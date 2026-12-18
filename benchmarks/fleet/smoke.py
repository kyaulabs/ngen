"""Check the actual paced executable, without treating CI as reference hardware."""
import csv
import io
import subprocess
import sys


def run(*args):
    result = subprocess.run([sys.argv[1], *args], stdout=subprocess.PIPE,
                            text=True, check=True, timeout=30)
    return list(csv.DictReader(io.StringIO(result.stdout)))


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
