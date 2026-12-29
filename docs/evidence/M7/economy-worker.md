# Bounded economy worker

`ngen::persistence::EconomyWorker` runs PostgreSQL commands on one dedicated thread. The simulation owner can submit work or collect results without waiting for a database call. **Admission is not a receipt.** The worker publishes success only after synchronous commit.

## Server contract

Enable `NGEN_BUILD_PERSISTENCE`, link `ngen_ledger` and include `persistence/economy_worker.hpp`. This is a server build target, not an installed SDK component. The [private fixture](durable-transfer.md#verify-the-checkpoint) uses migrations `001`–`008`. The database owner provisions the account, inventory, vessel enrollment and roles before serving commands. Grant only the ledger privileges and function execution needed by each trusted worker. The test combines the ledger, market, lifecycle and factory roles on a disposable database. Never accept a connection string, actor, loss decision or clock sample from a player.

Call `EconomyWorker::open(conninfo, owner)` outside simulation ticks. Opening waits for the dedicated worker to connect and check `fsync`. Pass the live authority thread's `std::thread::id` if setup runs elsewhere; the default is the opening thread. Transfer the returned `unique_ptr` through a synchronized handoff. Only that owner calls `submit` and `poll`. Retire the worker before the owner thread exits.

| `submit(actor, command)` input | Result on commit |
|---|---|
| `Transfer` | [Ledger receipt](durable-transfer.md) with the historical debit and credit balances. |
| `StationOrder` | [Market](atomic-station-market.md) cursor, units, optional listing remainder and total. Supply the live generation for enrolled actors. Omit it only for unenrolled actors. |
| `VesselCommand` | [Lifecycle](durable-wrecks.md) state, generation and units moved. Specify a source wreck only for salvage. |
| `FactorySample` | [Production](offline-manufacturing.md) job, progress, observation watermark, reservation, issuance and clock event. Omit the job to start one. |

With [M10 regional enrollment](../M10/region-fence.md), attach the issuing `RegionFence` to each `VesselCommand` and to `StationOrder` for deposits and withdrawals. Keep the station order book separate. The worker size below predates these fields.

Use a positive operation ID and retain the original request. Keep IDs distinct across command kinds, particularly transfers and market payments. The host still checks game admission, including docking and control. It must suspend control before dispatching a loss and keep unresolved cargo unavailable. A historical success does not reauthorize an old vessel. Property, faction and outbox dispatch are not part of this queue.

- An empty return from `submit` reserves one slot. `busy`, `invalid` or `unavailable` at submission means no admission. `poll()` returns the next `Completion` with actor, operation and typed outcome, or nothing if the oldest result is not ready. A non-owner cannot submit or consume replies.
- One 64-slot ring covers waiting requests, the transaction in progress and unread replies. The owner publishes the request and wakes the worker. The worker acquires that slot and publishes its result. Only the owner's acquire and copy of that result permits reuse. Neither side needs a growing list of futures or retry objects.
- A normal business refusal or transaction contention reports a `Failure` for that request. `unavailable` or `uncertain` closes admission. An unresolved commit is **not** a confirmed rollback. The worker stops dispatching; admitted but unstarted requests receive `unavailable` in order. It never silently retries on another connection.
- Stop new submissions before teardown. Drain results to retain local acknowledgments. Destruction wakes the worker, drains accepted work and joins; it does not cancel a transaction or preserve unread results. Open and retire connections off the active tick path. Reconcile any uncertain or lost response by replaying the same actor, ID and arguments on a fresh worker. Revalidate unstarted work before resubmitting. Database timeouts are not a hard deadline on blocked host I/O or teardown.

## Outage drill

```sh
unshare --user --map-current-user --net ctest --preset persistence-release \
  -R '^economy_worker$' --no-tests=error -V
```

The initial worker admitted new transfers after losing its connection. The corrected version stays offline. `tests/economy_worker.py` observes a real PostgreSQL backend inside a deferred outbox trigger at commit. The queue holds one in-flight payment and 63 other commands, including a station listing, a vessel lock and a factory start. While the backend remains stalled, `tests/economy_worker.cpp` steps the native `Simulation` 600 times and rejects 600,000 further submissions as busy. A second observation confirms the same stall before immediate PostgreSQL shutdown.

The owner receives one `uncertain` and 63 `unavailable` completions. A further 600 simulation steps and 600,000 attempts while offline produce no admissions. After restart all 26 fixture tables match their pre-fault snapshot. A setup thread opens a replacement for the simulation owner. Repeating operation 1000 twice yields one payment, balances 99/36 and one outbox row. The test also wraps the queue, checks conflicting retries, stale generation, salvage and capped production, and verifies that shutdown drains accepted payments.

On Linux x86-64 the worker object including slots occupied 10,296 bytes. This is bounded command storage, not a bound on process RSS, thread stacks, client-library buffers, database storage or a caller's own backlog. These were unpaced steps, not a tick-latency or throughput benchmark. The [million-command run](economy-corpus.md) preceded this worker; it did not use this queue.

PostgreSQL 18.7: Clang 23.1.4 Release passed 20/20 CTests. The focused worker and ledger contracts each passed five additional runs. The non-PIE Clang 23.1.5 ASan/UBSan/LSan build passed all 11 private PostgreSQL fixtures. After the setup-thread change the worker test passed again there and in a separate TSan build. PostgreSQL and locked dependencies were not instrumented. The test does not establish live game integration, network partition recovery or host-loss protection. The [independent transaction and recovery review](transaction-review.md) passed. All six [reserved-host trials](acceptance.md#reserved-host-measurement) later passed. [ADR 0010](../../adr/0010-transactional-persistence.md) remains Proposed.
