"""Reduce the retained B7 fleet_soak captures. Python 3.11+, standard library only."""
import csv
import hashlib
import math
import re
import statistics
import sys
from pathlib import Path


def require(ok, *why):
    if not ok:
        raise ValueError(why)


def quantiles(ns):
    ordered = sorted(ns)
    return [round(ordered[math.ceil(len(ns) * p / 100) - 1] / 1e6, 6) for p in (50, 95, 99, 100)]


def table(path, rows):
    with path.open('x', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=rows[0], lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)


public = ('tick sweeps live hits misses prior losses ship object ship_rebounds object_rebounds '
          'metres views bytes decisions launches moves absorbed state').split()


def reduce_run(folder, label, density, divisor, seconds, heavy, baseline, samples):
    source = folder / (label + '.csv')
    log = (folder / (label + '.log')).read_text()
    meta = dict((k, int(v)) for k, v in re.findall(r'(\w+)=(\d+)', log))
    require('Fleet soak:' not in log and 'Session fixture child:' not in log and
            meta['outstanding'] == 0 and meta['wall_ns'] >= seconds * 10**9, label, 'end')
    with source.open() as f:
        rows = list(csv.DictReader(f))
    n = len(rows)
    require(meta['ticks'] == n * 2 and n > 0, label, 'length')
    if divisor:
        require(n * divisor == seconds * 30, label, 'paced count')
    else:
        require(int(rows[-1]['end_ns']) >= seconds * 10**9 > int(rows[-2]['end_ns']),
                label, 'wall stop')
    work, rss, heap, mapped, transitions = [], [], [], [], []
    previous_end = previous_cpu = refused = 0
    scale = divisor or 1
    ref = label == 'long-' + density + '-1'
    for i, r in enumerate(rows, 1):
        tick = 2 * i
        cost, end, cpu = (int(r[k]) for k in ('work_ns', 'end_ns', 'cpu_ns'))
        require(None not in r and int(r['tick']) == tick and 0 < cost <= end - previous_end and
                previous_cpu < cpu <= meta['cpu_ns'] and end <= meta['wall_ns'], label, i, 'time')
        previous_end, previous_cpu = end, cpu
        require(int(r['divisor']) == scale and int(r['next']) in (1, 2, 4), label, i, 'scale')
        new = int(r['next'])
        if new != scale:
            require(not divisor and tick % 60 == 0 and max(scale, new) == min(scale, new) * 2,
                    label, i, 'transition')
            transitions.append((tick, scale, new))
            scale = new
        if not divisor:
            refused += heavy if (tick - 2) // 60 % 16 < 6 else 1
        require(int(r['views_refused']) == refused and int(r['shots_refused']) == 1000 * refused,
                label, i, 'pressure')
        require(int(r['live']) == 10000 and int(r['sweeps']) == tick * 10000 and
                int(r['views']) == tick // 15 * 32 and int(r['bytes']) == tick // 15 * 32 * 92,
                label, i, 'workload')
        if tick % 60 == 0:
            require(re.fullmatch('[0-9a-f]{64}', r['state']) and
                    int(r['hits']) + int(r['misses']) == tick // 60 * 10000 and
                    int(r['decisions']) == tick // 60 * 5000 and
                    int(r['launches']) == (1 + tick // 60) * 10000, label, i, 'boundary')
        else:
            require(not r['state'], label, i, 'unexpected state')
        if tick == 720:
            expected = ((81228, 38772, 30760, 4316, 0, 0, 0, 0) if density == 'sparse' else
                        (120000, 0, 67480, 7040, 71390, 82392, 4558, 9844))
            require(tuple(int(r[k]) for k in public[3:11]) == expected, label, 'M9-A counters')
        values = tuple(r[k] for k in public)
        if ref:
            baseline.append(values)
        else:
            require(i <= len(baseline) and baseline[i - 1] == values, label, i, 'different public state')
        work.append(cost)
        rss.append(int(r['rss_kib']))
        heap.append(int(r['allocated']))
        mapped.append(int(r['mapped']))
    last = rows[-1]
    require(meta['resolved'] == int(last['hits']) + int(last['misses']) + 10000, label, 'drain')
    require(min(rss) > 0 and min(heap) > 0 and min(mapped) > 0, label, 'memory')
    with source.open('rb') as raw:
        digest = hashlib.file_digest(raw, 'sha256').hexdigest()
    result = dict(run=label, steps=n, init_ms=meta['setup_ns'] / 1e6, warm_ms=meta['warm_ns'] / 1e6,
                  wall_s=meta['wall_ns'] / 1e9, cpu_s=meta['cpu_ns'] / 1e9,
                  cpu_ms_s=round(1000 * meta['cpu_ns'] / meta['wall_ns'], 6),
                  hz=round(n * 1e9 / meta['wall_ns'], 6),
                  **dict(zip(('p50_ms', 'p95_ms', 'p99_ms', 'max_ms'), quantiles(work))),
                  above_25=sum(x > 25_000_000 for x in work),
                  above_period=sum(x * 30 > int(r['divisor']) * 10**9 for x, r in zip(work, rows)),
                  rss_first=rss[0], rss_last=rss[-1], rss_max=max(rss), peak_kib=last['peak_kib'],
                  heap_first=heap[0], heap_last=heap[-1], heap_max=max(heap), mapped_max=max(mapped),
                  **{k: last[k] for k in public[1:14] + ['shots_refused', 'views_refused']},
                  drained_total=meta['resolved'], changes=len(transitions),
                  trace_sha256=digest)
    if not divisor:
        pairs = [(int(a), int(b)) for a, b in re.findall(r'^echo=(\d+) delay_ns=(\d+)$', log, re.M)]
        gaps = [(int(a), int(b)) for a, b in re.findall(r'^admission=(\d+) gap_ns=(\d+)$', log, re.M)]
        require([a for a, _ in pairs] == list(range(1, meta['echoes'] + 1)) and
                [a for a, _ in gaps] == list(range(2, meta['admissions'] + 1)), label, 'heartbeat')
        require(0 < meta['max_poll_ns'] < 10**9 and
                max(t for _, t in pairs) == meta['max_echo_ns'] < 10**9 and
                max(t for _, t in gaps) < 10**9, label, 'stall')
        print(label, 'levels', [sum(r['divisor'] == str(s) for r in rows) for s in (1, 2, 4)],
              'first changes', transitions[:5], 'total changes', len(transitions),
              'echoes', len(pairs), quantiles([t for _, t in pairs]),
              'admissions', meta['admissions'], 'gaps', quantiles([t for _, t in gaps]),
              'poll_ns', meta['max_poll_ns'], 'peak_queue', meta['peak_queue'],
              'peer_cpu_us', meta['peer_cpu_us'], 'peer_peak_kib', meta['peer_peak_kib'])
    if label.startswith('long-'):
        for i in sorted({0, 29, 359, n // 2 - 1, n - 1, work.index(max(work)), rss.index(max(rss)),
                         *(tick // 2 - 1 for tick, _, _ in transitions[:4])}):
            samples.append({'run': label, **rows[i]})
    return result


def main(folder, out):
    require((folder / 'exit.txt').read_text().strip() == '0', 'suite did not finish')
    run = (folder / 'run.log').read_text()
    require('All B7 trials finished' in run and 'Heavy rounds 176' in run, 'wrong suite')
    records, samples = [], []
    for density in ('sparse', 'dense'):
        baseline = []
        for rate, divisor in (('1', 1), ('0.5', 2), ('0.25', 4), ('overload', 0)):
            if not divisor and density == 'sparse':
                continue
            name = f'{density}-{rate}' if divisor else rate
            for group in ('long', 'warm-1', 'warm-2', 'warm-3'):
                label = f'{group}-{name}'
                duration = 1800 if group == 'long' else 12 if divisor else 50
                require(f'End {label} ' in run, label, 'missing end')
                records.append(reduce_run(folder, label, density, divisor, duration, 176,
                                          baseline, samples))
            short = records[-3:]
            print(name, 'p99_ms and cpu_ms_s: short trials [min, max, sample standard deviation]')
            for field in ('p99_ms', 'cpu_ms_s'):
                values = [r[field] for r in short]
                print(field, min(values), max(values), round(statistics.stdev(values), 6))
    table(out / 'trials.csv', records)
    table(out / 'samples.csv', samples)
    print('matched', sum(r['steps'] for r in records) - 108000, 'steps and',
          sum(r['steps'] // 30 for r in records) - 3600, 'digests to 1x baselines')


if __name__ == '__main__':
    main(Path(sys.argv[1]), Path(sys.argv[2]))
