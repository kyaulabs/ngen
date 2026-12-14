# B6 economy conservation and recovery

The local PostgreSQL run reconstructed **1,088,615 first commits** in read-only staging. None of the checked balances, cargo, factory outputs, grants or rewards showed an unexplained change. The total excludes refusals, exact retries, registry commands, faction setup and the fault drills. This is correctness evidence, not a service latency measurement or [M7 acceptance](../../planning/milestones.md#m7--persist-the-universe-and-economy).

## Workload

The measured tree was `db192498be4016057fe82e3fcea56bdb6dfac560` ([signed commit](https://github.com/kyaulabs/ngen/commit/f0361a98b84d370b4f5ea56104fd4cd628e167ec)). The 46 min 36.745 s run included cluster setup, workload, recovery and checks. It used Linux x86-64, an i7-1185G7, ext4, Clang 23.1.4 Release, Python 3.14.10 and private PostgreSQL 18.7 with `fsync` and synchronous commit enabled. The laptop was not reserved. The Release probe's SHA-256 was `3062ca4536a59b5591c51feb623d14c9496b657f6048b8706cef132707078788`.

`tests/economy_corpus.py --full` ran 7,000 rounds per seed: `80627`, `120035`, `711`, `91337`, `196613`, `32771`, `104729`, `524287`. Five concurrent generators shared one database. Each used `Random(seed * 8 + lane)` with lane 0–4 in the order below. Seeds fix the inputs and submission order within a pair, not the database schedule or the winning transaction.

| Generator | First commits | Checked behavior |
|---|---:|---|
| C++ transfer worker | 56,000 | Opposing payments shared both accounts with fills. |
| Station orders | 212,912 | 56,000 posts, 100,912 fills and 56,000 cancellations. Cancellation beat the extra fill 11,088 times. |
| Vessel and cargo | 539,703 | 112,000 station moves and 427,703 lifecycle changes. The second loss locked the vessel before salvage 20,297 times. |
| Manufacturing | 280,000 | Each job saw a capped gap and a backward sample. Only one of two completion commands issued a part. |
| Property, additional | 1,752 | 438 grant, title transfer, extraction and revocation cycles. The registry stayed below its 4,096-command limit. |

The four main generators submitted 1,176,000 first attempts including 168,000 two-session contests. The 87,385 expected refusals comprise the two losing races above and 56,000 late completion attempts. There were 3,500 exact retries in those lanes, plus 438 replays of extraction after revocation. A failed command outside those expected outcomes fails the run. These counts are not database lock-wait measurements.

## Reconstruction

The [physical drill](economy-pitr.md) verified a base backup before the workload. After the writers drained, the fixture tested a separate one-subunit payment, inbox delivery and outbox acknowledgment. At each boundary it killed the worker and backend during deferred commit, then killed a replacement worker after commit but before its reply. The same request recovered the committed result. Delivering the older notice after the newer one and repeating both left two inbox effects. The other 156,911 notices remained pending.

The source marked `ngen_b6`, committed payment `7000001` beyond it, archived through segment `000000010000000000000047` and stopped immediately. Staging paused at exactly `0/47D8C398`, without the later payment. For each generator the test compared counts and SHA-256 hashes of acknowledged operation IDs and results against the restored receipts in key order, reading at most 4,096 keys at a time. It used the transactional recovery cursor, **not** operation ID order, to check every payment prefix. A separate read-only query checked the paused state. The [run record](economy-corpus.txt) includes the six hashes in transfer, order, move, lifecycle, manufacturing and property order. They identify this schedule, not a universal expected digest.

- All 156,913 payments balanced, including the fault payment. Accounts 10 and 20 held 10,001,512 and 9,998,488 subunits, totaling the original 20,000,000. Both delivered notices matched their journal entries.
- Available station ore was 999,557 / 832,440 / 5. Pilot 3 held two units aboard generation 112,001. The other holds, 112,000 wrecks, all listings and factory reservations were empty. The 56,001 outputs consumed 168,003 ore, accounting for all 2,000,007 original units. The extra job supplied the outpost; replay retained one commendation.
- Station 42 had owner 2 at title version 439. Its grant was inactive at version 876. Extraction left 8,737 of 10,000 units. These resource receipts are not station inventory credits.

## Reproduction

Use the [private PostgreSQL setup](durable-transfer.md#verify-the-checkpoint). Run the full corpus on disk with at least 10 GiB free beside the probe. It checks for low space during generation. The short CI run uses 16 rounds per seed and is not a substitute for the full run.

```sh
unshare --user --map-current-user --net ctest --preset persistence-release \
  -R '^(economy_corpus_smoke|economy_faults|economy_pitr|durable_transfer)$' --no-tests=error -V
systemd-inhibit --what=sleep --mode=block --why='NGEN B6 correctness' \
  unshare --user --map-current-user --net python3 -B tests/economy_corpus.py \
  "$PWD/build/persistence-release/durable_transfer_probe" \
  "$PWD/build/m7-postgres-18.7/prefix/bin" "$PWD/server/persistence/migrations" --full
```

The [follow-up fixture](https://github.com/kyaulabs/ngen/commit/ed2ba3fb15e5c04c86cedadf61e488da46108eba) keeps Unix sockets short even for deep build paths. Separately, `tests/economy_faults.py` interrupted 25 SQL commands before and after commit, with 50 immediate cluster restarts. In the negative control, autocommit had already persisted the first listing before the stop. With an explicit open transaction, neither the listing nor the tentative receipt survived. On the second attempt an observer saw committed state while the caller left the reply unread. All 26 tables matched the expected pre- or post-commit snapshot after restart. Exact retry returned the same result without another change. This covers both books, cargo moves, vessel replacement and salvage, jobs, property, faction control and a reward. It does not simulate a network partition.

Release passed 19/19 CTests. All ten PostgreSQL fixtures passed in a build with a non-PIE Clang 23.1.5 ASan/UBSan/LSan C++ worker. The SQL-only drill does not invoke that worker. PostgreSQL, its utilities and dependency archives were not instrumented.

These were same-host tests with synthetic input. They do not establish host-loss durability, writer promotion, external delivery, [portable format](portable-market-recovery.md) expansion or game integration. A [separate worker drill](economy-worker.md) covers bounded outage handling off the simulation thread. The [independent transaction and recovery review](transaction-review.md) passed. The later [reserved-host measurement](acceptance.md#reserved-host-measurement) used the worker at 100 mixed commands/s. [ADR 0010](../../adr/0010-transactional-persistence.md) remains Proposed.
