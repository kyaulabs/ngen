"""Replay one trusted encounter and the independent property and reward receipts beside it."""

import json
from pathlib import Path
import sys
import tempfile

from durable_market import session
from durable_property import SCHEMA, apply
from durable_transfer import Fixture, expect, run
from economy_pitr import snapshot
from police_restart import commit, create_log, interrupt, recover
from portable_recovery import refuses
from sector_contest import setup


def missing_case(db, probe):
    # Negative control in a disposable log. A contiguous prefix is not enough:
    # the driver witnessed two committed crimes before the last row disappeared.
    with session((probe,)) as owner:
        expect(commit(db, owner, 1, 1, 'strike')[0], 1)
        expect(commit(db, owner, 2, 2, 'strike')[0], 2)
    db.query('DELETE FROM police_v1 WHERE seq=2')
    with session((probe,)) as owner:
        try:
            recover(db, owner, 2)
        except ValueError as err:
            expect(str(err), 'incomplete encounter log: expected 2, got 1')
        else:
            raise AssertionError('accepted a prefix missing an acknowledged crime')
    db.query('TRUNCATE police_v1')


def patrol(fleet):
    # A separate, host-verified patrol, never a bounty for either player loss.
    db = fleet.db
    db.query('''
        CREATE ROLE career_worker LOGIN;
        GRANT USAGE ON SCHEMA ngen_faction_v1 TO career_worker;
        GRANT EXECUTE ON FUNCTION ngen_faction_v1.complete(bigint,bigint,boolean) TO career_worker;
    ''')
    expect(json.loads(db.query("SELECT ngen_faction_v1.apply(601,0,'produce',1000)"))['job'], 601)
    for op, now in ((602, 5000), (603, 9000), (604, 11000)):
        expect(fleet.industry.apply(op, 1, 'advance', 601, now)['status'], 'ok')
    expect(json.loads(db.query("SELECT ngen_faction_v1.apply(605,1,'establish',NULL)"))['contract'], 'patrol')
    return (*db.prefix[:-3], 'career_worker', '-d', 'postgres')


def replay(db, probe, migrations):
    fleet, titles, arbiter = setup(db, migrations)
    career = patrol(fleet)
    # Native player (offender) = principal 3, rival = 2. The jurisdiction comes
    # from the system, not from the title. Station 42 belongs to 3 independently.
    db.query('INSERT INTO ngen_lifecycle_v1.ship (actor) VALUES (2)')
    route = f'SELECT {SCHEMA}.starter_access(2,11)'
    result = f'SELECT {SCHEMA}.resolve(703,1,10,1,702,2)'
    complete = 'SELECT ngen_faction_v1.complete(2,2,true)'
    expect(run(*titles, '-c', route), 't')
    expect(apply(titles, 701, 3, 42, 'grant', 0, 2, 'resource')['grant_version'], 1)
    expect(json.loads(run(*titles, '-c', f'SELECT {SCHEMA}.challenge(702,2,10,1)'))['owner'], 3)
    with session((probe,)) as owner:
        expect(commit(db, owner, 1, 1, 'out'), (0, 0, 0, 0, 100, 100, 0, 3))
        hit = commit(db, owner, 2, 2, 'duel')
        expect(hit, (0, 0, 0, 0, 100, 80, 0, 3))
        expect(commit(db, owner, 3, 3601, 'blocked'), hit)
        expect(commit(db, owner, 4, 3602, 'home'), (0, 0, 0, 0, 100, 80, 0, 5))
        print('Lawless loss of 20 hull, no dispatch; pursuit held through 3601, return at 3602')
        # Neither controlling a sector nor winning a fight authorizes an award.
        before = snapshot(db)
        refuses(*titles, '-c', result, why='permission denied')
        refuses(*titles, '-c', complete, why='permission denied')
        refuses(*titles, '-c', 'DELETE FROM police_v1', why='permission denied')
        expect(json.loads(run(*career, '-c', 'SELECT ngen_faction_v1.complete(3,2,true)'))['status'], 'denied')
        expect(apply(titles, 710, 3, 11, 'transfer', 1, 3)['status'], 'denied')
        expect(snapshot(db), before)
        first = commit(db, owner, 5, 3603, 'strike')
        expect(first, (1, 3603, 0, 0, 100, 60, 1, 5))
        expect(commit(db, owner, 6, 3603, 'defend'), (1, 3603, 0, 0, 80, 60, 1, 5))
        order = commit(db, owner, 7, 3604, 'drone')
        expect(order, (2, 3603, 0, 0, 80, 60, 1, 5))
        expect(commit(db, owner, 8, 3604, 'handoff'), order)
        expect(commit(db, owner, 9, 3605, 'strike'), (3, 3603, 0, 0, 80, 20, 1, 5))
        # Change title during enforcement. The trusted arbiter's independent
        # result and career owner's clearance are not inferred from combat.
        captured = run(*arbiter, '-c', result)
        expect(json.loads(captured)['owner'], 2)
        extracted = apply(titles, 704, 2, 42, 'extract', 1, amount=5)
        expect((extracted['issued'], extracted['remaining']), (5, 7))
        expect(apply(titles, 705, 3, 42, 'revoke', 1, 2, 'resource')['grant_version'], 2)
        reward = run(*career, '-c', complete)
        expect(json.loads(reward)['commendation'], 1)
        saved = snapshot(db)
        interrupt(db, owner)
    with session((probe,)) as owner:
        recover(db, owner, 9)
        expect(snapshot(db), saved)
        expect(run(*arbiter, '-c', result), captured)
        expect(run(*career, '-c', complete), reward)
        expect(apply(titles, 704, 2, 42, 'extract', 1, amount=5), extracted)
        expect(apply(titles, 706, 2, 42, 'extract', 1, amount=5)['status'], 'denied')
        expect(apply(titles, 707, 3, 10, 'transfer', 1, 2)['status'], 'denied')
        expect(json.loads(run(*arbiter, '-c', f'SELECT {SCHEMA}.resolve(708,1,10,1,702,3)'))['status'], 'stale')
        expect(snapshot(db), saved)
        expect(apply(titles, 709, 3, 42, 'grant', 2, 2, 'resource')['grant_version'], 3)
        expect(apply(titles, 706, 2, 42, 'extract', 1, amount=5)['status'], 'stale')
        expect(commit(db, owner, 7, 3604, 'drone'), order)
        lost = commit(db, owner, 10, 3606, 'strike')
        expect(lost, (5, 3603, 0, 0, 80, 0, 1, 5))
        expect(commit(db, owner, 11, 3606, 'logout'), lost)
        expect(commit(db, owner, 12, 3607, 'retired'), lost)
        print('Lawful defense at 3603; primary at 3605, collateral and victim loss at 3606')
        # Bystander hull, trace count, primary, secondary, then every case in order:
        # tick, system, original actor, individual victim, trace number (zero for direct).
        cases = (80, 1, 3605, 3606,
                 3603, 1, 1, 2, 0,
                 3604, 1, 1, 2, 1,
                 3605, 1, 1, 2, 0,
                 3606, 1, 1, 3, 1,
                 3606, 1, 1, 2, 0)
        expect(commit(db, owner, 13, 3607, 'trace'), cases)
        expect(fleet.apply(711, 2, 'lock', 1)['state'], 'pending')
        victim = fleet.apply(712, 2, 'destroy', 1)
        expect(victim['units'], 0)
        interrupt(db, owner)
    with session((probe,)) as owner:
        recover(db, owner, 13)
        expect(commit(db, owner, 5, 3603, 'strike'), first)
        expect(commit(db, owner, 14, 3903, 'clock'), (5, 3603, 3903, 0, 80, 0, 1, 5))
        closed = commit(db, owner, 15, 4143, 'clock')
        expect(closed, (5, 3603, 3903, 4143, 0, 0, 1, 5))
        expect(fleet.apply(713, 3, 'lock', 1)['state'], 'pending')
        offender = fleet.apply(714, 3, 'destroy', 1)
        expect(offender['units'], 2)
        saved = snapshot(db)
        interrupt(db, owner)
    with session((probe,)) as owner:
        recover(db, owner, 15)
        expect(commit(db, owner, 15, 4143, 'clock'), closed)
        expect(commit(db, owner, 16, 5000, 'trace'), cases)
        print('Police arrived at 3903, offender lost at 4143; five retained cases:', cases)
    expect(fleet.apply(712, 2, 'destroy', 1), victim)
    expect(fleet.apply(714, 3, 'destroy', 1), offender)
    expect(run(*titles, '-c', route), 't')
    expect(run(*career, '-c', complete), reward)
    expect(run(*arbiter, '-c', result), captured)
    expect(apply(titles, 704, 2, 42, 'extract', 1, amount=5), extracted)
    expect(snapshot(db), saved)
    expect(db.query(f'SELECT id, owner, title_version, remaining FROM {SCHEMA}.parcel '
                    'WHERE id IN (10,11,42) ORDER BY id'), '10|2|2|0\n11|1|1|0\n42|3|1|7')
    expect(db.query('SELECT actor, generation, units FROM ngen_lifecycle_v1.wreck ORDER BY actor'), '2|1|0\n3|1|2')
    expect(db.query('SELECT actor, version FROM ngen_faction_v1.reward'), '2|2')
    expect(db.query('SELECT count(*) FROM police_v1'), '16')
    print('Three restarts: sector 10 owner 2 v2, protected route open, station 42 owner 3 with 7/12 units, '
          'one patrol award, wrecks 0/2, 16 receipts')


if __name__ == '__main__':
    native, ledger, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-security-', dir='/tmp') as scratch:
        fixture = Fixture(Path(scratch), ledger, pg_bin, migrations / '001_ledger.sql')
        fixture.start()
        try:
            create_log(fixture)
            missing_case(fixture, native)
            replay(fixture, native, migrations)
        finally:
            fixture.stop()
