"""Check one encounter's ship and cargo commands against private PostgreSQL."""

import json
from pathlib import Path
import sys
import tempfile

from durable_market import command as trade, line, send, session
from durable_transfer import Fixture, expect, run
from durable_wrecks import Fleet, command
from economy_pitr import wait_for
from economy_worker import check
from portable_recovery import refuses


def request(epoch, operation, actor, action, generation=1, argument=None, *, region=7):
    if action not in ('lock', 'destroy', 'recover', 'salvage', 'deposit', 'withdraw', 'fill'):
        raise AssertionError('unexpected test action')
    value = 'NULL' if argument is None else str(int(argument))
    return (f'SELECT ngen_region_v1.apply({int(region)}, {int(epoch)}, {int(operation)}, '
            f"{int(actor)}, '{action}', {int(generation)}, {value})")


def apply(worker, *args, **kwargs):
    return json.loads(run(*worker, '-c', request(*args, **kwargs)))


def provision(db, migrations):
    fleet = Fleet(db, migrations)
    run(*db.prefix, '-f', migrations / '009_sovereignty.sql')
    run(*db.prefix, '-f', migrations / '010_region.sql')
    db.query('''
        CREATE ROLE north LOGIN;
        CREATE ROLE south LOGIN;
        GRANT USAGE ON SCHEMA ngen_region_v1 TO north, south;
        GRANT EXECUTE ON FUNCTION ngen_region_v1.apply(bigint,bigint,bigint,bigint,text,bigint,bigint)
            TO north, south;
        INSERT INTO ngen_region_v1.ownership(region, writer) VALUES (7, 'north');
        INSERT INTO ngen_region_v1.member(actor, region) VALUES (1, 7), (3, 7);
    ''')
    return fleet


def verify(db, migrations):
    fleet = provision(db, migrations)
    # The original worker still has EXECUTE and the correct ship generation.
    refuses(*fleet.worker, '-c', command(901, 3, 'lock', 1), why='region authority required')
    expect(fleet.ship(), '1|live|5|2')
    expect(db.query('SELECT count(*) FROM ngen_lifecycle_v1.history'), '0')
    for action in ('deposit', 'withdraw'):
        refuses(*fleet.market.worker, '-c', trade(902, 3, action, quantity=1, generation=1),
                why='region authority required')
    expect(fleet.ship(), '1|live|5|2')
    expect(db.query('SELECT count(*) FROM ngen_lifecycle_v1.admission'), '0')
    # The global market still handles station stock. A non-member is unaffected.
    expect(fleet.trade(1, 903, 3, 'post', 'sell', 1, 1, 4)['status'], 'ok')
    expect(fleet.market.apply(904, 2, 'withdraw', quantity=1)['status'], 'ok')

    north = (*db.prefix[:-3], 'north', '-d', 'postgres')
    south = (*db.prefix[:-3], 'south', '-d', 'postgres')
    for worker, epoch, region, actor in ((south, 1, 7, 3), (north, 2, 7, 3), (north, 0, 7, 3),
                                         (north, 1, 8, 3), (north, 1, 7, 2)):
        expect(apply(worker, epoch, 905, actor, 'lock', region=region)['status'], 'stale')
    expect(fleet.ship(), '1|live|4|2')
    locked = apply(north, 1, 905, 3, 'lock')
    expect(locked['status'], 'ok')
    expect(fleet.ship(), '1|pending|4|2')
    expect(apply(north, 1, 905, 3, 'lock'), locked)
    expect(apply(north, 1, 905, 3, 'destroy')['status'], 'conflict')

    # A coordinator must wait for an accepted effect all the way through COMMIT.
    move = ("UPDATE ngen_region_v1.ownership SET writer='south', epoch=epoch+1 "
            "WHERE region=7 AND writer='north' AND epoch=1 RETURNING epoch")
    with session(north) as writer:
        send(writer, 'BEGIN; ' + request(1, 906, 3, 'destroy') + ';')
        expect(json.loads(line(writer))['state'], 'destroyed')
        expect(fleet.ship(), '1|pending|4|2')
        refuses(*db.prefix, '-c', "SET lock_timeout='150ms'; " + move, why='lock timeout')
        send(writer, 'ROLLBACK; SELECT 1;')
        expect(line(writer), '1')

    # Conversely, a pending owner change must block admission under the old epoch.
    with session(db.prefix) as coordinator, session(north) as waiting:
        send(coordinator, 'BEGIN; ' + move + ';')
        expect(line(coordinator), '2')
        send(waiting, 'BEGIN ISOLATION LEVEL READ COMMITTED; ' + request(1, 906, 3, 'destroy') + ';')
        wait_for(db, "SELECT count(*) FROM pg_stat_activity WHERE usename='north' "
                     "AND wait_event_type='Lock' AND cardinality(pg_blocking_pids(pid)) > 0", '1', timeout=3)
        send(coordinator, 'COMMIT; SELECT 1;')
        expect(line(coordinator), '1')
        expect(json.loads(line(waiting))['status'], 'stale')
        send(waiting, 'COMMIT; SELECT 1;')
        expect(line(waiting), '1')
    expect(db.query('SELECT count(*) FROM ngen_lifecycle_v1.history WHERE operation_id=906'), '0')
    expect(apply(north, 1, 906, 3, 'destroy')['status'], 'stale')
    expect(apply(north, 2, 906, 3, 'destroy')['status'], 'stale')
    expect(fleet.ship(), '1|pending|4|2')
    expect(apply(south, 2, 906, 3, 'destroy')['units'], 2)
    expect(fleet.ship(), '1|destroyed|4|0')

    # A new writer cannot reuse the old epoch, even by mistake in the coordinator.
    change = 'UPDATE ngen_region_v1.ownership SET '
    for assignment in ("writer='north'", 'epoch=1', 'region=8, epoch=3'):
        refuses(*db.prefix, '-c', change + assignment, why='region epoch must advance')
    refuses(*south, '-c', change + 'epoch=3', why='permission denied')
    # A paused writer's transaction clock still predates the revocation when
    # the live clock has passed it. Neither clock decides who can write.
    with session(south) as paused:
        send(paused, 'BEGIN; SELECT 1;')
        expect(line(paused), '1')
        expiry = int(db.query(change + 'writer=NULL, epoch=3 RETURNING '
                              '(extract(epoch FROM clock_timestamp()) * 1000000)::bigint'))
        send(paused, f'SELECT extract(epoch FROM now()) * 1000000 < {expiry} AND '
                     f'extract(epoch FROM clock_timestamp()) * 1000000 > {expiry};')
        expect(line(paused), 't')
        for login in (north, south):
            expect(apply(login, 3, 907, 3, 'recover')['status'], 'stale')
        send(paused, request(2, 907, 3, 'recover') + ';')
        expect(json.loads(line(paused))['status'], 'stale')
        expect(db.query(change + "writer='north', epoch=4 RETURNING epoch"), '4')
        send(paused, request(2, 907, 3, 'recover') + ';')
        expect(json.loads(line(paused))['status'], 'stale')
    db.stop()
    db.start()
    expect(apply(north, 1, 907, 3, 'recover')['status'], 'stale')
    expect(apply(south, 2, 907, 3, 'recover')['status'], 'stale')
    expect(apply(north, 4, 907, 3, 'recover')['generation'], 2)
    expect(fleet.ship(), '2|live|4|0')

    # A current message may still name a stale vessel. Check both pilots and
    # reconcile an operation across epochs without moving the same cargo twice.
    expect(apply(north, 4, 908, 3, 'salvage', 1, 1)['status'], 'stale')
    expect(apply(north, 4, 908, 3, 'salvage', 2, 1)['units'], 2)
    expect(apply(north, 4, 909, 3, 'deposit', 1, 2)['status'], 'stale')
    saved = apply(north, 4, 909, 3, 'deposit', 2, 2)
    expect(saved['status'], 'ok')
    expect(fleet.ship(), '2|live|6|0')
    expect(apply(north, 4, 910, 1, 'withdraw', 1, 1)['status'], 'ok')
    expect(fleet.ship(1), '1|live|2|1')
    expect(db.query(change + "writer='south', epoch=5 RETURNING epoch"), '5')
    expect(apply(north, 4, 909, 3, 'deposit', 2, 2)['status'], 'stale')
    expect(apply(north, 4, 911, 1, 'deposit', 1, 1)['status'], 'stale')
    expect(apply(south, 5, 909, 3, 'deposit', 2, 2), saved)
    expect(apply(south, 5, 909, 3, 'deposit', 2, 1)['status'], 'conflict')
    expect(apply(south, 5, 911, 3, 'fill', 2, 1)['status'], 'invalid')
    expect(fleet.ship(), '2|live|6|0')
    expect(fleet.ship(1), '1|live|2|1')
    db.query('GRANT market_worker, lifecycle_worker TO ledger_worker')
    check(db, 'region-legacy')
    expect(fleet.ship(), '2|live|6|0')
    expect(fleet.ship(1), '1|live|2|1')
    db.conn = f"host='{db.socket}' dbname=postgres user=south"
    check(db, 'region-vessel')
    expect(fleet.ship(), '2|pending|6|0')
    check(db, 'region-cargo')
    expect(fleet.ship(1), '1|live|3|0')
    expect(db.query('SELECT count(admitted) FROM ngen_region_v1.member'), '0')
    print('Both pilots fenced across epochs 1-5; waiting old command refused; one wreck salvaged')


if __name__ == '__main__':
    probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-region-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            verify(db, migrations)
        finally:
            db.stop()
