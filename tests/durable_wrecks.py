"""Exercise one durable cargo owner through loss, recovery and salvage."""

import json
from pathlib import Path
import sys
import tempfile

from durable_market import Market, command as market_command, line, race, send, session
from durable_transfer import Fixture, expect, run
from offline_manufacturing import Industry
from portable_recovery import json_arg, refuses


SCHEMA = 'ngen_lifecycle_v1'


def command(operation, actor, action, generation, wreck=None):
    if action not in ('lock', 'destroy', 'recover', 'salvage'):
        raise AssertionError('unknown fixture action')
    source = 'NULL' if wreck is None else str(int(wreck))
    return (f"SELECT {SCHEMA}.apply({int(operation)}, {int(actor)}, '{action}', "
            f'{int(generation)}, {source})')


class Fleet:
    def __init__(self, db, migrations):
        self.db = db
        self.market = Market(db, migrations)
        self.industry = Industry(self.market, migrations / '005_industry.sql')
        for name in ('006_faction.sql', '007_market_recovery.sql'):
            run(*db.prefix, '-f', migrations / name)
        migration = migrations / '008_lifecycle.sql'
        if not migration.is_file():
            raise AssertionError('durable vessel loss is missing')
        run(*db.prefix, '-f', migration)
        capture = 'SELECT ngen_market_v1.capture_checkpoint(120, 7, -8100, 0, 22)'
        checkpoint = json.loads(db.query(capture))
        db.query(f'''
            CREATE ROLE lifecycle_worker LOGIN;
            GRANT USAGE ON SCHEMA {SCHEMA} TO lifecycle_worker, market_worker;
            GRANT EXECUTE ON FUNCTION {SCHEMA}.apply(bigint,bigint,text,bigint,bigint) TO lifecycle_worker;
            GRANT EXECUTE ON FUNCTION {SCHEMA}.trade(bigint,bigint,text,text,bigint,bigint,bigint,bigint)
                TO market_worker;
            INSERT INTO {SCHEMA}.ship (actor) VALUES (1), (3);
        ''')
        # Neither half of a market-only cut may silently omit the enrolled ships.
        refuses(*db.prefix, '-c', capture, why='lifecycle')
        refuses(*db.prefix, '-c', f'SELECT ngen_market_v1.capture_tail({json_arg(checkpoint)})', why='lifecycle')
        self.worker = (*db.prefix[:-3], 'lifecycle_worker', '-d', 'postgres')

    def apply(self, *args):
        return json.loads(run(*self.worker, '-c', command(*args)))

    def trade(self, generation, *args, **kwargs):
        sql = market_command(*args, **kwargs, generation=generation)
        return json.loads(run(*self.market.worker, '-c', sql))

    def ship(self, actor=3):
        return self.db.query(f'SELECT generation, state, station, vessel FROM {SCHEMA}.ship '
                             f'JOIN ngen_market_v1.inventory USING (actor) WHERE actor={int(actor)}')


def pending(fleet):
    expect(fleet.ship(), '1|live|5|2')
    expect(fleet.apply(800, 3, 'destroy', 1)['status'], 'stale')
    lock = fleet.apply(800, 3, 'lock', 1)
    expect(lock['status'], 'ok')
    fleet.db.stop()
    fleet.db.start()
    expect(fleet.ship(), '1|pending|5|2')
    expect(fleet.apply(800, 3, 'lock', 1), lock)
    expect(fleet.apply(800, 3, 'destroy', 1)['status'], 'conflict')
    expect(fleet.apply(800, 1, 'lock', 1)['status'], 'denied')
    expect(fleet.apply(801, 3, 'lock', 1)['status'], 'stale')
    expect(fleet.apply(801, 3, 'recover', 1)['status'], 'stale')
    refuses(*fleet.worker, '-c', f"UPDATE {SCHEMA}.ship SET state='live'", why='permission denied')
    # Even previously granted market workers cannot move the locked cargo.
    move = market_command(880, 3, 'deposit', quantity=2)
    refuses(*fleet.market.worker, '-c', move, why='vessel generation')
    expect(fleet.ship(), '1|pending|5|2')
    expect(fleet.market.apply(881, 2, 'withdraw', quantity=1)['status'], 'ok')


def loss(fleet):
    db = fleet.db
    destroy = (801, 3, 'destroy', 1)
    with session(fleet.worker) as client:
        send(client, f'BEGIN; {command(*destroy)};')
        tentative = json.loads(line(client))
        expect(tentative['status'], 'ok')
        expect((tentative['state'], tentative['units']), ('destroyed', 2))
        expect(fleet.ship(), '1|pending|5|2')
        expect(db.query(f'SELECT count(*) FROM {SCHEMA}.wreck'), '0')
        # Disconnect before commit. The separate durable intent must survive.
    db.stop()
    db.start()
    expect(fleet.ship(), '1|pending|5|2')
    expect(db.query(f'SELECT count(*) FROM {SCHEMA}.wreck'), '0')
    replies = race(*(lambda: fleet.apply(*destroy) for _ in range(8)))
    expect(replies, [tentative] * 8)
    expect(fleet.apply(802, 3, 'destroy', 1)['status'], 'stale')
    expect(fleet.ship(), '1|destroyed|5|0')
    expect(db.query(f'SELECT actor, generation, units FROM {SCHEMA}.wreck'), '3|1|2')
    expect(db.query('SELECT count(*) FROM ngen_ledger_v1.journal'), '0')


def recover(fleet):
    expect(fleet.apply(802, 3, 'salvage', 1, 1)['status'], 'stale')
    attempts = [(802, 3, 'recover', 1), (803, 3, 'recover', 1)]
    replies = race(*(lambda args=args: fleet.apply(*args) for args in attempts))
    expect(sorted(reply['status'] for reply in replies), ['ok', 'stale'])
    index = next(i for i, reply in enumerate(replies) if reply['status'] == 'ok')
    expect((replies[index]['generation'], replies[index]['units']), (2, 0))
    expect(fleet.apply(804, 3, 'lock', 1)['status'], 'stale')
    expect(fleet.apply(801, 3, 'destroy', 1)['units'], 2)
    expect(fleet.apply(*attempts[index]), replies[index])
    expect(fleet.ship(), '2|live|5|0')
    expect(fleet.db.query(f'SELECT units FROM {SCHEMA}.wreck'), '2')


def salvage(fleet):
    db = fleet.db
    take = (804, 3, 'salvage', 2, 1)
    expect(fleet.apply(804, 1, 'salvage', 1, 1)['status'], 'empty')
    expect(fleet.apply(804, 3, 'salvage', 2, None)['status'], 'invalid')
    replies = race(*(lambda: fleet.apply(*take) for _ in range(8)))
    receipt = replies[0]
    expect(receipt['status'], 'ok')
    expect(receipt['units'], 2)
    expect(replies, [receipt] * 8)
    expect(fleet.apply(805, 3, 'salvage', 2, 1)['status'], 'empty')
    expect(fleet.ship(), '2|live|5|2')
    expect(db.query(f'SELECT units FROM {SCHEMA}.wreck'), '0')
    expect(fleet.apply(805, 3, 'lock', 2)['status'], 'ok')
    expect(fleet.apply(806, 3, 'destroy', 2)['units'], 2)
    db.stop()
    db.start()
    expect(fleet.apply(*take), receipt)
    expect(fleet.ship(), '2|destroyed|5|0')
    expect(fleet.apply(807, 3, 'recover', 2)['generation'], 3)
    claim, lock = race(lambda: fleet.apply(808, 3, 'salvage', 3, 2),
                       lambda: fleet.apply(809, 3, 'lock', 3))
    expect(lock['status'], 'ok')
    moved = 2 if claim['status'] == 'ok' else 0
    expect(claim['status'], 'ok' if moved else 'stale')
    expect(fleet.apply(810, 3, 'salvage', 3, 2)['status'], 'stale')
    expect(fleet.apply(811, 3, 'destroy', 3)['units'], moved)
    expect(db.query(f'SELECT units FROM {SCHEMA}.wreck ORDER BY generation'), f'0\n{2-moved}\n{moved}')
    expect(fleet.apply(812, 3, 'recover', 3)['generation'], 4)
    expect(fleet.apply(813, 3, 'salvage', 4, 3 if moved else 2)['units'], 2)
    expect(fleet.ship(), '4|live|5|2')


def trade(fleet):
    db = fleet.db
    refuses(*fleet.market.worker, '-c', command(820, 3, 'lock', 4), why='permission denied')
    expect(fleet.trade(3, 880, 3, 'deposit', quantity=2)['status'], 'stale')
    expect(fleet.trade(4, 880, 3, 'deposit', quantity=3)['status'], 'insufficient')
    deposit = fleet.trade(4, 880, 3, 'deposit', quantity=2)
    expect(deposit['status'], 'ok')
    expect(fleet.ship(), '4|live|7|0')
    expect(fleet.trade(4, 880, 3, 'withdraw', quantity=2)['status'], 'conflict')
    expect(fleet.trade(1, 880, 1, 'deposit', quantity=2)['status'], 'denied')
    expect(fleet.market.apply(882, 2, 'post', 'sell', 12, 2, 4)['status'], 'ok')
    raw = market_command(883, 3, 'fill', 'sell', 12, 2)
    refuses(*fleet.market.worker, '-c', raw, why='vessel generation')
    expect(db.probe('next'), 'empty')
    expect(fleet.market.listings('sell'), '12|2|4')
    fill = fleet.trade(4, 883, 3, 'fill', 'sell', 12, 2)
    expect((fill['status'], fill['total']), ('ok', 8))
    expect(fleet.trade(4, 884, 3, 'withdraw', quantity=6)['status'], 'ok')
    expect(fleet.apply(820, 3, 'lock', 4)['status'], 'ok')
    expect(fleet.trade(4, 885, 3, 'deposit', quantity=6)['status'], 'stale')
    expect(fleet.trade(4, 886, 3, 'post', 'sell', 13, 1, 1)['status'], 'stale')
    expect(fleet.apply(821, 3, 'destroy', 4)['units'], 6)
    expect(fleet.trade(4, 883, 3, 'fill', 'sell', 12, 2), fill)
    expect(fleet.apply(822, 3, 'recover', 4)['generation'], 5)
    expect(fleet.trade(4, 880, 3, 'deposit', quantity=2), deposit)
    expect(fleet.trade(5, 880, 3, 'deposit', quantity=2)['status'], 'conflict')
    expect(fleet.trade(4, 885, 3, 'withdraw', quantity=3)['status'], 'stale')
    expect(fleet.ship(), '5|live|3|0')
    expect(db.probe('next'), 'notice 883 20 8')
    expect(db.query('SELECT count(*) FROM ngen_ledger_v1.journal'), '1')


def contend(fleet):
    db = fleet.db
    start = (890, 3, 'start', None, 1000)
    # Three station units and six in a wreck. Whichever commands commit before
    # lock win admission; the job can still use independent station stock.
    job, withdraw, claim, lock, payment = race(
        lambda: fleet.industry.apply(*start),
        lambda: fleet.trade(5, 891, 3, 'withdraw', quantity=3),
        lambda: fleet.apply(892, 3, 'salvage', 5, 4),
        lambda: fleet.apply(893, 3, 'lock', 5),
        lambda: db.transfer(894, 7))
    expect(payment, 'ok 894 93 50')
    expect(lock['status'], 'ok')
    moved = 3 if withdraw['status'] == 'ok' else 0
    if not moved:
        expect(withdraw['status'] in ('insufficient', 'stale'), True)
    expect(job['status'], 'insufficient' if moved else 'ok')
    claimed = 6 if claim['status'] == 'ok' else 0
    expect(claim['status'], 'ok' if claimed else 'stale')
    expect(fleet.ship(), f'5|pending|0|{moved + claimed}')
    expect(fleet.apply(895, 3, 'destroy', 5)['units'], moved + claimed)
    expect(fleet.apply(896, 3, 'recover', 5)['generation'], 6)
    if not claimed:
        expect(fleet.apply(897, 3, 'salvage', 6, 4)['units'], 6)
    if moved + claimed:
        expect(fleet.apply(898, 3, 'salvage', 6, 5)['units'], moved + claimed)
    if moved:
        expect(fleet.trade(6, 899, 3, 'deposit', quantity=3)['status'], 'ok')
    expect(fleet.industry.apply(*start)['reserved'], 3)
    for op, now, progress in ((900, 90000, 4000), (901, 7000, 4000), (902, 94000, 8000), (903, 96000, 10000)):
        expect(fleet.industry.apply(op, 3, 'advance', 890, now)['progress_ms'], progress)
    # Deliver the later payment first, with a duplicate before acknowledgment.
    for operation, amount in ((894, 7), (883, 8), (894, 7)):
        expect(db.probe('deliver', operation, 20, amount), 'ok')
    db.stop()
    db.start()
    for operation in (883, 894):
        expect(db.probe('ack', operation), 'ok')
    expect(db.probe('next'), 'empty')
    expect(db.query('SELECT count(*), sum(amount) FROM ngen_ledger_v1.inbox'), '2|15')
    expect(db.query('SELECT balance FROM ngen_ledger_v1.account WHERE id IN (10,20,50) ORDER BY id'), '93\n50\n32')
    expect(fleet.ship(), '6|live|0|6')
    expect(db.query(f'SELECT count(*), sum(units) FROM {SCHEMA}.wreck'), '5|0')
    expect(db.query('SELECT sum(station + vessel) FROM ngen_market_v1.inventory'), '19')
    expect(db.query('SELECT job, parts FROM ngen_industry_v1.output'), '890|1')
    expect(fleet.industry.apply(903, 3, 'advance', 890, 96000)['issued'], 1)
    print(f'Loss race: withdrawal={withdraw["status"]} salvage={claim["status"]}; '
          '19 ore + one part, five empty wrecks, two credit notices')


def capacity(fleet):
    # A new actor starts at the inventory limit. After death another fill
    # takes the space that was freed. A sell hold must remain refundable.
    db = fleet.db
    maximum = (1 << 63) - 1
    db.query(f'''
        INSERT INTO ngen_ledger_v1.account VALUES (60, 4, 10);
        INSERT INTO ngen_market_v1.inventory VALUES (4, 60, {maximum - 1}, 1);
        INSERT INTO {SCHEMA}.ship (actor) VALUES (4);
    ''')
    expect(fleet.apply(910, 4, 'lock', 1)['status'], 'ok')
    expect(fleet.apply(911, 4, 'destroy', 1)['units'], 1)
    expect(fleet.apply(912, 4, 'recover', 1)['generation'], 2)
    expect(fleet.trade(2, 913, 4, 'post', 'sell', 13, 1, 1)['status'], 'ok')
    expect(fleet.market.apply(914, 2, 'post', 'sell', 14, 1, 1)['status'], 'ok')
    expect(fleet.trade(2, 915, 4, 'fill', 'sell', 14, 1)['status'], 'ok')
    expect(fleet.apply(916, 4, 'salvage', 2, 1)['status'], 'overflow')
    expect(fleet.trade(2, 917, 4, 'cancel', 'sell', 13)['units'], 1)
    expect(fleet.ship(4), f'2|live|{maximum}|0')
    expect(db.query(f'SELECT units FROM {SCHEMA}.wreck WHERE actor=4'), '1')
    expect(fleet.industry.apply(918, 4, 'start', None, 1000)['reserved'], 3)
    expect(fleet.apply(916, 4, 'salvage', 2, 1)['units'], 1)
    expect(fleet.ship(4), f'2|live|{maximum - 3}|1')


if __name__ == '__main__':
    probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-wreck-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            fleet = Fleet(db, migrations)
            pending(fleet)
            loss(fleet)
            recover(fleet)
            salvage(fleet)
            trade(fleet)
            contend(fleet)
            capacity(fleet)
        finally:
            db.stop()
