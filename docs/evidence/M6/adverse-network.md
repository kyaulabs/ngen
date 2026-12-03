# M6-F: 32-client adverse-network fixture

One Linux host ran 32 authenticated GNS client processes and a headless owner process for 1,800.254 seconds with an isolated loopback `netem` qdisc. The run used the signed source `19c850232ddf0cd224737a5930b12f2b1c4f11c9` and `net_sessions_tests` SHA-256 `6e9a3841999b383111ae453dbb5af31fd75ada01153350b2788f43f5ec3d6e84`. Host: Intel Core i7-1185G7, eight logical CPUs, Linux 7.3.6-hardened1, iproute2 7.3.0, Clang 23.1.5, pinned GNS 1.6.1 and Jolt 5.6.0. [Per-peer results](adverse-network-peers.csv) contain test indices, not identities or credentials.

## Reproduce

Use the pinned Linux build tools, `iproute2`, and permission to create a **private** user and network namespace. No existing interface, qdisc, firewall, public address or system sleep setting is changed. `systemd-inhibit` holds a scoped sleep/idle inhibitor for this command; on a host without logind, use an awake dedicated test runner. Build first so compilation does not compete with the run.

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release
cmake --build --preset transport-release --target net_sessions_tests
systemd-inhibit --what=sleep:idle --who=NGEN --why='M6-F loopback test' --mode=block \
  unshare --user --map-root-user --net sh -eu -c '
    ip link set lo up
    tc qdisc add dev lo root netem delay 75ms 15ms loss random 2% reorder 0.5% 0% seed 80627
    tc -s qdisc show dev lo
    ip -s link show dev lo
    rc=0; "$1" --adverse 1800 32 || rc=$?
    tc -s qdisc show dev lo
    ip -s link show dev lo
    exit "$rc"
  ' sh "$PWD/build/transport-release/net_sessions_tests"
```

The qdisc adds nominal 150 ms round-trip delay with ±30 ms round-trip jitter before effects of reordering and GNS RTT estimation. It is applied at both legs of the loopback exchange. Drop accounting was 97,256 of 4,859,995 handled packets (2.001%); `netem` reported 23,907 reordered packets. The separate GNS estimated RTT percentiles below are lower than the configured nominal RTT; they are not direct measurements of every packet. The seed repeats the configured random stream, not process scheduling or packet order.

The server drives 32 separate native flight domains (28 free-flight, four with static wall contact) at 60 Hz with 10 Hz controlled snapshots and 4 Hz interest views. It accepts queued intent for at most 16 ticks ahead only in this fixture; the published next-tick default and wire encoding are unchanged. On this single host, clients use a shared monotonic start and aim eight ticks ahead; this is not clock synchronization across hosts. Bulk assets and durable actions are absent. Seven times, at four-minute intervals, the listener renews under the original root and identity and rotates admissions one client per 100 ms. Each reconnect sends one old-lease command as a negative control. The final drain compares every client to its authoritative final state at the same tick.

## Results

| Measure | Result |
|---|---|
| Client convergence | Exact final pose, velocities, lease and tick for 32/32; no crash or duplicate applied sequence within a lease |
| Flight | 3,445,433 inputs sent; 2,755,123 applied (78.7–80.4% of scheduled ticks per client); 687,466 rejected including 224 rejected stale-lease probes |
| Reconnect | 224 reconnects; eight admissions per client; longest observed recovery 3,084 ms from client detecting closure to the next authenticated snapshot |
| Replication | 229,700 delivered views; zero refresh requests in this run (explicit missing-baseline cases are covered by the [M6-E fixture](interest-replication.md)) |
| GNS estimated RTT | Per-client p50 132–133 ms; p95 143 ms; p99 147–148 ms |
| Queues | Sampled max pending: 636 bytes server, 1,050 bytes client; sent-but-unacknowledged: 818 and 1,846 bytes; at most 64 pending prediction ticks |
| Bytes | 236,897,260 server RX / 79,914,508 server TX application payload bytes; qdisc counted 722,216,051 sent bytes including packet overhead and retransmission |
| Owner tick | p99 measured work 3.726 ms; max work 28.513 ms; max start lateness 16.964 ms. These are single-host fixture timings, not a shared-region or 30 Hz scheduling evaluation. |

There were 573,825 same-tick correction samples after warmup, split by fixture. Ranges are across client percentiles, not pooled percentiles.

| Fixture | Per-client p95 range | Per-client p99 range | Worst sample |
|---|---:|---:|---:|
| Free flight | 0.1550 m | 0.1650 m | 0.4850 m |
| Wall contact | 0.0000000062–0.000004325 m | 0.0000000078–0.000006721 m | 0.02051 m |

The first long run was invalid: the host suspended for 18 min 41 s and the leaf expired while it slept. The listener refused expired renewal rather than bypassing the lifetime. The identical signed binary passed with the run-scoped inhibitor. Before that run, a 32-client 20-second rehearsal under the same qdisc exercised two staggered renewals. The native CI smoke is four clients for seven seconds with one renewal and no `netem`. All 20 local transport Release CTests and six targeted non-PIE ASan/UBSan/LSan CTests passed; locked third-party archives were Release. The three targeted loopback and authority tests passed from fresh source using pinned Clang 23.1.4, CMake 4.4.5, Ninja 1.13.2 and Conan 2.34.0. The [signed integration's CPU matrix](https://github.com/kyaulabs/ngen/actions/runs/47008461364) passed 4/4. See [input and renewal boundary tests](input-lookahead.md) for the Red/Green authority and session checks.

This meets the declared M6-F fixture run, not integrated multiplayer acceptance or downstream adoption. It does not measure large shared contact domains, production accounts, a separate bulk link, cross-machine clock sync, or attack resilience beyond the exercised boundaries. The roughly 20% missing control ticks and occasional 3 s reconnect are real limitations of the reliable fixture. Security/replication specialist review and the integrated cadence decision remain separate gates. ADRs 0006 and 0009 stay Proposed.
