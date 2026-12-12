"""Interrupt SQL economy commands on both sides of the commit boundary."""

import json
from pathlib import Path
import sys
import tempfile

from durable_market import command as market, line, send, session
from durable_transfer import Fixture, expect, run
from durable_wrecks import command as life
from economy_pitr import provision, snapshot, wait_for
from offline_manufacturing import command as industry


def interrupt(db, worker, sql):
    def unchanged(expected, phase):
        actual = snapshot(db)
        changed = [table for table in expected if actual[table] != expected[table]]
        if changed:
            raise AssertionError(f'{sql}: {phase} changed {changed}')

    before = snapshot(db)
    with session(worker) as client:
        send(client, f'BEGIN; {sql};')
        tentative = json.loads(line(client))
        expect(tentative['status'], 'ok')
        db.stop()
    db.start()
    unchanged(before, 'interruption before commit')

    # Do not read the result pipe on this attempt. A different connection
    # must see the commit before the cluster and worker are stopped.
    with session(worker) as client:
        send(client, 'BEGIN; SELECT pg_backend_pid();')
        pid = int(line(client))
        send(client, f'{sql}; COMMIT;')
        wait_for(db, f'SELECT state FROM pg_stat_activity WHERE pid={pid}', 'idle')
        committed = snapshot(db)
        if committed == before:
            raise AssertionError(f'{sql}: no committed change visible')
        db.stop()
    db.start()
    unchanged(committed, 'restart after commit')
    expect(json.loads(run(*worker, '-c', sql)), tentative)
    unchanged(committed, 'exact retry')


def verify(db, migrations):
    fleet = provision(db, migrations)
    db.query("INSERT INTO ngen_property_v1.parcel (id, kind, protected, registrar, initial_stock) "
             "VALUES (11, 'sector', false, 1, 0)")
    port = fleet.market.worker
    factory = fleet.industry.worker
    pilot = fleet.worker
    commands = [
        (port, market(1, 2, 'post', 'sell', 1, 4, 4)),
        (port, market(2, 3, 'fill', 'sell', 1, 2, generation=1)),
        (port, market(3, 2, 'cancel', 'sell', 1)),
        (port, market(4, 3, 'withdraw', quantity=2, generation=1)),
        (pilot, life(5, 3, 'lock', 1)),
        (pilot, life(6, 3, 'destroy', 1)),
        (pilot, life(7, 3, 'recover', 1)),
        (pilot, life(8, 3, 'salvage', 2, 1)),
        (port, market(9, 3, 'deposit', quantity=4, generation=2)),
        (db.prefix, "SELECT ngen_property_v1.apply(10,3,42,'grant',0,2,'resource',NULL)"),
        (db.prefix, "SELECT ngen_property_v1.apply(11,3,42,'transfer',1,1,NULL,NULL)"),
        (db.prefix, "SELECT ngen_property_v1.apply(12,2,42,'extract',1,NULL,NULL,5)"),
        (db.prefix, "SELECT ngen_property_v1.apply(13,1,42,'revoke',1,2,'resource',NULL)"),
        (db.prefix, "SELECT ngen_faction_v1.apply(14,0,'produce',1000)"),
        (factory, industry(15, 1, 'advance', 14, 5000)),
        (factory, industry(16, 1, 'advance', 14, 9000)),
        (factory, industry(17, 1, 'advance', 14, 11000)),
        (db.prefix, "SELECT ngen_faction_v1.apply(18,1,'establish',NULL)"),
        (db.prefix, 'SELECT ngen_faction_v1.complete(2,2,true)'),
        (db.prefix, "SELECT ngen_faction_v1.apply(20,2,'withdraw',NULL)"),
        (port, market(21, 2, 'post', 'buy', 1, 2, 4)),
        (port, market(22, 3, 'fill', 'buy', 1, 1, generation=2)),
        (port, market(23, 2, 'cancel', 'buy', 1)),
        (factory, industry(24, 2, 'start', None, 12000)),
        (db.prefix, "SELECT ngen_property_v1.apply(25,1,11,'claim',0,2,NULL,NULL)"),
    ]
    for worker, sql in commands:
        interrupt(db, worker, sql)
    expect(db.query('SELECT balance FROM ngen_ledger_v1.account WHERE id IN (20,50) ORDER BY id'), '39\n36')
    expect(db.query('SELECT operation_id, delivered FROM ngen_ledger_v1.outbox ORDER BY operation_id'), '2|f\n22|f')
    expect(db.query('SELECT station, vessel FROM ngen_market_v1.inventory ORDER BY actor'), '0|0\n8|0\n8|0')
    expect(db.query('SELECT count(*) FROM ngen_market_v1.listing WHERE remaining > 0'), '0')
    expect(db.query('SELECT units FROM ngen_lifecycle_v1.wreck'), '0')
    expect(db.query('SELECT owner, title_version FROM ngen_property_v1.parcel WHERE id=11'), '2|1')
    expect(db.query('SELECT owner, remaining FROM ngen_property_v1.parcel WHERE id=42'), '1|7')
    expect(db.query('SELECT active FROM ngen_property_v1.entitlement'), 'f')
    expect(db.query('SELECT id, reserved FROM ngen_industry_v1.job ORDER BY id'), '14|0\n24|3')
    expect(db.query('SELECT job, parts FROM ngen_industry_v1.output'), '14|1')
    expect(db.query('SELECT version, job FROM ngen_faction_v1.outpost'), '3|14')
    expect(db.query('SELECT actor, version FROM ngen_faction_v1.reward'), '2|2')
    print(f'{len(commands)} SQL commands each survived both interruption windows and exact retry')


if __name__ == '__main__':
    probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-faults-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            verify(db, migrations)
        finally:
            db.stop()
