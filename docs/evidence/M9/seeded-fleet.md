# M9-A: seeded fleet workload

Both variants kept **200 primary ships, 800 additional fighters and 10,000 damaging game pulses** active in one region. In 12 simulated seconds, each resolved 120,000 pulses and published 1,536 interest views. Dense traffic reduced aggregate travel from 32,654 m to 20,873 m without contact damage. These are activity checks for [#39](https://github.com/kyaulabs/ngen/issues/39), not a B7 performance result.

## Fixed inputs

[Signed source](https://github.com/kyaulabs/ngen/commit/f4aff293fc5c7103c9a86400328a350cf5c15dc6), tree `5d80011c9c20bcd0c0e8416fecdb756f44a8e13d`. The [manifest](../../../benchmarks/fleet/manifest.hpp) and [scenario](../../../benchmarks/fleet/scenario.cpp) define the reference workload. Seed 80627 drives one `mt19937` stream in slot order. Each group of four draws a phase modulo ten. Both sides use the same fit and phase in each group.

| Fit | Per side | Full dimensions (m) | Mass (kg) | Shield / hull |
|---|---:|---|---:|---:|
| Small | 60 | 12 × 6 × 6 | 12,000 | 6 / 24 |
| Medium | 30 | 24 × 10 × 10 | 40,000 | 8 / 36 |
| Large | 10 | 48 × 16 × 16 | 160,000 | 10 / 48 |
| Additional fighter | 400 | 4 × 2 × 2 | 1,000 | 2 / 12 |

- One 30 Hz region step runs two 60 Hz physics steps. Every slot decides at 5 Hz, alternating between goals 3 m either side of its entry, with a 4 m/s intent limit and 16 m/s² acceleration limit. The controller applies mass-scaled thrust to Jolt. Movement counts actual X displacement, not commands or replacement jumps.
- One buffered domain holds 500 friendly pairs, each with two end stops and eight side panels: 5,000 static boxes. The sparse hull gap / outer clearance is 36 / 24 m; dense uses 0.8 / 1.5 m. The 8 cm shell surrounds each moving box. These lanes exercise ship and obstacle repulsion, not an unrestricted all-to-all battle.
- Each craft has a drive, shield and pulse emitter. Ten staggered pulses per slot start in flight. Each advances every physics step, crosses the opposing lane 120 m away within its 128 m range, and resolves once against the corresponding moving X/Z rectangle. A hit spends one shield point, then hull when the shield is empty. Each slot refills at 10 Hz. These are logical projectiles with a fixed target plane, not cosmetic particles, extra rigid bodies or general 3D collision queries.
- Resolve the whole quantum before retiring losses. Each replacement gets a fresh generation at its original entry. Jolt checks the new shell against all live world bounds, including rotated neighbours. A conservative refusal ends the run rather than reducing activity. In-flight effects retain their original `BodyId`. Activity totals follow the slot across generations.
- At 4 Hz, 32 primary slots evenly sampled by index each publish a full 92-byte interest frame from a 64-slot cell. The controlled craft and opposing threat have priority over optional nearby records within 90 m. Reassignment starts a new sender. No clients, acknowledgments, transport or projectile lifecycle messages are simulated.

## Activity checks

[Tests](../../../tests/fleet.cpp) require 360 region steps, 720 physics steps and 7,200,000 pulse advances per variant. Every slot must move, decide 60 times, absorb damage and emit 130 pulses including the initial ten. That leaves 10,000 live after 120,000 resolutions. Dense lanes keep every opposing rectangle in reach: 120 hits per slot imply 4, 2, 2 and 8 losses respectively by fit. The first ten resolutions after a loss retain the previous source, truncated at the last step. That predicts 67,480 such hits.

| Observed at 12 simulated seconds | Sparse | Dense |
|---|---:|---:|
| Hits / misses | 81,228 / 38,772 | 120,000 / 0 |
| Hits from retired sources | 30,760 | 67,480 |
| Losses replaced | 4,316 | 7,040 |
| Ship contact samples / rebounds | 0 / 0 | 71,390 / 4,558 |
| End-stop contact samples / rebounds | 0 / 0 | 82,392 / 9,844 |
| Aggregate travel (m) | 32,654.225 | 20,872.545 |
| Full views / bytes | 1,536 / 141,312 | 1,536 / 141,312 |

Contact samples count touching pairs per step, not unique incidents. A rebound requires a reversal from an X speed too high for one steering command to reverse. The ship check samples the left member of each pair. No contact spends hull or shield. A separate two-second dense replay reproduced positions, generations and per-slot activity with the same seed; seed 711 changed the totals. No cross-platform bitwise guarantee.

## Verification

Follow the [Linux build guide](../../build-toolchain.md). Both physics and transport must be enabled for this benchmark. The tests below need no display, network service or private assets.

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release
cmake --build --preset transport-release --parallel 1 --target physics_tests fleet_tests
ctest --preset transport-release -R '^(physics|fleet)$' --no-tests=error -V
```

Linux 7.3.7-hardened1-1-hardened, i7-1185G7, eight logical CPUs, Clang 23.1.4, C++20/libstdc++ Release, Jolt 5.6.0, Catch2 3.16.0. Local `fleet_tests` SHA-256 `730ac36e949ca6d9733bfa450b0dc2d9442bf40f3515cd1209c63641627ad96c`.

- Combined Release 25/25, Flight with Lua 23/23, four relocated SDK tests. Five fleet cases passed 17,271 assertions. Three [physics cases](../../../tests/physics.cpp) passed 6,028 assertions, including a 6,000-body rebase, stale identity refusal and one-sided replacement. Ordinary Flight still defaults to 128 bodies.
- Clang 23.1.5 non-PIE ASan/UBSan with leak detection: 7/7 (physics, fleet, flight, travel, pilot authority, prediction and replication), same activity results. No skips or sanitizer diagnostics. Dependency archives were not instrumented. Format, scoped tidy, actionlint and 19 release policy tests passed.
- Initial failures included admission at body 129, no activity, missing replacement and zero views. Independent static Pi review found that X separation alone could miss a rotated survivor. A regression reproduced unsafe admission before the bounds check. The separate tools-disabled re-review passed (report SHA-256 `1341e235f2642b4512545a0c7c5bb7ccee89a0babfa23a204e99fd16eeece0fc`). It did not run tests or provide human sign-off.

This does not establish saturation policy, queue or memory headroom, player control, optimization, time dilation, or the 30-minute p99 target. The Jolt pair/contact limits and 128 distance-constraint slots did not increase. [M9-B](https://github.com/kyaulabs/ngen/issues/40) is next.
