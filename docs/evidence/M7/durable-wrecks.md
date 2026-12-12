# Durable wrecks and starter recovery

The [offline lifecycle](../M5/wreck-recovery.md) did not protect the station's PostgreSQL inventory. `008_lifecycle.sql` uses that inventory directly. An enrolled actor owns one vessel generation at a time. All of its ore survives destruction, only that actor can salvage it, and a starter has no sellable equipment or credit payout. This is a B6 prerequisite, not live Nullfield integration or M7 acceptance.

## Worker contract

Apply migrations `001` through `008` in order. Before serving commands, the owner provisions [market accounts and inventory](atomic-station-market.md) and inserts each participating actor into `ngen_lifecycle_v1.ship (actor)`. The first generation is 1. Leave unenrolled actors on the existing station API. Grant trusted workers schema `USAGE` and `EXECUTE` only on their required functions. The owner retains table writes.

`ngen_lifecycle_v1.apply(operation, actor, action, generation, wreck)` takes positive `bigint` IDs and a `text` action. Pass `NULL` for `wreck` except on salvage. Use distinct operation IDs per transition. The trusted authority supplies identity and loss decisions, not a player. Stop control before dispatching a loss. Treat a response inside a transaction as tentative; use synchronous commit off the simulation thread. If the outcome is uncertain, keep the vessel unavailable and retry the same operation and arguments.

| Action | Required state | Committed effect |
|---|---|---|
| `lock` | Live, expected generation | Record pending destruction. The cargo stays aboard but cannot move. |
| `destroy` | Pending, same generation | Mark destroyed, empty the vessel and create one wreck keyed by actor and generation, even for zero units. |
| `recover` | Destroyed, same generation | Advance once to the next live generation with an empty hold. |
| `salvage` | Live receiver, nonempty owned wreck | Move the wreck's entire contents aboard. Refuse overflow including the room needed to cancel sell holds. |

A successful receipt records `generation`, `state` and `units` moved. Exact retries return the historical result, not permission to control the vessel. A changed request conflicts and a different actor cannot read the receipt. Refusals consume no operation ID. A committed lock survives disconnect; if finalization aborts, retry `destroy`, not a new recovery. The host must handle pending control and reconnection; SQL does not revoke flight leases.

For enrolled pilots the station worker checks docking and calls `ngen_lifecycle_v1.trade` with the [seven market arguments](atomic-station-market.md#commit-and-retry) followed by the expected generation. The market operation ID binds that generation as well as the original market request. Old receipts remain replayable after replacement. New commands require a live matching generation. A history trigger rolls back unversioned mutations for enrolled pilots, including their payments. Existing station listings can still settle against other takers: reserved stock is not aboard the lost vessel. Station manufacturing uses only available station stock.

The market head row orders all three writers. Lifecycle writes update that row without inventing a market cursor, so an older repeatable-read snapshot cannot act on a stale generation. Ship state, wreck cargo, inventory and the lifecycle receipt commit together. Only payments generate credit notices. Keep lifecycle IDs separate from the market/payment and industry namespaces. This fixture retains all receipts and wrecks; it does not establish a retention policy or production throughput.

## Verification

Use the [pinned private PostgreSQL setup](durable-transfer.md#verify-the-checkpoint) and run:

```sh
unshare --user --map-current-user --net ctest --preset persistence-release \
  -R '^durable_wrecks$' --no-tests=error --output-on-failure
```

The first test failed with `durable vessel loss is missing`. After adding the pending state, a legacy deposit still returned `ok` for both locked units. The guarded call now rolls back. A disconnected, uncommitted destruction left the pending vessel intact after immediate restart. Eight identical destroy calls created one wreck. Two recovery operations produced one successor, and eight identical claims returned one salvage result. A later loss raced salvage, withdrawal, a factory reservation and a standalone transfer. The fixture accounted for all 22 ore as 19 remaining plus three consumed for one part, five empty wrecks and balances of 93/50/32 across the three participating accounts. Out-of-order and repeated delivery left two inbox entries totaling 15. A separate capacity case kept a sell hold refundable and let the original salvage succeed only after manufacturing freed space.

Linux x86-64, PostgreSQL 18.7, pinned Clang 23.1.4 Release: 16/16 CTests and five additional wreck runs passed. Seven PostgreSQL tests passed with a non-PIE Clang 23.1.5 ASan/UBSan/LSan C++ worker probe. The server, SQL and locked libraries were not instrumented. These are private, same-storage restarts, not host loss or a clean restore.

## B6 audit at the wreck checkpoint

The later [seeded corpus and crash drills](economy-corpus.md) cover the workload-scale checks below. See the [execution order](../../planning/execution-order.md#current-position) for remaining gates.

| Path | Evidence and gap |
|---|---|
| Transfers, fills, cancellations and notices | [Ledger](durable-transfer.md) and [market](atomic-station-market.md) have real commit and retry tests. The short mixed race is not the seeded million-command corpus or a full crash matrix. |
| Manufacturing, property and faction | [Clock and stock](offline-manufacturing.md), [titles and extraction](durable-property.md) and [outpost rewards](faction-outpost.md) have individual tests. The property registry stops at 4,096 committed commands. Its separate restore is not a shared recovery point. |
| Recovery | [Portable market recovery](portable-market-recovery.md) limits tables and the ledger suffix to 4,096 records each. Both checkpoint and tail refuse enrolled ships or manufacturing history rather than omit their effects. The [physical staging drill](economy-pitr.md) covers a small combined cut, not workload-scale replay. |
| Service and review | Verify bounded queues and memory during outage, no simulation-thread DB waits, and the proposed p95 at 100 mixed commands/s on a pinned host. Report contention and retries separately. Independent transaction/recovery review is still required. |
