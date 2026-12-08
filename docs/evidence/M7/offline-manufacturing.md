# M7-D offline manufacturing

[Issue #31](https://github.com/kyaulabs/ngen/issues/31) completes one persisted factory job even when its owner is disconnected. The fixture converts **three ore units into one part** in 10,000 ms of credited elapsed time. The [station market](atomic-station-market.md) and the factory use the same available station stock. Work in progress and finished parts are separate from ore on the market.

## Job and clock contract

`server/persistence/migrations/005_industry.sql` adds `ngen_industry_v1`. `start` takes three available ore units and opens one job for the actor, with the operation ID as its job ID. Market withdrawal, sell reservation and factory reservation serialize on the same station lock. A second job for an actor cannot start until the first finishes. There is no auto-restart, cancellation, item trading for parts, or resource issuance without a job.

`advance` accepts an absolute wall-clock sample in nonnegative integer milliseconds, supplied by the trusted scheduler, not by a player. On restart the scheduler can get the owner and timestamp from the persisted job. Each successful observation uses this rule:

| Reading | Credited time | Durable timestamp | Audit |
|---|---|---|---|
| Below the saved timestamp | None | Keep the saved timestamp | `backward` |
| Equal | None | Unchanged | `none` |
| Ahead by at most 4,000 ms | Elapsed time up to remaining work | Store the reading | `none` |
| Ahead by more than 4,000 ms | At most 4,000 ms, or remaining work if less | Store the full reading | `capped` |

The owner chose to credit capped time after a forward gap rather than halt the job. A replay, or a new command observing the same timestamp, cannot claim the excess. A backward correction earns nothing until the clock passes the saved timestamp; a grossly wrong future timestamp can stall progress after correction. There is no automatic rebase or claim to detect actual downtime separately from a clock jump. The cap applies per observed gap, not per missed tick. Manufacturing is separate from the flight and 1 Hz rules clocks.

## Transaction and worker

The factory role needs schema `USAGE`, `EXECUTE` on `ngen_industry_v1.apply(bigint,bigint,text,bigint,bigint)` and, for process restart discovery, optional read access to jobs and output. It has no direct writes to stock, jobs or output. Bind the operation ID, authorized actor, action, job ID (`NULL` to start) and trusted sample. Run off the simulation tick, with bounded lock and statement timeouts and synchronous commit. Report success only after commit. Retry the same actor, operation and sample if outcome is uncertain. A changed request conflicts; a different actor cannot read its receipt or advance its job.

Completion changes the job from active to finished, consumes its reservation, inserts one output row keyed by job, and saves the receipt together. It moves no GameCredit and creates no market or ledger event. Both completion and progress roll back if the transaction fails. This checkpoint proves a same-storage restart, not whole-factory staging recovery, a multi-site scheduler, or Nullfield adoption.

## Verified

The PostgreSQL 18.7 fixture ran the five migrations on a private Unix socket. The initial reservation, elapsed-time, and output regressions failed before their respective implementations. A job withheld three ore from both station withdrawal and a sell order. A separate race between job admission and vessel withdrawal let one take the available stock, never both.

The test credited 2,000 ms, restarted PostgreSQL, then gave zero credit to a backward sample. An 88,000 ms gap added only 4,000 ms; an identical retry, a changed-sample conflict, and a new request at the same sample added nothing more. Two further 2,000 ms observations reached completion. A rolled-back completion left all three inputs reserved and no part or receipt. Two racing completion keys produced one part, and eight retries returned the exact winner's receipt. A second immediate PostgreSQL restart preserved it. The 22 input units were accounted for as 19 remaining ore plus one part made from three ore.

Pinned Clang 23.1.4 Release passed 14/14 CTests, with five additional `offline_manufacturing` runs. The five persistence fixtures passed with a non-PIE ASan/UBSan/LSan C++ ledger probe; PostgreSQL and its SQL procedures were not sanitizer-instrumented. The clock samples were explicit test inputs, not changes to the host clock. No integrated B6 or time-dilation fairness result is claimed.
