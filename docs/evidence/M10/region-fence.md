# One writer for an encounter's ships and cargo

[M10-A #45](https://github.com/kyaulabs/ngen/issues/45) covers the first two-pilot region's durable commands. Both ships belong to one region. A ship generation identifies the vessel, not the simulation process allowed to change it. An ownership change leaves the generation intact but makes the earlier region epoch stale.

## Contract

Apply [migration 010](../../../server/persistence/migrations/010_region.sql) after 001–009 in the optional PostgreSQL store. Provision the fixed roster offline with no old transactions running. The trusted coordinator owns the tables, assigns each enrolled lifecycle actor to exactly one region and reserves a distinct, stable database login per simulation process. Grant those logins only schema usage and execution of `ngen_region_v1.apply`, not direct writes, legacy worker roles or ownership changes. Do not share a login between processes or rely on `SET ROLE` to change `session_user`.

The trusted simulation owner attaches `RegionFence{region, epoch}` to each [worker command](../../../server/persistence/economy_worker.hpp) when issued. The bounded queue copies the fence. Never refresh the epoch on delayed work. The [worker](../M7/economy-worker.md) keeps SQL off flight ticks. It dispatches vessel lock, destruction, recovery and salvage, plus generation-bound ship deposits and withdrawals. Station listings, fills, accounts and industry remain global. The host still checks identity, docking and gameplay permission.

- The database matches the login, region, epoch and actor before accepting a command, even a retry. It holds a shared row lock on ownership through commit or rollback. Changing the writer conflicts with that lock. A transaction waiting behind a change must match the updated row at `READ COMMITTED`.
- The worker temporarily records the operation on the member row. The existing lifecycle and market functions write a receipt in the same transaction as the effect. Receipt triggers reject an unfenced change for that member and roll the writes back. The regional function clears admission before returning. Other transactions never see an open admission.
- A missing or mismatched grant returns `stale`. A legacy worker attempting a new protected change receives `denied`, not a database outage. Existing receipts may be read without creating an effect. Keep operation IDs distinct across command kinds. Reconcile uncertain results under the current authority with the original business arguments. Do not treat a historical receipt as authority to act.
- Epochs start at one in the fixture and advance by exactly one on each ownership update. A null writer pauses the region. Lease loss takes effect at **committed revocation**, not a caller's clock reading. An unreachable store cannot authorize a new effect. No automatic lease timer or promotion is provided.

## Verification

In the [private PostgreSQL 18.7 build](../M7/durable-transfer.md#verify-the-checkpoint), run:

```sh
unshare --user --map-current-user --net ctest --preset persistence-release \
  -R '^region_fence$' --no-tests=error -V
```

The [fixture](../../../tests/region_fence.py) used actors 1 and 3 in region 7. With the first implementation an ownership change completed while the old writer had an uncommitted destruction. After the lock fix, the change timed out instead. In the opposite order the fixture observed a blocked destruction, committed the change and checked that **the same waiting statement** returned `stale`. It left no receipt or wreck. Only the new writer moved the two cargo units to a wreck.

A paused session's transaction clock still preceded revocation while the database wall clock had passed it. Its command failed both while paused and after reassignment. Returning ownership to the original login and restarting PostgreSQL did not revive its first epoch. The fixture checked both pilots through epoch 5, one salvage, exact cargo retry across owners, and refusal of changed arguments. A review caught a legacy refusal shutting down the worker. The [native checks](../../../tests/economy_worker.cpp) now require that same worker to post and cancel a global listing after the denial.

On 2026-12-29 UTC, Linux x86-64 Clang 23.1.4 Release passed 23/23 CTests and three focused repetitions. Separate Clang 23.1.7 ASan/UBSan with leak detection and TSan builds each passed six selected persistence tests. PostgreSQL and dependencies were not instrumented. The 64-slot worker occupied 11,832 bytes here. No latency or capacity claim follows. A separate tools-disabled static review rechecked both findings; this is not the milestone's independent distributed-systems acceptance.

The fixture changes ownership directly as the coordinator to test contention. It does not authorize a live transfer. A durable snapshot, an atomic transfer referencing it, routing and the B8 trials remain [steps 48–51](../../planning/execution-order.md#4751-fenced-regional-handoff). [ADR 0011](../../adr/0011-regional-scaling-and-fencing.md) remains Proposed.
