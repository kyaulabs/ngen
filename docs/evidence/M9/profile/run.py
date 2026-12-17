"""Alternate order to balance warmup/drift; keep every sample, including tick one."""
import csv
import datetime
import itertools
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parent / 'final'
freq = Path('/sys/devices/system/cpu/cpu2/cpufreq')
temp = Path('/sys/class/thermal/thermal_zone7')
ac = Path('/sys/class/power_supply/AC/online')
assert (temp / 'type').read_text().strip() == 'x86_pkg_temp'


def read(path):
    return path.read_text().strip()


def sensors():
    return [datetime.datetime.now(datetime.UTC).isoformat(timespec='milliseconds'),
            read(ac), read(temp / 'temp'), read(freq / 'scaling_cur_freq')]


print({key: read(freq / key) for key in ['scaling_driver', 'scaling_governor', 'scaling_min_freq',
                                         'scaling_max_freq', 'energy_performance_preference']})
with (root / 'runs.csv').open('x') as output, (root / 'steps.csv').open('x') as raw:
    runs = csv.writer(output, lineterminator='\n')
    steps = csv.writer(raw, lineterminator='\n')
    runs.writerow('trial,density,build,start,ac,mC,kHz,end,ac_end,mC_end,kHz_end,setup_ns,wall_ns,cpu_ns,initial_KiB,end_KiB,maxrss_KiB'.split(','))
    steps.writerow(['trial','density','build'] + [str(i+1) for i in range(360)])
    for trial, order in enumerate(itertools.permutations(['before','balance','both']), 1):
        for density in (['sparse','dense'] if trial % 2 else ['dense','sparse']):
            for build in order:
                key = [trial,density,build]
                start = sensors()
                result = subprocess.check_output(['taskset','-c','2',root/('trace-'+build),density,'time'], text=True)
                end = sensors()
                numbers = list(map(int,result.split(',')))
                assert len(numbers)==366 and min(numbers)>0 and sum(numbers[6:])<=numbers[1]
                runs.writerow(key + start + end + numbers[:6])
                steps.writerow(key + numbers[6:])
                output.flush()
                raw.flush()
                print(*key, *numbers[:6], flush=True)
