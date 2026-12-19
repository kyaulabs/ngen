# A distant nebula for the flight scene

[Step 56, #54](https://github.com/kyaulabs/ngen/issues/54) passed on the X1 at 1280×720. The owner accepted the look and motion after private review. The cloud gives the pilot a fixed reference when turning. It stays behind opaque ships and asteroids and shows through translucent exhaust. This is a distant backdrop, not a volume the ship can enter. It does not light the hull, affect gameplay or require a new asset.

Use `flight_demo <ship.ngas> --nebula` with a compatible flight package. Omit `--nebula` to restore the original view. [ADR 0019](../../adr/0019-distant-nebula.md) covers this choice only. The [shader](../../../shaders/pbr.slang) reconstructs rays from the centered perspective axes, ignoring translation. Four fixed noise scales shape the luminous band and dust lane. A single triangle tests for clear depth inside the HDR pass. There is no extra target, sampled history, depth write or valid sky motion. The renderer creates the pipeline on first use, not in the disabled path.

## Cost on Iris Xe

[All 18 trials](nebula-trials.csv) used a fresh process, 60 warmup frames and 600 measured frames. The table gives each condition's median trial p95 in milliseconds. Parentheses give the sample standard deviation of those three p95s. The last column instead compares each enabled trial with the disabled trial in the same round.

| Scene | Build | Host frame | GPU | Added GPU p95 by round |
|---|---|---:|---:|---|
| Local | Previous | 17.211 (0.053) | 8.941 (0.030) | — |
| Local | Off | 17.229 (0.072) | 9.017 (0.100) | — |
| Local | On | 17.207 (0.075) | 9.597 (0.089) | 0.755 / 0.509 / 0.456 |
| Crossing | Previous | 17.304 (0.119) | 9.652 (0.264) | — |
| Crossing | Off | 17.395 (0.160) | 9.193 (0.158) | — |
| Crossing | On | 17.290 (0.134) | 9.920 (0.139) | 0.217 / 0.736 / 0.727 |

For each frame, sum the shadow, PBR, post and UI timestamp intervals **before** ranking. This measures the timed GPU work, not elapsed presentation time. Use the ordinary median and nearest-rank p95/p99. The largest added GPU p95 was 0.756 ms rounded up, below 2 ms. PBR alone increased by at most 0.698 ms. Comparing off with previous in the same round, the largest p95 increases were 0.53% for host frames, 0.57% for intervals between queues, 1.65% for GPU work and 2.85% for PBR (rounded up). All stayed below 5%.

Across all trials, the worst host median/p95/p99/max were 16.926/17.450/17.809/22.740 ms. The longest of 10,782 host queue gaps was 22.729 ms. These meet [B1](../../planning/benchmarks-risks.md) but do not measure scan-out. All 10,800 GPU rows were ready. The recorded camera, physical state and control traces matched across all nine runs of each scene. Every crossing arrived at frame 8 and showed the landmark for 592 frames.

The background still shades almost the whole frame. A separate validation build bracketed **only** the sky draw with Vulkan precise occlusion and fragment invocation queries. Over 600 frames after warmup:

| Scene | Samples passing depth | Fragment shader invocations | Invocations per output pixel |
|---|---:|---:|---:|
| Local | 547,075,320 | 547,750,932 | 0.991 |
| Crossing | 545,111,016 | 545,961,344 | 0.987 |

Each denominator is 552,960,000 pixels. This measures added work, not total scene overdraw. Not every invocation produces visible light. The two query features are private instrumentation, not runtime requirements or part of the speed measurements.

The largest frame-sampled VMA allocation was 234,608,524 bytes **including** textures; reserved bytes peaked at 243,852,488. The cloud adds no textures. Local replay counted zero measured C++ allocations, crossing counted 32 with every build, and ImGui counted zero. Peak process RSS was 386,912 KiB (`wait4`). Sampling DRM `fdinfo` about every 10 ms and deduplicating device/client pairs gave 312,696,832 resident and 314,798,080 total bytes at most. These overlap on shared memory. Do not add them or treat samples as a hard bound. The present queue depth was not measured.

## Image checks

- [Scene probe](../../../apps/scene_probe/draw.cpp): at 256×128, 21,881 HDR pixels changed, all over previously black space with invalid motion. Opaque geometry, shadow and motion checks passed. The same color and motion returned after a live 256 m rebase across cells 145,000,000,000 and 145,000,000,001. Looking away matched the disabled view; turning back reproduced the original frame.
- Review found that direct mesh callers could submit masks after blends. The enabled path now refuses that order before recording. With a discarded mask and a half-alpha marker, 19 pixels transmitted half the background green within 0.0005 linear units. The comparison subtracts the marker's own lit contribution.
- Disabled and previous captures matched byte-for-byte after 245 local frames and 120 crossing frames. A separate validation replay with motion vectors and six forced blocked exits produced the same final image as the ordinary enabled crossing.
- A private readback build captured 84 paired world frames without UI, slowing each loop by 85 ms. Enabled median queue gap was 112.052 ms. Frames 0–13 remained identical during transit and the blocked exit. Arrival was at 14. From frames 16–39 the camera turned by −0.04 rad yaw and −0.01 rad pitch each frame; 40–63 reversed it. The return matched frame 15 exactly. Resizing presentation to 800×600 for frames 66–74 and restoring 1280×720 reproduced the pre-resize image. The HDR target stayed 1280×720.
- For both on and off, 19 of 24 reverse pairs matched exactly. The other five had small camera quaternion differences (up to 3.73 × 10⁻⁹ per component). At most 239 pixels changed on, 236 off. This does not establish perfect temporal stability. The owner accepted the paired motion clip, including the resize. No desktop or audio was recorded.

## Reproduction and limits

Use the private [M4 inputs](../M4/flight-acceptance.md) and the `demo-release` configuration with Lua enabled. Run each command with the previous executable, the new executable without the flag, and the new executable with it. Use a fresh output path each time.

```sh
flight_demo "$frigate" --replay --mute --frames=600 --warmup=60 --width=1280 --height=720 --report=local.csv --nebula
flight_demo "$frigate" --replay --mute --frames=600 --warmup=60 --width=1280 --height=720 --report=crossing.csv --crossing --destination="$landmark" --nebula
```

Local order was previous/off/on, off/on/previous, on/previous/off. Reverse each round's order for crossing. Run crossing first in round two. Workload: field seed `0x4e47454e`, one detailed ship and 100 instanced asteroids (249,942 triangles), one 1024² shadow map, no RT. The destination adds a triangle and the sky adds one. A preliminary parser stopped after one previous-build run because GPU nanoseconds were fractional. That trace is separate. The complete comparison retained every sample and used floating-point timestamps.

- Measured 2026-12-19 04:31:20–04:34:50 UTC on the reserved X1 Carbon Gen 9, Linux `7.3.7-hardened1-1-hardened`, isolated virtual KWin Wayland, Iris Xe TGL GT2 `8680499a-0100-0000-0002-000000000000`, Mesa 26.3.1-arch1.3, Vulkan 1.4.363. The application uses the Vulkan 1.3 path. The isolated session logged desktop portal startup errors; presentation and owned render readback did not depend on those services.
- i7-1185G7, four cores/eight threads, CPU 0–7, no quota, 16,063,756 KiB RAM. AC, powersave/balance_performance. Across 16,629 observations: CPU0 391–4,700 MHz, GT 0–1,350 MHz including idle, package 46–88°C. Swap counters rose by four pages in and 3,925 out between preflight and completion, including the preliminary run. No attribution to the demo or claim of a noise-free host.
- Clang 23.1.4, libstdc++, C++20, `-O3 -DNDEBUG`, CMake 4.4.5, Conan 2.34.0, [demo lock](../../../conan-demo.lock) SHA-256 `a1703bdfb72f8c67f2db174539573e83f11026490f3269b184b6b73b82b2ec47`. Slang 2026.21, SPIRV-Tools 1.4.357.0, SDL 3.4.16 Wayland, Jolt 5.6.0. No validation or sanitizers in timings.
- Previous `3bb29b8c80faa3786181190d9c0d8190e55e7a74`, executable SHA-256 `fe498a3bfef6b7d34c3a882e4357deb3ee4ee0d54b9fb848b31b6f331a7c213a`. Measured staged tree `36eebfc9f667e7f7c7d90bc4988deef3d422d677`, subsequently signed as `cf33f4a3ceff1d4488819913b45ab5c487535da2`. Reconfiguring at the signed revision reproduced executable SHA-256 `64155f225bae3e9f79114beb2509fb62feb54c083f5855c544200130336cf649` byte-for-byte.
- Private `build/m11-nebula/`: `measured/` CSVs, logs, memory and CPU samples (`measured.sha256` digest `6018154031f399ea46b12aab1e0b1a2f86b9f2676de4fbd668504ef87b125e2b`), `instrument/`, `overdraw-{local,crossing}.txt`, `capture.cpp`, `images/{compare.png,orbit.mp4}` and original frames. No private media, packages or machine logs ship.

Release passed 42/42 CTests. Separate Clang 23.1.5 ASan/UBSan with leak detection passed the scene and CLI tests, the Vulkan scene probe and the motion-vector blocked crossing. The renderer-disabled server CLI passed without graphics dependencies. The Windows build-script fixture ran under PowerShell on Linux, not Windows hardware. This is not acceptance for another platform, a live game integration or the rest of M11.
