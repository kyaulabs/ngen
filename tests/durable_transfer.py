"""Exercise the worker against a fresh, socket-only PostgreSQL cluster."""

from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


# The fixture never uses a developer's service files, password or ambient host.
ENV = {key: value for key, value in os.environ.items()
       if not key.startswith('PG') and key != 'NGEN_TEST_HOLD_LEDGER_REPLY'}


def run(*args):
    process = subprocess.run(args, capture_output=True, text=True, timeout=25, env=ENV)
    if process.returncode:
        raise AssertionError(f'{args[0]} exited {process.returncode}: {process.stderr}')
    return process.stdout.strip()


def expect(actual, expected):
    if actual != expected:
        raise AssertionError(f'expected {expected!r}, got {actual!r}')


class Fixture:
    def __init__(self, directory, probe, pg_bin, migration, *, initialize=True, socket=None):
        self.probe_program = probe
        self.pg_bin = pg_bin
        self.migration = migration
        self.data = directory / 'data'
        self.socket = directory / 'sock' if socket is None else socket
        self.socket.mkdir(mode=0o700)
        self.log = directory / 'postgres.log'
        self.running = False
        self.prefix = (self.pg_bin / 'psql', '-XqAt', '-v', 'ON_ERROR_STOP=1', '-h', self.socket,
                       '-U', 'fixture', '-d', 'postgres')
        self.conn = (f"host='{self.socket}' dbname=postgres user=ledger_worker "
                     'application_name=ngen_ledger_probe')
        if initialize:
            run(self.pg_bin / 'initdb', '-D', self.data, '--no-locale', '--encoding=UTF8',
                '--auth-local=trust', '--auth-host=reject', '-U', 'fixture')

    def start(self):
        run(self.pg_bin / 'pg_ctl', '-D', self.data, '-l', self.log, '-w', 'start',
            '-o', f'-h "" -k "{self.socket}" -c unix_socket_permissions=0700')
        self.running = True

    def stop(self):
        if self.running:
            run(self.pg_bin / 'pg_ctl', '-D', self.data, '-m', 'immediate', '-w', 'stop')
            self.running = False

    def query(self, sql):
        return run(*self.prefix, '-c', sql)

    def setup(self):
        expect(self.query('SHOW server_version_num'), '180007')
        run(*self.prefix, '-f', self.migration)
        self.query('''
            CREATE ROLE ledger_worker LOGIN;
            GRANT USAGE ON SCHEMA ngen_ledger_v1 TO ledger_worker;
            GRANT SELECT, UPDATE(balance) ON ngen_ledger_v1.account TO ledger_worker;
            GRANT SELECT, INSERT ON ngen_ledger_v1.journal, ngen_ledger_v1.inbox TO ledger_worker;
            GRANT SELECT, INSERT(operation_id), UPDATE(delivered) ON ngen_ledger_v1.outbox TO ledger_worker;
            INSERT INTO ngen_ledger_v1.account VALUES
                (10, 1, 100), (20, 2, 35), (30, 1, 5), (40, 2, 9223372036854775807);
        ''')

    def probe(self, *args):
        return run(self.probe_program, self.conn, *map(str, args))

    def transfer(self, operation, amount=25, *, actor=1, debit=10, credit=20):
        return self.probe('transfer', actor, operation, debit, credit, amount)

    def balances(self):
        return self.query('SELECT balance FROM ngen_ledger_v1.account WHERE id IN (10, 20) ORDER BY id')

    def stopped_before_commit(self, table, action, operation, *, while_staged=None):
        # Defer this fault to COMMIT, after all the writes are staged. A second
        # connection sees the backend enter the trigger and kills that backend
        # after killing the worker, so it cannot resume and commit after EOF.
        event = 'UPDATE' if action[0] == 'ack' else 'INSERT'
        self.query(f'''
            CREATE FUNCTION ngen_ledger_v1.pause() RETURNS trigger LANGUAGE plpgsql AS $$
            BEGIN PERFORM pg_sleep(10); RETURN NEW; END $$;
            CREATE CONSTRAINT TRIGGER fault AFTER {event}
            ON ngen_ledger_v1.{table} DEFERRABLE INITIALLY DEFERRED
            FOR EACH ROW EXECUTE FUNCTION ngen_ledger_v1.pause();
        ''')
        try:
            def blocked():
                pid = self.query("SELECT pid FROM pg_stat_activity WHERE "
                                 "application_name='ngen_ledger_probe' AND wait_event='PgSleep'")
                if pid and while_staged:
                    while_staged()
                return pid

            pid = self.kill_worker(action, blocked)
            expect(self.query(f'SELECT pg_terminate_backend({int(pid)}, 2000)'), 't')
            committed = ' AND delivered' if action[0] == 'ack' else ''
            expect(self.query(f'SELECT count(*) FROM ngen_ledger_v1.{table} '
                              f'WHERE operation_id={operation}{committed}'), '0')
        finally:
            self.query(f'DROP TRIGGER fault ON ngen_ledger_v1.{table}; DROP FUNCTION ngen_ledger_v1.pause()')

    def kill_worker(self, action, ready, *, hold=False):
        env = dict(ENV, NGEN_TEST_HOLD_LEDGER_REPLY='1') if hold else ENV
        with subprocess.Popen((self.probe_program, self.conn, *map(str, action)), env=env,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as child:
            try:
                deadline = time.monotonic() + 3
                while time.monotonic() < deadline:
                    if child.poll() is not None:
                        raise AssertionError(f'worker left the fault window: {child.stdout.read()!r}')
                    if value := ready():
                        return value
                    time.sleep(0.01)
                raise AssertionError('worker did not reach the expected fault boundary')
            finally:
                if child.poll() is None:
                    child.kill()
                expect(child.wait(timeout=4), -9)


def transactions(db):
    receipt = db.transfer(40)
    expect(receipt, 'ok 40 75 60')
    expect(db.balances(), '75\n60')
    expect(db.query('SELECT operation_id FROM ngen_ledger_v1.journal'), '40')
    expect(db.query('SELECT operation_id FROM ngen_ledger_v1.outbox WHERE NOT delivered'), '40')
    expect(db.transfer(40), receipt)
    expect(db.transfer(40, 26), 'error 2')
    expect(db.transfer(40, actor=2), 'error 1')
    expect(db.transfer(41, actor=2), 'error 1')
    expect(db.transfer(41, 0), 'error 0')
    expect(db.transfer(41, 6, debit=30), 'error 3')
    expect(db.transfer(41, 1, credit=40), 'error 4')
    expect(db.balances(), '75\n60')

    peek = db.probe('next')
    expect(peek, 'notice 40 20 25')
    expect(db.probe('ack', 40), 'error 1')
    expect(db.probe('deliver', 40, 10, 25), 'error 1')
    expect(db.probe('deliver', 40, 20, 25), 'ok')
    expect(db.probe('next'), peek)  # Delivery alone did not ack.
    expect(db.probe('deliver', 40, 20, 25), 'ok')
    expect(db.probe('ack', 40), 'ok')
    expect(db.probe('ack', 40), 'ok')
    expect(db.probe('next'), 'empty')
    expect(db.query('SELECT operation_id, account_id, amount FROM ngen_ledger_v1.inbox'), '40|20|25')
    expect(db.balances(), '75\n60')

    with ThreadPoolExecutor(max_workers=8) as pool:
        same = list(pool.map(db.transfer, [42] * 8))
        expect(same, ['ok 42 50 85'] * 8)
        competing = list(pool.map(lambda op: db.transfer(op, 40), [43, 44]))
        expect(sum(result == 'error 3' for result in competing), 1)
        expect(sum(result in ('ok 43 10 125', 'ok 44 10 125') for result in competing), 1)
    expect(db.balances(), '10\n125')
    expect(db.transfer(40), receipt)  # Replay returns the old balances, not current ones.
    expect(db.query('SELECT count(*) FROM ngen_ledger_v1.journal'), '3')
    expect(db.query('SELECT count(*) FROM ngen_ledger_v1.outbox'), '3')
    print('Committed exact receipts, conflicts, eight duplicate contenders and one of two overdrafts')


def crashes(db):
    args = ('transfer', 2, 50, 20, 10, 12)
    db.stopped_before_commit('outbox', args, 50)
    expect(db.balances(), '10\n125')
    expect(db.query('SELECT count(*) FROM ngen_ledger_v1.journal WHERE operation_id=50'), '0')
    db.kill_worker(args, lambda: db.query('SELECT operation_id FROM ngen_ledger_v1.outbox '
                                         'WHERE operation_id=50'), hold=True)
    expect(db.probe(*args), 'ok 50 113 22')
    expect(db.balances(), '22\n113')

    delivery = ('deliver', 50, 10, 12)
    db.stopped_before_commit('inbox', delivery, 50)
    expect(db.probe('ack', 50), 'error 1')
    db.kill_worker(delivery, lambda: db.query('SELECT operation_id FROM ngen_ledger_v1.inbox '
                                             'WHERE operation_id=50'), hold=True)
    expect(db.query('SELECT delivered FROM ngen_ledger_v1.outbox WHERE operation_id=50'), 'f')
    expect(db.probe(*delivery), 'ok')
    db.stopped_before_commit('outbox', ('ack', 50), 50)
    expect(db.query('SELECT delivered FROM ngen_ledger_v1.outbox WHERE operation_id=50'), 'f')
    db.kill_worker(('ack', 50), lambda: db.query('SELECT operation_id FROM ngen_ledger_v1.outbox '
                                               'WHERE operation_id=50 AND delivered'), hold=True)
    db.stop()  # Immediate PostgreSQL shutdown; reboot must replay its WAL.
    db.start()
    expect(db.probe('ack', 50), 'ok')
    expect(db.probe(*delivery), 'ok')
    expect(db.probe(*args), 'ok 50 113 22')
    expect(db.query('SELECT operation_id, account_id, amount FROM ngen_ledger_v1.inbox '
                    'WHERE operation_id=50'), '50|10|12')
    expect(db.query('SELECT delivered FROM ngen_ledger_v1.outbox WHERE operation_id=50'), 't')
    expect(db.balances(), '22\n113')
    # Derive balances from the original holdings and immutable balanced postings.
    expect(db.query('''
        WITH postings AS (
            SELECT debit_id AS id, -amount AS amount FROM ngen_ledger_v1.journal
            UNION ALL
            SELECT credit_id, amount FROM ngen_ledger_v1.journal
        ), initial(id, balance) AS (VALUES (10, 100), (20, 35))
        SELECT initial.balance + coalesce(sum(postings.amount), 0)
        FROM initial LEFT JOIN postings USING(id) GROUP BY initial.id, initial.balance ORDER BY initial.id
    '''), db.balances())
    print('Killed workers before/after transfer, delivery and acknowledgment commits; WAL recovery passed')


if __name__ == '__main__':
    # Unix socket paths are limited even when the build directory is nested.
    with tempfile.TemporaryDirectory(prefix='ngen-ledger-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), *map(Path, sys.argv[1:]))
        db.start()
        try:
            db.setup()
            transactions(db)
            crashes(db)
        finally:
            db.stop()
