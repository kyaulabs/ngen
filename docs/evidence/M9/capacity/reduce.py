"""Verify the 36 synchronized capacity captures. Inputs are the original private CSV/log pairs."""
import csv
import hashlib
import math
import re
import statistics
import sys
from pathlib import Path


def check(ok, *details):
    if not ok:
        raise ValueError(details)


def table(path, rows):
    with path.open('x', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=rows[0], lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)


def main(folder, dest):
    check((folder/'exit.txt').read_text().strip() == '0', 'incomplete suite')
    log = (folder/'run.log').read_text()
    check('All capacity trials finished' in log and log.count('Start pass-') == 36, 'schedule')
    fields = ('tick sweeps live hits misses prior losses ship object ship_rebounds object_rebounds '
              'metres views bytes decisions launches moves absorbed state').split()
    summary, examples = [], []
    for density in ('sparse', 'dense'):
        base = []
        for count in range(1, 7):
            for trial in (1, 2, 3):
                name = f'pass-{trial}-{density}-{count}'
                check(f'Start {name} {density} regions 60 {count} ' in log and f'End {name} ' in log,
                      name, 'wrong schedule')
                status = (folder / f'{name}.log').read_text()
                meta = {key: int(value) for key, value in re.findall(r'(\w+)=(\d+)', status)}
                check('Fleet soak:' not in status and meta['wall_ns'] >= 60_000_000_000 and
                      meta['outstanding'] == 0, name, 'incomplete trial')
                path = folder / f'{name}.csv'
                with path.open() as f:
                    rows = list(csv.DictReader(f))
                n = len(rows)
                check(0 < n <= 1800 and meta['ticks'] == n * 2 and n + meta['unserved'] == 1800,
                      name, 'missing releases')
                if count == trial == 1:
                    check(n == 1800, name, 'short control')
                    base = [tuple(r[k] for k in fields) for r in rows]
                costs, rss, lateness = [], [], []
                end = cpu = 0
                for i, r in enumerate(rows, 1):
                    check(None not in r and int(r['regions']) == count and int(r['tick']) == 2 * i
                          and r['divisor'] == r['next'] == '1', name, i, 'missing work')
                    check(tuple(r[k] for k in fields) == base[i - 1], name, i, 'control mismatch')
                    check(int(r['live']) == 10000 and int(r['sweeps']) == 20000 * i and
                          int(r['views']) == (2*i // 15) * 32 and int(r['bytes']) == int(r['views']) * 92,
                          name, i, 'workload')
                    if i % 30 == 0:
                        check(int(r['launches']) == 10000 * (1 + i // 30) and
                              int(r['decisions']) == 5000 * (i // 30) and
                              int(r['hits']) + int(r['misses']) == 10000 * (i // 30) and
                              re.fullmatch('[a-f0-9]{64}', r['state']), name, i, 'activity')
                    cost = int(r['work_ns'])
                    finish = int(r['end_ns'])
                    start = finish - cost
                    deadline = (i + 1) * 1_000_000_000 // 30
                    check(cost > 0 and end <= start and i * 10**9 <= start * 30 and
                          start < 60_033_333_333 and int(r['deadline_ns']) == deadline and
                          finish <= meta['wall_ns'] and cpu < int(r['cpu_ns']) <= meta['cpu_ns'],
                          name, i, 'timing')
                    end, cpu = finish, int(r['cpu_ns'])
                    costs.append(cost)
                    rss.append(int(r['rss_kib']))
                    lateness.append(max(finish - deadline, 0))
                late = sum(x > 0 for x in lateness)
                last = rows[-1]
                admitted = int(last['hits']) + int(last['misses']) + 10000
                check(late == meta['late'] and admitted == meta['resolved'] and
                      meta['total_resolved'] == count * admitted, name, 'accounting')
                ordered = sorted(costs)
                with path.open('rb') as f:
                    digest = hashlib.file_digest(f, 'sha256').hexdigest()
                summary.append(dict(run=name, batches=n, late=late, unserved=1800-n,
                                    over_period=sum(x * 30 > 10**9 for x in costs),
                                    **{f'p{q}_ms': ordered[math.ceil(q*n/100)-1]/1e6 for q in (50,95,99)},
                                    max_ms=max(costs)/1e6, worst_late_ms=max(lateness)/1e6,
                                    cpu_ms_s=round(1000*meta['cpu_ns']/meta['wall_ns'], 6),
                                    warm_ms=meta['warm_ns']/1e6, setup_ms=meta['setup_ns']/1e6,
                                    wall_s=meta['wall_ns']/1e9, cpu_s=meta['cpu_ns']/1e9,
                                    rss_first=rss[0], rss_last=rss[-1], rss_max=max(rss),
                                    peak_kib=last['peak_kib'], heap_max=max(int(r['allocated']) for r in rows),
                                    mapped_max=max(int(r['mapped']) for r in rows),
                                    total_resolved=meta['total_resolved'], trace_sha256=digest))
                for j in sorted({0, 29, 359, n-1, costs.index(max(costs)), lateness.index(max(lateness))}):
                    if j < n:
                        examples.append(dict(run=name, **rows[j]))
            group = summary[-3:]
            p99 = [item['p99_ms'] for item in group]
            print(density, count, 'p99', p99, 'sd', round(statistics.stdev(p99), 3),
                  'in budget', sum(v <= 25 for v in p99), 'late/unserved/over',
                  *[sum(item[k] for item in group) for k in ('late','unserved','over_period')],
                  'served', [item['batches'] for item in group])
    table(dest/'trials.csv', summary)
    table(dest/'samples.csv', examples)
    print('batches, seconds, resolved', sum(r['batches'] for r in summary),
          sum(r['batches']//30 for r in summary), sum(r['total_resolved'] for r in summary))


if __name__ == '__main__':
    main(Path(sys.argv[1]), Path(sys.argv[2]))
