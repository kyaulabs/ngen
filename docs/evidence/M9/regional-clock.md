# Regional clock

[M9-E #43](https://github.com/kyaulabs/ngen/issues/43) verified the [three clocks](../../adr/0006-commands-and-time.md#m9-e-clock-split) and [destination admission decision](../../adr/0011-regional-scaling-and-fencing.md#m9-e-regional-clock) in signed source `c8cf6a17178354a68a9f6cf1b59066e4fa45812c`, tree `90572848618f0b26aadcd5f93607c4c7e55e5d19`. The tests inject elapsed time and work durations. **They do not measure CPU savings, wall deadlines or B7 capacity.**

## Fixed simulation time

The [owner](../../../engine/simulation/region_clock.hpp) polls transport independently and calls `Clock::begin` with monotonic time since region start. A due step reserves one pair of 60 Hz flight quanta. Only `finish` after successful work advances the published flight tick by two. A failed simulation ends that domain. A second begin while pending, an out-of-order finish or a backward reading cannot publish work. The scheduler preserves fractional cadence without rounding each interval to milliseconds. If two or more intervals have accrued, it admits one step and discards excess wall credit, never simulation ticks.

The adaptive clock starts at 1×. Each window measures 30 completed region steps, one simulated second. Two consecutive windows with mean step cost **above** the current budget slow by one level. Recovery takes four consecutive windows **at or below** the headroom threshold for the faster rate. These are fixture controls, not the B7 p99 gate.

| Active speed | Region steps / wall second | Slow if mean exceeds | Recover if mean at most |
|---|---:|---:|---:|
| 1× | 30 | 25 ms | — |
| ½× | 15 | 50 ms | 20 ms |
| ¼× | 7.5 | — | 40 ms |

A change clears both streaks. The new interval starts at publication, not at the start of the old work. `Time` announces the completed tick and next scale. For one trusted subscription, `Playback` returns the confirmed frame pair and blend fraction. It starts on a confirmed frame, blends adjacent frames over the announced interval, holds at the end and snaps across gaps. It refuses stale or odd ticks, bad scales, backward local time and transitions too early even allowing for missed frames. Discard it on authority change. No clock synchronization, new network packet, installed SDK header or renderer is implied.

## Outcomes

The [closed comparison](../../../tests/region_fleet.cpp) pinned each scale, the [existing fleet](seeded-fleet.md), seed 80627, tick-driven AI and fire, reinforcement offers at flight ticks 60/600 and supplies at 120/420. Both densities ran 360 steps at each scale with 1 ms synthetic polling. At every simulated second the test required exact equality of totals, slot activity, body slots and generations, poses, velocities and destination state. Separate worlds have different world IDs. Private projectile arrays and packet bytes were not compared.

| Speed | Injected wall time | Flight ticks | Sparse hits / replacements | Dense hits / replacements |
|---|---:|---:|---|---|
| 1× | 12 s | 720 | 81,228 / 4,316 | 120,000 / 7,040 |
| ½× | 24 s | 720 | 81,228 / 4,316 | 120,000 / 7,040 |
| ¼× | 48 s | 720 | 81,228 / 4,316 | 120,000 / 7,040 |

Every run advanced 7,200,000 pulses, resolved 120,000, retained 10,000 live and published 1,536 views. [Destination](../../../benchmarks/fleet/support.hpp) is a separate bounded fixture: repair one hull point per completed simulation second, from 80 to at most 100; admit at most one ship **or** supply per such boundary, with two places each. No saved credit or queued offer. All closed runs ended at 92 hull with two of each. At four wall seconds under continuous offers, hull was 84/82/81. These are test values, not live game balance or additional bodies in the full fleet.

- **Security:** a strike and lawful tractor defense at tick 2 gave police arrival at 302 and resolution at 602 at every speed. The offender's transfer hold survived slowdown. The defending actor could not cross at 3600 but could at 3602. Tick 3600 took 60/120/240 wall seconds.
- **Control:** the [fighter fixture](../../../tests/fighter.cpp) staged thrust, polled every 20 wall ms and stopped receiving synthetic heartbeats at 40 ms. A replacement admission was busy at 80 ms. After 60 ms of silence it succeeded at 100 ms, before the first quarter-speed step. The old lease was refused and neither quantum applied its thrust. This is an injected timeout policy, not a network latency measurement.
- **Industry:** the [native worker](../../../tests/economy_worker.cpp) and [private PostgreSQL verifier](../../../tests/economy_worker.py) ran jobs 6000/6010/6020. Each reserved three ore and issued one part at 10,000 ms of durable observations despite retries. All three committed progress at 2,001 ms with no flight advance. At completion the regions had reached ticks 600/300/150. Explicit repeat offers first succeeded at 660/360/180. The test observes the real receipt outside simulation work and models destination admission separately; it does not move ledger stock into a live battle. No transfer bypass or atomic cross-region transaction is provided.

## Verification

Use the [Linux toolchain](../../build-toolchain.md) with `transport-release` and `persistence-release`. Supply the pinned PostgreSQL 18 bin directory to the latter. Run persistence as an unprivileged user. For example, after configuring:

```sh
cmake --build --preset transport-release --parallel 1 --target ngen_tests fleet_tests pilot_authority_tests
ctest --preset transport-release -R '^(ngen_tests|fleet|pilot_authority)$' --no-tests=error -V
cmake --build --preset persistence-release --parallel 1 --target economy_worker_tests
unshare --user --map-current-user --net ctest --preset persistence-release -R '^economy_worker$' --no-tests=error -V
```

Linux x86-64, i7-1185G7, Clang 23.1.4, C++20/libstdc++ Release, locked Jolt 5.6.0, Catch2 3.16.0 and PostgreSQL 18.7. Clock: 4,491 assertions / nine cases. Combined Release 25/25 including 489,100 fleet assertions / 16 cases, Flight/Lua 23/23, relocated SDK 4/4, persistence 22/22. The first full database invocation mapped the owner to namespace root; `initdb` refused. The unprivileged run passed. Clang 23.1.5 non-PIE ASan/UBSan with leak detection: five selected combined tests and the worker fixture passed, including 775 regional industry assertions. PostgreSQL itself was not instrumented. Scoped format/tidy, 39 automation tests, actionlint and ShellCheck passed.

Independent tools-disabled Pi review found early first deadlines, impossible client transitions, a malformed offer that could erase repair and missing off-step factory coverage. Recheck caught premature recovery after a known slowdown. Native regressions cover these cases, including one nanosecond before the first new deadline, and verify that a healthy lease stays busy. Final scoped static recheck passed (`6bd06d8e1ea41dddc41f21b1d3ca10eab82f035f97e439c218d56be875f8e7b3`). Logs: `build/m9-clock/`. This was not independent execution or human performance/gameplay acceptance. [M9-F](https://github.com/kyaulabs/ngen/issues/44) remains open.
