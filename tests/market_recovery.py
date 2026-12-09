"""Restore one cut of the station market and its corresponding ledger tail."""

from copy import deepcopy
import json
from pathlib import Path
import sys
import tempfile

from durable_market import Market, command, line, send, session
from durable_transfer import Fixture, expect, run
from offline_manufacturing import Industry
from portable_recovery import json_arg, refuses


SCHEMA = 'ngen_market_v1'
POSE = '120,7,-8100,0,22'


def verify(db, migrations, work):
    market = Market(db, migrations)
    industry = Industry(market, migrations / '005_industry.sql')
    run(*db.prefix, '-f', migrations / '006_faction.sql')
    migration = migrations / '007_market_recovery.sql'
    if not migration.is_file():
        raise AssertionError('portable market recovery is missing')
    run(*db.prefix, '-f', migration)
    capture = f'SELECT {SCHEMA}.capture_checkpoint({POSE})'
    expect(market.apply(710, 2, 'post', 'sell', 1, 4, 4)['status'], 'ok')
    expect(market.apply(712, 1, 'post', 'buy', 1, 3, 5)['status'], 'ok')
    base = json.loads(db.query(capture))
    fill = command(711, 1, 'fill', 'sell', 1, 2)
    with session(market.worker) as client:
        send(client, f'BEGIN; {fill};')
        tentative = json.loads(line(client))
        expect((tentative['status'], tentative['total'], tentative['remaining']), ('ok', 8, 2))
        expect(json.loads(db.query(capture)), base)
        before_commit = json.loads(db.query(f'SELECT {SCHEMA}.capture_tail({json_arg(base)})'))
        expect(before_commit['ledger']['events'], [])
        expect(len(before_commit['market']['history']), 2)
    # The killed writer left no evidence in either half of the capture.
    expect(market.apply(711, 1, 'fill', 'sell', 1, 2), tentative)
    expect(market.apply(700, 3, 'deposit', quantity=1)['status'], 'ok')
    buy = market.apply(709, 3, 'fill', 'buy', 1, 1)
    expect((buy['status'], buy['total'], buy['remaining']), ('ok', 5, 2))
    expect(db.probe('deliver', 711, 20, 8), 'ok')
    expect(db.probe('ack', 711), 'ok')
    source = db.query(capture)
    expect(json.loads(source)['ledger']['cursor'], 4)
    suffix = json.loads(db.query(f'SELECT {SCHEMA}.capture_tail({json_arg(base)})'))
    expect(len(suffix['market']['history']), 5)
    expect([(event['kind'], event['operation_id']) for event in suffix['ledger']['events']],
           [('transfer', 711), ('transfer', 709), ('deliver', 711), ('ack', 711)])
    refuses(*market.worker, '-c', capture, why='permission denied')

    db.query('CREATE DATABASE market_staging')
    staging = (*db.prefix[:-1], 'market_staging')
    for item in sorted(migrations.glob('00[1-7]_*.sql')):
        run(*staging, '-f', item)
    cli = (sys.executable, Path(__file__).resolve().parents[1] / 'tools/ledger_recovery.py',
           '--psql', db.pg_bin / 'psql', '--socket', db.socket, '--role', 'fixture')
    base_path, tail_path = work / 'checkpoint.json', work / 'tail.json'
    base_path.write_text(json.dumps(base), encoding='utf-8')
    tail_path.write_text(run(*cli, '--database', 'postgres', 'market-tail', base_path), encoding='utf-8')
    expect(json.loads(tail_path.read_text(encoding='utf-8')), suffix)
    expect(json.loads(run(*cli, '--database', 'postgres', 'market-checkpoint', '120', '7', '-8100', '0', '22')),
           json.loads(source))

    def query(sql):
        return run(*staging, '-c', sql)

    def restore_sql(checkpoint, tail):
        return f'SELECT {SCHEMA}.restore_checkpoint({json_arg(checkpoint)}, {json_arg(tail)})'

    def rejected(bad_base, bad_tail, why):
        refuses(*staging, '-c', restore_sql(bad_base, bad_tail), why=why)
        for table in ('ngen_ledger_v1.account', 'ngen_ledger_v1.recovery_pose', f'{SCHEMA}.inventory',
                      f'{SCHEMA}.listing', f'{SCHEMA}.history'):
            expect(query(f'SELECT count(*) FROM {table}'), '0')
        expect(query("SELECT tgenabled FROM pg_trigger WHERE tgname='capture_transfer'"), 'O')

    bad = deepcopy(base)
    bad['ledger']['pose']['tick'] = 121  # Same source and cursors, different cut document.
    rejected(bad, suffix, 'checkpoint and tail do not match')
    bad = deepcopy(suffix)
    bad['ledger'] = before_commit['ledger']
    rejected(base, bad, 'checkpoint and tail do not match')
    bad = deepcopy(suffix)
    bad['market']['inventory'][0]['station'] += 1
    rejected(base, bad, 'stock conservation')
    bad = deepcopy(suffix)
    next(row for row in bad['market']['history'] if row['operation_id'] == 711)['receipt']['total'] += 1
    rejected(base, bad, 'market receipt')
    bad = deepcopy(suffix)
    next(row for row in bad['market']['history'] if row['operation_id'] == 711)['receipt']['remaining'] += 1
    rejected(base, bad, 'market receipt')
    bad = deepcopy(suffix)
    next(row for row in bad['market']['listing'] if row['side'] == 'buy')['remaining'] = 1000
    rejected(base, bad, 'buy hold')

    expect(run(*cli, '--database', 'market_staging', 'market-restore', base_path, tail_path), '4')
    db.stop()
    db.start()
    refuses(*staging, '-c', restore_sql(base, suffix), why='empty staging')
    expect(query('SELECT tick,vessel_id,x_mm,y_mm,z_mm FROM ngen_ledger_v1.recovery_pose'), '120|7|-8100|0|22')
    for table, order in (('inventory', 'actor'), ('listing', 'side,listing'), ('history', 'cursor')):
        sql = f'SELECT jsonb_agg(t ORDER BY {order}) FROM {SCHEMA}.{table} t'
        expect(query(sql), db.query(sql))
    expect(query('SELECT balance FROM ngen_ledger_v1.account WHERE id IN (10,20,50) ORDER BY id'), '87\n43\n45')
    expect(query('SELECT operation_id,delivered FROM ngen_ledger_v1.outbox ORDER BY operation_id'), '709|f\n711|t')
    expect(query('SELECT operation_id,account_id,amount FROM ngen_ledger_v1.inbox'), '711|20|8')
    expect(json.loads(query(fill)), tentative)
    expect(json.loads(query(command(709, 3, 'fill', 'buy', 1, 1))), buy)
    expect(query('SELECT count(*) FROM ngen_ledger_v1.journal'), '2')
    query('''
        GRANT USAGE ON SCHEMA ngen_ledger_v1 TO ledger_worker;
        GRANT SELECT, UPDATE(balance) ON ngen_ledger_v1.account TO ledger_worker;
        GRANT SELECT, INSERT ON ngen_ledger_v1.journal TO ledger_worker;
        GRANT SELECT, INSERT(operation_id) ON ngen_ledger_v1.outbox TO ledger_worker;
    ''')
    stage_conn = db.conn.replace('dbname=postgres ', 'dbname=market_staging ')
    expect(run(db.probe_program, stage_conn, 'transfer', '1', '715', '10', '20', '78'), 'error 3')
    expect(query('SELECT cursor FROM ngen_ledger_v1.recovery_clock'), '0')
    if query('SELECT stream FROM ngen_ledger_v1.recovery_clock') == base['ledger']['stream']:
        raise AssertionError('restored market must not publish on the source stream')
    expect(json.loads(query(command(713, 2, 'cancel', 'sell', 1)))['cursor'], 6)
    expect(query(f'SELECT station FROM {SCHEMA}.inventory WHERE actor=2'), '10')

    expect(industry.apply(714, 2, 'start', None, 1000)['status'], 'ok')
    refuses(*db.prefix, '-c', capture, why='manufacturing')
    refuses(*db.prefix, '-c', f'SELECT {SCHEMA}.capture_tail({json_arg(base)})', why='manufacturing')
    print('Restored the original fill, balances, held stock and one delivered notification into empty staging')


if __name__ == '__main__':
    probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-market-restore-', dir='/tmp') as scratch:
        workspace = Path(scratch)
        db = Fixture(workspace, probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            verify(db, migrations, workspace)
        finally:
            db.stop()
