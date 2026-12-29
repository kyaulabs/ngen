"""Publish one encounter in a private PostgreSQL cluster, outside flight ticks."""

from contextlib import contextmanager
from hashlib import sha256
import json
import os
from pathlib import Path
import select
import struct
import subprocess
import sys
import tempfile

from durable_market import line, send, session
from durable_transfer import ENV, Fixture, expect, run
from economy_pitr import wait_for
from portable_recovery import refuses
from region_fence import apply, provision, request


def storage_sample():
    # Persistence-only CTest: exercise the store envelope without linking Jolt.
    # The zero-filled solver area is never passed to a native reader.
    header = struct.pack('<4s5Q', b'NER\x01', 7, 1, 81, 1, 1)
    binding = struct.pack('<4s64x6Q', b'NEC\x02', 11, 3, 1, 42, 3, 43)
    return header.ljust(198, b'\0') + binding.ljust(8604, b'\0')


def publish(payload, digest, *, tick=3, epoch=1, transfer=81):
    return (f'SELECT ngen_region_v1.publish(7, {int(epoch)}, {int(transfer)}, {int(tick)}, '
            f"decode('{payload.hex()}', 'hex'), decode('{digest.hex()}', 'hex'))")


def read_exact(child, size):
    record = b''
    while len(record) < size:
        if not select.select([child.stdout], [], [], 5)[0]:
            raise AssertionError('snapshot timed out')
        data = os.read(child.stdout.fileno(), size - len(record))
        if not data:
            raise AssertionError('incomplete migration record')
        record += data
    return record


@contextmanager
def quiesce(probe):
    if probe is None:
        payload = storage_sample()
        yield payload, sha256(payload).digest()
        return
    with subprocess.Popen([probe, '--publish'], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, env=ENV) as child:
        try:
            record = read_exact(child, 32 + 8802)
            digest, payload = record[:32], record[32:]
            expect(sha256(payload).digest(), digest)
            yield payload, digest
            # Only acknowledge the matching receipt after synchronous COMMIT.
            expect(child.communicate(input=digest, timeout=5)[0], b'')
            expect(child.returncode, 0)
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=5)


RECEIPT = ("SELECT region, epoch, transfer, tick, encode(digest, 'hex') "
           'FROM ngen_region_v1.snapshot WHERE transfer=81')


def store(db, north, payload, digest):
    statement = publish(payload, digest)
    south = (*db.prefix[:-3], 'south', '-d', 'postgres')
    expect(run(*south, '-c', statement), 'stale')
    expect(run(*north, '-c', publish(payload, digest, epoch=2)), 'stale')
    expect(run(*north, '-c', publish(payload, digest, tick=4)), 'invalid')
    expect(run(*north, '-c', publish(payload, digest, transfer=82)), 'invalid')
    expect(run(*north, '-c', publish(payload, bytes(32))), 'invalid')
    for damaged in (payload[:-1], payload + b'\0', b'NER\x02' + payload[4:],
                    payload[:198] + b'NEC\x01' + payload[202:],
                    payload[:282] + struct.pack('<Q', 2) + payload[290:]):
        expect(run(*north, '-c', publish(damaged, sha256(damaged).digest())), 'invalid')
    expect(db.query('SELECT count(*) FROM ngen_region_v1.snapshot'), '0')
    # A result inside the transaction is not a durable acknowledgement.
    with session(north) as source:
        send(source, 'BEGIN; ' + statement + ';')
        expect(line(source), 'stored')
        expect(db.query(RECEIPT), '')
        send(source, 'ROLLBACK; SELECT 1;')
        expect(line(source), '1')
    expect(db.query(RECEIPT), '')
    expect(run(*north, '-c', 'SET synchronous_commit=off; ' + statement), 'unsafe')
    with session(north) as source:
        send(source, 'BEGIN; ' + request(1, 925, 3, 'lock') + ';')
        expect(json.loads(line(source))['state'], 'pending')
        send(source, statement + ';')
        expect(line(source), 'busy')
        send(source, 'ROLLBACK; SELECT 1;')
        expect(line(source), '1')
    # A later command already waiting at the barrier cannot change the cut.
    with session(north) as source, session(north) as delayed:
        send(source, 'BEGIN; ' + statement + ';')
        expect(line(source), 'stored')
        send(delayed, request(1, 927, 3, 'lock') + ';')
        wait_for(db, "SELECT count(*) FROM pg_stat_activity WHERE usename='north' "
                     "AND wait_event_type='Lock' AND cardinality(pg_blocking_pids(pid)) > 0", '1', timeout=3)
        send(source, 'COMMIT; SELECT 1;')
        expect(line(source), '1')
        expect(json.loads(line(delayed))['status'], 'stale')
    expect(run(*north, '-c', statement), 'stored')
    changed = bytearray(payload)
    changed[28] ^= 2  # Other source frame, same tick and transfer.
    expect(run(*north, '-c', publish(changed, sha256(changed).digest())), 'conflict')
    changed = bytearray(payload)
    struct.pack_into('<Q', changed, 20, 82)
    expect(run(*north, '-c', publish(changed, sha256(changed).digest(), transfer=82)), 'conflict')
    expect(db.query(RECEIPT), f'7|1|81|3|{digest.hex()}')


def setup(db, migrations):
    fleet = provision(db, migrations)
    run(*db.prefix, '-f', migrations / '011_region_snapshot.sql')
    db.query('GRANT EXECUTE ON FUNCTION ngen_region_v1.publish(bigint,bigint,bigint,bigint,bytea,bytea) '
             'TO north, south')
    north = (*db.prefix[:-3], 'north', '-d', 'postgres')
    expect(db.query('SHOW fsync'), 'on')
    expect(db.query('SHOW synchronous_commit'), 'on')
    expect(apply(north, 1, 926, 1, 'withdraw', 1, 1)['status'], 'ok')
    return fleet, north


def verify(db, migrations, probe=None):
    fleet, north = setup(db, migrations)
    with quiesce(probe) as (payload, digest):
        store(db, north, payload, digest)
    del payload  # The source has exited. Only its expected receipt is retained.
    db.stop()
    db.start()
    expect(db.query(RECEIPT), f'7|1|81|3|{digest.hex()}')
    stored = bytes.fromhex(db.query("SELECT encode(payload, 'hex') FROM ngen_region_v1.snapshot WHERE transfer=81"))
    expect(sha256(stored).digest(), digest)
    if probe is not None:
        subprocess.run([probe, '--recover'], input=digest + stored, check=True, timeout=15, env=ENV)
        print('Fresh process: both pilots and contacts matched through tick 123; one collateral at 4')
    expect(apply(north, 1, 928, 1, 'deposit', 1, 1)['status'], 'stale')
    expect(fleet.ship(1), '1|live|2|1')
    expect(fleet.ship(3), '1|live|5|2')
    expect(db.query('SELECT count(*) FROM ngen_lifecycle_v1.history'), '0')
    expect(db.query('SELECT writer, epoch FROM ngen_region_v1.ownership'), 'north|1')
    refuses(*north, '-c', 'DELETE FROM ngen_region_v1.snapshot', why='permission denied')
    expect(fleet.trade(1, 929, 3, 'post', 'sell', 1, 1, 4)['status'], 'ok')
    print(f'Region 7, epoch 1, transfer 81, tick 3: {len(stored)} bytes survived restart')


if __name__ == '__main__':
    pg_bin, migrations, *native = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-snapshot-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), None, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            verify(db, migrations, *native)
        finally:
            db.stop()
