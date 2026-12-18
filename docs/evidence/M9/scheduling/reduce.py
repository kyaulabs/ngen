"""Verify the local scheduling captures against the signed single-world screen (Python 3.11+)."""
import csv
import hashlib
import re
import statistics
import sys
from pathlib import Path


BASE = {
    'sparse': '50f07e81e1d49586a1dceb26fa65f2346f826423f0c2fb44b7fdbb23bb5064d8',
    'dense': '3947d14a64a45f33904c8e2cfabde8bb35420d7a2877e4a5968c9086ee266729',
}
FIELDS = ('tick sweeps live hits misses prior losses ship object ship_rebounds object_rebounds '
          'metres views bytes state').split()
NS = 10**9
OFFERS = 1800


def check(ok, *details):
    if not ok:
        raise ValueError(details)


def digest(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def read(path):
    with path.open() as f:
        return list(csv.DictReader(f))


def write(path, rows):
    with path.open('x', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=rows[0], lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)


def stats(label, values):
    ordered = sorted(values)
    return {f'{label}_{key}_ms': ordered[(q*len(ordered)-1)//100]/1e6 if ordered else 'NA'
            for key, q in (('p50', 50), ('p95', 95), ('p99', 99), ('max', 100))}


def lane(name, number, phase, rows, log, control, wall):
    status = re.fullmatch(rf'lane={number} late=(\d+) unserved=(\d+) resolved=(\d+) world=(\d+)', log)
    check(status, name, 'missing lane')
    late, unserved, resolved, world = map(int, status.groups())
    cutoff = (2*OFFERS + phase + 2)*NS // 60
    check(world and len(rows) + unserved == OFFERS and (not unserved or wall >= cutoff),
          name, number, 'missing offers')
    times, delays = [], []
    previous = missed = 0
    for i, row in enumerate(rows, 1):
        check(int(row['world']) == world and all(row[k] == control[i-1][k] for k in FIELDS),
              name, number, i, 'control mismatch')
        end, work = int(row['end_ns']), int(row['work_ns'])
        start = end - work
        release = ((2*i + phase)*NS + 59) // 60
        deadline = (2*i + phase + 2)*NS // 60
        check(int(row['deadline_ns']) == deadline and max(previous, release) <= start < cutoff
              and start < end <= wall, name, number, i, 'off grid')
        times.append((start, end))
        delays.append(end - release)
        missed += end > deadline
        previous = end
    accepted = 10000 + (int(rows[-1]['hits']) + int(rows[-1]['misses']) if rows else 0)
    check(late == missed and accepted == resolved, name, number, 'accounting')
    work = [b-a for a, b in times]
    summary = dict(run=name, lane=number, world=world, completed=len(rows), late=late,
                   unserved=unserved, resolved=resolved, over_period=sum(t*30 > NS for t in work),
                   **stats('work', work), **stats('response', delays))
    return summary, times, delays


def reduce_trial(folder, name, mode, control):
    header, owners, *logs = (folder/f'{name}.log').read_text().splitlines()
    match = re.fullmatch(r'warm_ns=(\d+) setup_ns=(\d+) wall_ns=(\d+) cpu_ns=(\d+)', header)
    staggered = mode == 'staggered'
    check(match and len(logs) == 2 and owners == f'owners={1 if staggered else 2}', name, 'setup')
    warm, setup, wall, cpu = map(int, match.groups())
    check(min(warm, setup, cpu) > 0 and wall >= 60*NS, name, 'duration')
    path = folder/f'{name}.csv'
    rows = read(path)
    check(all(None not in r and r['lane'] in ('0', '1') for r in rows), name, 'invalid row')
    split = [[r for r in rows if r['lane'] == str(i)] for i in (0, 1)]
    a, b = [lane(name, i, i if staggered else 0, split[i], logs[i], control, wall) for i in (0, 1)]
    check(a[0]['world'] != b[0]['world'], name, 'shared world')
    if staggered:
        ordered = [t for _, t in sorted((2*j+i, t) for i, trace in enumerate((a, b))
                                       for j, t in enumerate(trace[1]))]
        check(all(y <= x for (_, y), (x, _) in zip(ordered, ordered[1:])), name, 'serial overlap')
    summed, spans, response = [], [], []
    overlap = 0
    for (x, y), (u, v), r, s in zip(a[1], b[1], a[2], b[2]):
        summed.append(y-x + v-u)
        spans.append(max(y, v) - min(x, u))
        response.append(max(r, s))
        overlap += max(x, u) < min(y, v)
    peak = {key: max((int(row[key]) for row in rows), default='NA')
            for key in ('rss_kib', 'peak_kib', 'allocated', 'mapped')}
    trial = dict(run=name, pairs=len(summed), unmatched=len(rows)-2*len(summed), overlap=overlap,
                 **stats('sum', summed), **stats('span', spans), **stats('response', response),
                 warm_ms=warm/1e6, setup_ms=setup/1e6, wall_s=wall/NS, cpu_s=cpu/NS,
                 cpu_ms_s=round(1000*cpu/wall, 6), **peak, trace_sha256=digest(path))
    selected = {0, 29, len(summed)-1}
    for values in (summed, spans, response):
        if values:
            selected.add(values.index(max(values)))
    examples = [dict(run=name, **part[i]) for i in sorted(selected) for part in split if 0 <= i < len(part)]
    return trial, [a[0], b[0]], examples


def main(folder, controls, dest):
    log = (folder/'run.log').read_text()
    check((folder/'exit.txt').read_text().strip() == '0' and 'All scheduling trials finished' in log
          and log.count('Start pass-') == log.count('End pass-') == 12, 'incomplete suite')
    trials, lanes, examples = [], [], []
    for density, sha in BASE.items():
        path = controls/f'pass-1-{density}-1.csv'
        check(digest(path) == sha, density, 'wrong baseline')
        control = read(path)
        for mode in ('staggered', 'parallel'):
            for i in (1, 2, 3):
                name = f'pass-{i}-{density}-{mode}'
                check(f'Start {name} {density} {mode} 60 ' in log and f'End {name} ' in log, name, 'schedule')
                trial, pair, samples = reduce_trial(folder, name, mode, control)
                trials.append(trial)
                lanes.extend(pair)
                examples.extend(samples)
            print(density, mode)
            for key in ('sum_p99_ms', 'span_p99_ms', 'response_p99_ms', 'cpu_ms_s'):
                values = [t[key] for t in trials[-3:]]
                print(key, values, 'sample sd', 'NA' if 'NA' in values else round(statistics.stdev(values), 3))
            print('late/unserved', *[sum(t[k] for t in lanes[-6:]) for k in ('late', 'unserved')])
    print('completed/late/unserved/resolved', *[sum(t[k] for t in lanes)
                                              for k in ('completed', 'late', 'unserved', 'resolved')])
    write(dest/'trials.csv', trials)
    write(dest/'lanes.csv', lanes)
    if examples:
        write(dest/'samples.csv', examples)


if __name__ == '__main__':
    main(*(Path(arg) for arg in sys.argv[1:]))
