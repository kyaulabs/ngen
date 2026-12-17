"""Exercise the native economy worker on a private PostgreSQL socket."""

from pathlib import Path
import re
import select
import subprocess
import sys
import tempfile

from durable_market import send
from durable_transfer import ENV, Fixture, expect
from durable_wrecks import Fleet
from economy_pitr import snapshot, wait_for


def check(db, case, extra=''):
    subprocess.run([db.probe_program, f'[{case}]'], input=db.conn + '\n' + extra, text=True, env=ENV,
                   check=True, timeout=20)


def outage(db):
    before = snapshot(db)
    db.query('''
        CREATE FUNCTION ngen_ledger_v1.pause() RETURNS trigger LANGUAGE plpgsql AS $$
        BEGIN PERFORM pg_sleep(10); RETURN NEW; END $$;
        CREATE CONSTRAINT TRIGGER fault AFTER INSERT ON ngen_ledger_v1.outbox
            DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION ngen_ledger_v1.pause();
    ''')
    blocked = ("SELECT count(*) FROM pg_stat_activity WHERE application_name='ngen_ledger_probe' "
               "AND wait_event='PgSleep'")
    with subprocess.Popen([db.probe_program, '[outage]'], env=ENV, text=True,
                          stdin=subprocess.PIPE, stderr=subprocess.PIPE) as client:
        try:
            send(client, db.conn)
            wait_for(db, blocked, '1', timeout=4)
            send(client, 'blocked')
            if not select.select([client.stderr], [], [], 3)[0]:
                raise AssertionError('simulation failed to advance while commit was stalled')
            expect(client.stderr.readline().strip(), 'ticks=600 rejected=600000')
            expect(db.query(blocked), '1')
            db.stop()
            _, errors = client.communicate('stopped\n', timeout=10)
            if client.returncode or errors:
                raise AssertionError(f'outage worker failed: {client.returncode} {errors}')
        finally:
            if client.poll() is None:
                client.kill()
    db.start()
    db.query('DROP TRIGGER fault ON ngen_ledger_v1.outbox; DROP FUNCTION ngen_ledger_v1.pause()')
    expect(snapshot(db), before)
    check(db, 'reopen')
    expect(db.balances(), '99\n36')
    expect(db.query('SELECT operation_id FROM ngen_ledger_v1.outbox WHERE operation_id >= 1000'), '1000')


def fighter_loss(program=None):
    # The independent persistence build replays the same pinned observation.
    # With a combined transport build, capture it directly from the seeded run.
    recorded = 'fighter_loss slot=200 generation=1 observed=80'
    if program is not None:
        result = subprocess.run([program, '[fighter-loss]'], text=True, capture_output=True,
                                check=True, timeout=30, env=ENV)
        lines = [line for line in result.stdout.splitlines() if line.startswith('fighter_loss ')]
        expect(lines, [recorded])
        recorded = lines[0]
    slot, generation, tick = map(int, re.fullmatch(
        r'fighter_loss slot=(\d+) generation=(\d+) observed=(\d+)', recorded).groups())
    return tick * 1000 + slot, generation


def verify(db, migrations, loss):
    Fleet(db, migrations)
    check(db, 'payments')
    expect(db.balances(), '100\n35')
    expect(db.query('SELECT count(*) FROM ngen_ledger_v1.journal'), '64')
    expect(db.query('SELECT count(*) FROM ngen_ledger_v1.outbox WHERE NOT delivered'), '64')
    db.query('GRANT market_worker, lifecycle_worker, factory_worker TO ledger_worker')
    outage(db)
    check(db, 'market')
    expect(db.query('SELECT station, vessel FROM ngen_market_v1.inventory ORDER BY actor'), '5|0\n10|0\n5|2')
    expect(db.query('SELECT operation_id, amount FROM ngen_ledger_v1.journal WHERE operation_id > 1000'), '2001|8')
    expect(db.balances(), '91\n44')
    operation, generation = loss
    check(db, 'vessel', f'{operation} {generation}\n')
    expect(db.query("SELECT operation_id, receipt->>'units' FROM ngen_lifecycle_v1.history "
                    "WHERE request->>'action'='destroy'"), f'{operation}|2')
    expect(db.query('SELECT station, vessel FROM ngen_market_v1.inventory WHERE actor=3'), '7|0')
    expect(db.query('SELECT generation, units FROM ngen_lifecycle_v1.wreck'), '1|0')
    check(db, 'industry')
    expect(db.query('SELECT station, vessel FROM ngen_market_v1.inventory WHERE actor=3'), '4|0')
    expect(db.query('SELECT job, parts FROM ngen_industry_v1.output'), '4000|1')
    check(db, 'regional-industry')
    expect(db.query('SELECT station FROM ngen_market_v1.inventory WHERE actor=2'), '1')
    expect(db.query("SELECT count(*) FROM ngen_industry_v1.history WHERE operation_id >= 6000 "
                    "AND receipt->>'progress_ms'='2001'"), '3')
    expect(db.query('SELECT job, parts FROM ngen_industry_v1.output WHERE job >= 6000 ORDER BY job'),
           '6000|1\n6010|1\n6020|1')
    check(db, 'drain')
    expect(db.query('SELECT operation_id FROM ngen_ledger_v1.journal WHERE operation_id >= 5000 '
                    'ORDER BY operation_id'), '5000\n5001')
    expect(db.balances(), '91\n44')


if __name__ == '__main__':
    probe, pg_bin, migrations, *fleet = map(Path, sys.argv[1:])
    loss = fighter_loss(*fleet)
    with tempfile.TemporaryDirectory(prefix='ngen-worker-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            verify(db, migrations, loss)
        finally:
            db.stop()
