"""Compose the first-party faction rule, survey encounter and durable outpost."""

import json
from pathlib import Path
import sys
import tempfile

from durable_market import Market, line, race, send, session
from durable_transfer import Fixture, expect, run
from offline_manufacturing import Industry
from portable_recovery import refuses


SCHEMA = 'ngen_faction_v1'


class Outpost:
    def __init__(self, industry, migration, planner):
        self.industry = industry
        self.db = industry.db
        self.planner = planner
        if not migration.is_file():
            raise AssertionError('durable faction outpost is missing')
        db = self.db
        run(*db.prefix, '-f', migration)
        db.query(f'''
            INSERT INTO ngen_property_v1.principal VALUES (1, 'npc'), (2, 'individual'), (3, 'group');
            INSERT INTO ngen_property_v1.parcel (id, kind, parent_id, parent_kind, protected, registrar,
                                                 initial_owner, initial_stock)
            VALUES (10, 'sector', NULL, NULL, false, 1, 3, 0),
                   (11, 'sector', NULL, NULL, true, 1, 1, 0),
                   (42, 'station', 10, 'sector', false, 1, 3, 0);
            SELECT ngen_property_v1.apply(70, 3, 42, 'grant', 0, 2, 'access', NULL);
            INSERT INTO {SCHEMA}.outpost (sector, npc, recruit) VALUES (10, 1, 2);
            CREATE ROLE faction_worker LOGIN;
            CREATE ROLE career_worker LOGIN;
            GRANT USAGE ON SCHEMA {SCHEMA} TO faction_worker, career_worker;
            GRANT EXECUTE ON FUNCTION {SCHEMA}.snapshot() TO faction_worker, career_worker;
            GRANT EXECUTE ON FUNCTION {SCHEMA}.apply(bigint,bigint,text,bigint) TO faction_worker;
            GRANT EXECUTE ON FUNCTION {SCHEMA}.complete(bigint,bigint,boolean) TO career_worker;
        ''')
        self.faction = (*db.prefix[:-3], 'faction_worker', '-d', 'postgres')
        self.career = (*db.prefix[:-3], 'career_worker', '-d', 'postgres')

    def snapshot(self):
        return json.loads(run(*self.faction, '-c', f'SELECT {SCHEMA}.snapshot()'))

    def plan(self, *, lost=False):
        view = self.snapshot()
        proposal = run(self.planner, 'plan', str(view['phase']), str(3 if lost else view['signal']))
        return view['version'], proposal

    def command(self, op, version, action, observed=None):
        if action not in ('produce', 'establish', 'withdraw', 'hold'):
            raise AssertionError('unknown faction action')
        time = 'NULL' if observed is None else str(int(observed))
        return f"SELECT {SCHEMA}.apply({int(op)},{int(version)},'{action}',{time})"

    def apply(self, *args):
        return json.loads(run(*self.faction, '-c', self.command(*args)))

    def complete(self, actor, version, cleared):
        return json.loads(run(*self.career, '-c',
                              f'SELECT {SCHEMA}.complete({int(actor)},{int(version)},{str(cleared).lower()})'))


def encounter(site, cleared):
    outcome = run(site.planner, 'encounter', 'win' if cleared else 'loss')
    expect(outcome, 'cleared' if cleared else 'lost')
    return outcome == 'cleared'


def verify(site):
    db = site.db
    industry = site.industry
    rights = 'SELECT ngen_property_v1.capture()'
    before = db.query(rights)
    expect(db.query('SELECT asset,subject,active FROM ngen_property_v1.entitlement'), '42|2|t')
    expect((site.snapshot()['contract'], site.snapshot()['part_spent']), (None, False))
    # Owner misconfiguration must fail closed without entering protected space.
    protected = f'UPDATE {SCHEMA}.outpost SET sector=11 WHERE singleton;'
    denied = run(*db.prefix, '-c', f'BEGIN; {protected} {site.command(609,0,"produce",1000)}; ROLLBACK;')
    expect(json.loads(denied)['status'], 'denied')
    expect(industry.market.apply(601, 1, 'withdraw', quantity=3)['status'], 'ok')
    expect(site.plan(), (0, 'hold'))
    expect(site.apply(610, 0, 'produce', 1000)['status'], 'insufficient')
    expect(site.apply(610, 0, 'establish')['status'], 'denied')
    expect(site.apply(610, 0, 'withdraw')['status'], 'denied')
    expect(site.plan(lost=True), (0, 'hold'))
    expect(industry.market.apply(602, 1, 'deposit', quantity=3)['status'], 'ok')
    expect(site.plan(), (0, 'produce'))
    start = site.apply(610, *site.plan(), 1000)
    expect((start['status'], start['version'], start['job']), ('ok', 1, 610))
    expect(site.apply(610, 0, 'produce', 1000), start)
    expect(site.apply(610, 0, 'produce', 1001)['status'], 'conflict')
    expect(site.plan(), (1, 'hold'))
    expect(site.apply(617, 1, 'establish')['status'], 'denied')
    expect(db.query('SELECT station FROM ngen_market_v1.inventory WHERE actor=1'), '0')
    expect(industry.apply(611, 1, 'advance', 610, 5000)['progress_ms'], 4000)
    expect(industry.apply(612, 1, 'advance', 610, 9000)['progress_ms'], 8000)
    expect(industry.apply(613, 1, 'advance', 610, 11000)['issued'], 1)
    expect(site.plan(), (1, 'establish'))
    with session(site.faction) as client:
        send(client, f'BEGIN; {site.command(614, *site.plan())};')
        tentative = json.loads(line(client))
        expect((tentative['version'], tentative['contract'], tentative['part_spent']), (2, 'patrol', True))
        expect(site.plan(), (1, 'establish'))
        expect(site.snapshot()['contract'], None)
        expect(db.query(f'SELECT count(*) FROM {SCHEMA}.history WHERE operation_id=614'), '0')
        # The client disconnects with an uncommitted installation and receipt.
    db.stop()
    db.start()
    expect(site.snapshot()['contract'], None)
    attempts = ((614, 1, 'establish'), (615, 1, 'establish'))
    replies = race(*(lambda args=args: site.apply(*args) for args in attempts))
    expect(sorted(reply['status'] for reply in replies), ['ok', 'stale'])
    winner = next(i for i, reply in enumerate(replies) if reply['status'] == 'ok')
    expect(replies[winner], tentative)
    expect(race(*(lambda: site.apply(*attempts[winner]) for _ in range(8))), [tentative] * 8)
    expect(site.plan(), (2, 'hold'))
    expect(site.snapshot()['contract'], 'patrol')
    expect(site.complete(2, 2, encounter(site, False))['status'], 'incomplete')
    expect(site.complete(3, 2, True)['status'], 'denied')
    delayed_patrol = encounter(site, True)
    expect(site.plan(lost=True), (2, 'withdraw'))
    lost = site.apply(616, *site.plan(lost=True))
    expect((lost['status'], lost['version'], lost['contract'], lost['part_spent']), ('ok', 3, 'relief', True))
    expect(site.complete(2, 2, delayed_patrol)['status'], 'stale')
    cleared = encounter(site, True)
    awards = race(*(lambda: site.complete(2, 3, cleared) for _ in range(8)))
    expect(awards, [{'status': 'ok', 'version': 3, 'contract': 'relief', 'commendation': 1}] * 8)
    db.stop()
    db.start()
    expect(site.apply(616, 2, 'withdraw'), lost)
    expect(site.apply(*attempts[winner]), tentative)
    expect(site.complete(2, 3, True), awards[0])
    expect(site.snapshot()['contract'], 'relief')
    expect(site.plan(lost=True), (3, 'hold'))
    expect(site.apply(617, 3, 'produce', 12000)['status'], 'denied')
    expect(db.query('SELECT id,progress_ms,reserved FROM ngen_industry_v1.job'), '610|10000|0')
    expect(db.query('SELECT job,parts FROM ngen_industry_v1.output'), '610|1')
    expect(db.query(f'SELECT count(*) FROM {SCHEMA}.history'), '3')
    expect(db.query(f'SELECT count(*) FROM {SCHEMA}.reward'), '1')
    expect(db.query(rights), before)
    expect(db.balances(), '100\n35')
    refuses(*site.faction, '-c', f'SELECT {SCHEMA}.complete(2,3,true)', why='permission denied')
    refuses(*site.career, '-c', f"SELECT {SCHEMA}.apply(720,3,'withdraw',NULL)", why='permission denied')
    refuses(*site.faction, '-c', f'UPDATE {SCHEMA}.outpost SET version=0', why='permission denied')
    print('One lawless outpost supplied, established and lost; one durable relief commendation')


if __name__ == '__main__':
    planner, probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-faction-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            industry = Industry(Market(db, migrations), migrations / '005_industry.sql')
            verify(Outpost(industry, migrations / '006_faction.sql', planner))
        finally:
            db.stop()
