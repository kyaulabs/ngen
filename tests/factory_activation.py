"""Drive the native detail owner while advancing the same persisted factory job."""

import json
from pathlib import Path
import sys
import tempfile

from durable_market import Market, line, send, session
from durable_transfer import Fixture, expect
from offline_manufacturing import Industry


def verify(industry, native):
    db = industry.db
    start = industry.apply(500, 2, 'start', None, 1000)
    expect(start['reserved'], 3)
    with session((native,)) as scene:
        send(scene, str(start['job']))
        coarse = line(scene).split()
        expect(coarse[0], 'ok')
        expect(coarse[2:], ['42', '19', '500', '0'])
        if int(coarse[1]) <= 0:
            raise AssertionError('factory needs a manifest identity')
        identity = coarse[:5]
        previous_instances = set()
        for cycle in range(8):
            first, second = 10 + 2 * cycle, 11 + 2 * cycle
            send(scene, f'e {first}')
            detailed = line(scene).split()
            expect(detailed[:6], [*identity, '1'])
            instance = detailed[6]
            if int(instance) <= 0 or instance in previous_instances:
                raise AssertionError('reactivation did not create a fresh detail instance')
            previous_instances.add(instance)
            expect(detailed[7:], ['0', '0', '-12', '32', '-4', '0'])
            send(scene, f'e {second}')
            expect(line(scene).split(), [*identity, '2', *detailed[6:]])

            if cycle == 0:
                expect(industry.apply(501, 2, 'advance', 500, 3500)['progress_ms'], 2500)
            if cycle == 1:
                # Advance and complete while the same native detail remains open.
                expect(industry.apply(503, 2, 'advance', 500, 8500)['progress_ms'], 7500)
                finished = industry.apply(504, 2, 'advance', 500, 11000)
                expect((finished['job'], finished['reserved'], finished['issued']), (500, 0, 1))

            send(scene, f'l {first} {instance}')
            expect(line(scene).split(), detailed)
            send(scene, f'l {second} {instance}')
            expect(line(scene).split(), coarse)
            expect(db.query('SELECT station FROM ngen_market_v1.inventory WHERE actor=2'), '9')
            if cycle == 0:
                # Strategic representation needs no detail to apply wall time.
                expect(industry.apply(502, 2, 'advance', 500, 6000)['progress_ms'], 5000)
                expect(db.query('SELECT reserved FROM ngen_industry_v1.job WHERE id=500'), '3')
                expect(db.query('SELECT count(*) FROM ngen_industry_v1.output'), '0')
            else:
                expect(db.query('SELECT job, parts FROM ngen_industry_v1.output'), '500|1')
        send(scene, 'q')
        expect(scene.wait(timeout=5), 0)
        expect(json.loads(db.query('SELECT receipt FROM ngen_industry_v1.history WHERE operation_id=504')), finished)
        expect(db.query('SELECT count(*) FROM ngen_industry_v1.job'), '1')
    print('Eight native activations, two observers per scene, one continuous job and one issued part')


if __name__ == '__main__':
    native, probe, pg_bin, migrations = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-activation-', dir='/tmp') as scratch:
        db = Fixture(Path(scratch), probe, pg_bin, migrations / '001_ledger.sql')
        db.start()
        try:
            verify(Industry(Market(db, migrations), migrations / '005_industry.sql'), native)
        finally:
            db.stop()
