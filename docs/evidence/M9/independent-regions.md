# Independent regions on one owner

**One full B7 region met the 25 ms combined p99 budget; two did not.** This holds in all three trials of each density on the reserved Apollo guest. Two sparse regions still finished every batch by the 30 Hz deadline. Two dense regions finished seven of 5,400 batches late. The budget measures headroom, not a hard population cap.

This is the owner's entry check before [M10-A](https://github.com/kyaulabs/ngen/issues/45), not a second 30-minute [B7 acceptance](acceptance.md). It establishes contention on **one thread**, not exhaustion of the VM. No comparison with multiple local owners, staggered regions or multiple processes was made. Do not split interacting ships or infer a need for distributed migration from this result alone.

## Measurement

[Signed source `83b0a9c`](https://github.com/kyaulabs/ngen/commit/83b0a9c4c7358df29daf234bd4ae687903c84c66), tree `9decb8541ff36b91a9e77cb0a13259b9b12f079c`. The [screen](../../../benchmarks/fleet/soak.cpp) advances one through six separate worlds serially. Each repeats the [manifest](../../../benchmarks/fleet/manifest.hpp): 200 fitted ships, 800 additional fighters, 5,000 static shapes, 10,000 live damaging pulses, 32 simulated views. Same density, seed 80627, commands and controlled support in every world. All releases, AI, contacts, losses and replication phases align. No real clients, database, intentional overload requests, worker fan-out or time dilation.

Each fresh process warms the requested number of worlds for 60 batches, then builds fresh measured worlds. The screen offers **1,800 batches in 60 seconds**. Batch `k` is eligible at `k/30` and due at `(k+1)/30` seconds from start, numbering from one. Work spans the release check, two fixed flight quanta per world including all scenario work and support, and playback receipt for each world. State checks and CSV output follow timing but count towards CPU, backlog and future deadlines. Sleep 1 ms between idle polls. A late start never moves the grid. Stop starting batches at the final deadline, finish admitted work, then drain each world outside timing. No live clock or server policy changed.

- **Late**: a completed batch finished after its original deadline. Earlier backlog can make a short batch late.
- **Unserved**: an offer never started before the cutoff. No accepted simulation step was skipped. Late and unserved are disjoint.
- **Over period**: batch work alone exceeded 33⅓ ms. This can overlap late. The screen compares each trial's nearest-rank combined work p99 with 25 ms. It does not impose 25 ms on every individual sample.

## Results

Times in ms. The three p99s are individual trials in order, with sample standard deviation. Counts sum across 5,400 offers per row. [Trial records](capacity/trials.csv) include p50/p95/p99/max, durations, process CPU, memory, accounting and trace hashes. [Selected rows](capacity/samples.csv) include first, middle-workload checkpoints, end and extremes. Counters in a per-step row describe **one** world after every world's totals match; work time is for **all** worlds.

| Density | Worlds | p99 by trial | SD | Late | Unserved | Over period |
|---|---:|---|---:|---:|---:|---:|
| Sparse | 1 | 14.775 / 14.185 / 14.710 | 0.323 | 0 | 0 | 0 |
| Sparse | 2 | 25.192 / 26.999 / 25.525 | 0.962 | 0 | 0 | 0 |
| Sparse | 3 | 28.616 / 34.672 / 30.613 | 3.086 | 78 | 0 | 53 |
| Sparse | 4 | 37.556 / 34.040 / 36.000 | 1.762 | 368 | 0 | 171 |
| Sparse | 5 | 43.112 / 47.443 / 42.047 | 2.858 | 1,092 | 0 | 325 |
| Sparse | 6 | 56.406 / 53.972 / 48.673 | 3.954 | 4,772 | 467 | 2,326 |
| Dense | 1 | 16.104 / 17.051 / 15.173 | 0.939 | 0 | 0 | 0 |
| Dense | 2 | 27.921 / 27.980 / 26.921 | 0.595 | 7 | 0 | 5 |
| Dense | 3 | 39.531 / 33.627 / 37.049 | 2.965 | 125 | 0 | 68 |
| Dense | 4 | 42.337 / 37.723 / 40.479 | 2.322 | 489 | 0 | 221 |
| Dense | 5 | 41.598 / 44.625 / 54.376 | 6.678 | 2,538 | 30 | 761 |
| Dense | 6 | 53.266 / 50.570 / 50.030 | 1.733 | 4,632 | 723 | 3,508 |

Across 64,800 offers, 63,580 batches completed, 14,101 of them late. The first unserved offers appeared at five dense worlds in trial three and six sparse worlds in all trials. Six worlds consumed median process CPU of 996.37 / 998.37 ms per wall second sparse / dense. No outliers were removed. These are synchronized 60-second observations, not confidence bounds or a sustainable launch capacity.

Every admitted prefix matched the same-density control, including the public-state hashes at completed simulated seconds. Each body's frame ID must match its world. The screen normalizes that local ID only for cross-world hashing; the original B7 format is unchanged. Both controls reproduced the first 1,800 B7 step counters and distances. Across all worlds and final drains, **74,427,424** launches reconciled with hits plus misses, zero outstanding. This is aggregate accounting, not individual shot tracing.

## Conditions and checks

New reservation, 2026-12-18 05:45:34–06:22:44 UTC. Same [B7 host, compiler, lock, recipe and image](acceptance.md#resources-and-reproduction): Linux `7.2.10-hardened1-3-hardened`, QEMU Xeon E3-12xx v2, eight guest CPUs 0–7, no CPU quota or exclusive pinning, 16,363,496 KiB RAM. Read-only, offline Docker container, 6 GiB limit and no container swap. No observed swap activity, throttling or steal in 75 samples roughly 30 seconds apart. Physical clock, power and thermal state unavailable. Two existing containers were nearly idle at preflight. Clang 23.1.4 C++20 `-O3 -DNDEBUG`, unsanitized. Executable SHA-256 `13eb71914e7efa01103eda3c28f39799b4264e837cfa78d83952f481bc45c931`.

Measured duration 60.008–60.084 s, warmup 304–2,174 ms, setup 31–189 ms. Largest sampled RSS 42,660 KiB; largest reported `ru_maxrss` 42,568 KiB. `mallinfo2` maximum in-use heap 35,298,559 bytes, mapped 201,351,168 bytes. These are separate observations, not total allocation counts or hard bounds.

The first pair exposed different world-local frame IDs. Independent review also caught the live clock's intentional pause recovery shifting a benchmark offer after a stall. The [regression](../../../tests/region_fleet.cpp) reproduced a second batch unavailable at 71 ms after polling first at 70 ms. The absolute grid fixed that without changing live recovery. Static recheck passed. Linux Release 26/26, SDK 4/4 and three selected sanitizer checks passed before the grid correction. Both affected tests passed again in Release and ASan/UBSan with leak detection after it. A separate instrumented two-second six-world check exercised both late and unserved reporting. Format and scoped tidy passed.

To reproduce, use the [B7 build](acceptance.md#resources-and-reproduction), then run `fleet_soak DENSITY regions 60 COUNT` in a fresh process per trial. In three passes, increase `COUNT` from 1 through 6. Run sparse then dense for each count, reversing density order in pass two. Capture `pass-PASS-DENSITY-COUNT.csv` on stdout and `.log` on stderr. The [reducer](capacity/reduce.py) expects the original schedule log and exit record; run `python3 -B docs/evidence/M9/capacity/reduce.py INPUT EXISTING_EMPTY_OUTPUT_DIR` with Python 3.11+. [80 file hashes](capacity/sha256.txt) identify private captures under `ngen-capacity.wjZjLNGf/results` on Apollo and `build/m9-capacity/collected` locally. Checksum inventory SHA-256 `8a6eb10ef7cc12d4494fc74c0927873c8bc2a56a8f66597bebc291a0628a0ff5`.
