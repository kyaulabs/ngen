# Fleet sweep profile

[M9-D #42](https://github.com/kyaulabs/ngen/issues/42) reduced the time to run 360 complete [seeded fleet](seeded-fleet.md) steps by a paired median **20.12% sparse and 14.93% dense** on the reserved X1. All six sparse pairs and five of six dense pairs improved. Public replay hashes matched. This is a 12-simulated-second CPU comparison, not the dedicated-host B7 soak, a network test or a frame-rate promise.

## What changed

`JPH::QuadTree::CastAABox` was the largest sampled symbol. A swept box tests four child bounds. Stock Jolt sorted four fractions even if none or only one passed the collector's cutoff. Two changes address different costs:

- `balance`: [World::step](../../../engine/physics/world.cpp) balances both broadphase layers once before the first valid update of worlds configured above 128 bodies. This avoids searching the insertion tree after bulk admission. The measured first step includes the rebuild. The ordinary 128-body default skips it.
- `both`: also [patch Jolt 5.6.0](../../../recipes/joltphysics/patches/single-sweep-child.patch) for all physics builds. Use the same strict cutoff. With no eligible children, push none; with one, push its ID and fraction together. Keep the stock sort for multiple hits and the later cutoff check when popping. Only `QuadTree.cpp.o` differed among 130 Release archive members. Recheck this stack contract on Jolt upgrades. No new dependency, CPU instruction requirement, worker or change to continuous collision detection.

A [rejected shared tree](profile/rejected-shared-runs.csv) reduced sweep attribution to 21.78% sparse and 18.17% dense but raised rebuilding to 15.53% and 12.57% from 4.32% and 3.76%. Paired wall time **increased** 0.96% and 5.51%. `after` in that earlier file means this rejected experiment only. We retained separate moving and static trees.

## Results

[Run totals and sensors](profile/runs.csv) and [all 12,960 step times](profile/steps.csv) use nanoseconds. Each row identifies one fresh process. Each cell below covers six runs of 360 steps; step percentiles use pooled nearest ranks. First step, setup, wall and process CPU are medians across runs. All times in the table are **ms**.

| Density / build | Setup | First step | Step p50 / p95 / p99 / max | Wall (range) | CPU |
|---|---:|---:|---|---|---:|
| Sparse before | 17.34 | 57.24 | 3.631 / 4.932 / 5.605 / 72.032 | 1335.31 (1297.56–1688.88) | 1326.51 |
| Sparse balance | 16.97 | 4.76 | 3.627 / 4.853 / 5.345 / 6.403 | 1284.12 (1253.83–1588.36) | 1276.41 |
| Sparse both | 17.15 | 4.23 | 2.905 / 3.857 / 4.272 / 5.752 | 1056.49 (1039.62–1317.22) | 1049.75 |
| Dense before | 16.65 | 57.95 | 3.919 / 5.400 / 6.547 / 71.008 | 1410.63 (1394.48–1771.85) | 1401.07 |
| Dense balance | 17.21 | 4.61 | 3.924 / 5.393 / 6.440 / 7.207 | 1360.87 (1351.32–1701.50) | 1351.18 |
| Dense both | 16.95 | 4.22 | 3.634 / 5.066 / 6.280 / 7.084 | 1338.75 (1190.78–1495.55) | 1329.59 |

Pair by trial and density, then take the median of `100 × (1 − both/control)`, not the ratio of column medians. Against stock, process CPU fell 20.14% sparse and 14.97% dense. Against balance alone, wall fell 17.48% and 11.52%. Trial 5 included both the largest sparse saving (38.44%) and a dense regression (6.02% slower than stock, 9.97% slower than balance). No outliers removed. Clocks varied; six pairs cannot establish a universal speedup.

[Sample counts](profile/samples.csv) came from separate runs, not the timer. `CastAABox` remained the largest symbol, but accounted for fewer samples proportionally:

| Density | Before | Balance | Both |
|---|---|---|---|
| Sparse | 6473/18861 (34.32%) | 3501/10429 (33.57%) | 5048/19307 (26.15%) |
| Dense | 4147/16044 (25.85%) | 3213/12170 (26.40%) | 1996/10472 (19.06%) |

One full warmup, then nine fresh scenarios per profile. `ITIMER_PROF` requested a sample every 1,000 µs of process CPU during steps. A lock-free signal handler recorded instruction addresses. `nm` and `dladdr` attributed them by symbol (`-` unresolved; prefixes before `(` can combine overloads). Delivery varies; totals are not elapsed milliseconds. Local raw addresses, rejected trials and check logs remain under `build/m9-profile/`.

## Work and memory

Seed 80627, one owner thread, 200 fitted AI ships, 800 active fighters, 5,000 static shapes, 10,000 damaging pulses and 32 simulated recipients. Unchanged 30 Hz region, 60 Hz physics, 5 Hz decisions, 10 Hz fire and 4 Hz views. No external work queue. Both densities completed 720 physics updates, 7,200,000 pulse advances, 120,000 resolutions, 1,536 views and 141,312 bytes, with 10,000 pulses still live. No run or activity check failed.

| Density | Hits / misses | Previous source hits | Replacements | Ship / static contact samples | Ship / static rebounds | Travel (m) |
|---|---|---:|---:|---|---|---:|
| Sparse | 81,228 / 38,772 | 30,760 | 4,316 | 0 / 0 | 0 / 0 | 32,654.225 |
| Dense | 120,000 / 0 | 67,480 | 7,040 | 71,390 / 82,392 | 4,558 / 9,844 | 20,872.545 |

Separate replays dumped scalar totals and each slot's public body state, identity, frame and activity after **every** region step. SHA-256 matched across stock, balance, both and the rejected variant. These are native Linux x86-64 field bytes, not private pulse state, packet bytes or a cross-platform determinism guarantee.

- Sparse: `c564160257eb523e32106ab9627971dcff63df79c3f13f28c20b23e6f84c2ad4`
- Dense: `0829062d52d3c5f4ad2411ac4559d1dcc5957f4cfe2d318bccadf3d055465b89`

Final resident memory (`/proc/self/statm`, KiB) went from 10,848–11,060 to 9,772–9,820 sparse and 11,092–11,208 to 10,196–10,256 dense. Maximum reported process high-water mark was 13,592 KiB for every group (`getrusage`, includes warmup and may include inherited high water). This is not a memory bound.

A separate link audit counted requests reaching the wrappers below, not live bytes, allocator internals or shared libraries. Setup through scene creation: 18,037 requests / 39,506,116 bytes in all builds. Over the steps, sparse went from 14,399 / 17,243,232 to 14,403 / 17,328,768; dense from 22,571 / 18,506,624 to 22,575 / 18,592,160. Balance added four requests totaling 85,536 bytes. The patch added none over balance.

## Reproduction

- Stock `94f44c8f480653ac94b6460f6e42f53485ed17f7`, tree `89971042af49367f85b5d21be56c6185120fe1f7`; final `a2190c706738797c5728ee4ddf6d06c9ee7c7acb`, tree `d1f1503be57a9c3369a5f57d76eab13e6c2a6e81`. [SHA-256 inventory](profile/sha256.txt) uses logical build prefixes. All builds share the same manifest, scenario sources, test and scenario object. Jolt recipe `67a3b4c0d2e06dc7514a970066ac5074` → `e95a9f145525433da999080dbb876b0b`; only Jolt changed in the consuming locks.
- X1 Carbon Gen 9, i7-1185G7 (4 cores / 8 threads), 16,063,756 KiB RAM, no cgroup CPU or memory cap. Arch Linux 7.3.7-hardened1-1-hardened. Headless; no GPU, display or graphics driver involved. Clang 23.1.4, libstdc++, C++20, native unsanitized Release, CMake 4.4.5, Ninja 1.13.2, Conan 2.34.0.
- 2026-12-17 08:12:29–08:14:09 UTC, AC, CPU 2 via `taskset`, no concurrent builds. `intel_pstate`, `powersave`, `balance_performance`, reported limits 400–2,400 MHz at start. Process boundary readings 399,415–3,000,069 kHz and 63–74 °C, not a fixed clock. Each timed process warmed a separate scene for 360 steps, destroyed it, measured setup of a fresh one separately and ran 360 unpaced steps including the first. All six build orders, alternating density order.

Build [transport-release](seeded-fleet.md#verification) at each revision. In the final checkout set `base` and `final` to the two absolute build directories and `stock` and `patched` to the corresponding `libJolt.a` paths from their Ninja link lines. Use a fresh output directory. The recorded runner checks the X1's package sensor; map the sensor paths explicitly on a different host.

```bash
set -eo pipefail
p=docs/evidence/M9/profile
out=$(mktemp -d build/profile.XXXXXX)
cp "$p/run.py" "$out/"
mkdir "$out/final"
for v in before balance both; do
  physics=$final jolt=$stock
  if [[ $v == before ]]; then physics=$base; fi
  if [[ $v == both ]]; then jolt=$patched; fi
  for tool in trace sample count; do
    flags=()
    if [[ $tool == count ]]; then
      flags=(-Wl,--wrap={malloc,realloc,posix_memalign,_Znwm,_ZnwmSt11align_val_t})
    fi
    clang++ -std=c++20 -m64 -stdlib=libstdc++ -O3 -DNDEBUG -Wall -Wextra -Wconversion -Werror \
      -Ibenchmarks -Iengine "$p/$tool.cpp" "$final/CMakeFiles/fleet_tests.dir/benchmarks/fleet/scenario.cpp.o" \
      "$physics/libngen_physics.a" "$final"/libngen_{replication,coordinates}.a "$jolt" -lpthread \
      "$final/libngen_core.a" -lm -ldl -no-pie "${flags[@]}" -o "$out/final/$tool-$v"
  done
done
python3 "$out/run.py"
for v in before balance both; do
  for d in sparse dense; do
    taskset -c 2 "$out/final/trace-$v" "$d" replay | sha256sum
    taskset -c 2 "$out/final/count-$v" "$d"
    taskset -c 2 "$out/final/sample-$v" "$d" > "$out/$v-$d.txt"
    python3 "$p/symbols.py" "$out/final/sample-$v" "$out/$v-$d.txt"
  done
done
```

[Physics characterization](../../../tests/physics.cpp) covered thin walls, moving neighbours and nearest-hit ordering before and after the corresponding changes. Final physics: 549,533 assertions / 25 cases; fleet: 141,722 / 11. Combined Release 25/25, Flight with Lua 23/23, relocated SDK 4/4. Separate Clang 23.1.5 non-PIE ASan/UBSan with leak detection 7/7, including instrumented Jolt. Format, scoped tidy, Conan CRT generator test, 39 automation tests, actionlint and ShellCheck passed. Independent tools-disabled Pi static review passed (`12033de4756b28df4be922af4e49b762664e59c6e8547e9a69c6062b9db8a1c7`); not independent execution, Windows validation or human acceptance.
