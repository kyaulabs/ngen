# M8: security law and sovereignty

The protected-space victim defended lawfully and still lost the ship. Police destroyed the offender, not the defender. Lawless combat caused damage without dispatch. A sector changed hands without changing its station's title or disabling protected starter access. In a separate 32-client run, security work and police replication fit the measured 60 Hz budget for 30 minutes.

## What the fixtures establish

- [Direct aggression](encounter.md) and [enforcement](police-response.md): only the victim may defend against that aggressor in the same encounter. A nonresponding victim can flee. Each accepted aggressive act blocks its actor's inter-system travel for 3,600 simulation ticks. Logout, encounter end and changes of control do not erase a case. The first offense dispatches immediately. Police arrive after 300 ticks and resolve within 600 or on earlier loss of that ship.
- [Indirect responsibility](indirect-aggression.md): actual harm refreshes the original actor's timer. Admission-time permission is specific to the opponent. The drone's new owner does not inherit blame. Protected collateral creates its own case on harm. Buffered ship contacts can obstruct navigation without contact damage. These are bounded box fixtures, not guarantees for arbitrary hulls or fleets.
- [Sector contests](sector-contests.md): a trusted arbiter binds the verified result to one lawless sector, title version and active contest. The owner may surrender to that challenger. Child titles stay independent. Grants survive until revoked. The 4,096-event registry has no reserved outcome slots; exhaustion can strand a pending contest.
- [Combined replay](security-replay.md) at `dcfec28` ([#276](https://github.com/kyaulabs/ngen/pull/276)): three forced owner and database restarts retained five ordered crimes, two wrecks, one capture, five extracted units and one unrelated patrol commendation. No tested unauthorized action changed gameplay or durable outcomes. A missing final crime failed the new recovery check. The surviving driver knows the acknowledged prefix; outcomes are not one atomic transaction across systems.

## Measured workload

[Signed source](https://github.com/kyaulabs/ngen/commit/afbc837afcdc3785c7084ead6a2b631ed52af48d), tree `3a470176e3bdcc85cb8f9e847b5ad6fc9ad56c1c`. Linux 7.3.7-hardened1-1-hardened, i7-1185G7, eight logical CPUs, iproute2 7.3.0, Clang 23.1.4, C++20/libstdc++ Release, CMake 4.4.5, Ninja 1.13.2, GNS 1.6.1 and Jolt 5.6.0. Test binary SHA-256 `22630a540ba76c8b4b11d7cfdf27f076f51049bf3dd9ff6816aacadce2acae39`. [Per-peer results](security-peers.csv) record only synthetic slot indices. Raw local log SHA-256 `f5e79dc2915df83c164b186161f0d209d9a8733bc15e708e635ab5c050c97244`.

The [opt-in fixture](../../../tests/net_sessions.cpp) adds one independent three-seat encounter per M6 flight domain on the same owner thread. Each jurisdiction has 14 free-flight and two wall-contact domains. The 32 authenticated loopback clients send flight intent. The host scripts the encounters, which continue during reconnect. Encounter casualties do not destroy the flight benchmark's pilot bodies. Real police state drives the extra replicated threat; no new wire format, player-submitted crime command, durable write or database wait runs in the tick.

Every 720 steps the host starts fresh encounters. The host admits a drone chain on local tick 2. It hits the primary on 3 and the bystander on 4. Hostile tractor orders fill protected history to eight cases and seven traces, or lawless history to eight traces and zero cases. The once-per-second rule attempts another action after each 60 completed steps. Across 150 cycles per domain, 52,800 attempts failed at capacity and 4,800 because the ship was already lost. All 2,400 protected responses dispatched at 2, arrived at 302 and resolved at 602. Both other hulls ended at 80. No lawless ship drew a response. Each `Encounter` occupied 1,416 bytes inline, excluding the arena allocation, process and network memory.

The workload retained the [M6 adverse network](../M6/adverse-network.md): 60 Hz flight, 10 Hz controlled snapshots, 4 Hz interest, 16-tick admission window and eight-tick lead. The 92-byte interest budget admits three records. On arrival the police threat displaces an optional nearby marker if necessary. Clients checked its presence, absence and priority at every applied view's authoritative tick. There were **48,000 protected police views and zero lawless police views**. The ordinary `--adverse` mode remains separate.

## Results

2026-12-16 09:51:26–10:21:31 UTC including setup and teardown. The measured loop ran 1,800.251482 seconds including 16 terminal flight steps. The following nearest-rank figures exclude those terminal steps. Units are microseconds per owner step across all 32 domains, not per client. Flight/network includes polling inside the step, renewal, flight, snapshot and interest work. Between-step polling and waiting are excluded. Timing includes fixture assertions and clock overhead.

| Work | Samples | p50 | p95 | p99 | Maximum |
|---|---:|---:|---:|---:|---:|
| Flight and network | 108,000 | 309.017 | 901.981 | 1,266.425 | 4,973.886 |
| Encounter advance, admission and enforcement | 108,000 | 4.295 | 7.460 | 13.000 | 323.338 |
| Periodic rules only | 1,800 | 4.092 | 6.772 | 9.530 | 19.950 |
| Entire step when rules ran | 1,800 | 732.724 | 1,311.079 | 1,552.942 | 2,264.513 |

**Zero of 108,000** steps exceeded 16,666,666 ns of work or finished later than scheduled start plus that interval. Including the terminal drain, owner p99 was 1.272 ms, maximum 4.979 ms and maximum start lateness 4.408 ms. These are local execution and scheduling measurements, not delivery deadlines.

- All 32 clients converged exactly at the terminal tick. Seven rotations produced 224 rejected old leases. Longest observed reconnect: 1,707 ms. Of 3,445,527 issued controls, 2,757,801 applied (79.8% of 3,456,000 scheduled slots). There were 684,929 rejections including stale probes. Counts need not balance across disconnect and drain. About one in five slots had no applied input.
- Of 229,710 applied interest views, 114,854 were protected and 114,856 lawless. No baseline refresh was requested. Server application RX/TX: 236,907,872 / 79,849,100 bytes. Peak sampled pending/unacknowledged bytes: server 609/706, client 1,133/2,069. Maximum pending prediction: 64 ticks.
- The private queue dropped 97,268 of 4,860,498 handled packets (2.001%) and reordered 23,910. Per-peer estimated RTT p50/p95/p99: 132/143/147–148 ms. Configured nominal RTT was 150 ms with 30 ms jitter, not the same measurement.
- 573,842 same-tick samples after warmup. Each free-flight p95 was about 0.155 m (target below 0.5 m), p99 about 0.165 m, worst 0.545 m. Wall-contact p95 ranged from 0.000000011 to 0.00000560 m, worst 0.215 m. The p95 target is not a maximum-error guarantee.

The current [response probe](../../../tests/police_probe.cpp) also measured three independent runs of 10,000 calls each after 1,000 warmups per run. First-strike dispatch p95 was 94/93/126 ns; full-log refusal 28/28/45 ns; advancing two pending responses 42/42/43 ns. Worst observed call: 11,924 ns. These are separate local microtimings, not the earlier M8-B figures or the full tick. Binary SHA-256 `99f73c8e7f02c2c05ab17df5bd8aa400288dd2449af7105f8fff379e8dea7047`.

## Reproduce

Follow the [Linux build guide](../../build-toolchain.md). The network setup below affects only the disposable namespace. Keep the host awake and avoid competing builds. Use the [replay instructions](security-replay.md) separately for PostgreSQL and the [response commands](police-response.md#checks) for microtiming.

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release
cmake --build --preset transport-release --target net_sessions_tests
systemd-inhibit --what=sleep:idle --who=NGEN --why='M8 loopback timing' --mode=block \
  unshare --user --map-root-user --net sh -eu -c '
    ip link set lo up
    tc qdisc add dev lo root netem delay 75ms 15ms loss random 2% reorder 0.5% 0% seed 80627
    tc -s qdisc show dev lo
    rc=0; "$1" --security 1800 32 240 || rc=$?
    tc -s qdisc show dev lo
    exit "$rc"
  ' sh "$PWD/build/transport-release/net_sessions_tests"
```

The new smoke first failed because no protected police view arrived. With replication but without saturated histories it accepted excess work. The completed fixture passed all 24 transport Release CTests, one transport-only session test without physics, and three non-PIE ASan/UBSan/LSan session tests with Clang 23.1.5. None were skipped. Scoped tidy initially flagged unchecked optional access; explicit guards fixed it. Formatting, tidy and actionlint passed. CI's four-client 12-second smoke has no packet impairment and cannot establish the measured budget.

A separate tools-disabled Pi security/game-rule review passed the bounded M8 gate on 2026-12-16. It compared source, criteria, the replay, per-peer data and timing output, including pursuit, escape, attribution and sovereignty. It did not rerun the tests or supply human sign-off. Report SHA-256 `2ff49dcc6a9177225950d0b7271be091b5a5fb170fedbb1ef480cf8a2ec99fe4`. The p99 check permits some overruns; zero is the observation from this run.

This is a headless reference workload, not live Nullfield integration, a shared fleet region, general fraud prevention, independent hardware certification or a production durability guarantee. ADRs 0004, 0006, 0009 and 0010 remain Proposed.
