"""Test durable property operations and restore on real private PostgreSQL."""

from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import select
import subprocess
import sys
import tempfile

from durable_transfer import ENV, Fixture, expect, run
from portable_recovery import json_arg, refuses


SCHEMA = 'ngen_property_v1'


def text(value):
    # Fixed fixture tokens, not a user-facing SQL interface.
    if isinstance(value, str):
        if not value.isalpha():
            raise AssertionError('unexpected fixture token')
        return "'" + value + "'"
    return str(value) if value is not None else 'NULL'


def apply(prefix, operation, actor, asset, action, version, subject=None, kind=None, amount=None):
    values = ', '.join(map(text, (operation, actor, asset, action, version, subject, kind, amount)))
    return json.loads(run(*prefix, '-c', f'SELECT {SCHEMA}.apply({values})'))


def competing_baselines(db, migration):
    db.query('CREATE DATABASE baseline_staging')
    stage = (*db.prefix[:-1], 'baseline_staging')
    run(*stage, '-f', migration)

    def restore(identity):
        baseline = dict(format='ngen-property-1', through=0, parcels=[], history=[],
                        principals=[dict(id=identity, kind='npc')])
        return f'SELECT {SCHEMA}.restore({json_arg(baseline)})'

    with subprocess.Popen(stage, env=ENV, text=True, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as older:
        try:
            older.stdin.write(f'BEGIN ISOLATION LEVEL REPEATABLE READ;\nSELECT count(*) FROM {SCHEMA}.principal;\n')
            older.stdin.flush()
            if not select.select([older.stdout], [], [], 5)[0]:
                raise AssertionError('old transaction did not take its snapshot')
            expect(older.stdout.readline().strip(), '0')
            expect(run(*stage, '-c', restore(10)), '0')
            _, error = older.communicate(f'{restore(20)};\nCOMMIT;\n', timeout=5)
            if older.returncode == 0 or 'could not serialize' not in error:
                raise AssertionError('the older snapshot did not reject its competing baseline')
        finally:
            if older.poll() is None:
                older.kill()
    expect(run(*stage, '-c', f'SELECT id FROM {SCHEMA}.principal'), '10')


def verify(db, migrations, scratch):
    db.setup()
    run(*db.prefix, '-f', migrations / '002_recovery.sql')
    ledger_receipt = db.transfer(71)
    expect(ledger_receipt, 'ok 71 75 60')
    path = migrations / '003_property.sql'
    if not path.is_file():
        raise AssertionError('durable property registry is missing')
    run(*db.prefix, '-f', path)
    db.query(f'''
        CREATE ROLE title_worker LOGIN;
        GRANT USAGE ON SCHEMA {SCHEMA} TO title_worker;
        GRANT EXECUTE ON FUNCTION {SCHEMA}.apply(bigint,bigint,bigint,text,bigint,bigint,text,bigint)
            TO title_worker;
        GRANT SELECT ON {SCHEMA}.entitlement TO title_worker;
        INSERT INTO {SCHEMA}.principal VALUES (1, 'npc'), (2, 'individual'), (3, 'group'), (4, 'individual');
        INSERT INTO {SCHEMA}.parcel (id, kind, parent_id, parent_kind, protected, registrar, initial_owner, initial_stock)
        VALUES (10, 'sector', NULL, NULL, false, 1, NULL, 0),
               (11, 'sector', NULL, NULL, true, 1, 1, 0),
               (20, 'planet', 10, 'sector', false, 1, 3, 0),
               (30, 'moon', 20, 'planet', false, 1, 2, 12),
               (40, 'station', 11, 'sector', false, 1, 3, 0);
    ''')
    worker = (*db.prefix[:-3], 'title_worker', '-d', 'postgres')

    def perform(operation, actor, asset, action, version, subject=None, kind=None, amount=None):
        return apply(worker, operation, actor, asset, action, version, subject, kind, amount)

    expect(perform(100, 2, 10, 'claim', 0, 2)['status'], 'denied')
    expect(perform(100, 1, 11, 'transfer', 1, 3)['status'], 'denied')
    contenders = [(101, 1, 10, 'claim', 0, 3), (102, 1, 10, 'claim', 0, 4)]
    with ThreadPoolExecutor(max_workers=4) as tasks:
        outcomes = list(tasks.map(lambda args: perform(*args), contenders))
    expect(sorted(result['status'] for result in outcomes), ['ok', 'stale'])
    winner = outcomes[[result['status'] for result in outcomes].index('ok')]
    owner = winner['owner']
    contender = 4 if owner == 3 else 3
    with ThreadPoolExecutor(max_workers=8) as tasks:
        replays = list(tasks.map(lambda _: perform(105, owner, 10, 'transfer', 1, contender), range(8)))
    expect(replays, [replays[0]] * 8)
    expect(replays[0]['status'], 'ok')
    expect(replays[0]['title_version'], 2)
    expect(perform(105, owner, 10, 'transfer', 1, 2)['status'], 'conflict')
    expect(perform(105, contender, 10, 'transfer', 1, contender)['status'], 'denied')
    expect(db.query(f'SELECT owner, title_version FROM {SCHEMA}.parcel WHERE id IN (11,20,30,40) ORDER BY id'),
           '1|1\n3|1\n2|1\n3|1')
    expect(db.query(f'SELECT protected, registrar FROM {SCHEMA}.parcel WHERE id=11'), 't|1')
    with ThreadPoolExecutor(max_workers=2) as tasks:
        transfers = list(tasks.map(lambda args: perform(*args),
                                   [(106, 3, 20, 'transfer', 1, 2), (107, 3, 20, 'transfer', 1, 4)]))
    expect(sorted(result['status'] for result in transfers), ['denied', 'ok'])
    planet = next(result for result in transfers if result['status'] == 'ok')
    expect(db.query(f'SELECT owner, title_version FROM {SCHEMA}.parcel WHERE id=20'), f"{planet['owner']}|2")

    expect(perform(110, 2, 30, 'grant', 0, 3, 'access')['grant_version'], 1)
    expect(run(*worker, '-c', f'SELECT version, active FROM {SCHEMA}.entitlement WHERE asset=30 AND kind=\'access\''),
           '1|t')
    expect(perform(112, 3, 30, 'extract', 1, None, None, 5)['status'], 'denied')
    expect(perform(113, 2, 30, 'grant', 0, 3, 'resource')['grant_version'], 1)
    expect(perform(114, 2, 30, 'transfer', 1, 1)['title_version'], 2)
    expect(perform(115, 2, 30, 'revoke', 1, 3, 'access')['status'], 'denied')
    expect(perform(116, 1, 30, 'revoke', 1, 3, 'access')['grant_version'], 2)
    with ThreadPoolExecutor(max_workers=8) as tasks:
        receipts = list(tasks.map(lambda _: perform(117, 3, 30, 'extract', 1, None, None, 8), range(8)))
    expect(receipts, [receipts[0]] * 8)
    expect(receipts[0]['issued'], 8)
    with ThreadPoolExecutor(max_workers=2) as tasks:
        issues = list(tasks.map(lambda op: perform(op, 3, 30, 'extract', 1, None, None, 3), (118, 119)))
    expect(sorted(result['status'] for result in issues), ['insufficient', 'ok'])
    expect(perform(120, 1, 30, 'revoke', 1, 3, 'resource')['grant_version'], 2)
    expect(perform(121, 3, 30, 'extract', 1, None, None, 1)['status'], 'denied')
    expect(perform(122, 3, 40, 'grant', 0, 2, 'access')['grant_version'], 1)
    expect(db.query(f'SELECT owner, title_version, remaining FROM {SCHEMA}.parcel WHERE id=30'), '1|2|1')
    refuses(*worker, '-c', f'UPDATE {SCHEMA}.parcel SET protected=false', why='permission denied')
    refuses(*worker, '-c', f'SELECT {SCHEMA}.capture()', why='permission denied')
    db.stop()
    db.start()
    expect(perform(117, 3, 30, 'extract', 1, None, None, 8), receipts[0])
    expect(db.transfer(71), ledger_receipt)
    expect(db.query('SELECT cursor FROM ngen_ledger_v1.recovery_clock'), '1')

    cmd = (sys.executable, Path(__file__).resolve().parents[1] / 'tools/ledger_recovery.py',
           '--psql', db.pg_bin / 'psql', '--socket', db.socket, '--role', 'fixture')
    artifact = scratch / 'property.json'
    captured = run(*cmd, '--database', 'postgres', 'property-checkpoint')
    saved = json.loads(captured)
    db.query(f"BEGIN; SELECT {SCHEMA}.apply(123,3,40,'revoke',1,2,'access',NULL); ROLLBACK;")
    expect(json.loads(db.query(f'SELECT {SCHEMA}.capture()')), saved)
    artifact.write_text(captured, encoding='utf-8')
    db.query('CREATE DATABASE property_staging')
    staging = (*db.prefix[:-1], 'property_staging')
    run(*staging, '-f', path)
    bad = json.loads(captured)
    bad['history'][-1]['receipt']['owner'] = 4
    refuses(*staging, '-c', f'SELECT {SCHEMA}.restore({json_arg(bad)})', why='historical receipt')
    expect(run(*staging, '-c', f'SELECT count(*) FROM {SCHEMA}.parcel'), '0')
    expect(run(*cmd, '--database', 'property_staging', 'property-restore', artifact),
           str(len(saved['history'])))
    expect(json.loads(run(*staging, '-c', f'SELECT {SCHEMA}.capture()')), saved)
    refuses(*staging, '-c', f'SELECT {SCHEMA}.restore({json_arg(saved)})', why='empty property registry')
    expect(apply(staging, 117, 3, 30, 'extract', 1, None, None, 8), receipts[0])
    expect(run(*staging, '-c', f'SELECT owner, title_version, remaining FROM {SCHEMA}.parcel WHERE id=30'), '1|2|1')
    expect(run(*staging, '-c', f'SELECT asset, subject, kind, version, active FROM {SCHEMA}.entitlement ORDER BY asset, kind'),
           '30|3|access|2|f\n30|3|resource|2|f\n40|2|access|1|t')
    expect(run(*staging, '-c', f'SELECT count(*) FROM {SCHEMA}.history WHERE operation_id=117'), '1')

    # No pruning in v1: fill the real history through the command API before
    # verifying admission stops, but old receipts remain available at capacity.
    run(*staging, '-c', f'''
        DO $$
        DECLARE
            n bigint;
            reply jsonb;
        BEGIN
            FOR n IN 0 .. {4096 - len(saved['history']) - 1} LOOP
                reply := {SCHEMA}.apply(1000+n, 3, 40,
                    CASE WHEN n%2=0 THEN 'grant' ELSE 'revoke' END, n, 4, 'access', NULL);
                IF reply->>'status' IS DISTINCT FROM 'ok' THEN
                    RAISE EXCEPTION 'failed to fill registry: %', reply;
                END IF;
            END LOOP;
        END $$;
    ''')
    expect(apply(staging, 9000, 3, 40, 'transfer', 1, 2)['status'], 'capacity')
    expect(apply(staging, 117, 3, 30, 'extract', 1, None, None, 8), receipts[0])
    expect(run(*staging, '-c', f"SELECT {SCHEMA}.capture()->>'through'"), '4096')
    expect(run(*staging, '-c', f'SELECT owner, title_version FROM {SCHEMA}.parcel WHERE id=40'), '3|1')
    competing_baselines(db, path)
    print('Restored all four parcel types, split rights, one title/version, one extraction and its audit')


if __name__ == '__main__':
    probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-title-', dir='/tmp') as scratch:
        root = Path(scratch)
        db = Fixture(root, probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            verify(db, migrations, root)
        finally:
            db.stop()
