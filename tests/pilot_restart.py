"""Private, optional restart rehearsal across the SDK, flight and persistence builds."""

from contextlib import nullcontext
import json
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time

from durable_market import Market, command as market_command, send, session
from durable_transfer import ENV, Fixture, expect
from police_restart import commit, create_log, recover


def barrier(launcher, message):
    if not select.select([launcher.stdout], [], [], 16)[0]:
        raise AssertionError(f'maintenance timed out before {message}')
    expect(launcher.stdout.readline().strip(), message)


def check_payments(db):
    expect(db.balances(), '91\n44')
    expect(db.query('SELECT operation_id, amount FROM ngen_ledger_v1.journal ORDER BY 1'),
           '711|8\n712|1')


FILL = (711, 1, 'fill', 'sell', 1, 2)
TRANSFER = ('transfer', 1, 712, 10, 20, 1)


def verify_receipts(db, market, purchase):
    expect(market.apply(*FILL), purchase)
    expect(db.probe(*TRANSFER), 'ok 712 91 44')
    check_payments(db)
    expect(market.listings('sell'), '1|2|4')
    expect(db.query('SELECT station, vessel FROM ngen_market_v1.inventory ORDER BY actor'),
           '5|0\n8|0\n5|2')


def lose_transfer_reply(db):
    db.kill_worker(TRANSFER, lambda: db.query('SELECT operation_id FROM ngen_ledger_v1.outbox '
                                             'WHERE operation_id=712'), hold=True)


def crash(launcher, db, market):
    barrier(launcher, 'confirmed defense 3')
    # Drop both worker replies. Observe the original receipts independently;
    # neither command is retried until the active server has been reaped.
    with session(market.worker) as worker:
        send(worker, f'BEGIN; {market_command(*FILL)}; COMMIT;')
        deadline = time.monotonic() + 3
        while not (stored := db.query('SELECT receipt FROM ngen_market_v1.history WHERE operation_id=711')):
            if time.monotonic() >= deadline:
                raise AssertionError('fill did not commit')
            time.sleep(0.01)
    original = json.loads(stored)
    expect((original['status'], original['total']), ('ok', 8))
    lose_transfer_reply(db)
    expect(db.query('SELECT debit_after, credit_after FROM ngen_ledger_v1.journal WHERE operation_id=712'),
           '91|44')
    send(launcher, 'ok')
    barrier(launcher, 'crashed 11')
    verify_receipts(db, market, original)
    send(launcher, 'ok')
    barrier(launcher, 'restored 12')
    check_payments(db)
    send(launcher, 'ok')
    barrier(launcher, 'crashed 12')
    verify_receipts(db, market, original)
    send(launcher, 'ok')
    barrier(launcher, 'restored 13')
    check_payments(db)
    send(launcher, 'ok')
    expect(launcher.wait(timeout=10), 0)
    check_payments(db)
    print(launcher.stdout.read().strip())
    print('Recovered defense and collateral across two server deaths; retried 711/712, balances 91/44')


def rehearse(launcher, db, market, police, purchase):
    # 7/42 is actor 1; in the shared encounter 8/43 is actor 2. Only the
    # single-pilot SDK rehearsal needs a separate encounter probe.

    with (session((police,)) if police else nullcontext()) as owner:
        barrier(launcher, 'stopped 2')
        if owner:
            offense = commit(db, owner, 1, 2, 'strike')
            expect(offense, (1, 2, 0, 0, 100, 80, 1, 1))
        # Do not publish either cut with an uncertain transfer.
        lose_transfer_reply(db)
        expect(db.probe(*TRANSFER), 'ok 712 91 44')
        send(launcher, 'ok')
        barrier(launcher, 'exited')
    db.stop()
    db.start()
    with (session((police,)) if police else nullcontext()) as owner:
        if owner:
            recover(db, owner, 1)
            expect(commit(db, owner, 2, 2, 'clock'), offense)
        verify_receipts(db, market, purchase)
        send(launcher, 'ok')
        if not owner:
            # Instance 12 must be gone and 13 restored before either pilot rejoins.
            barrier(launcher, 'restored 13')
            send(launcher, 'ok')
            barrier(launcher, 'stopped 3')
            check_payments(db)
            send(launcher, 'ok')
            barrier(launcher, 'exited 3')
            db.stop()
            db.start()
            verify_receipts(db, market, purchase)
            send(launcher, 'ok')
            barrier(launcher, 'restored 14')
            send(launcher, 'ok')
        expect(launcher.wait(timeout=10), 0)
        check_payments(db)
        if owner:
            expect(commit(db, owner, 3, 3, 'clock'), offense)
            expect(commit(db, owner, 4, 302, 'clock'), (1, 2, 302, 0, 100, 80, 1, 1))
            expect(commit(db, owner, 5, 602, 'clock'), (1, 2, 302, 602, 0, 80, 1, 1))
    print('One fill, one transfer, balances 91/44;',
          'pilot resumed 2 -> 3, police 302/602' if police else 'two pilots resumed 2 -> 3 -> 4, police 302/542')


if __name__ == '__main__':
    recovery = sys.argv[1:2] == ['--recovery']
    if recovery or sys.argv[1:2] == ['--encounter']:
        consumer, ledger_probe, pg_bin, migrations = [Path(p).resolve() for p in sys.argv[2:]]
        police_probe = None
    else:
        consumer, police_probe, ledger_probe, pg_bin, migrations = [Path(p).resolve() for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix='ngen-restart-', dir='/tmp') as scratch:
        root = Path(scratch)
        fixture = Fixture(root, ledger_probe, pg_bin, migrations / '001_ledger.sql')
        fixture.start()
        try:
            station = Market(fixture, migrations)
            if police_probe:
                create_log(fixture)
            expect(station.apply(710, 2, 'post', 'sell', 1, 4, 4)['status'], 'ok')
            if recovery:
                command = [consumer, '--recovery-ledger']
            else:
                purchase = station.apply(*FILL)
                expect((purchase['status'], purchase['total']), ('ok', 8))
                command = [consumer, '--maintenance' if police_probe else '--encounter-maintenance']
            with subprocess.Popen(command, cwd=root, env=ENV, text=True,
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE) as process:
                try:
                    if recovery:
                        crash(process, fixture, station)
                    else:
                        rehearse(process, fixture, station, police_probe, purchase)
                finally:
                    if process.poll() is None:
                        process.kill()
        finally:
            fixture.stop()
