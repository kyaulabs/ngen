"""Exercise version-bound lawless sector contests on a private PostgreSQL cluster."""

import json
from pathlib import Path
import sys
import tempfile

from durable_market import race
from durable_property import SCHEMA, apply
from durable_transfer import Fixture, expect, run
from economy_faults import interrupt
from economy_pitr import provision
from portable_recovery import json_arg, refuses


def setup(db, migrations):
    fleet = provision(db, migrations)
    run(*db.prefix, '-f', migrations / '009_sovereignty.sql')
    db.query(f'''
        CREATE ROLE title_worker LOGIN;
        CREATE ROLE arbiter LOGIN;
        GRANT USAGE ON SCHEMA {SCHEMA} TO title_worker, arbiter;
        GRANT EXECUTE ON FUNCTION {SCHEMA}.apply(bigint,bigint,bigint,text,bigint,bigint,text,bigint),
            {SCHEMA}.challenge(bigint,bigint,bigint,bigint),
            {SCHEMA}.surrender(bigint,bigint,bigint,bigint,bigint),
            {SCHEMA}.starter_access(bigint,bigint) TO title_worker;
        GRANT EXECUTE ON FUNCTION {SCHEMA}.resolve(bigint,bigint,bigint,bigint,bigint,bigint) TO arbiter;
        INSERT INTO {SCHEMA}.principal VALUES (4, 'group'), (5, 'individual');
        INSERT INTO {SCHEMA}.parcel (id, kind, parent_id, parent_kind, protected, registrar,
                                    initial_owner, initial_stock)
        VALUES (11, 'sector', NULL, NULL, true, 1, 1, 0),
               (12, 'sector', NULL, NULL, false, 1, NULL, 9),
               (20, 'planet', 12, 'sector', false, 1, 2, 0),
               (30, 'moon', 20, 'planet', false, 1, 3, 12),
               (40, 'station', 30, 'moon', false, 1, 4, 4),
               (41, 'station', 11, 'sector', false, 1, 1, 0);
    ''')
    worker = (*db.prefix[:-3], 'title_worker', '-d', 'postgres')
    arbiter = (*db.prefix[:-3], 'arbiter', '-d', 'postgres')
    return fleet, worker, arbiter


def verify(db, migrations):
    fleet, worker, arbiter = setup(db, migrations)

    def resolve(op, version, contest, winner, *, sector=12, registrar=1):
        sql = f'SELECT {SCHEMA}.resolve({op},{registrar},{sector},{version},{contest},{winner})'
        return json.loads(run(*arbiter, '-c', sql))

    def surrender(op, actor, version, contest):
        sql = f'SELECT {SCHEMA}.surrender({op},{actor},12,{version},{contest})'
        return json.loads(run(*worker, '-c', sql))

    def challenge(op, actor, sector=12, version=1):
        return json.loads(run(*worker, '-c', f'SELECT {SCHEMA}.challenge({op},{actor},{sector},{version})'))

    # Register one player title with the existing NPC registrar. An outsider
    # cannot challenge a vacant sector, a protected start or a child parcel.
    expect(challenge(101, 4)['status'], 'denied')
    expect(apply(worker, 100, 1, 12, 'claim', 0, 2)['owner'], 2)
    for asset in (11, 20, 30, 40, 41):
        expect(challenge(101, 5, asset)['status'], 'denied')
    for actor in (1, 2, 99):
        expect(challenge(101, actor)['status'], 'denied')
    expect(challenge(101, 4, version=2)['status'], 'stale')
    results = race(lambda: challenge(101, 4), lambda: challenge(102, 5))
    expect(sorted(r['status'] for r in results), ['busy', 'ok'])
    opened = next(r for r in results if r['status'] == 'ok')
    challenger = 4 if results[0]['status'] == 'ok' else 5
    contest = 101 if challenger == 4 else 102
    expect((opened['owner'], opened['title_version'], opened['challenger'], opened['contest']),
           (2, 1, challenger, contest))
    expect(challenge(contest, challenger), opened)
    expect(challenge(contest, 3)['status'], 'denied')
    expect(challenge(contest, challenger, 10)['status'], 'conflict')
    expect(apply(worker, contest, challenger, 12, 'transfer', 1, 5)['status'], 'conflict')
    refuses(*worker, '-c', f'UPDATE {SCHEMA}.parcel SET owner=4', why='permission denied')
    print('One challenge, unchanged player title, protected and child contests refused')
    refuses(*worker, '-c', f'SELECT {SCHEMA}.resolve(103,1,12,1,{contest},{challenger})',
            why='permission denied')
    refuses(*worker, '-c', f"SELECT {SCHEMA}.contest(103,1,12,'result',1,{contest},{challenger})",
            why='permission denied')
    expect(resolve(103, 1, contest, challenger, registrar=challenger)['status'], 'denied')
    expect(resolve(103, 1, contest, 3)['status'], 'denied')
    expect(resolve(103, 1, contest, challenger, sector=10)['status'], 'stale')
    expect(resolve(103, 1, contest + 1, challenger)['status'], 'stale')
    expect(resolve(103, 2, contest, challenger)['status'], 'stale')
    # Defense closes the contest without manufacturing a new title. The old
    # result must not decide another contest even on the same title version.
    defended = resolve(103, 1, contest, 2)
    expect((defended['owner'], defended['title_version']), (2, 1))
    expect(challenge(104, 4)['status'], 'ok')
    expect(resolve(105, 1, contest, challenger)['status'], 'stale')
    expect(resolve(103, 1, contest, 2), defended)
    expect(resolve(103, 1, contest, challenger)['status'], 'conflict')
    expect(apply(worker, 106, 2, 12, 'grant', 0, 5, 'access')['status'], 'ok')
    expect(apply(worker, 107, 2, 12, 'grant', 0, 5, 'resource')['status'], 'ok')
    expect(apply(worker, 108, 3, 30, 'grant', 0, 5, 'resource')['status'], 'ok')
    wins = race(*(lambda: resolve(109, 1, 104, 4) for _ in range(6)))
    expect(wins, [wins[0]] * 6)
    expect((wins[0]['owner'], wins[0]['title_version']), (4, 2))
    expect(resolve(110, 1, 104, 4)['status'], 'stale')
    expect(apply(worker, 111, 5, 12, 'extract', 1, amount=2)['remaining'], 7)
    expect(db.query(f'SELECT asset, kind, active FROM {SCHEMA}.entitlement ORDER BY asset, kind'),
           '12|access|t\n12|resource|t\n30|resource|t')
    expect(db.query(f'SELECT id, owner, title_version, remaining FROM {SCHEMA}.parcel '
                    'WHERE id IN (11,12,20,30,40,41) ORDER BY id'),
           '11|1|1|0\n12|4|2|7\n20|2|1|0\n30|3|1|12\n40|4|1|4\n41|1|1|0')
    print('Verified winner captured only sector 12; grants, child titles and finite stocks survived')
    expect(challenge(112, 3, version=2)['status'], 'ok')
    expect(surrender(113, 3, 2, 112)['status'], 'denied')
    expect(surrender(113, 4, 2, 104)['status'], 'stale')
    yielded = surrender(113, 4, 2, 112)
    expect((yielded['owner'], yielded['title_version']), (3, 3))
    expect(resolve(114, 2, 112, 4)['status'], 'stale')
    expect(challenge(115, 2, version=3)['status'], 'ok')
    # Race with a real fixed-price fill and independent child grants/stock.
    expect(fleet.trade(1, 201, 1, 'post', 'sell', 20, 2, 4)['status'], 'ok')
    won, lost, sold, station, planet, moon, ore, fill = race(
        lambda: resolve(116, 3, 115, 2),
        lambda: surrender(117, 3, 3, 115),
        lambda: apply(worker, 118, 3, 12, 'transfer', 3, 5),
        lambda: apply(worker, 119, 4, 40, 'transfer', 1, 2),
        lambda: apply(worker, 120, 2, 20, 'transfer', 1, 4),
        lambda: apply(worker, 121, 3, 30, 'transfer', 1, 2),
        lambda: apply(worker, 122, 5, 30, 'extract', 1, amount=7),
        lambda: fleet.market.apply(202, 2, 'fill', 'sell', 20, 2))
    expect(sum(r['status'] == 'ok' for r in (won, lost, sold)), 1)
    expect([r['status'] for r in (station, planet, moon, ore, fill)], ['ok'] * 5)
    expect((ore['issued'], ore['remaining'], fill['total']), (7, 5, 8))
    owner = 5 if sold['status'] == 'ok' else 2
    expect(db.query(f'SELECT id, owner, title_version, remaining FROM {SCHEMA}.parcel '
                    'WHERE id IN (12,20,30,40) ORDER BY id'),
           f'12|{owner}|4|7\n20|4|2|0\n30|2|2|5\n40|2|2|4')
    expect(surrender(113, 4, 2, 112), yielded)
    expect(resolve(109, 1, 104, 4), wins[0])
    expect(apply(worker, 122, 5, 30, 'extract', 1, amount=7), ore)
    expect(fleet.market.apply(202, 2, 'fill', 'sell', 20, 2), fill)
    expect(db.balances(), '108\n27')
    expect(apply(worker, 123, 3, 12, 'revoke', 1, 5, 'access')['status'], 'denied')
    expect(apply(worker, 123, owner, 12, 'revoke', 1, 5, 'access')['grant_version'], 2)
    expect(db.query(f'SELECT asset, kind, active FROM {SCHEMA}.entitlement ORDER BY asset, kind'),
           '12|access|f\n12|resource|t\n30|resource|t')
    print(f'Surrender to challenger; contested title v4 owner={owner}, one fill and one extraction')

    # The NPC starter route does not depend on private facility permission.
    route = f'SELECT {SCHEMA}.starter_access(5,11)'
    expect(run(*worker, '-c', route), 't')
    expect(apply(worker, 124, 1, 11, 'transfer', 1, 4)['status'], 'denied')
    expect(apply(worker, 125, 1, 41, 'transfer', 1, 4)['status'], 'ok')
    expect(apply(worker, 126, 4, 41, 'grant', 0, 5, 'access')['status'], 'ok')
    expect(apply(worker, 127, 4, 41, 'revoke', 1, 5, 'access')['status'], 'ok')
    expect(run(*worker, '-c', route), 't')
    for actor, place in ((99, 11), (5, 41), (5, 12), (5, 99)):
        expect(run(*worker, '-c', f'SELECT {SCHEMA}.starter_access({actor},{place})'), 'f')
    expect(apply(worker, 128, 5, 41, 'extract', 1, amount=1)['status'], 'denied')

    # Each helper crashes the real database before commit and after a separate
    # session sees the commit but before its original reply is read.
    interrupt(db, worker, f'SELECT {SCHEMA}.challenge(130,3,12,4)')
    interrupt(db, arbiter, f'SELECT {SCHEMA}.resolve(131,1,12,4,130,3)')
    interrupt(db, worker, f'SELECT {SCHEMA}.challenge(132,4,12,5)')
    interrupt(db, worker, f'SELECT {SCHEMA}.surrender(133,3,12,5,132)')
    expect(db.query(f'SELECT owner, title_version, remaining FROM {SCHEMA}.parcel WHERE id=12'), '4|6|7')
    expect(resolve(134, 3, 115, 2)['status'], 'stale')
    expect(challenge(135, 5, version=6)['status'], 'ok')
    expect(run(*worker, '-c', route), 't')
    expect(db.balances(), '108\n27')
    print('Eight immediate stops preserved one version, receipt, grant set and resource balance')
    restore(db, migrations)


def restore(db, migrations):
    capture = f'SELECT {SCHEMA}.capture()'
    original = json.loads(db.query(capture))
    db.query('CREATE DATABASE sector_staging')
    stage = (*db.prefix[:-1], 'sector_staging')
    for name in ('003_property.sql', '009_sovereignty.sql'):
        run(*stage, '-f', migrations / name)
    saved = json_arg(original)
    original['history'][-1]['receipt']['challenger'] = 2
    refuses(*stage, '-c', f'SELECT {SCHEMA}.restore({json_arg(original)})', why='historical receipt')
    expect(run(*stage, '-c', f'SELECT count(*) FROM {SCHEMA}.parcel'), '0')
    expect(run(*stage, '-c', f'SELECT {SCHEMA}.restore({saved})'), str(original['through']))
    expect(run(*stage, '-c', capture), db.query(capture))
    expect(run(*stage, '-c', f'SELECT {SCHEMA}.resolve(131,1,12,4,130,3)'),
           db.query(f'SELECT {SCHEMA}.resolve(131,1,12,4,130,3)'))
    continued = json.loads(run(*stage, '-c', f'SELECT {SCHEMA}.surrender(136,4,12,6,135)'))
    expect((continued['owner'], continued['title_version']), (5, 7))
    expect(run(*stage, '-c', f'SELECT id, remaining FROM {SCHEMA}.parcel WHERE id IN (12,30) ORDER BY id'),
           '12|7\n30|5')
    print('Restored the pending contest and closed it once in isolated staging')


if __name__ == '__main__':
    probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-sector-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            verify(db, migrations)
        finally:
            db.stop()
