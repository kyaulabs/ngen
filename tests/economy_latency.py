"""Run an isolated single-host B6 schedule. Only --full measures the service target."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from durable_transfer import ENV, Fixture, expect, run
from durable_wrecks import Fleet


PER_SECOND = 100
TARGET_NS = 100_000_000


def summarize(trace, workers, warmup, samples):
    # Native output is one row per offered command, including warmup. Check
    # the original schedule rather than trusting reported service durations.
    latencies = []
    late = depth = 0
    previous = [0] * workers
    for index, row in enumerate(trace.read_text().splitlines()):
        seq, lane, submitted, received, outstanding = map(int, row.split(','))
        expect((seq, lane), (index, index % workers))
        due = (index // workers) * workers * (1_000_000_000 // PER_SECOND)
        if not (due <= submitted <= received and previous[lane] <= received and 1 <= outstanding <= 64):
            raise AssertionError(f'bad timestamp or depth: {row}')
        previous[lane] = received
        if index >= warmup:
            latencies.append(received - due)
            depth = max(depth, outstanding)
            late = max(late, submitted - due)
    expect(len(latencies), samples)
    latencies.sort()

    def percentile(p):
        return latencies[(p * samples + 99) // 100 - 1]

    return dict(samples=samples, p50_ns=percentile(50), p95_ns=percentile(95), p99_ns=percentile(99),
                max_ns=latencies[-1], max_dispatch_lag_ns=late, max_outstanding_per_worker=depth,
                last_receipt_ns=max(previous), refusals=0, retries=0,
                trace_sha256=sha256(trace.read_bytes()).hexdigest())


def verify(db, cycles):
    expect(db.balances(), '100\n35')
    expect(db.query('SELECT station,vessel FROM ngen_market_v1.inventory ORDER BY actor'), '3|0\n12|0\n5|2')
    expect(db.query('SELECT count(*),sum(remaining) FROM ngen_market_v1.listing'), f'{2 * cycles}|0')
    expect(db.query('SELECT count(*) FROM ngen_ledger_v1.outbox WHERE NOT delivered'), str(4 * cycles))
    expect(db.query('SELECT count(*),sum(amount) FROM ngen_ledger_v1.journal'), f'{4 * cycles}|{10 * cycles}')
    expect(db.query('SELECT generation,state FROM ngen_lifecycle_v1.ship WHERE actor=3'), f'{cycles + 1}|live')
    expect(db.query('SELECT count(*),sum(units) FROM ngen_lifecycle_v1.wreck'), f'{cycles}|0')
    expect(db.query('SELECT count(*),sum(parts) FROM ngen_industry_v1.output'), f'{cycles}|{cycles}')
    for schema, per_cycle in (('market', 10), ('lifecycle', 4), ('industry', 4)):
        expect(db.query(f'SELECT count(*) FROM ngen_{schema}_v1.history'), str(cycles * per_cycle))


def trial(args, output, workers, number):
    warmup, samples = (3000, 30000) if args.full else (20, 80)
    cycles = (warmup + samples) // 20
    name = f'workers-{workers}-run-{number}'
    trace = output / f'{name}.csv'
    with (tempfile.TemporaryDirectory(dir=output, prefix='cluster-') as root,
          tempfile.TemporaryDirectory(dir='/tmp', prefix='ngen-b6-') as sockets):
        db = Fixture(Path(root), args.probe, args.pg_bin, args.migrations / '001_ledger.sql',
                     socket=Path(sockets) / 'socket')
        db.start()
        try:
            Fleet(db, args.migrations)
            db.query('GRANT market_worker, lifecycle_worker, factory_worker TO ledger_worker')
            db.query(f'UPDATE ngen_market_v1.inventory SET station=station+{cycles * 3} WHERE actor=2')
            expect(db.query('SHOW fsync'), 'on')
            expect(db.query('SHOW synchronous_commit'), 'on')
            expect(db.query('SHOW full_page_writes'), 'on')
            settings = db.query("SELECT name, setting, unit FROM pg_settings WHERE name IN "
                                "('server_version', 'fsync', 'synchronous_commit', 'full_page_writes', "
                                "'wal_sync_method', 'wal_level', 'checkpoint_timeout', 'max_wal_size', "
                                "'shared_buffers') ORDER BY name")
            (output / f'{name}.settings').write_text(settings + '\n')
            if not args.full:
                # Force a queue behind the first measured post. An unpaced
                # loop or timing from dispatch alone must not hide this delay.
                db.query('''
                    CREATE FUNCTION pause_post() RETURNS trigger LANGUAGE plpgsql AS $$
                    BEGIN PERFORM pg_sleep(0.2); RETURN NEW; END $$;
                    CREATE CONSTRAINT TRIGGER delay AFTER INSERT ON ngen_market_v1.history
                        DEFERRABLE INITIALLY DEFERRED FOR EACH ROW WHEN (NEW.operation_id=100020)
                        EXECUTE FUNCTION pause_post();
                ''')
            with trace.open('x') as stream:
                probe = subprocess.run([args.probe, str(workers), 'full' if args.full else 'smoke'],
                                       input=db.conn + '\n', text=True, stdout=stream, stderr=subprocess.PIPE,
                                       env=ENV, timeout=400 if args.full else 15)
            if probe.returncode:
                raise AssertionError(f'{name} exited {probe.returncode}: {probe.stderr}')
            result = summarize(trace, workers, warmup, samples)
            memory = re.fullmatch(r'VmHWM:\s+([1-9]\d*) kB\nVmRSS:\s+([1-9]\d*) kB\n', probe.stderr)
            if not memory:
                raise AssertionError(f'{name}: expected probe peak and final RSS, got {probe.stderr!r}')
            result['probe_peak_rss_kib'], result['probe_rss_kib'] = map(int, memory.groups())
            verify(db, cycles)
            if not args.full and (result['p95_ns'] <= TARGET_NS or result['max_outstanding_per_worker'] < 2):
                raise AssertionError('the delayed commit was not visible in the queue and p95')
            print(name, json.dumps(result, sort_keys=True), flush=True)
            return result
        finally:
            db.stop()
            shutil.copyfile(db.log, output / f'{name}.postgres.log')


def run_all(args, output):
    probe_hash = sha256(args.probe.read_bytes()).hexdigest()
    results = {}
    for workers in (1, 2):
        results[workers] = [trial(args, output, workers, n + 1) for n in range(3 if args.full else 1)]
    expect(sha256(args.probe.read_bytes()).hexdigest(), probe_hash)
    p95 = {workers: [row['p95_ns'] for row in runs] for workers, runs in results.items()}
    passed = all(max(values) <= TARGET_NS for values in p95.values())
    report = dict(probe_sha256=probe_hash, warmup=3000 if args.full else 20,
                  rate=PER_SECOND, runs=results, threshold_ns=TARGET_NS, within_target=passed,
                  p95_spread_ns={key: max(vals) - min(vals) for key, vals in p95.items()})
    (output / 'results.json').write_text(json.dumps(report, indent=2) + '\n')
    if not args.full:
        expect(passed, False)
        print('Smoke only: detected delayed commit in both schedules. Not a reference result.')
    elif not passed:
        raise SystemExit('B6 latency target missed; retain all traces')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('probe', type=Path)
    parser.add_argument('pg_bin', type=Path)
    parser.add_argument('migrations', type=Path)
    parser.add_argument('--full', type=Path, metavar='NEW_DIRECTORY', help='retain six runs on reserved storage')
    args = parser.parse_args()
    if args.full:
        output = args.full.absolute()
        storage = run('findmnt', '-no', 'FSTYPE', '--target', output.parent)
        if storage in ('tmpfs', 'ramfs', 'devtmpfs'):
            parser.error('use disk-backed storage for the reserved-host run')
        output.mkdir(mode=0o700)
        if shutil.disk_usage(output).free < 2 * 2**30:
            parser.error('allow at least 2 GiB for the private fixture and traces')
        run_all(args, output)
    else:
        with tempfile.TemporaryDirectory(dir='/tmp', prefix='ngen-b6-smoke-') as scratch:
            run_all(args, Path(scratch))
