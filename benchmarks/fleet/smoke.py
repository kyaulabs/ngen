"""Check the actual paced executable, without treating CI as reference hardware."""
import csv
import io
import re
import subprocess
import sys


def run(*args, control=None):
    result = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=30)
    sys.stderr.write(result.stderr)
    result.check_returncode()
    rows = list(csv.DictReader(io.StringIO(result.stdout)))
    if control is not None:
        expected = 2 if args[1] == 'parallel' else 1
        check(f'owners={expected}\n' in result.stderr, 'wrong number of owner threads')
        check({r['lane'] for r in rows} == {'0', '1'} and len({r['world'] for r in rows}) == 2,
              'missing independent world')
        for lane in ('0', '1'):
            samples = [r for r in rows if r['lane'] == lane]
            check(len({r['world'] for r in samples}) == 1, 'world changed owners')
            status = re.search(rf'lane={lane} late=(\d+) unserved=(\d+) resolved=(\d+)', result.stderr)
            late, unserved, resolved = map(int, status.groups())
            check(len(samples) + unserved == int(args[2]) * 30, 'lost offer')
            check(late == sum(int(r['end_ns']) > int(r['deadline_ns']) for r in samples), 'late count')
            check(resolved == 10000 + int(samples[-1]['hits']) + int(samples[-1]['misses']), 'drain')
            for i, r in enumerate(samples, 1):
                phase = int(lane) if expected == 1 else 0
                start = int(r['end_ns']) - int(r['work_ns'])
                cutoff = (int(args[2])*60 + phase + 2)*10**9 // 60
                check(start < cutoff, 'admitted past final deadline')
                check(int(r['tick']) == 2*i and start*60 >= (2*i + phase)*10**9, 'early release')
                check(int(r['deadline_ns']) == (2*i + phase + 2)*10**9 // 60, 'wrong phase')
                if i <= len(control):
                    for key in ('sweeps', 'hits', 'losses', 'views', 'state'):
                        check(r[key] == control[i - 1][key], f'local schedule changed {key}')
    if args[1] == 'regions':
        meta = {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', result.stderr)}
        check(meta['wall_ns'] >= int(args[2]) * 1_000_000_000, 'short trial')
        check(int(args[2]) * 30 == len(rows) + meta['unserved'], 'missing releases')
        late = sum(int(row['end_ns']) > int(row['deadline_ns']) for row in rows)
        check(late == meta['late'], 'missed deadlines not recorded')
        accepted = int(rows[-1]['hits']) + int(rows[-1]['misses']) + 10000
        check(int(args[3]) * accepted == meta['total_resolved'], 'incomplete final drain')
    return rows


def check(condition, message):
    if not condition:
        raise ValueError(message)


slow = run('sparse', '0.25', '2')
check([int(row['tick']) for row in slow] == list(range(2, 31, 2)), 'quarter cadence')
check(int(slow[-1]['end_ns']) >= 2_000_000_000, 'shortened wall interval')
check(all(int(row['work_ns']) > 0 and int(row['cpu_ns']) > 0 for row in slow), 'missing costs')
check(int(slow[-1]['sweeps']) == 300000 and int(slow[-1]['views']) == 64, 'lost work')

baseline = run('dense', '1', '1')
first = baseline[-1]
second = run('dense', '0.5', '2')[-1]
check(first['tick'] == second['tick'] == '60', 'unequal simulated duration')
check(len(first.get('state', '')) == 64 and first['state'] == second['state'],
      'missing or different public fleet state digest')
check(first['decisions'] == '5000' and first['launches'] == '20000', 'missing pilot activity')

pressure = run('dense', 'overload', '2', '1')
last = pressure[-1]
check(int(last['shots_refused']) == 1000 * len(pressure) and
      int(last['views_refused']) == len(pressure), 'pressure was not applied')
check(int(last.get('echoes', 0)) > 0 and int(last['max_echo_ns']) > 0,
      'no loopback response during pressure')
check(int(last.get('admissions', 0)) == 2 and int(last.get('max_poll_ns', 0)) > 0,
      'missing readmission or poll gap')
# Overload ends by wall time, not by tick count. Compare the common prefix.
for original, loaded in zip(baseline, pressure):
    for field in ('tick', 'live', 'sweeps', 'hits', 'misses', 'prior', 'losses', 'views',
                  'bytes', 'metres', 'ship', 'object', 'state'):
        check(original[field] == loaded[field], f'rejected offers changed {field}')

# A common release must service two intact, independently owned worlds.
single = run('dense', 'regions', '1', '1')
paired = run('dense', 'regions', '1', '2')
check(paired and all(row['regions'] == '2' for row in paired), 'wrong region count')
for i, row in enumerate(paired, 1):
    check(int(row['tick']) == 2 * i and int(row['sweeps']) == 20000 * i, 'missing per-world work')
    check(int(row['deadline_ns']) == (i + 1) * 1_000_000_000 // 30, 'shifted deadline')
    if i <= len(single):
        check(row['state'] == single[i - 1]['state'], 'region changed the shared prefix')
    check(row['hits'] == baseline[i - 1]['hits'], 'changed damage under contention')

# Independent owners share the release grid without transferring a live world.
run('dense', 'parallel', '1', control=single)

# Offset only the second region's wall schedule, never its simulated tick.
staggered = run('dense', 'staggered', '1', control=single)
previous = 0
for row in sorted(staggered, key=lambda r: int(r['end_ns'])):
    start = int(row['end_ns']) - int(row['work_ns'])
    check(start >= previous, 'one owner overlapped regions')
    previous = int(row['end_ns'])
