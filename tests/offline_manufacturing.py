"""Run one reserved-input factory job against private PostgreSQL."""

import json
from pathlib import Path
import sys
import tempfile

from durable_market import Market, race
from durable_transfer import Fixture, expect, run
from portable_recovery import refuses


SCHEMA = 'ngen_industry_v1'


def command(operation, actor, action, job, now):
    # Only fixed test action names and integer fixture values reach the SQL.
    if action not in ('start', 'advance'):
        raise AssertionError('unknown fixture action')
    job = 'NULL' if job is None else str(int(job))
    return f"SELECT {SCHEMA}.apply({int(operation)}, {int(actor)}, '{action}', {job}, {int(now)})"


class Industry:
    def __init__(self, market, migration):
        self.market = market
        self.db = market.db
        if not migration.is_file():
            raise AssertionError('offline manufacturing is missing')
        run(*self.db.prefix, '-f', migration)
        self.db.query(f'''
            CREATE ROLE factory_worker LOGIN;
            GRANT USAGE ON SCHEMA {SCHEMA} TO factory_worker;
            GRANT EXECUTE ON FUNCTION {SCHEMA}.apply(bigint,bigint,text,bigint,bigint) TO factory_worker;
        ''')
        self.worker = (*self.db.prefix[:-3], 'factory_worker', '-d', 'postgres')

    def apply(self, *args):
        return json.loads(run(*self.worker, '-c', command(*args)))


def reserve(industry):
    started = industry.apply(500, 2, 'start', None, 10000)
    expect(started['status'], 'ok')
    expect((started['job'], started['progress_ms'], started['reserved'], started['issued']), (500, 0, 3, 0))
    expect(industry.apply(500, 2, 'start', None, 10000), started)
    expect(industry.apply(500, 2, 'start', None, 10001)['status'], 'conflict')
    expect(industry.apply(501, 2, 'start', None, 10050)['status'], 'active')
    expect(industry.db.query('SELECT station FROM ngen_market_v1.inventory WHERE actor=2'), '9')
    expect(industry.market.apply(501, 2, 'post', 'sell', 21, 10, 1)['status'], 'insufficient')
    expect(industry.market.apply(502, 2, 'withdraw', quantity=10)['status'], 'insufficient')
    return started


def recover_elapsed(industry):
    db = industry.db
    initial = industry.apply(503, 2, 'advance', 500, 12000)
    expect((initial['status'], initial.get('progress_ms'), initial.get('clock_event')), ('ok', 2000, 'none'))
    expect(industry.apply(504, 1, 'advance', 500, 14000)['status'], 'denied')
    db.stop()
    db.start()
    expect(industry.apply(503, 2, 'advance', 500, 12000), initial)
    backward = industry.apply(505, 2, 'advance', 500, 9000)
    expect((backward['progress_ms'], backward['observed_ms'], backward['clock_event']), (2000, 12000, 'backward'))
    jump = industry.apply(506, 2, 'advance', 500, 100000)
    expect((jump['progress_ms'], jump['observed_ms'], jump['clock_event']), (6000, 100000, 'capped'))
    expect(industry.apply(506, 2, 'advance', 500, 100000), jump)
    expect(industry.apply(506, 2, 'advance', 500, 104000)['status'], 'conflict')
    repeated_sample = industry.apply(507, 2, 'advance', 500, 100000)
    expect((repeated_sample['progress_ms'], repeated_sample['issued']), (6000, 0))
    expect(industry.apply(508, 2, 'advance', 500, 102000)['progress_ms'], 8000)
    expect(db.query(f'SELECT count(*) FROM {SCHEMA}.output'), '0')


def complete_once(industry):
    db = industry.db
    complete = command(509, 2, 'advance', 500, 104000)
    tentative = json.loads(run(*industry.worker, '-c', f'BEGIN; {complete}; ROLLBACK;'))
    expect((tentative['progress_ms'], tentative['reserved'], tentative['issued']), (10000, 0, 1))
    expect(db.query(f'SELECT progress_ms, reserved FROM {SCHEMA}.job WHERE id=500'), '8000|3')
    expect(db.query(f'SELECT count(*) FROM {SCHEMA}.output'), '0')
    expect(db.query(f'SELECT count(*) FROM {SCHEMA}.history WHERE operation_id=509'), '0')

    attempts = [(509, 2, 'advance', 500, 104000), (510, 2, 'advance', 500, 104000)]
    replies = race(*(lambda args=args: industry.apply(*args) for args in attempts))
    expect(sorted(reply['status'] for reply in replies), ['finished', 'ok'])
    winner = next(i for i, reply in enumerate(replies) if reply['status'] == 'ok')
    retries = race(*(lambda: industry.apply(*attempts[winner]) for _ in range(8)))
    expect(retries, [tentative] * 8)
    db.stop()
    db.start()
    expect(industry.apply(*attempts[winner]), tentative)
    expect(industry.apply(511, 2, 'advance', 500, 110000)['status'], 'finished')
    expect(db.query(f'SELECT job, parts FROM {SCHEMA}.output'), '500|1')
    expect(db.query(f'SELECT progress_ms, reserved FROM {SCHEMA}.job'), '10000|0')
    expect(db.query(f"SELECT string_agg(receipt->>'clock_event', ',' ORDER BY operation_id) "
                    f"FROM {SCHEMA}.history WHERE receipt->>'clock_event' <> 'none'"), 'backward,capped')
    expect(db.query('SELECT sum(station::numeric + vessel) FROM ngen_market_v1.inventory'), '19')
    expect(db.query('SELECT cursor FROM ngen_market_v1.head'), '0')
    expect(db.query('SELECT cursor FROM ngen_ledger_v1.recovery_clock'), '0')
    refuses(*industry.worker, '-c', f'INSERT INTO {SCHEMA}.output VALUES (500,1)', why='permission denied')


def contend_for_inputs(industry):
    reserved, moved = race(lambda: industry.apply(600, 1, 'start', None, 1),
                           lambda: industry.market.apply(600, 1, 'withdraw', quantity=3))
    expect(sorted([reserved['status'], moved['status']]), ['insufficient', 'ok'])
    expect(industry.db.query('SELECT station, vessel FROM ngen_market_v1.inventory WHERE actor=1'),
           '0|0' if reserved['status'] == 'ok' else '0|3')


if __name__ == '__main__':
    probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-industry-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            industry = Industry(Market(db, migrations), migrations / '005_industry.sql')
            reserve(industry)
            recover_elapsed(industry)
            complete_once(industry)
            contend_for_inputs(industry)
            print('Reserved three ore, granted bounded downtime, and committed exactly one part')
        finally:
            db.stop()
