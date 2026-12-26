# Waiting for the launcher before confirming flight

**Do not put the synchronous wait on the flight thread yet.** In a local experiment, retaining a complete encounter in a second process added 0.208 ms to median server readiness, but four post-capture publication round trips took longer than the 16.667 ms flight period. The [proposed design](../../adr/0011-regional-scaling-and-fencing.md#proposed-recovery-after-server-process-loss) requires recoverable state before confirmation, not a particular scheduling strategy. The [crash recovery drill](../../planning/simulation-network-persistence.md#server-process-loss) has not run.

## Results

Readiness spans both input submissions including encoding, one shared step, optional capture and publication, receipt checks and both snapshot encodings. Only receipt values and encoded sizes were checked, so the compiler could omit receipt byte writes. Readiness excludes initial scheduling delay, network delivery and later combat at the same tick. Nearest-rank times in milliseconds, in execution order:

| Run | Mode | p50 | p95 | p99 | Maximum | Work over period | Late finishes |
|---|---|---:|---:|---:|---:|---:|---:|
| 1 | Baseline | 0.076 | 0.095 | 0.149 | 7.171 | 0 | 0 |
| 2 | Launcher | 0.305 | 2.541 | 6.509 | 24.400 | 4 | 7 |
| 3 | Launcher | 0.264 | 0.777 | 2.607 | 12.809 | 0 | 0 |
| 4 | Baseline | 0.056 | 0.081 | 0.100 | 1.132 | 0 | 3 |
| 5 | Baseline | 0.057 | 0.076 | 0.093 | 0.999 | 0 | 0 |
| 6 | Launcher | 0.223 | 0.340 | 0.702 | 2.233 | 0 | 0 |

Subtracting baseline quantiles from launcher quantiles within adjacent pairs gave median differences of **+0.208/+0.696/+2.507 ms** at p50/p95/p99. The p99 differences ranged from +0.609 to +6.360 ms. These are differences between trial quantiles, not paired samples of the same tick. [Trial statistics](launcher-timing.csv) include population standard deviations and worst steps.

Work includes the later actions and contact check. A late finish also counts the delay from scheduled release to actual start. The CSV's `ack_ns` spans packet construction, send, launcher verification, retention, reply and key comparison. `gate` adds capture time. Baseline zeros for these stages mean the work was absent. In run 2, steps 719, 733, 1929 and 1931 spent 21.197, 19.132, 17.607 and 24.157 ms respectively between capture and acknowledgement. At step 1931 capture itself took 0.123 ms. Run 4 started one step 44.109 ms late without a launcher wait. Machine load varied substantially; this is neither an isolated cost estimate nor a production timing guarantee.

## Experiment

- On 2026-12-26 22:27–22:33 UTC, six fresh process pairs ran absolute monotonic releases at 60 Hz. Each warmed for 300 steps then measured 3,600 more, with no skipped work. Both pilots pushed along X at thrust 1 and 0.5 in the [loopback field](../../../tests/encounter_loopback.cpp), without torque. Ship–ship and ship–station contact held on every measured step.
- A disposable copy factored the [terminal serializer](../../../apps/server/encounter_authority.cpp) into a shared encoder and a nonterminal owner-thread probe. The executable was identical in both modes. Baseline skipped retention. The launcher mode sent one private `SOCK_SEQPACKET` message (8,604 bytes plus 56 bytes for instance, serial, tick and SHA-256). The receiver checked the expected order, record binding and digest, retained the new state in alternating slots and returned the 56-byte key. Only one request could be outstanding.
- Each launcher trial retained 3,903 records: initial state, 3,900 steps and two additional same-tick records for a chain shot and defense at ticks 3899 and 3900. The expected collateral damage was present in the final restored state at tick 3901. All six runs matched across the complete encoded snapshot streams and terminal digests. After each clean child exit, the launcher restored its final record and checked both contacts, three hulls at 80 and two crimes. No injected crash, actual network client, database, disk sync or downtime measurement was involved.
- Server process CPU over 3,600 measured steps ranged from 0.252–0.338 seconds baseline and 0.534–0.924 seconds with retention. The active launcher used 0.231–0.316 seconds. Peak reported RSS was 8,352 KiB server and 20,212 KiB launcher, not a combined peak. Ordinary C++ `new`/`new[]` calls on the server rose from zero to 10,806 per measured run: three per capture. This excludes C and aligned allocations. No transfer or validation failed.

The unreserved local i7-1185G7 had four cores/eight threads, 16,063,684 KiB RAM, Linux 7.3.9-hardened1-2-hardened, AC power, `powersave`, no CPU pinning and no finite CPU/memory limit reported by the immediate cgroup. One-second samples recorded package temperatures 57–80 °C and one-minute load 3.59–10.84. Do not treat these as reserved X1 or Apollo measurements.

Source `3145667ec8880645e5a67fbcbd0205fd95a4184a`, tree `c9f3b8e9f181dc61901ff4aec4eb2b3dfe2b9e87`; Clang 23.1.4, C++20/libstdc++, `-O3 -DNDEBUG`, existing Release libraries including Jolt 5.6.0 and OpenSSL 3.5.9. Probe executable SHA-256 `41e5229363496646c6d20ab420c4968be9f5d2c8af25fb959824844fb239b3eb`. Private `build/launcher-screen/evidence.tar.gz` retains the disposable source and patch, input and binary hashes, build command, driver, raw CSVs including warmup, logs, environment and reducer. Inventory SHA-256 `4ac27dbe12e09f206867b3070ec3c19d40bf5fd8f1d495847f2e40e88d229ebf`. No probe code is part of the build.

For a local recheck, unpack the private archive into an empty scratch directory and run `sha256sum -c inventory.sha256` there. `python3 -B analyze.py` regenerates the trial statistics from all six raw traces. The checked-in CSV uses LF line endings. For a new measurement, use a separate scratch copy, apply `probe.patch` to copies of the two authority files there, then run `bash "$scratch/build.sh"` from the source root with the recorded library paths. Run `python3 -B "$scratch/run.py"` only in a fresh output directory without prior trial files.
