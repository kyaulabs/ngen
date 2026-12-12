"""Recover a private mixed economy at a named PostgreSQL restore point."""

import json
from pathlib import Path
import sys
import tempfile
import time

from durable_property import apply as property_command
from durable_transfer import Fixture, expect, run
from durable_wrecks import Fleet


def provision(db, migrations):
    fleet = Fleet(db, migrations)
    db.query('''
        -- A previously saved pose, not a live sample inferred from the WAL clock.
        INSERT INTO ngen_ledger_v1.recovery_pose (tick, vessel_id, x_mm, y_mm, z_mm)
            VALUES (120, 7001, -8100, 0, 22);
        INSERT INTO ngen_property_v1.principal VALUES (1, 'npc'), (2, 'individual'), (3, 'individual');
        INSERT INTO ngen_property_v1.parcel (id, kind, parent_id, parent_kind, protected, registrar,
                                             initial_owner, initial_stock)
        VALUES (10, 'sector', NULL, NULL, false, 1, 3, 0),
               (42, 'station', 10, 'sector', false, 1, 3, 12);
        INSERT INTO ngen_faction_v1.outpost (sector, npc, recruit) VALUES (10, 1, 2);
    ''')
    return fleet


def seed(db, migrations):
    fleet = provision(db, migrations)
    expect(property_command(db.prefix, 940, 3, 42, 'grant', 0, 2, 'resource')['grant_version'], 1)
    expect(json.loads(db.query("SELECT ngen_faction_v1.apply(941,0,'produce',1000)"))['job'], 941)
    expect(fleet.market.apply(942, 2, 'post', 'sell', 1, 4, 4)['status'], 'ok')
    expect(fleet.apply(943, 3, 'lock', 1)['status'], 'ok')
    return fleet


def settle(fleet):
    db = fleet.db
    expect(fleet.apply(944, 3, 'destroy', 1)['units'], 2)
    expect(fleet.apply(945, 3, 'recover', 1)['generation'], 2)
    expect(fleet.apply(946, 3, 'salvage', 2, 1)['units'], 2)
    expect(fleet.trade(2, 947, 3, 'fill', 'sell', 1, 2)['total'], 8)
    expect(db.transfer(948, 7), 'ok 948 93 50')
    expect(db.probe('deliver', 947, 20, 8), 'ok')
    expect(db.probe('ack', 947), 'ok')
    expect(property_command(db.prefix, 949, 2, 42, 'extract', 1, amount=5)['remaining'], 7)
    expect(property_command(db.prefix, 950, 3, 42, 'transfer', 1, 1)['title_version'], 2)
    expect(property_command(db.prefix, 951, 1, 42, 'revoke', 1, 2, 'resource')['grant_version'], 2)
    for op, now in ((952, 5000), (953, 9000), (954, 11000)):
        expect(fleet.industry.apply(op, 1, 'advance', 941, now)['status'], 'ok')
    expect(json.loads(db.query("SELECT ngen_faction_v1.apply(955,1,'establish',NULL)"))['part_spent'], True)
    expect(json.loads(db.query('SELECT ngen_faction_v1.complete(2,2,true)'))['commendation'], 1)
    expect(fleet.apply(956, 3, 'lock', 2)['status'], 'ok')
    expect(fleet.apply(957, 3, 'destroy', 2)['units'], 2)
    expect(fleet.apply(958, 1, 'lock', 1)['state'], 'pending')


def snapshot(db):
    # Compare complete rows, including the canonical requests, receipts, holds
    # and cursors, in one read of this small, quiescent synthetic fixture.
    tables = {
        'ledger': 'account journal outbox inbox recovery_clock recovery_event recovery_pose',
        'market': 'inventory listing head history',
        'industry': 'job output history',
        'property': 'principal parcel entitlement head history',
        'faction': 'outpost history reward',
        'lifecycle': 'ship wreck history admission',
    }
    fields = []
    for schema, names in tables.items():
        for name in names.split():
            table = f'ngen_{schema}_v1.{name}'
            fields.append(f"'{table}', (SELECT jsonb_agg(t ORDER BY to_jsonb(t)) FROM {table} t)")
    return json.loads(db.query(f"SELECT jsonb_build_object({', '.join(fields)})"))


def wait_for(db, sql, expected, timeout=15):
    deadline = time.monotonic() + timeout
    while (value := db.query(sql)) != expected:
        if time.monotonic() >= deadline:
            raise AssertionError(f'{sql}: timed out waiting for {expected!r}, last saw {value!r}')
        time.sleep(0.05)


def backup(source, staging):
    expect(source.query('SHOW fsync'), 'on')
    expect(source.query('SHOW synchronous_commit'), 'on')
    run(source.pg_bin / 'pg_basebackup', '-h', source.socket, '-U', 'fixture', '-w', '-D', staging.data,
        '--wal-method=stream', '--checkpoint=fast', '--manifest-checksums=SHA256')
    run(source.pg_bin / 'pg_verifybackup', staging.data)


def replay(source, staging, target, timeout=15):
    segment = source.query('SELECT pg_walfile_name(pg_switch_wal())')
    wait_for(source, 'SELECT last_archived_wal FROM pg_stat_archiver', segment)
    source.stop()
    # Both data directories are two levels below the private scratch root.
    # Only the verified base and archived segments are available to replay.
    with (staging.data / 'postgresql.conf').open('a', encoding='utf-8') as config:
        config.write("""
archive_mode = off
restore_command = 'cp ../../archive/%f %p'
recovery_target_timeline = 'current'
recovery_target_name = 'ngen_b6'
recovery_target_action = 'pause'
""")
    (staging.data / 'recovery.signal').touch(exist_ok=False)
    staging.start()
    wait_for(staging, 'SELECT pg_get_wal_replay_pause_state()', 'paused', timeout)
    expect(staging.query('SELECT pg_last_wal_replay_lsn()'), target)
    expect(staging.query('SELECT pg_is_in_recovery()'), 't')
    expect(staging.query('SHOW transaction_read_only'), 'on')
    return segment


def verify(source, staging, migrations):
    fleet = seed(source, migrations)
    backup(source, staging)
    settle(fleet)
    expected = snapshot(source)
    target = source.query("SELECT pg_create_restore_point('ngen_b6')")
    # This payment is durable on the source but deliberately beyond the recovery target.
    expect(source.transfer(959, 1), 'ok 959 92 51')
    segment = replay(source, staging, target)
    expect(staging.balances(), '93\n50')
    expect(staging.query('SELECT tick, vessel_id, x_mm, y_mm, z_mm FROM ngen_ledger_v1.recovery_pose'),
           '120|7001|-8100|0|22')
    expect(staging.query('SELECT count(*) FROM ngen_ledger_v1.journal WHERE operation_id=959'), '0')
    expect(staging.query('SELECT operation_id, delivered FROM ngen_ledger_v1.outbox ORDER BY operation_id'),
           '947|t\n948|f')
    expect(staging.query("SELECT remaining FROM ngen_market_v1.listing WHERE side='sell' AND listing=1"), '2')
    expect(staging.query('SELECT actor, generation, state FROM ngen_lifecycle_v1.ship ORDER BY actor'),
           '1|1|pending\n3|2|destroyed')
    expect(staging.query('SELECT generation, units FROM ngen_lifecycle_v1.wreck ORDER BY generation'), '1|0\n2|2')
    expect(staging.query('SELECT owner, title_version, remaining FROM ngen_property_v1.parcel WHERE id=42'), '1|2|7')
    expect(staging.query('SELECT version, active FROM ngen_property_v1.entitlement'), '2|f')
    expect(staging.query('SELECT job, parts FROM ngen_industry_v1.output'), '941|1')
    expect(staging.query("SELECT actor, receipt->>'commendation' FROM ngen_faction_v1.reward"), '2|1')
    actual = snapshot(staging)
    for table, rows in expected.items():
        if actual[table] != rows:
            raise AssertionError(f'{table} does not match the source at the restore point')
    print(f'Replayed {segment} to ngen_b6 at {target}: {len(actual)} tables match, payment 959 excluded')


def drill(probe, pg_bin, migrations, exercise, *, directory):
    # The full corpus needs disk-backed data and WAL. Keep socket paths short
    # even when the build directory would exceed Linux's 107-byte limit.
    with (tempfile.TemporaryDirectory(prefix='ngen-pitr-', dir=directory) as scratch,
          tempfile.TemporaryDirectory(prefix='ngen-sockets-', dir='/tmp') as sockets):
        work = Path(scratch)
        (work / 'source').mkdir(mode=0o700)
        (work / 'staging').mkdir(mode=0o700)
        source = Fixture(work / 'source', probe, pg_bin, migrations / '001_ledger.sql',
                         socket=Path(sockets) / 'source')
        staging = Fixture(work / 'staging', probe, pg_bin, migrations / '001_ledger.sql',
                          socket=Path(sockets) / 'staging', initialize=False)
        (work / 'archive').mkdir(mode=0o700)
        with (source.data / 'postgresql.conf').open('a', encoding='utf-8') as config:
            config.write("""
archive_mode = on
archive_command = 'test ! -f ../../archive/%f && cp %p ../../archive/%f'
""")
        source.start()
        try:
            exercise(source, staging, migrations)
        finally:
            staging.stop()
            source.stop()


if __name__ == '__main__':
    drill(*map(Path, sys.argv[1:]), verify, directory='/tmp')
