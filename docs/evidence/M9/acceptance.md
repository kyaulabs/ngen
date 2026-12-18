# M9 fleet and time dilation

The [B7](../../planning/benchmarks-risks.md) workload met the **25 ms p99 target at 30 Hz** on the owner-reserved Apollo VM. Sparse and dense each completed 54,000 region steps in 30 minutes. Slower regions used less process CPU per wall second. This is a measured point for one interacting fleet, not a maximum, a client count or a production sizing rule.

## What ran

[Signed source `5702cbf`](https://github.com/kyaulabs/ngen/commit/5702cbf9afa71b6b08fa1e8e7a727219c4dea19d), tree `a07e45b80037ac50ab943eac27d34ea8487cb574`. The [runner](../../../benchmarks/fleet/soak.cpp) paced the [seeded scenario](seeded-fleet.md) with the [regional clock](regional-clock.md). Both [manifest](../../../benchmarks/fleet/manifest.hpp) and scenario match the [profiled inputs](fleet-profile.md). Seed 80627, 120 small, 60 medium and 20 large AI ships, **800 additional active fighters**, 5,000 static shapes, 10,000 live damaging pulses. One buffered Jolt domain; two fixed 60 Hz quanta per region step. AI at 5 Hz, ten shots per simulated second per slot, 32 simulated recipient views at 4 Hz. Collision repulsion costs travel, not hull. These are fitted lane encounters with moving targets on fixed opposing planes, not unrestricted combat.

Each process warmed a separate world for 60 region steps, then built a fresh measured world. The clock reserved work using monotonic time, sleeping 1 ms between idle polls. Each timed step included reservation, any refusal pressure, both quanta, AI, physics, contacts, pulse resolution and refill, replacements, due replication, destination support, publication and playback receipt. Listener polling between attempts, CSV writing, sampling and digest generation are outside step timing but inside measured process CPU and elapsed time. Setup, warmup, final heartbeat shutdown and the final drain are separate. Fixed trials stop by exact step count; overload stops after the step reaching 1,800 wall seconds. No discarded steps or outliers.

## Results

Nearest-rank times in ms. CPU is `CLOCK_PROCESS_CPUTIME_ID` for the whole owner process in ms per wall second. The [28 trial records](soak/trials.csv) include setup, totals, durations, memory and raw trace hashes. Each long run lasted 1,800.015–1,800.060 seconds (rounded). The fixed runs reached 29.99968–29.99976, 14.99986–14.99987 and 7.49991–7.49992 Hz.

| Density / speed | Steps | p50 | p95 | p99 | Max | CPU ms/s | Work > period |
|---|---:|---:|---:|---:|---:|---:|---:|
| Sparse 1× | 54,000 | 9.086 | 13.166 | 14.756 | 25.510 | 374.74 | 0 |
| Sparse ½× | 27,000 | 10.528 | 14.042 | 15.603 | 23.259 | 277.34 | 0 |
| Sparse ¼× | 13,500 | 11.932 | 14.949 | 16.491 | 24.010 | 220.95 | 0 |
| Dense 1× | 54,000 | 9.332 | 14.326 | 16.618 | 29.203 | 390.49 | 0 |
| Dense ½× | 27,000 | 11.171 | 15.787 | 18.469 | 30.318 | 289.11 | 0 |
| Dense ¼× | 13,500 | 12.389 | 16.964 | 20.157 | 27.533 | 221.76 | 0 |
| Dense adaptive pressure | 20,027 | 9.178 | 74.020 | 91.044 | 124.411 | 644.65 | 5,040 |

One sparse and five dense full-speed steps exceeded 25 ms. No fixed step's work exceeded its interval. That is not constant completion spacing: maximum consecutive full-speed completion gaps were 49.375 and 53.681 ms. The slowest full-speed finish relative to its nominal start was 26.783 / 29.848 ms.

Quarter speed saved **41.0% sparse / 43.2% dense** versus full speed, not 75%. Individual steps cost more, and polling still costs CPU. Even over the same first 450 simulated seconds, cumulative CPU/elapsed through the completing step was 380.47 → 288.03 → 220.95 ms/s sparse and 386.37 → 285.62 → 221.76 dense. The six fixed runs have no network peer. Do not compare the separate adaptive row as a fourth fixed speed.

Three preliminary 12-second runs per fixed condition and three 50-second adaptive runs preceded the long runs. Sample standard deviations of short-run p99 in table order were 0.383, 2.089, 1.853, 1.435, 1.173, 1.882 and 1.177 ms. CPU standard deviations were 23.21, 6.71, 19.57, 30.60, 33.03, 18.47 and 1.72 ms/s. In the first short dense group, quarter speed used **240.49** versus **235.27** ms/s at half speed. That inversion did not persist in the long runs. There is one long run per condition, not three independent long-run estimates.

## Integrity and fairness

The [reduction](soak/analyze.py) compared 106,553 non-baseline step rows to the corresponding density's full-speed prefix, including all preliminary trials. Counts, distances and views matched exactly. All 3,550 shared simulated-second SHA-256 comparisons matched. The digest covers support, each body slot and generation, tick, pose, velocities, mass, frame and activity counters, not independently assigned world IDs, private projectile arrays or packet bytes. The [trace excerpts](soak/samples.csv) include the first step, first and twelfth simulated seconds, middle, end, maximum work and RSS, and first four adaptive changes. The whole traces, not these excerpts, supply quantiles.

Each full-speed fleet advanced 1.08 billion pulses, resolved 18 million, retained 10,000 live and published 230,400 views (21,196,800 bytes). Sparse recorded 11,985,960 hits, 6,014,040 misses, 701,436 replacements and 4,926,412 m travel without sampled contacts. Dense recorded 18 million hits, 1,130,740 replacements, 10,654,074 ship and 12,734,648 object contact samples and 3,125,703 m travel. Prior-generation hits numbered 5,498,864 / 11,305,840. Every timed run then stopped refilling for one simulated second and reconciled cumulative launches against hits plus misses with zero outstanding. This is accounting plus replay, not individual pulse IDs in the trace.

- [Admission](fleet-admission.md): each slot owns ten places across generations. Body, contact, queue, observer and replication limits have separate failure checks. A terminal native overload is not a partial successful step.
- [Fighter control](fighter-lease.md): handoff, recall, stale controls, loss and range fallback use the separate two-body authority. The 800 benchmark fighters are AI, not remote pilot seats.
- [Clock checks](regional-clock.md): the measured fixture offered reinforcements at flight ticks 60/600 and supplies at 120/420. It did not add Jolt bodies or move stock. Separate tests cover repair, saturated support, police, travel holds, leases and capped PostgreSQL manufacturing between steps. No database ran in the timed owner. This does not prove atomic ledger-to-fleet transfers, migration or live game integration.

## Overload

A five-second calibration at 240 refusal rounds had median step work 88.995 ms. Before the trials we fixed **176 rounds** for six simulated seconds, then one for ten, repeating with the same dense fleet. Each round submits a shot from all 1,000 current bodies and one observer request. Only `capacity` counts. This is actual bounded application work, not a delay or a measured public request rate. The clock changed 167 times. It first slowed at flight ticks 120 and 240, recovered at 600 and 840, and repeated. Of 4,980 / 7,487 / 7,560 steps at 1× / ½× / ¼×, respectively 2,520 / 2,520 / 0 exceeded the current period. Even quarter speed would not protect unbounded work.

All 1,343,027,000 excess shots and 1,343,027 additional views were refused. The 20,027 admitted region steps matched the unpressured dense prefix through flight tick 40,054. After the drain, 6,685,604 shots had resolved. No refusal displaced an accepted shot in the observed accounting.

[One authenticated GNS echo peer](../../../benchmarks/fleet/heartbeat.hpp) used loopback on the same listener owner, not 32 connected peers. At most one outstanding sequence, offered no faster than every 100 ms. Peer readmission followed listener renewal after one second and then every 180 seconds. All 15,879 echoes returned in order. Round-trip p50/p95/p99/max: 5.969/74.058/79.520/126.868 ms. Maximum poll gap 126.965 ms, largest sampled sender backlog 11 bytes, ten readmissions with maximum gap 148.029 ms. The one-second stall guard never fired. These are observations under load, not guaranteed interactive latency. The separate peer used 839.585 CPU seconds over its lifetime and reported peak RSS 6,812 KiB. Its CPU is **not** included in the owner column; it only reflected messages.

## Verification and review

The combined Linux Release suite passed 26/26, including 489,171 fleet assertions in 19 cases. Relocated SDK checks passed 4/4. Selected ASan/UBSan/leak checks passed 3/3: fleet, paced smoke and network sessions. The final smoke passed again in both configurations. Format, scoped tidy, workflow lint, ShellCheck and 39 automation tests passed. The sanitizer runs were not timed trials.

The first loopback attempt used an invalid 2,400-second certificate lifetime. The runner now uses 285 seconds with renewal and readmission. Independent static review caught a peer inheriting fleet mappings and an overload test assuming a full simulated second. A two-wall-second local stress case reached only 34 flight ticks. The peer now forks before physics initialization, and the smoke compares the available prefix. Recheck passed before measurement.

Separate tools-disabled Pi **performance and gameplay reviews passed** for this bounded M9 result. Both compared the manifest, code, counters, trial summaries and trace excerpts. Neither independently executed the suite, inspected all private rows or provided human playtest acceptance. Local reports in `build/m9-soak/`: `performance.md` SHA-256 `256e6ed671a92b6e8d44a3f9e168038c37e2e39ae5b4d9f74488d411fe850d63`, `gameplay.md` `a0e091ad80243b8a5e44c320b99728e31ec6f26778f0ddbce9b25973bb47e6d5`.

## Resources and reproduction

Owner-reserved QEMU Linux VM, 2026-12-17 22:20:43 to 2026-12-18 01:57:05 UTC. Linux `7.2.10-hardened1-3-hardened`, Xeon E3-12xx v2 guest, eight vCPUs 0–7, no CPU quota or exclusive physical pinning, 16,363,496 KiB RAM. Docker 29.9.2, cgroup v2, 6 GiB limit, no container swap, 128 PIDs, unprivileged read-only image `sha256:34b6a9b2a652f4667d985698a9f1affe7ececa0c71b3e6ae72a9f8a9bad237b0`, glibc 2.44, network disabled except loopback, ext4 trace volume. Two existing containers were nearly idle at preflight. No reported steal, swap activity or CPU throttling across 433 roughly 30-second observations. Physical clock, governor, power and thermal telemetry unavailable. No GPU, renderer or display.

Long-run sampled RSS maxima were 14,872–15,516 KiB fixed and 16,668 KiB adaptive. Within each last quarter RSS varied by at most 8 KiB. Linux `/proc/self/statm` and `getrusage` counters can disagree; both are recorded. Largest observed container peak 54,489,088 bytes includes file cache. `mallinfo2` in-use heap peaked at 6,158,087 bytes fixed and 6,535,175 adaptive; adaptive first/last samples 6,492,151/6,524,039. Mapped allocations reported 33,558,528 bytes. These are allocator samples, not counts of all requests, a leak proof or a hard memory bound. See the [separate allocation audit](fleet-profile.md).

Build with the [pinned Linux tools](../../build-toolchain.md), Clang 23.1.4, libstdc++, C++20 `-O3 -DNDEBUG`, CMake 4.4.5, Ninja 1.13.2, Conan 2.34.0. No sanitizers in measurements. [Transport lock](../../../conan-transport.lock) SHA-256 `1d3e3cdcb47b9b36bddacf1967f5c577fe30c23d410b134a94f8fb8efa524c91`, including patched Jolt 5.6.0, GNS 1.6.1 and OpenSSL 3.5.9. Runner SHA-256 `45d7ccbfb53e0c4c7c881dae1b349d9e6bb7b5f6340d39cfe95f466427b3bbd0`; scenario object `07b7d20a4155496c19a5b69edc447befe9efb66310cdbe96ba2e990dc9d46615`.

```bash
sh tools/prepare.sh transport-release
cmake --preset transport-release -DNGEN_INSTALL_SDK=ON
cmake --build --preset transport-release --parallel 1 --target fleet_tests fleet_soak
unshare --user --map-root-user --net sh -ec '
  ip link set lo up
  ctest --preset transport-release -R "^(fleet|fleet_soak_smoke)$" --no-tests=error -V'
```

For a new reserved run use fresh output files and private loopback. Capture stdout as CSV and stderr as a separate log. In each preliminary group run `fleet_soak DENSITY RATE 12` for `1`, `0.5`, `0.25`, sparse then dense per rate; finish with `fleet_soak dense overload 50 176`. Repeat three groups, then once with all durations `1800`. Record startup, exits, hardware and cgroup samples separately. The [capture-specific reducer](soak/analyze.py) expects the original labels and logs, not arbitrary runs. The [64 file hashes](soak/sha256.txt) cover private raw traces, logs and host records in `ngen-b7.iLl2fWye/results` on Apollo, mirrored under `build/m9-soak/collected` locally. Checksum inventory SHA-256 `ea9b900916ce8fe6cf6d552cde3669ada427e8b70e6baffea19aa3e9ae0e8ecb`. With those records, use `python3 -B docs/evidence/M9/soak/analyze.py INPUT EXISTING_EMPTY_OUTPUT_DIR` (Python 3.11+).
