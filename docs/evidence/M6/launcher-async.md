# Flight while the launcher reply is pending

**One extra slot helped flight keep time, not confirmations.** When the launcher deliberately held replies, the asynchronous probe finished 18 steps late instead of 72. Both modes sent results late for the same 72 steps. With no injected delay, neither missed a deadline. This was a local timing experiment, not the [server-loss drill](../../planning/simulation-network-persistence.md#server-process-loss).

## Deadlines

Each row covers three runs of 3,600 measured steps. A deadline is the next absolute 60 Hz release. Count each step once per column, including start lateness for both deadline columns. The last two columns show the worst times in milliseconds from scheduled release.

| Launcher reply | Mode | Loop duration over period | Late loop finishes | Late result sends | Worst loop | Worst send |
|---|---|---:|---:|---:|---:|---:|
| Normal | Blocking | 0 | 0 | 0 | 7.080 | 7.077 |
| Normal | Async | 0 | 0 | 0 | 3.100 | 3.146 |
| Delayed | Blocking | 36 | 72 | 72 | 50.652 | 50.649 |
| Delayed | Async | 18 | 18 | 72 | 17.428 | 50.616 |

After retaining the record, the launcher delayed its reply on steps 450, 750, …, 3750, alternating 24 and 50 ms. Actual waits were 24.049–24.244 and 50.059–50.202 ms. Across the three runs per mode:

- Each of 18 shorter holds caused one late result in both modes. Only the blocking loop finished late.
- Each of 18 longer holds caused three late results. The blocking loop missed all three deadlines. The asynchronous loop finished the held step and the next on time, then paused **before** changing the encounter again. That third step waited 16.713–17.210 ms for space and finished late. Four follow-up waits of 11–33 µs cost no further deadlines.

The [trial statistics](launcher-async.csv) use nearest ranks and population standard deviations. `owner_ns` runs from actual start through input, simulation, capture, staging, any in-loop waiting, scripted actions and contact checks. It excludes servicing replies between steps. `flight_ns` ends just after the local send of both pilots' results; `all_ns` includes any later combat result for that step. `owner_elapsed` and `all_elapsed` add start delay (`lag`). `capture_ns` sums captures within the step. These are wall times, not CPU savings or client latency.

Without injection, median async-minus-blocking differences in loop duration were −0.135/−0.200/−0.217 ms at p50/p95/p99. For the last send from actual start they were +0.004/−0.010/+0.006 ms. These compare quantiles within adjacent trial pairs, not individual ticks. The [earlier screen](launcher-timing.md) included ordinary flight without retention. This comparison reran blocking retention with the same output checks as async, not that earlier baseline.

## Confirmation checks

One server thread owned both ships. It captured the same 8,604-byte record as the earlier probe, with a 56-byte key for authority, publication number, tick and digest. The launcher checked order, binding and digest on a private `SOCK_SEQPACKET` channel, retained the record and returned the key. Blocking mode waited after each capture. Async serviced replies between releases and before each change. It allowed one request on the channel and one immutable unsent record with its results. A full queue stopped the next change; no state was dropped.

Only an exact reply unlocked the corresponding output. The launcher also acted as observer: it checked each output's key, kind and server timestamp against retention and decoded both receipts and snapshots. Combat used separate markers, not client messages. In separate unpaced checks:

- Holding publication 601 filled both slots at tick 602. Holding 3899 filled them with flight and the chain shot at the same tick. The server reported a full queue each time but sent neither a confirmation nor the queued record until the matching reply arrived. After each hold, publication resumed in order.
- Returning the flight key for the later shot at tick 3899 stopped output at publication 3899, before 3900. Withholding the defense reply at tick 3900 hit the probe's two-second timeout. Output stopped at 3901, before 3902. Both children reported refusal and exited without further output.

## Reproduction

On 2026-12-27 at 21:11–21:25 UTC, each series ran fresh process pairs in blocking/async, async/blocking, blocking/async order. Each warmed for 300 steps. Both contacts held on all 43,200 measured steps in the [two-ship field](../../../tests/encounter_loopback.cpp), with X thrust 1 and 0.5 and no torque. All runs matched on encoded receipts and snapshots; snapshots also matched the earlier baseline. Each executable matched across its six runs on all 3,903 publication keys (initial, 3,900 steps and two actions) and the terminal digest. Native records bind the executable. After clean server exit, each final restore at tick 3901 had both contacts, three hulls at 80 and two crimes.

Per measured interval, the server used 0.442–0.602 CPU seconds and the launcher 0.241–0.319. Highest reported RSS was 7,568 KiB for the server and 19,100 KiB for the launcher, not a combined peak. Each server counted 10,806 ordinary C++ allocations, excluding C and aligned allocations. Unreserved i7-1185G7, four cores/eight threads, 16,063,660 KiB RAM, Linux 7.3.10-hardened1-2-hardened, AC, `powersave`, no pinning or finite immediate-cgroup CPU/memory limit. One-second samples: 45–80 °C package, one-minute load 0.55–7.99. No hardware acceptance, network delivery, database, disk sync, crash or downtime test.

Source `1f210bd3382a1d0d20d7d42488cb8ee87de1b306`, tree `8497c9ab969ce2b6277fd3c087264c3720db2ac3`. Clang 23.1.4, C++20/libstdc++, `-O3 -DNDEBUG`, existing Release libraries including Jolt 5.6.0 and OpenSSL 3.5.9. Probe SHA-256: normal `2ef068c77c6a4f41012a593d4b1357d63b6b206892f388be5a52d649e1c09345`, delayed `ef21c4c02725bf1e33448546b9051f53f7bc5802bc8a614b0b0d1db3b5792000`.

Private `build/launcher-async/evidence.tar.gz` preserves source, patch, commands, input hashes, raw traces, environment, logs and reducers. Inventory SHA-256 `272fadd0deffd7a3f3839f5866185f4cffff3a82c8f6ec110426e68fe52428e3`. In a fresh extraction, run `sha256sum -c inventory.sha256`, then `python3 -B -Werror analyze.py` in the root and `delayed/`. Run `python3 -B -Werror check.py` in the root to recheck deadlines and regenerate the combined CSV. See `commands.txt` for new runs in separate scratch space. No probe code ships with NGEN.
