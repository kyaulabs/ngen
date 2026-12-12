"""Seeded PostgreSQL conservation workload. Not a service latency benchmark."""

import argparse
from contextlib import contextmanager
from hashlib import sha256
import json
from pathlib import Path
import random
import shutil

from durable_market import command as market, line, race, send, session
from durable_property import apply as title
from durable_transfer import expect
from durable_wrecks import Fleet, command as life
from economy_pitr import backup, drill, replay
from offline_manufacturing import command as industry


SEEDS = (80627, 120035, 711, 91337, 196613, 32771, 104729, 524287)
FULL_ROUNDS = 7000


def generated(db, rounds, lane):
    for group, seed in enumerate(SEEDS):
        rng = random.Random(seed * 8 + lane)
        for index in range(rounds):
            if rounds == FULL_ROUNDS and index % 512 == 0 and shutil.disk_usage(db.data).free < 3 * 2**30:
                raise AssertionError('stopping the corpus to preserve 3 GiB of build storage')
            yield group * rounds + index, rng


@contextmanager
def connection(prefix):
    with session(prefix) as client:
        send(client, "SET lock_timeout='2s'; SET statement_timeout='4s'; SET synchronous_commit=on; SELECT 1;")
        expect(line(client), '1')
        yield client


def invoke(client, sql):
    send(client, sql + ';')
    return json.loads(line(client))


def compete(rng, first, second):
    # Two independent autocommit sessions. Randomize submission order; do not
    # assume that a submitted command wins or that the schedule is repeatable.
    pair = [first, second]
    rng.shuffle(pair)
    for client, sql in pair:
        send(client, sql + ';')
    return json.loads(line(first[0])), json.loads(line(second[0]))


class Receipts:
    def __init__(self):
        self.digest = sha256()
        self.count = 0

    def record(self, op, result):
        expect(result['status'], 'ok')
        self.digest.update(json.dumps([op, result], sort_keys=True).encode() + b'\n')
        self.count += 1

    def check(self, db, table, start, stop, projection='receipt'):
        # Compare all acknowledged receipts, not just final balances. Page by
        # operation key, never interpreting that key as WAL or commit order.
        actual = Receipts()
        for low in range(start, stop, 4096):
            rows = db.query(f'SELECT operation_id, {projection} FROM {table} '
                            f'WHERE operation_id >= {low} AND operation_id < {min(low + 4096, stop)} '
                            'ORDER BY operation_id')
            for row in rows.splitlines():
                op, receipt = row.split('|', 1)
                actual.record(int(op), json.loads(receipt))
        expect(actual.count, self.count)
        expect(actual.digest.hexdigest(), self.digest.hexdigest())


def payments(db, rounds):
    net = 0
    receipts = Receipts()
    for index, rng in generated(db, rounds, 0):
        operation = 1000000 + index
        amount = rng.randint(1, 12)
        direction = rng.choice((-1, 1))
        actor, debit, credit = (1, 10, 20) if direction == 1 else (2, 20, 10)
        receipt = db.transfer(operation, amount, actor=actor, debit=debit, credit=credit)
        expect(receipt.split()[:2], ['ok', str(operation)])
        _, _, after_debit, after_credit = receipt.split()
        receipts.record(operation, dict(status='ok', debit=int(after_debit), credit=int(after_credit)))
        net += direction * amount
        if index % 64 == 0:
            expect(db.transfer(operation, amount, actor=actor, debit=debit, credit=credit), receipt)
    return receipts, net


def orders(fleet, rounds):
    history = Receipts()
    goods = cost = cancelled_first = 0
    with connection(fleet.market.worker) as maker, connection(fleet.market.worker) as taker:
        for index, rng in generated(fleet.db, rounds, 1):
            op = 2000000 + 4 * index
            listing = index + 1
            side = rng.choice(('buy', 'sell'))
            quantity, price = rng.randint(3, 7), rng.randint(1, 9)
            history.record(op, invoke(maker, market(op, 2, 'post', side, listing, quantity, price)))
            first = rng.randint(1, quantity - 2)
            fill = market(op + 1, 1, 'fill', side, listing, first, generation=1)
            receipt = invoke(taker, fill)
            history.record(op + 1, receipt)
            expect(receipt['total'], first * price)
            extra, cancel = compete(rng, (taker, market(op + 2, 1, 'fill', side, listing, 1, generation=1)),
                                     (maker, market(op + 3, 2, 'cancel', side, listing)))
            sold = first
            if extra['status'] == 'ok':
                history.record(op + 2, extra)
                sold += 1
            else:
                expect(extra['status'], 'insufficient')
                cancelled_first += 1
            history.record(op + 3, cancel)
            expect(cancel['units'], quantity - sold)
            if index % 64 == 0:
                expect(invoke(taker, fill), receipt)
            signed = sold if side == 'sell' else -sold
            goods += signed
            cost += signed * price
    return history, goods, cost, cancelled_first


def losses(fleet, rounds):
    holds, wrecks = Receipts(), Receipts()
    locked_first = 0
    with (connection(fleet.market.worker) as port, connection(fleet.worker) as pilot,
          connection(fleet.worker) as authority):
        for index, rng in generated(fleet.db, rounds, 2):
            generation = 2 * index + 1
            move = 3000000 + 2 * index
            op = 4000000 + 8 * index
            units = rng.randint(1, 2)
            for offset, action in enumerate(('deposit', 'withdraw')):
                sql = market(move + offset, 3, action, quantity=units, generation=generation)
                holds.record(move + offset, invoke(port, sql))
            wrecks.record(op, invoke(authority, life(op, 3, 'lock', generation)))
            destroyed = invoke(authority, life(op + 1, 3, 'destroy', generation))
            wrecks.record(op + 1, destroyed)
            expect(destroyed['units'], 2)
            wrecks.record(op + 2, invoke(pilot, life(op + 2, 3, 'recover', generation)))
            take = life(op + 3, 3, 'salvage', generation + 1, generation)
            lock = life(op + 4, 3, 'lock', generation + 1)
            claim, pending = compete(rng, (pilot, take), (authority, lock))
            source = generation
            if claim['status'] == 'ok':
                wrecks.record(op + 3, claim)
                expect(claim['units'], 2)
                source += 1
            else:
                expect(claim['status'], 'stale')
                locked_first += 1
            wrecks.record(op + 4, pending)
            lost = invoke(authority, life(op + 5, 3, 'destroy', generation + 1))
            wrecks.record(op + 5, lost)
            expect(lost['units'], 2 if source > generation else 0)
            wrecks.record(op + 6, invoke(pilot, life(op + 6, 3, 'recover', generation + 1)))
            recovered = invoke(pilot, life(op + 7, 3, 'salvage', generation + 2, source))
            wrecks.record(op + 7, recovered)
            expect(recovered['units'], 2)
            if index % 64 == 0:
                expect(invoke(authority, life(op + 1, 3, 'destroy', generation)), destroyed)
    return holds, wrecks, locked_first


def production(fleet, rounds):
    history = Receipts()
    with connection(fleet.industry.worker) as factory, connection(fleet.industry.worker) as rival:
        for index, rng in generated(fleet.db, rounds, 3):
            job = 5000000 + index * 6
            base = 1000000 * (index + 1)
            late = base + rng.randint(5000, 90000)
            samples = ((base, 0, 'none'), (late, 4000, 'capped'), (base, 4000, 'backward'),
                       (late + 4000, 8000, 'none'))
            for step, (now, progress, event) in enumerate(samples):
                sql = industry(job + step, 2, 'advance' if step else 'start', job if step else None, now)
                row = invoke(factory, sql)
                history.record(job + step, row)
                expect((row['progress_ms'], row['clock_event'], row['reserved']), (progress, event, 3))
            commands = [industry(job + offset, 2, 'advance', job, late + 6000) for offset in (4, 5)]
            results = compete(rng, (factory, commands[0]), (rival, commands[1]))
            expect(sorted(row['status'] for row in results), ['finished', 'ok'])
            winner = 0 if results[0]['status'] == 'ok' else 1
            history.record(job + 4 + winner, results[winner])
            expect((results[winner]['progress_ms'], results[winner]['issued']), (10000, 1))
            if index % 64 == 0:
                expect(invoke(rival, commands[winner]), results[winner])
    return history


def rights(db, rounds):
    history = Receipts()
    remaining = 10000
    # The registry accepts at most 4096 commands. Exercise 4 per 128 rounds,
    # alternating title owners and preserving the separate extraction grant.
    for index, rng in generated(db, rounds, 4):
        if index % 128:
            continue
        turn = index // 128
        op = 6000000 + 4 * turn
        owner, successor = (1, 2) if turn % 2 else (2, 1)
        grant = 2 * turn + 1
        amount = rng.randint(1, 5)
        history.record(op, title(db.prefix, op, owner, 42, 'grant', grant - 1, 3, 'resource'))
        history.record(op + 1, title(db.prefix, op + 1, owner, 42, 'transfer', turn + 1, successor))
        issued = title(db.prefix, op + 2, 3, 42, 'extract', grant, amount=amount)
        history.record(op + 2, issued)
        remaining -= amount
        expect(issued['remaining'], remaining)
        history.record(op + 3, title(db.prefix, op + 3, successor, 42, 'revoke', grant, 3, 'resource'))
        expect(title(db.prefix, op + 2, 3, 42, 'extract', grant, amount=amount), issued)
    return history, remaining


def faults(db):
    # The pause triggers are fixture-wide, so use them only after writers drain.
    def around(table, args, ready, expected):
        db.stopped_before_commit(table, args, 7000000)
        db.kill_worker(args, lambda: db.query(ready), hold=True)
        expect(db.probe(*args), expected)

    before = list(map(int, db.balances().splitlines()))
    around('outbox', ('transfer', 1, 7000000, 10, 20, 1),
           'SELECT operation_id FROM ngen_ledger_v1.outbox WHERE operation_id=7000000',
           f'ok 7000000 {before[0] - 1} {before[1] + 1}')
    around('inbox', ('deliver', 7000000, 20, 1),
           'SELECT operation_id FROM ngen_ledger_v1.inbox WHERE operation_id=7000000', 'ok')
    # Deliver an older notice after the newer one and repeat both.
    credit, amount = db.query('SELECT credit_id, amount FROM ngen_ledger_v1.journal '
                              'WHERE operation_id=1000000').split('|')
    for _ in range(2):
        expect(db.probe('deliver', 1000000, credit, amount), 'ok')
    around('outbox', ('ack', 7000000),
           'SELECT operation_id FROM ngen_ledger_v1.outbox WHERE operation_id=7000000 AND delivered', 'ok')
    expect(db.probe('ack', 1000000), 'ok')


def audit_payments(db, count):
    # Reconstruct each prefix from the initial funds and immutable postings in
    # *commit* order. A compensating mistake later cannot hide a bad receipt.
    expect(db.query('''
        WITH balances AS (
            SELECT j.*, 10000000 + sum(CASE WHEN debit_id=10 THEN -amount ELSE amount END)
                OVER (ORDER BY e.cursor) AS first_balance
            FROM ngen_ledger_v1.recovery_event e JOIN ngen_ledger_v1.journal j USING (operation_id)
            WHERE e.kind='transfer'
        )
        SELECT count(*), count(*) FILTER (WHERE first_balance NOT BETWEEN 0 AND 20000000 OR NOT (
            (debit_id=10 AND credit_id=20 AND actor_id=1 AND debit_after=first_balance
             AND credit_after=20000000-first_balance) OR
            (debit_id=20 AND credit_id=10 AND actor_id=2 AND credit_after=first_balance
             AND debit_after=20000000-first_balance))) FROM balances
    '''), f'{count}|0')
    expect(db.query('SELECT count(*) FROM ngen_ledger_v1.journal'), str(count))
    expect(db.query('SELECT count(*), count(*) FILTER (WHERE delivered) FROM ngen_ledger_v1.outbox'),
           f'{count}|2')
    expect(db.query('SELECT operation_id FROM ngen_ledger_v1.inbox ORDER BY operation_id'), '1000000\n7000000')
    expect(db.query('''
        SELECT count(*) FROM ngen_market_v1.history h LEFT JOIN ngen_ledger_v1.journal j USING (operation_id)
        WHERE h.request->>'action'='fill' AND (j.amount IS DISTINCT FROM (h.receipt->>'total')::bigint OR
            j.actor_id IS DISTINCT FROM CASE h.request->>'side' WHEN 'sell' THEN 1 ELSE 2 END)
    '''), '0')


def exercise(source, staging, migrations, rounds):
    fleet = Fleet(source, migrations)
    # Fund both directions before the cut. The market and ledger share these rows.
    source.query('UPDATE ngen_ledger_v1.account SET balance=10000000 WHERE id IN (10,20)')
    source.query('UPDATE ngen_market_v1.inventory SET station=1000000 WHERE actor IN (1,2)')
    source.query('''
        INSERT INTO ngen_property_v1.principal VALUES (1, 'npc'), (2, 'individual'), (3, 'individual');
        INSERT INTO ngen_property_v1.parcel (id, kind, parent_id, parent_kind, protected, registrar,
                                             initial_owner, initial_stock)
        VALUES (10, 'sector', NULL, NULL, false, 1, 1, 0),
               (42, 'station', 10, 'sector', false, 1, 2, 10000);
        INSERT INTO ngen_faction_v1.outpost (sector, npc, recruit) VALUES (10, 1, 2);
    ''')
    backup(source, staging)
    expect(json.loads(source.query("SELECT ngen_faction_v1.apply(10,0,'produce',1000)"))['job'], 10)
    for op, now in ((11, 5000), (12, 9000), (13, 11000)):
        expect(fleet.industry.apply(op, 1, 'advance', 10, now)['status'], 'ok')
    expect(json.loads(source.query("SELECT ngen_faction_v1.apply(14,1,'establish',NULL)"))['part_spent'], True)
    award = 'SELECT ngen_faction_v1.complete(2,2,true)'
    reward = source.query(award)
    expect(json.loads(reward)['commendation'], 1)
    transfers, trades, ships, jobs, registry = race(
        lambda: payments(source, rounds), lambda: orders(fleet, rounds), lambda: losses(fleet, rounds),
        lambda: production(fleet, rounds), lambda: rights(source, rounds))
    expect(source.query(award), reward)
    faults(source)
    target = source.query("SELECT pg_create_restore_point('ngen_b6')")
    expect(source.transfer(7000001, 1).split()[:2], ['ok', '7000001'])
    segment = replay(source, staging, target, timeout=600)
    count = rounds * len(SEEDS)
    ledger, net = transfers
    history, goods, cost, cancelled = trades
    ledger.check(staging, 'ngen_ledger_v1.journal', 1000000, 1000000 + count,
                 "jsonb_build_object('status','ok','debit',debit_after,'credit',credit_after)")
    history.check(staging, 'ngen_market_v1.history', 2000000, 2000000 + count * 4)
    holds, wrecks, locked = ships
    holds.check(staging, 'ngen_market_v1.history', 3000000, 3000000 + count * 2)
    wrecks.check(staging, 'ngen_lifecycle_v1.history', 4000000, 4000000 + count * 8)
    jobs.check(staging, 'ngen_industry_v1.history', 5000000, 5000000 + count * 6)
    titles, remaining = registry
    titles.check(staging, 'ngen_property_v1.history', 6000000, 6000000 + titles.count)
    expect(staging.query('SELECT remaining FROM ngen_property_v1.parcel WHERE id=42'), str(remaining))
    expect(staging.query('SELECT active FROM ngen_property_v1.entitlement'), 'f')
    expect(staging.query('SELECT receipt FROM ngen_faction_v1.reward'), reward)
    net += cost + 1  # The additional fault-injected transfer committed exactly once.
    expect(staging.balances(), f'{10000000 - net}\n{10000000 + net}')
    expect(staging.query('SELECT station FROM ngen_market_v1.inventory WHERE actor IN (1,2) ORDER BY actor'),
           f'{1000000 + goods - 3}\n{1000000 - goods - count * 3}')
    expect(staging.query('SELECT count(*), sum(parts) FROM ngen_industry_v1.output'), f'{count + 1}|{count + 1}')
    expect(staging.query('SELECT count(*) FROM ngen_industry_v1.job WHERE reserved <> 0'), '0')
    expect(staging.query("SELECT count(*) FROM ngen_market_v1.listing WHERE state <> 'cancelled'"), '0')
    expect(staging.query('SELECT count(*) FROM ngen_ledger_v1.journal WHERE operation_id=7000001'), '0')
    audit_payments(staging, 3 * count - cancelled + 1)
    expect(staging.query('SELECT count(*), sum(units) FROM ngen_lifecycle_v1.wreck'), f'{2 * count}|0')
    expect(staging.query('SELECT generation, state, station, vessel FROM ngen_lifecycle_v1.ship '
                         'JOIN ngen_market_v1.inventory USING (actor) WHERE actor=3'), f'{2 * count + 1}|live|5|2')
    committed = ledger.count + history.count + holds.count + wrecks.count + jobs.count
    expect(committed, 20 * count - cancelled - locked)
    if rounds == FULL_ROUNDS and committed < 1000000:
        raise AssertionError('fewer than one million first commits')
    print(f'committed={committed} transfers={ledger.count} orders={history.count} moves={holds.count} '
          f'lifecycle={wrecks.count} industry={jobs.count} cancel_first={cancelled} lock_first={locked}')
    print(f'contests={3 * count} refused={cancelled + locked + count} exact_retries={4 * ((count + 63) // 64)} '
          f'additional_property={titles.count} remaining={remaining} net={net} goods={goods}')
    print(f'paused={target} archived_through={segment} receipts=' + ','.join(
        group.digest.hexdigest() for group in (ledger, history, holds, wrecks, jobs, titles)))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('probe', type=Path)
    parser.add_argument('pg_bin', type=Path)
    parser.add_argument('migrations', type=Path)
    parser.add_argument('--full', action='store_true', help='run the million-command corpus on build storage')
    args = parser.parse_args()
    directory = args.probe.resolve().parent if args.full else Path('/tmp')
    rounds = FULL_ROUNDS if args.full else 16
    if args.full and shutil.disk_usage(directory).free < 10 * 2**30:
        parser.error('full corpus requires 10 GiB free on the build filesystem')
    print(f'seeds={SEEDS} rounds_per_seed={rounds} scratch_parent={directory}', flush=True)
    drill(args.probe, args.pg_bin, args.migrations, lambda *dbs: exercise(*dbs, rounds), directory=directory)
