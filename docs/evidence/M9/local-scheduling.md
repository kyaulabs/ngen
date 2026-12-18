# Two independent regions in one process

**Both local schedules met every 30 Hz deadline.** Staggering starts on one thread did not reliably preserve the 25 ms work budget: five of six trials exceeded it. With one owner thread per region, the p99 time from the common release until **both** regions finished was 13.08–15.23 ms. This used more process CPU, not less.

The [earlier capacity screen](independent-regions.md) found contention when one thread advanced two full B7 regions together. The owner requested this comparison before [M10-A](https://github.com/kyaulabs/ngen/issues/45). The results support keeping the two intact regions in one process for this workload. They do not establish a need to migrate ownership for throughput. Maintenance and recovery are separate questions. No server scheduler, ownership store or deployment changed.

## Results

Three fresh 60-second processes per condition, nearest-rank milliseconds, trial order retained. Each trial offered 1,800 steps **per region**. All 21,600 pairs matched by ordinal, with zero unmatched, late or unserved steps. No outliers were removed.

| Density | Schedule | Sum of work p99 | Slower response p99 | Process CPU ms/s, median |
|---|---|---|---|---:|
| Sparse | Staggered | 24.572 / 25.064 / 25.253 | 13.641 / 14.056 / 14.566 | 484.41 |
| Sparse | Parallel | 23.829 / 22.999 / 23.955 | 13.495 / 13.076 / 14.094 | 636.23 |
| Dense | Staggered | 27.210 / 27.742 / 28.405 | 15.120 / 16.038 / 15.984 | 496.55 |
| Dense | Parallel | 25.091 / 27.342 / 26.040 | 13.624 / 15.230 / 14.404 | 672.68 |

- **Sum of work** adds both step durations for each ordinal *before* ranking. On one thread this measures the work competing for the 25 ms budget, without the intentional idle gap. On two threads it double-counts overlapping time. Even in parallel, the dense sums exceeded 25 ms in all trials. This sum is not CPU time.
- **Slower response** takes the larger of the two finish times relative to each region's own scheduled release. It includes waiting for the owner and wake-up delay. Only in parallel do both releases coincide. Worst individual responses were 27.160 ms staggered and 22.743 ms parallel, below 33⅓ ms. Sample standard deviations of response p99 across the three trials were 0.463, 0.512, 0.515 and 0.803 ms in table order.
- **Parallel span** measures first start to last finish. Its p99 was 13.103 / 12.602 / 13.680 ms sparse and 13.243 / 14.785 / 13.940 ms dense. All 10,800 parallel pairs had overlapping work intervals. This does not prove continuous simultaneous execution on physical cores. Each parallel owner's individual work p99 was below 14 ms. Staggered spans include the offset and are not a work budget.
- **Cost:** parallel owners used 31.3% more median process CPU per wall second sparse and 35.5% more dense than staggering. In all six same-pass comparisons, parallel owners reduced the slower response's p99 but increased its median. Do not infer a throughput multiplier from the span.

[Trial summaries](scheduling/trials.csv) include p50/p95/p99/max, process CPU, memory and trace hashes. [Per-region records](scheduling/lanes.csv) retain both work and response, all deadlines and drains. [Selected trace pairs](scheduling/samples.csv) include the first step, first complete second, last step and worst sum, span and response in each trial.

## What ran

[Signed source `95fbfc5`](https://github.com/kyaulabs/ngen/commit/95fbfc551da53c393fca3467d9a9a32154de73e7), tree `d4bb70b6bc8f082c1e89f346f5aefa2301288dde`. Each [world](../../../benchmarks/fleet/manifest.hpp) retained 200 equipped ships, 800 additional fighters, 10,000 live damaging projectiles, 5,000 static shapes and 32 simulated recipient views. Identical seed 80627, density and simulation inputs. No interacting group was split. No adaptive slowdown, live clients, database, overload peer or Nullfield integration.

The [runner](../../../benchmarks/fleet/soak.cpp) warms a separate world for 60 steps per region and constructs fresh trials on their owners. For ordinal `k` starting at 1, release at `k/30` seconds, deadline one period later. Staggered mode adds exactly 1/60 s to the second region's releases **and** deadlines. Parallel mode starts both schedules together. Threads synchronize after warmup, before timing and before drain, not between steps. Idle polls sleep 1 ms. Admit nothing at or after each lane's final cutoff, finish admitted work and drain every world on its original owner.

Each timed step includes two fixed 60 Hz flight quanta, all fleet activity, controlled support and playback receipt. Memory samples, boundary hashes and trace buffering are outside step work but inside the measured process interval. CSV formatting follows the run. The previous screen streamed output and ran in a separate reservation; it is a workload control, not a matched timing baseline.

All **43,200** steps matched the corresponding single-world control's counters and distances. All **1,440** simulated-second state hashes matched, normalizing only the validated process-local frame ID. The worlds advanced 864 million pulses, published 184,320 views and reconciled **14,640,000** admitted shots including drains, with none outstanding. This is aggregate shot accounting, not a per-shot history.

## Conditions and verification

Fresh Apollo reservation, measurements 2026-12-18 07:31:00–07:43:10 UTC. Same [B7 hardware, image, toolchain and dependency lock](acceptance.md#resources-and-reproduction): QEMU Xeon E3-12xx v2 guest, Linux `7.2.10-hardened1-3-hardened`, eight vCPUs 0–7 without quota or exclusive pinning, 16,363,496 KiB RAM. Read-only offline Docker 29.9.2, glibc 2.44, 6 GiB limit, no container swap, 128 PIDs. No reported steal, swap movement or CPU throttling across 25 samples about 30 seconds apart. No physical clock, governor, power or thermal telemetry. The container exited successfully and was removed.

Clang 23.1.4, C++20 `-O3 -DNDEBUG`, unsanitized. Runner SHA-256 `802cef23a028e9722a7471f59f9fc200e5c5ff2ab4cf6ef6d56be4fbc2ddd850`. Warmup 312–707 ms, setup 34–66 ms, measured duration 60.009–60.028 s. Maximum sampled RSS 21,084 KiB, maximum `ru_maxrss` 20,676 KiB; these Linux counters can disagree. Largest sampled `mallinfo2` heap in use 12,815,014 bytes, mapped 67,117,056 bytes. These are process samples, not allocation counts or hard bounds.

Linux Release passed 26/26, relocated SDK 4/4 and selected ASan/UBSan/leak checks 3/3. Independent static review caught the loss of a peer's results if a valid owner served no offers. A failing native regression reproduced it. [Reporting](../../../benchmarks/fleet/schedule.hpp) now distinguishes absent worlds from empty lanes. Recheck passed, as did both affected tests in Release and ASan/UBSan (fleet: 489,181 assertions in 21 cases). Separate ThreadSanitizer runs with instrumented Jolt exercised both parallel densities, including unserved work, without a reported race. These were correctness checks, not timing evidence. Format, scoped tidy and 39 automation tests passed.

A separate tools-disabled Pi review of the code, reducer, trial summaries and excerpts passed. It did not replay the private traces or provide human acceptance. Report `build/m9-scheduling/results.md`, SHA-256 `fd9e3def130f40afd32a6ba757a91037b271aeda7a4bef97d849fa3f5db328df`.

To reproduce, use the [B7 build](acceptance.md#resources-and-reproduction), then `fleet_soak DENSITY MODE 60` once per process. Passes one and three: sparse staggered, sparse parallel, dense parallel, dense staggered. Reverse that order for pass two. Capture stdout/stderr as `pass-N-DENSITY-MODE.csv` and `.log`. The [reducer](scheduling/reduce.py) requires the private suite log, exit record and two hash-pinned control CSVs from the previous screen. With Python 3.11+:

```bash
python3 -B docs/evidence/M9/scheduling/reduce.py \
  build/m9-scheduling/collected build/m9-capacity/collected EXISTING_EMPTY_OUTPUT_DIR
```

The [31 file hashes](scheduling/sha256.txt) identify private records in `ngen-scheduling.Id0gKxtj/results` on Apollo, mirrored locally under `build/m9-scheduling/collected`. Inventory SHA-256 `60cd6c8bf71e9e04fe6065e69fa029d7f6f9317c053962576f8ce081602bb0f7`. Fresh reduction reproduced all three CSVs. Altered copies with truncation, changed state, shifted deadline or misreported lateness were rejected. A synthetic empty lane preserved the peer's data and reported unavailable percentiles, not zeros.
