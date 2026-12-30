# One encounter moving between two simulation processes

[B8 / #49](https://github.com/kyaulabs/ngen/issues/49) completed **10,000 faulted moves and 4,000 separate cancellations** on Apollo. Every case resumed both pilots at tick 4. No tested stale write succeeded, no cargo or salvage effect was duplicated, and no case needed a manual decision. Healthy p95 authority pauses were **217.474, 216.248 and 216.321 ms** against a 500 ms aim. These results cover one trusted host, not general failover or a production client.

## What moved

Each [trial](../../../tests/region_trials.py) ran a fresh two-pilot contact and combat scene. It did **not** fly one ship through 10,000 consecutive jumps. Within each pass the same PostgreSQL cluster retained the ownership chain, snapshots, inventory, generations and receipts. The next case started from the previous committed writer at the next epoch. Each launcher used fresh simulation processes and increasing encounter instances. Region 7 had two fixed simulation logins, `north` and `south`, and a separate coordinator. The global market and industry did not migrate.

1. Before flight, pilot 3 lost a loaded ship, recovered an empty replacement and claimed the two units in the old wreck. This salvage was the tested reward, not a recurring credit grant. Pilot 1 had a one-unit deposit or withdrawal ready. Each operation kept its original business ID on retry.
2. Both clients connected directly to the authenticated source. It retained the shared flight, projectile and pending collateral, stopped at completed tick 3 and issued an 8,802-byte [native cut](region-snapshot.md). The coordinator checked the region, epoch, transfer ID, tick and SHA-256, then compared every byte from an independent read after synchronous publication. Publication sealed the old epoch. The destination loaded passively unless it was unavailable. The database and network never ran inside the flight step.
3. The [decision](region-handoff.md) committed the new epoch and the exact acknowledged snapshot together. Only the matching committed row, read separately, authorized startup. A healthy cancelled source rebuilt in the same stopped process. A killed winner was replaced from another store read, not a new decision. No timer or unread reply transferred ownership.
4. The [two pilots](region-routing.md) reauthenticated in reverse order with new leases and full views. They rejected delayed source motion, interest and receipts, then applied sequence 1 and the fresh delta. The tick-4 collateral still had cause 1. The rival and bystander each had 80 hull. [The earlier motion control](region-snapshot.md) follows contacts to tick 123; the timed trials stop at 4.
5. For both pilots, both logins tried the old epoch and the losing login tried the new one. The [fence](region-fence.md) rejected them. Only the winner could reconcile the original salvage receipt and post and retry the cargo operation. The harness checked the exact generation and stock of both live ships after every decision. At pass end it checked owner, epoch, snapshot and receipt counts, empty wrecks and no open admission.

## Recovery boundaries

Each row below represents 1,000 cases. The first ten moved the encounter. The last four returned it to the source at a fresh epoch. During uncertainty both simulations waited. A failed check or timeout failed the pass; it did not omit a sample.

| Fault | What happened before control returned |
|---|---|
| `source-after` | Kill and reap the source immediately after the move commits, before reading the grant. Release the loaded destination. |
| `destination-after` | Kill the committed destination before release. Read the stored cut again and start a replacement destination. |
| `paused` | Observe the source stopped by `SIGSTOP` across commit, continue it and refuse its original epoch. |
| `waiting` | Observe the old cargo statement blocked behind the ownership transaction. That same statement returns `stale` after commit. |
| `partition` | Drop 100% of sends and receives with GNS test settings on the winning listener for 60 ms during baseline delivery. Neither client acknowledged a view in the outage. Restore traffic and finish both exchanges. |
| `duplicate` | Repeat the decision, refuse its opposite, then redeliver the grant after both pilots applied tick 4. The timed harness expected that retry in advance. See the correction below. |
| `opposite` | Observe a competing cancellation blocked behind the move. It loses after commit. |
| `lost-publication` | Discard the publishing session's reply. Observe storage independently and retry the exact bytes. |
| `lost-decision` | Discard the decision session's reply. Observe the committed owner and retry the exact decision. |
| `held-grant` | Withhold the committed notification for 100 ms. The old command fails and no completion arrives. Release the verified grant. |
| `cut-loss` | Kill the stopped source after the launcher receives the complete cut but before publication. Store and verify it, cancel and start a replacement source. |
| `unavailable` | Lose the prepared destination before it loads the published cut. Resume the healthy source. |
| `source-before` | Kill the source during an uncommitted move. Verify the old row externally, roll back, commit cancellation and replace the source. |
| `destination-before` | Kill the loaded destination before deciding. Commit cancellation and resume the healthy source. |

The GNS outage covers the client data path. The control channel uses private local IPC; delayed grants and discarded SQL replies exercise missing information, not a cross-host database partition. PostgreSQL, the launcher and the host survive. The [separate interruption checks](region-handoff.md) include database restarts. This does not test lost unpublished bytes, independent coordinators, failover between database replicas, or rollback after new gameplay is confirmed.

## Unannounced retries

The independent distributed-systems review initially **blocked** acceptance. The timed launcher knew when a second grant was coming. Without that hint it waited for EOF before acting. Leaving the ordinary stream open reproduced `snapshot timed out`. The SQL retries were valid, but those 1,000 timed duplicate cases did not establish recovery from an unexpected replay.

[Correction `878aa87`](https://github.com/kyaulabs/ngen/commit/878aa879a5bf0832bba9d2d030a087bd67e22891) reads the first complete grant without waiting for EOF. After both pilots apply tick 4, the launcher reports completion. It checks subsequent grants against that decision and acknowledges each exact replay without starting another authority. A queued identical grant passed and a conflicting writer failed. The normal open-stream path passed 1,000 additional late retries locally, ending at `north/1001` with 4,000 lifecycle receipts, 1,001 market receipts including initial stock preparation, and zero units left in 1,000 wrecks. All 16 smoke cases passed again in Release and ASan/UBSan. Local probe SHA-256 `4f6bf50a9ebc7360887d01a778b952ef08efe984a24e8655177e7687101dd0f4`; `build/m10-b8/retry.csv` SHA-256 `a49a15f1693edcf32df8ff85488323be9ace06813994f09689aaa2834c963e63`. These checks supplement the measured source; they are not Apollo timing runs or extra entries in the 10,000 moves.

A separate tools-disabled Pi distributed-systems re-review (`openai-codex/gpt-6.2-astra`) **passed the bounded M10 milestone** after the correction. It assessed fencing, rollback boundaries, the partition, retries, pilot routing and the busy receiver from supplied sources, tables and trace excerpts. It did not rerun the benchmark or verify every raw sample. This is not human, GitHub or deployment approval. The initial and final reports in `build/m10-b8/` have SHA-256 `f0783b2a5e928d2da4b131457210550d4409c699744ebff09d4e4ea95f718ac0` and `0ab49cf1a3325e3d7fc872033dae7ea987c9a862c3e063ccf1c9be5b3da9bd0d`.

## Timing

All samples use the Linux monotonic clock. The [launcher](../../../tests/region_routing.cpp) timestamps the verified retention of ticks 3 and 4, before acknowledging either. Their difference measures the authority pause, including source delivery, quiescence, storage, routing and the first fresh commands. Delivery ends when **both** clients report applying the new state. `digest_seen_ns`, `verified_ns` and `owner_seen_ns` are observer timestamps, not the instant of quiescence or database commit. Some include killing and reaping a process. Preparation and final stock audits are outside the pause.

| Case | Samples per pass | Authority p95, ms | Worst authority / delivery, ms |
|---|---:|---|---:|
| Healthy | 100 each | 217.474 / 216.248 / 216.321 | 236.769 / 238.711 |
| Busy receiver | 10 each | 219.433 / 214.242 / 218.196 | 219.433 / 223.015 |
| Faulted moves | 3,340 / 3,330 / 3,330 | 317.189 / 318.035 / 318.995 | 355.776 / 357.556 |
| Cancellations | 1,336 / 1,332 / 1,332 | 305.194 / 304.437 / 305.997 | 321.570 / 325.183 |

[Distributions](b8/trials.csv) use nearest ranks within each pass. With ten busy samples, p95 is the maximum. Sample standard deviation of healthy p95: 0.688 ms. The longest authority pause was the packet outage at pass 2, epoch 1,561. The [slowest authority trace per case and pass](b8/slowest.csv) retains the individual timeline, including both headless clients. Each sampled an immutable retained view on a separate thread during the retention interval. The largest observed sample gap was 19.513 ms. This measures availability of a frozen view, **not** rendered frames, smooth motion or a bound on arbitrary outages.

## Busy receiver

The owner selected the [full dense B7 workload](../M9/seeded-fleet.md) on an independent owner thread **inside the destination process**. The incoming contact group stayed together in its own world. Each [window](../../../tests/region_boundary.hpp) warmed for 60 unpaced regional steps, then ran a new scene on the fixed 30 Hz grid. Transfer preparation waited for five measured steps. The 90-step window had to bracket the handoff and delivery. No deadline or timestep changed to accommodate recovery.

Each window ran 180 flight quanta, 1.8 million projectile sweeps and 384 recipient views. Every window resolved 30,000 shots during measurement and another 10,000 on drain. Across 2,700 steps there were **zero missed 33⅓ ms deadlines**. Work p99 was **15.732 / 15.922 / 16.051 ms** against 25 ms, sample standard deviation 0.160 ms; maximum 20.780 ms. [Fleet results](b8/fleet.csv) separate all steps from the 64 / 66 / 68 whose work intervals intersected the authority pauses. These short windows complement, not replace, the [30-minute B7 soak](../M9/acceptance.md).

## Reproduction and limits

[Signed source `3599456`](https://github.com/kyaulabs/ngen/commit/35994561a6ff8d105aae275339cee60bf79feb0f), tree `8c76d2134363120011d0f5705e9d924e942d9650`. Linux x86-64, [pinned tools](../../build-toolchain.md), Clang 23.1.4, C++20 libstdc++ Release `-O3 -DNDEBUG`, [transport lock](../../../conan-transport.lock) `1d3e3cdcb47b9b36bddacf1967f5c577fe30c23d410b134a94f8fb8efa524c91`. Probe SHA-256 `e6513b6bc691637f121b605d46961504dbc356231173c8dfd94e714ec104846f`. Private socket-only PostgreSQL 18.7 server `6d29ed1ac61734b2cb506d0e8957263cd1ac9ff55f503dbafdcc4d2e05d0e49d`, migrations 001–012, `READ COMMITTED`, `fsync` and `synchronous_commit` on.

Apollo QEMU guest, 2026-12-30 02:18:52–04:07:44 UTC. Linux `7.3.11-hardened1-1-hardened`, Xeon E3-12xx v2, eight guest vCPUs 0–7 without quota, 16,362,784 KiB guest RAM. Docker 29.10.2, existing unprivileged read-only image `sha256:34b6a9b2a652f4667d985698a9f1affe7ececa0c71b3e6ae72a9f8a9bad237b0`, glibc 2.44, Python 3.14.11. Private loopback, ext4 data and results, 6 GiB container limit, no container swap, 128 PIDs. One other container appeared idle at preflight. Across 218 observations about 30 seconds apart, no reported steal, swapping or throttling; sampled cgroup peak 172,965,888 bytes including cache. No physical core reservation, clock, thermal, power, per-allocation or network queue profile. No GPU. No host-loss or storage power-loss claim.

Build `region_snapshot_probe` as in the [routing check](region-routing.md#verification). Use its private-loopback isolation and non-root account. Omit `--run` and `--work` for the 16-case smoke check. For a reserved run use a new private directory on the measured filesystem for each pass:

```sh
for n in 1 2 3; do
  mkdir -m 700 "$results/$n" || exit 1
  python3 -B -W error tests/region_trials.py "$PG_BIN" server/persistence/migrations \
    build/transport-release/region_snapshot_probe --work "$results/$n" --run "$n" \
    > "$results/$n/trials.csv" || exit 1
done
```

Each pass begins with ten excluded warmups, 100 healthy moves and ten busy receivers. Each subsequent block shuffles ten moves and four cancellations with seed `80627 + pass` and one continuing generator per pass. The fleet seed stays 80627. The [six raw CSV hashes](b8/sha256.txt) identify the local copies under `build/m10-b8/collected/`. The verified archive `build/m10-b8/results.tar` has SHA-256 `d3aeb48cf66d07ef946f238cb055855cb202fcbbedf80770c1fa7214cea60a29`. The task container and temporary directory were removed from Apollo after collection.

Local Release passed 28/28 transport-build CTests, 3/3 regional PostgreSQL tests and the integrated probes. ASan/UBSan with leak detection passed 9/9 selected tests and all 16 smoke cases. Separate TSan passed fleet, motion and prediction after extending the command timeout. **Network TSan failed** in the existing [GNS lock-order warning](region-routing.md#verification) before the first transfer. No sanitizer data contributed to timing. This is a reference fixture, not an installed routing service, a Nullfield rollout or a capacity claim.
