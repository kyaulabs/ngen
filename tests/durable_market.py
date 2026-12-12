"""Exercise separate fixed-price buy and sell listings on private PostgreSQL."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import json
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time

from durable_transfer import ENV, Fixture, expect, run
from portable_recovery import refuses


SCHEMA = 'ngen_market_v1'


def command(operation, actor, action, side=None, listing=None, quantity=None, price=None, *, generation=None):
    def field(value):
        if value is None:
            return 'NULL'
        if isinstance(value, int):
            return str(value)
        if not value.isascii() or not value.isalpha():
            raise AssertionError('expected a fixed test token')
        return f"'{value}'"

    values = ', '.join(map(field, (operation, actor, action, side, listing, quantity, price)))
    if generation is not None:
        return f'SELECT ngen_lifecycle_v1.trade({values}, {int(generation)})'
    return f'SELECT {SCHEMA}.apply({values})'


class Market:
    def __init__(self, db, migrations):
        self.db = db
        db.setup()
        for prior in ('002_recovery.sql', '003_property.sql'):
            run(*db.prefix, '-f', migrations / prior)
        migration = migrations / '004_market.sql'
        if not migration.is_file():
            raise AssertionError('durable station market is missing')
        run(*db.prefix, '-f', migration)
        db.query(f'''
            CREATE ROLE market_worker LOGIN;
            GRANT USAGE ON SCHEMA {SCHEMA} TO market_worker;
            GRANT EXECUTE ON FUNCTION {SCHEMA}.apply(bigint,bigint,text,text,bigint,bigint,bigint) TO market_worker;
            GRANT SELECT ON {SCHEMA}.buy_orders, {SCHEMA}.sell_orders TO market_worker;
            INSERT INTO ngen_ledger_v1.account VALUES (50, 3, 40);
            INSERT INTO {SCHEMA}.inventory (actor, account, station, vessel)
                VALUES (1, 10, 3, 0), (2, 20, 12, 0), (3, 50, 5, 2);
        ''')
        self.worker = (*db.prefix[:-3], 'market_worker', '-d', 'postgres')

    def apply(self, *args, **kwargs):
        return json.loads(run(*self.worker, '-c', command(*args, **kwargs)))

    def listings(self, side):
        return run(*self.worker, '-c', f'SELECT listing, remaining, price FROM {SCHEMA}.{side}_orders ORDER BY listing')


def verify(market):
    post = market.apply(101, 1, 'post', 'buy', 1, 9, 10)
    expect(post['status'], 'ok')
    expect(market.listings('buy'), '1|9|10')
    expect(market.listings('sell'), '')
    expect(market.db.transfer(102, 11), 'error 3')
    expect(market.db.balances(), '100\n35')

    expect(market.apply(103, 2, 'post', 'sell', 1, 6, 4)['status'], 'ok')
    expect(market.listings('buy'), '1|9|10')
    expect(market.listings('sell'), '1|6|4')
    expect(market.apply(113, 2, 'withdraw', quantity=7)['status'], 'insufficient')
    expect(market.apply(113, 2, 'fill', 'sell', 1, 2)['status'], 'denied')
    buy_stock = market.apply(104, 3, 'fill', 'sell', 1, 2)
    expect((buy_stock['status'], buy_stock.get('remaining'), buy_stock.get('total')), ('ok', 4, 8))
    sell_stock = market.apply(105, 3, 'fill', 'buy', 1, 3)
    expect((sell_stock['status'], sell_stock.get('remaining'), sell_stock.get('total')), ('ok', 6, 30))
    expect(market.db.query(f'SELECT actor, station FROM {SCHEMA}.inventory ORDER BY actor'), '1|6\n2|6\n3|4')
    expect(market.db.query('SELECT balance FROM ngen_ledger_v1.account WHERE id IN (10,20,50) ORDER BY id'),
           '70\n43\n62')
    expect(market.db.query('SELECT operation_id, debit_id, credit_id, amount FROM ngen_ledger_v1.journal '
                           'ORDER BY operation_id'), '104|50|20|8\n105|10|50|30')
    expect(market.db.probe('next'), 'notice 104 20 8')
    expect(market.apply(105, 3, 'fill', 'buy', 1, 3), sell_stock)
    expect(market.apply(105, 3, 'fill', 'buy', 1, 2)['status'], 'conflict')
    expect(market.apply(105, 2, 'fill', 'buy', 1, 3)['status'], 'denied')

    expect(market.apply(106, 3, 'cancel', 'sell', 1)['status'], 'denied')
    cancel = market.apply(107, 2, 'cancel', 'sell', 1)
    expect((cancel['status'], cancel.get('units'), cancel.get('remaining')), ('ok', 4, 0))
    expect(market.apply(107, 2, 'cancel', 'sell', 1), cancel)
    expect(market.listings('sell'), '')
    expect(market.listings('buy'), '1|6|10')
    expect(market.apply(108, 2, 'withdraw', quantity=10)['status'], 'ok')
    expect(market.apply(109, 2, 'withdraw', quantity=1)['status'], 'insufficient')
    expect(market.apply(110, 2, 'deposit', quantity=4)['status'], 'ok')
    expect(market.db.query(f'SELECT station, vessel FROM {SCHEMA}.inventory WHERE actor=2'), '4|6')
    expect(market.apply(111, 1, 'cancel', 'buy', 1)['status'], 'ok')
    expect(market.listings('buy'), '')
    expect(market.db.transfer(112, 11), 'ok 112 59 54')
    expect(market.apply(114, 2, 'post', 'sell', 2, 2, 3)['status'], 'ok')
    expect(market.apply(112, 1, 'fill', 'sell', 2, 1)['status'], 'conflict')
    expect(market.apply(115, 1, 'post', 'buy', 2, 9223372036854775807, 2)['status'], 'overflow')
    expect(market.listings('sell'), '2|2|3')
    expect(market.apply(116, 2, 'cancel', 'sell', 2)['status'], 'ok')
    refuses(*market.worker, '-c', f'UPDATE {SCHEMA}.listing SET price=1', why='permission denied')
    refuses(*market.worker, '-c', 'UPDATE ngen_ledger_v1.account SET balance=0', why='permission denied')


def race(*jobs):
    with ThreadPoolExecutor(max_workers=len(jobs)) as pool:
        futures = [pool.submit(job) for job in jobs]
        return [future.result() for future in futures]


def contend(market):
    expect(market.apply(201, 2, 'post', 'sell', 10, 4, 5)['status'], 'ok')
    take, cancel, withdraw = race(lambda: market.apply(202, 1, 'fill', 'sell', 10, 3),
                                  lambda: market.apply(203, 2, 'cancel', 'sell', 10),
                                  lambda: market.apply(204, 2, 'withdraw', quantity=4))
    expect(cancel['status'], 'ok')  # A partial fill can never take the last unit here.
    filled = take['status'] == 'ok'
    expect(take['status'], 'ok' if filled else 'insufficient')
    expect(cancel['units'], 1 if filled else 4)
    allowed = ('insufficient',) if filled else ('ok', 'insufficient')
    if withdraw['status'] not in allowed:
        raise AssertionError(f'unexpected withdrawal result: {withdraw}')
    moved = 4 if withdraw['status'] == 'ok' else 0
    expect(market.db.query(f'SELECT station, vessel FROM {SCHEMA}.inventory WHERE actor=2'),
           f'{cancel["units"] - moved}|{6 + moved}')

    expect(market.apply(205, 1, 'post', 'sell', 11, 4, 3)['status'], 'ok')
    attempts = [(206, 2, 'fill', 'sell', 11, 3), (207, 3, 'fill', 'sell', 11, 3)]
    replies = race(*(lambda args=args: market.apply(*args) for args in attempts))
    expect(sorted(reply['status'] for reply in replies), ['insufficient', 'ok'])
    index = next(i for i, reply in enumerate(replies) if reply['status'] == 'ok')
    retries = race(*(lambda: market.apply(*attempts[index]) for _ in range(8)))
    expect(retries, [replies[index]] * 8)
    expect(market.db.query('SELECT count(*) FROM ngen_ledger_v1.outbox WHERE operation_id IN (206,207)'), '1')
    expect(market.listings('sell'), '11|1|3')
    expect(market.apply(208, 1, 'cancel', 'sell', 11)['status'], 'ok')

    credits = int(market.db.query('SELECT balance FROM ngen_ledger_v1.account WHERE id=50'))
    reserve, spend = race(lambda: market.apply(209, 3, 'post', 'buy', 11, 1, credits),
                          lambda: market.db.transfer(210, 1, actor=3, debit=50, credit=20))
    if reserve['status'] == 'ok':
        expect(spend, 'error 3')
        expect(market.apply(211, 3, 'cancel', 'buy', 11)['status'], 'ok')
    else:
        expect(reserve['status'], 'insufficient')
        if not spend.startswith('ok 210 '):
            raise AssertionError(f'neither cash reservation nor transfer succeeded: {spend}')


@contextmanager
def session(prefix):
    with subprocess.Popen(prefix, env=ENV, text=True, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as client:
        try:
            yield client
        finally:
            if client.poll() is None:
                client.kill()


def send(client, sql):
    client.stdin.write(sql + '\n')
    client.stdin.flush()


def line(client):
    if not select.select([client.stdout], [], [], 5)[0]:
        raise AssertionError('timed out waiting for the database session')
    reply = client.stdout.readline().strip()
    if not reply:
        raise AssertionError('the database session closed before replying')
    return reply


def disconnect(market):
    db = market.db
    expect(market.apply(301, 3, 'post', 'buy', 20, 2, 3)['status'], 'ok')
    # Hold a real row lock, force a bounded contention failure, then retry with
    # the same operation. No receipt is visible after the timeout or abort.
    with session(db.prefix) as locker:
        send(locker, f'BEGIN; SELECT cursor FROM {SCHEMA}.head FOR UPDATE;')
        line(locker)
        blocked = command(302, 1, 'fill', 'buy', 20, 1)
        refuses(*market.worker, '-c', f"SET lock_timeout='120ms'; {blocked}", why='lock timeout')
        expect(db.query(f'SELECT count(*) FROM {SCHEMA}.history WHERE operation_id=302'), '0')
    expect(market.apply(302, 1, 'fill', 'buy', 20, 1)['status'], 'ok')

    fill = command(303, 1, 'fill', 'buy', 20, 1)
    committed = f'SELECT count(*) FROM {SCHEMA}.history WHERE operation_id=303'
    with session(market.worker) as client:
        send(client, f'BEGIN; {fill};')
        expect(json.loads(line(client))['status'], 'ok')  # Tentative, before COMMIT.
        expect(db.query(committed), '0')
        expect(db.query('SELECT count(*) FROM ngen_ledger_v1.outbox WHERE operation_id=303'), '0')
        expect(market.listings('buy'), '20|1|3')
        # Disconnect before COMMIT, rolling back cash, stock, listing and receipts.
    with session(market.worker) as client:
        send(client, f'BEGIN; {fill}; COMMIT;')
        deadline = time.monotonic() + 5
        while db.query(committed) != '1':
            if time.monotonic() >= deadline:
                raise AssertionError('the retried fill did not commit')
            time.sleep(0.015)
        # Drop the client without reading its reply. A fresh client must replay.
    original = json.loads(db.query(f'SELECT receipt FROM {SCHEMA}.history WHERE operation_id=303'))
    db.stop()
    db.start()
    receipt = market.apply(303, 1, 'fill', 'buy', 20, 1)
    expect((receipt['status'], receipt.get('remaining'), receipt.get('total')), ('ok', 0, 3))
    expect(receipt, original)
    expect(market.listings('buy'), '')
    expect(db.query('SELECT credit_id, amount FROM ngen_ledger_v1.journal WHERE operation_id=303'), '10|3')
    expect(db.query('SELECT count(*) FROM ngen_ledger_v1.outbox WHERE operation_id=303'), '1')

    expect(db.query(f'SELECT sum(station::numeric + vessel) FROM {SCHEMA}.inventory'), '22')
    expect(int(db.query('SELECT sum(balance) FROM ngen_ledger_v1.account')), (1 << 63) - 1 + 100 + 35 + 5 + 40)
    expect(db.query('SELECT cursor FROM ngen_ledger_v1.recovery_clock'),
           db.query('SELECT count(*) FROM ngen_ledger_v1.outbox'))
    expect(db.probe('deliver', 303, 10, 3), 'ok')
    expect(db.probe('deliver', 303, 10, 3), 'ok')
    expect(db.probe('ack', 303), 'ok')
    expect(db.query('SELECT account_id, amount FROM ngen_ledger_v1.inbox WHERE operation_id=303'), '10|3')


if __name__ == '__main__':
    probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-market-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            market = Market(db, migrations)
            verify(market)
            contend(market)
            disconnect(market)
            print('Independent buy/sell fills, conserved stock and credits, and durable receipts')
        finally:
            db.stop()
