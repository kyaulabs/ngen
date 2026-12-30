"""Decide one prepared encounter transfer on a private PostgreSQL registry."""

from contextlib import contextmanager
from hashlib import sha256
from pathlib import Path
import signal
import struct
import subprocess
import sys
import tempfile

from durable_market import line, send, session
from durable_transfer import ENV, Fixture, expect, run
from economy_pitr import wait_for
from portable_recovery import refuses
from region_fence import apply
from region_snapshot import RECEIPT, publish, read_exact, setup, storage_sample


OWNER = 'SELECT writer, epoch FROM ngen_region_v1.ownership WHERE region=7'


def decide(digest, move, *, epoch=1, transfer=81, tick=3):
    return (f'SELECT ngen_region_v1.decide(7, {int(epoch)}, {int(transfer)}, {int(tick)}, '
            f"decode('{digest.hex()}', 'hex'), {'true' if move else 'false'})")


def prepare(db, migrations):
    fleet, north = setup(db, migrations)
    run(*db.prefix, '-f', migrations / '012_region_handoff.sql')
    db.query('''
        CREATE ROLE coordinator LOGIN;
        GRANT USAGE ON SCHEMA ngen_region_v1 TO coordinator;
        GRANT EXECUTE ON FUNCTION ngen_region_v1.decide, ngen_region_v1.set_writer TO coordinator;
        INSERT INTO ngen_region_v1.handoff VALUES (81, 7, 1, 'north', 'south');
    ''')
    south = (*db.prefix[:-3], 'south', '-d', 'postgres')
    coordinator = (*db.prefix[:-3], 'coordinator', '-d', 'postgres')
    return fleet, north, south, coordinator


def verify(db, migrations):
    fleet, north, south, coordinator = prepare(db, migrations)
    # The former coordinator could move the ships without any recoverable cut.
    refuses(*db.prefix, '-c', "UPDATE ngen_region_v1.ownership SET writer='south', epoch=2 "
            "WHERE region=7 AND writer='north' AND epoch=1", why='committed snapshot required')
    expect(db.query(OWNER), 'north|1')
    sample = storage_sample()
    # Exercise the registry as the private fixture administrator. Even a valid
    # record visible in the current transaction has no durable receipt yet.
    digest = sha256(sample).digest()
    combined = ('BEGIN; SET LOCAL SESSION AUTHORIZATION north; '
                + publish(sample, digest) + '; RESET SESSION AUTHORIZATION; '
                "UPDATE ngen_region_v1.ownership SET writer='south', epoch=2, transfer=81, "
                f"acknowledgement=decode('{digest.hex()}', 'hex') WHERE region=7; ROLLBACK")
    refuses(*db.prefix, '-c', combined, why='committed snapshot required')
    expect(db.query('SELECT count(*) FROM ngen_region_v1.snapshot'), '0')
    move = decide(digest, True)
    abort = decide(digest, False)
    expect(run(*coordinator, '-c', move), 'stale')
    expect(run(*north, '-c', publish(sample, digest)), 'stored')
    # The transfer ID alone is not a receipt for this exact snapshot.
    refuses(*db.prefix, '-c', "UPDATE ngen_region_v1.ownership SET writer='south', "
            'epoch=2, transfer=81 WHERE region=7', why='committed snapshot required')
    expect(db.query(OWNER), 'north|1')
    for worker in (north, south):
        refuses(*worker, '-c', move, why='permission denied')
    for mismatch in (decide(bytes(32), True), decide(digest, True, tick=4),
                     decide(digest, True, epoch=2), decide(digest, True, transfer=82)):
        expect(run(*coordinator, '-c', mismatch), 'stale')
    expect(run(*coordinator, '-c', 'SET synchronous_commit=off; ' + move), 'unsafe')
    # A legacy direct grant must not be able to bypass synchronous decisions.
    direct = ("UPDATE ngen_region_v1.ownership SET writer='south', epoch=2, transfer=81, "
              f"acknowledgement=decode('{digest.hex()}', 'hex') WHERE region=7")
    refuses(*coordinator, '-c', direct, why='permission denied')
    db.query('GRANT SELECT, UPDATE ON ngen_region_v1.ownership TO coordinator; '
             'GRANT SELECT ON ngen_region_v1.handoff, ngen_region_v1.snapshot TO coordinator')
    refuses(*coordinator, '-c', 'SET synchronous_commit=off; ' + direct, why='registry function required')
    refuses(*coordinator, '-c', direct, why='registry function required')
    db.query('REVOKE SELECT, UPDATE ON ngen_region_v1.ownership FROM coordinator; '
             'REVOKE SELECT ON ngen_region_v1.handoff, ngen_region_v1.snapshot FROM coordinator')
    expect(db.query(OWNER), 'north|1')
    # An abort already waiting at the registry cannot overtake commit.
    with session(coordinator) as first, session(coordinator) as second:
        send(first, 'BEGIN; ' + move + ';')
        expect(line(first), 'destination')
        expect(db.query(OWNER), 'north|1')
        send(second, abort + ';')
        wait_for(db, "SELECT count(*) FROM pg_stat_activity WHERE usename='coordinator' "
                     "AND cardinality(pg_blocking_pids(pid)) > 0", '1', timeout=3)
        send(first, 'COMMIT; SELECT 1;')
        expect(line(first), '1')
        expect(line(second), 'stale')
    expect(db.query(OWNER), 'south|2')
    expect(apply(north, 1, 930, 1, 'deposit', 1, 1)['status'], 'stale')
    expect(apply(north, 2, 930, 1, 'deposit', 1, 1)['status'], 'stale')
    expect(apply(south, 2, 930, 1, 'deposit', 1, 1)['status'], 'ok')
    expect(fleet.ship(1), '1|live|3|0')
    # The commit reply may be lost. Retrying that decision does not issue another grant.
    expect(run(*coordinator, '-c', move), 'destination')
    expect(db.query(OWNER), 'south|2')
    # An explicit pause invalidates every pending decision. Only a fresh
    # coordinator assignment can resume the current owner, never a retry.
    expect(run(*coordinator, '-c', 'SELECT ngen_region_v1.set_writer(7,2,NULL)'), 't')
    for decision in (move, abort):
        expect(run(*coordinator, '-c', decision), 'stale')
    expect(db.query(OWNER), '|3')
    expect(run(*coordinator, '-c', "SELECT ngen_region_v1.set_writer(7,3,'north')"), 'f')
    expect(run(*coordinator, '-c', "SELECT ngen_region_v1.set_writer(7,2,'south')"), 'f')
    expect(run(*coordinator, '-c', "SELECT ngen_region_v1.set_writer(7,3,'south')"), 't')
    expect(db.query(OWNER), 'south|4')
    expect(apply(south, 2, 931, 1, 'withdraw', 1, 1)['status'], 'stale')
    expect(apply(south, 4, 931, 1, 'withdraw', 1, 1)['status'], 'ok')
    db.query('INSERT INTO ngen_region_v1.ownership(region) VALUES (8)')
    expect(run(*coordinator, '-c', "SELECT ngen_region_v1.set_writer(8,1,'north')"), 't')


@contextmanager
def process(probe, mode):
    with subprocess.Popen([probe, mode], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=ENV) as child:
        try:
            yield child
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=5)


def resume(db, child, writer, digest):
    # Only the committed registry row authorizes the coordinator's private reply.
    row = db.query("SELECT writer, epoch, transfer, encode(acknowledgement, 'hex') "
                   'FROM ngen_region_v1.ownership WHERE region=7')
    expect(row, f'{writer}|2|81|{digest.hex()}')
    grant = writer[:1].encode() + struct.pack('<Q', 2) + digest
    output, _ = child.communicate(input=grant, timeout=10)
    expect(child.returncode, 0)
    expect(output, b'resumed 4\n')


def interrupt(child):
    expect(child.poll(), None)
    child.kill()
    expect(child.wait(timeout=5), -signal.SIGKILL)


def restore(db, child, digest):
    stored = bytes.fromhex(db.query("SELECT encode(payload, 'hex') FROM ngen_region_v1.snapshot WHERE transfer=81"))
    expect(sha256(stored).digest(), digest)
    child.stdin.write(digest + stored)
    child.stdin.flush()


def restart(db, probe, writer, digest):
    mode = '--restart-source' if writer == 'north' else '--restart-destination'
    with process(probe, mode) as replacement:
        restore(db, replacement, digest)
        if writer == 'south':
            expect(read_exact(replacement, 1), b'L')
        resume(db, replacement, writer, digest)


@contextmanager
def prepared(probe):
    with process(probe, '--destination') as child:
        expect(read_exact(child, 1), b'R')
        yield child


def publish_cut(db, north, source):
    digest = read_exact(source, 32)
    payload = read_exact(source, 8802)
    expect(sha256(payload).digest(), digest)
    expect(run(*north, '-c', publish(payload, digest)), 'stored')
    expect(db.query(RECEIPT), f'7|1|81|3|{digest.hex()}')
    return digest


def route(db, migrations, probe, move):
    _, north, _, coordinator = prepare(db, migrations)
    writer = 'south' if move else 'north'
    with process(probe, '--route') as launcher:
        digest = publish_cut(db, north, launcher)
        restore(db, launcher, digest)
        expect(read_exact(launcher, 1), b'L')
        with session(coordinator) as transaction:
            send(transaction, 'BEGIN; ' + decide(digest, move) + ';')
            expect(line(transaction), 'destination' if move else 'source')
            expect(db.query(OWNER), 'north|1')
            # Reconnect requests arrive during the decision. Neither pilot
            # may advance or receive a new route on an uncommitted result.
            launcher.stdin.write(b'P')
            launcher.stdin.flush()
            expect(read_exact(launcher, 1), b'P')
            send(transaction, 'COMMIT; SELECT 1;')
            expect(line(transaction), '1')
        resume(db, launcher, writer, digest)
        print(f'{writer}/2: both pilots reconnected directly, vessels 42/43, tick 4')


def rehearse(db, migrations, probe, scenario):
    fleet, north, south, coordinator = prepare(db, migrations)
    with prepared(probe) as destination, process(probe, '--source') as source:
        digest = publish_cut(db, north, source)
        source.stdin.write(digest)
        source.stdin.flush()
        restore(db, destination, digest)
        expect(read_exact(destination, 1), b'L')
        expect(db.query(OWNER), 'north|1')
        if scenario in ('abort', 'source lost before commit'):
            if scenario == 'source lost before commit':
                # Disconnect while the transaction still holds a tentative move.
                with session(coordinator) as transaction:
                    send(transaction, 'BEGIN; ' + decide(digest, True) + ';')
                    expect(line(transaction), 'destination')
                    interrupt(source)
                db.stop()
                db.start()
                expect(db.query(OWNER), 'north|1')
            interrupt(destination)
            expect(run(*coordinator, '-c', decide(digest, False)), 'source')
            if scenario == 'abort':
                resume(db, source, 'north', digest)
            else:
                restart(db, probe, 'north', digest)
            winner, loser = north, south
        else:
            if scenario == 'destination lost after commit':
                # Do not read the decision reply. Discover commit from the registry.
                with session(coordinator) as transaction:
                    send(transaction, 'BEGIN; ' + decide(digest, True) + '; COMMIT;')
                    wait_for(db, OWNER, 'south|2', timeout=3)
                    interrupt(destination)
                db.stop()
                db.start()
                expect(run(*coordinator, '-c', decide(digest, False)), 'stale')
                expect(run(*coordinator, '-c', decide(digest, True)), 'destination')
                expect(source.poll(), None)
                restart(db, probe, 'south', digest)
            else:
                expect(run(*coordinator, '-c', decide(digest, True)), 'destination')
                interrupt(source)
                resume(db, destination, 'south', digest)
            winner, loser = south, north
        expect(run(*coordinator, '-c', decide(digest, winner == north)), 'stale')
        expect(apply(north, 1, 930, 1, 'deposit', 1, 1)['status'], 'stale')
        expect(apply(loser, 2, 930, 1, 'deposit', 1, 1)['status'], 'stale')
        expect(apply(winner, 2, 930, 1, 'deposit', 1, 1)['status'], 'ok')
        expect(fleet.ship(1), '1|live|3|0')
        print(f'{scenario}: {db.query(OWNER)} resumed tick 4, one deposit')


def exercise(pg_bin, migrations, check, *args, directory='/tmp'):
    with tempfile.TemporaryDirectory(prefix='ngen-handoff-', dir=directory) as scratch:
        db = Fixture(Path(scratch), None, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            check(db, migrations, *args)
        finally:
            db.stop()


if __name__ == '__main__':
    pg_bin, migrations = map(Path, sys.argv[1:3])
    if len(sys.argv) == 5 and sys.argv[4] == '--routing':
        for move in (True, False):
            exercise(pg_bin, migrations, route, Path(sys.argv[3]), move)
    elif len(sys.argv) == 4:
        for case in ('abort', 'move', 'source lost before commit', 'destination lost after commit'):
            exercise(pg_bin, migrations, rehearse, Path(sys.argv[3]), case)
    elif len(sys.argv) == 3:
        exercise(pg_bin, migrations, verify)
    else:
        raise SystemExit('usage: region_handoff.py PG_BIN MIGRATIONS [PROBE [--routing]]')
