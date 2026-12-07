"""Restore a portable world cut into a separate empty staging database."""

from copy import deepcopy
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from durable_transfer import ENV, Fixture, expect, run


def json_arg(value):
    # Fixture only: PostgreSQL text literal with standard_conforming_strings on.
    return "'" + json.dumps(value, ensure_ascii=True).replace("'", "''") + "'::jsonb"


def refuses(*args, why):
    result = subprocess.run(args, capture_output=True, text=True, timeout=20, env=ENV)
    if result.returncode == 0 or why not in result.stderr:
        raise AssertionError(f'expected refusal ({why}), got: {result.stdout!r} / {result.stderr!r}')


def verify(db, migrations, workspace):
    db.setup()
    expect(db.transfer(80, 10), 'ok 80 90 45')  # A v1 receipt predates the cursor.
    migrate = migrations / '002_recovery.sql'
    if not migrate.is_file():
        raise AssertionError('portable checkpoint and ordered-tail contract is missing')
    # A migration failure after staging the new clock and triggers must leave v1 intact.
    db.query('CREATE TABLE ngen_ledger_v1.recovery_pose (sentinel integer)')
    refuses(*db.prefix, '-f', migrate, why='already exists')
    expect(db.query("SELECT to_regclass('ngen_ledger_v1.recovery_clock') IS NULL"), 't')
    expect(db.query("SELECT count(*) FROM pg_trigger WHERE tgname = 'capture_transfer'"), '0')
    expect(db.transfer(80, 10), 'ok 80 90 45')
    db.query('DROP TABLE ngen_ledger_v1.recovery_pose')
    run(*db.prefix, '-f', migrate)
    def capture():
        return json.loads(db.query('SELECT ngen_ledger_v1.capture_checkpoint(120, 7, -8100, 0, 22)'))

    checkpoint = capture()
    expect(checkpoint['cursor'], 0)
    worker_psql = (*db.prefix[:-3], 'ledger_worker', '-d', 'postgres')
    refuses(*worker_psql, '-c', 'SELECT ngen_ledger_v1.capture_checkpoint(120, 7, 0, 0, 0)',
            why='permission denied')
    refuses(*worker_psql, '-c', 'UPDATE ngen_ledger_v1.recovery_clock SET cursor=9',
            why='permission denied')
    # Clock increment and writes are staged together, yet a new read sees none
    # of them before commit. Aborting must not leave a gap in the next tail.
    db.stopped_before_commit('outbox', ('transfer', 1, 71, 10, 20, 9), 71,
                             while_staged=lambda: expect(capture(), checkpoint))
    expect(capture(), checkpoint)
    # An operation ID is deliberately smaller than the checkpoint's existing ID.
    expect(db.transfer(70, 25), 'ok 70 65 70')
    expect(db.probe('deliver', 70, 20, 25), 'ok')
    expect(db.probe('ack', 70), 'ok')
    tail = json.loads(db.query(f'SELECT ngen_ledger_v1.capture_tail({json_arg(checkpoint)})'))
    expect([(entry['cursor'], entry['kind'], entry['operation_id']) for entry in tail['events']],
           [(1, 'transfer', 70), (2, 'deliver', 70), (3, 'ack', 70)])

    db.query('CREATE DATABASE ledger_staging')
    staging = (*db.prefix[:-1], 'ledger_staging')
    run(*staging, '-f', db.migration)
    run(*staging, '-f', migrate)
    def restore_sql(base, suffix):
        return f'SELECT ngen_ledger_v1.restore_checkpoint({json_arg(base)}, {json_arg(suffix)})'

    def query(sql):
        return run(*staging, '-c', sql)

    bad = deepcopy(tail)
    bad['events'][-1]['cursor'] += 1
    refuses(*staging, '-c', restore_sql(checkpoint, bad), why='tail gaps')
    expect(query('SELECT count(*) FROM ngen_ledger_v1.account'), '0')
    expect(query('SELECT count(*) FROM ngen_ledger_v1.recovery_pose'), '0')
    expect(query("SELECT tgenabled FROM pg_trigger WHERE tgname='capture_transfer'"), 'O')
    bad = deepcopy(tail)
    bad['events'][0]['transfer']['credit_after'] += 1
    refuses(*staging, '-c', restore_sql(checkpoint, bad), why='does not match transfer')
    refuses(*staging, '-c', restore_sql(checkpoint, dict(tail, events=[])), why='do not match')
    refuses(*staging, '-c', restore_sql(dict(checkpoint, format='unknown'), tail), why='do not match')
    refuses(*staging, '-c', restore_sql(checkpoint, dict(tail, stream='00000000-0000-0000-0000-000000000000')),
            why='do not match')

    command = (sys.executable, Path(__file__).resolve().parents[1] / 'tools/ledger_recovery.py',
               '--psql', db.pg_bin / 'psql', '--socket', db.socket, '--role', 'fixture')
    base_path, tail_path = workspace / 'checkpoint.json', workspace / 'tail.json'
    captured = run(*command, '--database', 'postgres', 'checkpoint', '120', '7', '-8100', '0', '22')
    expect(json.loads(captured)['cursor'], 3)
    fifo = workspace / 'blocked-artifact'
    os.mkfifo(fifo)
    refuses(*command, '--database', 'postgres', 'tail', fifo,
            why='not a regular file')
    base_path.write_text(json.dumps(checkpoint), encoding='utf-8')
    tail_path.write_text(run(*command, '--database', 'postgres', 'tail', base_path), encoding='utf-8')
    expect(json.loads(tail_path.read_text(encoding='utf-8')), tail)
    expect(run(*command, '--database', 'ledger_staging', 'restore', base_path, tail_path), '3')
    refuses(*staging, '-c', restore_sql(checkpoint, tail), why='empty staging')
    expect(query('SELECT tick, vessel_id, x_mm, y_mm, z_mm FROM ngen_ledger_v1.recovery_pose'),
           '120|7|-8100|0|22')
    expect(query('SELECT balance FROM ngen_ledger_v1.account WHERE id IN (10,20) ORDER BY id'),
           '65\n70')
    expect(query('SELECT operation_id, debit_after, credit_after FROM ngen_ledger_v1.journal '
                 'ORDER BY operation_id'), '70|65|70\n80|90|45')
    expect(query('SELECT operation_id, delivered FROM ngen_ledger_v1.outbox ORDER BY operation_id'),
           '70|t\n80|f')
    expect(query('SELECT operation_id, account_id, amount FROM ngen_ledger_v1.inbox'), '70|20|25')
    new_checkpoint = json.loads(query('SELECT ngen_ledger_v1.capture_checkpoint(120, 7, -8100, 0, 22)'))
    expect(new_checkpoint['cursor'], 0)
    if new_checkpoint['stream'] == checkpoint['stream']:
        raise AssertionError('staging must not publish recovery tails under the source lineage')
    query('''
        GRANT USAGE ON SCHEMA ngen_ledger_v1 TO ledger_worker;
        GRANT SELECT, UPDATE(balance) ON ngen_ledger_v1.account TO ledger_worker;
        GRANT SELECT, INSERT ON ngen_ledger_v1.journal, ngen_ledger_v1.inbox TO ledger_worker;
        GRANT SELECT, INSERT(operation_id), UPDATE(delivered) ON ngen_ledger_v1.outbox TO ledger_worker;
    ''')
    staged_worker = db.conn.replace('dbname=postgres ', 'dbname=ledger_staging ')
    expect(run(db.probe_program, staged_worker, 'transfer', '1', '80', '10', '20', '10'), 'ok 80 90 45')
    expect(run(db.probe_program, staged_worker, 'deliver', '70', '20', '25'), 'ok')
    expect(run(db.probe_program, staged_worker, 'next'), 'notice 80 20 10')
    expect(query('SELECT cursor FROM ngen_ledger_v1.recovery_clock'), '0')
    expect(run(db.probe_program, staged_worker, 'transfer', '1', '60', '10', '20', '1'), 'ok 60 64 71')
    expect(query('SELECT cursor FROM ngen_ledger_v1.recovery_clock'), '1')
    print('Restored one staged pose and every durable outcome through source cursor 3; rollback passed')


if __name__ == '__main__':
    probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-restore-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            verify(db, migrations, Path(scratch))
        finally:
            db.stop()
