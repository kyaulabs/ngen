# M7-C atomic station market

[Issue #30](https://github.com/kyaulabs/ngen/issues/30) adds one durable station market for one fungible resource. The owner chose separate **fixed-price buy and sell listings**. A taker selects an open listing and an exact quantity; the station does not cross the lists, match bids automatically, or replace the [offline market](../M5/docking-market.md).

## Orders and inventory

`server/persistence/migrations/004_market.sql` adds `ngen_market_v1`. The schema owner binds each admitted actor to an existing GameCredit account and seeds stock in two locations: station and vessel. The fixture has no stateless item grants, stack splitting across stations, taxes or NPC pricing. The trusted host checks station/docking access before dispatch and supplies the actor; the SQL worker is not a client endpoint. A disconnect does not cancel an order or reverse a committed fill.

| Action | Request | Effect |
|---|---|---|
| `post` | Side, new listing ID, quantity, unit price | A sell moves units from available station stock into that listing. A buy holds spendable GameCredit without making a transfer. |
| `fill` | Side, existing listing ID, quantity | All requested units or none, at the immutable listing price. A taker buys from a sell listing or sells available station stock to a buy listing. Self-trade is refused. |
| `cancel` | Side, existing listing ID | Only the maker can cancel the unfilled remainder. It releases the corresponding stock or cash hold. |
| `deposit` / `withdraw` | Quantity | Move the actor's available stock between vessel and station; reserved sell stock cannot move. |

Both books can have the same numeric listing ID. The pair `(side, listing)` is never reused. Quantities and GameCredit subunits are positive signed 64-bit integers; products and receiving capacity are checked. The actor's stock limit includes both locations and its open sell reservations, so cancellation can always return held stock. `buy_orders` and `sell_orders` expose open listings separately; order and limit results in the caller.

## Commit and retry

The worker needs schema `USAGE`, `EXECUTE` on `ngen_market_v1.apply(bigint,bigint,text,text,bigint,bigint,bigint)` and optional `SELECT` on the two book views. It does not need direct writes to either schema. Bind operation, actor, action, side, listing ID, quantity and price; pass `NULL` for unused arguments. Use a short synchronous-commit transaction with bounded lock and statement timeouts, off the simulation tick. A result inside the transaction is tentative; send it only after commit. Retry contention or an uncertain result with the original actor, operation and request. A successful retry returns the original receipt; the same actor using a changed tuple conflicts, and a different actor gets no receipt. Refusals do not consume an ID. Fills use their command operation ID for the GameCredit payment; allocate it distinctly from standalone transfers. A pre-existing transfer is never accepted as payment for a new fill.

A market row lock orders changes to the books, inventory and command receipts. Buy holds and fills also lock their GameCredit accounts; a fill takes the payment advisory lock and then account rows in ascending ID order, as in the [transfer worker](durable-transfer.md). The balance trigger rejects any standalone debit that would strand a buy hold. Account changes and hold changes commit in the same transaction. A fill writes stock movement, order remainder, balanced GameCredit journal, outbox notice and market receipt together. The existing relay can deliver the credit notice twice without issuing it twice. Retention, production parallelism and latency budgets are outside this checkpoint. The [ledger checkpoint and tail](portable-recovery.md) can carry the payment records; they do not export the market books or reserved inventory. Do not restore a ledger independently and treat it as a complete station recovery. The [paired market format](portable-market-recovery.md) adds a bounded market restore without changing the ledger-only format.

## Verified

The PostgreSQL 18.7 fixture applied all four migrations in a private network namespace. The initial regressions failed without reservations, fill or cancellation behavior. Both lists accepted the same numeric ID without crossing. A two-unit fill of a sell listing paid eight GameCredit subunits; a three-unit fill of a buy listing paid thirty. Neither replay charged twice. An ordinary debit that would use a buy hold failed; racing a full-balance hold against an ordinary debit allowed only one to succeed.

Two takers each requested three out of four units: one succeeded and one was refused. Eight repeats returned the identical winning receipt and one committed notice. A three-way fill/cancel/withdraw race returned only unfilled stock to the maker and moved only available stock. A real lock timeout left no receipt, then the same fill succeeded on retry. Disconnect before commit left the old listing and no payment or receipt. A retried fill committed without the client reading its reply, and the exact receipt survived an immediate PostgreSQL restart. The inbox retained one durable notification after duplicate delivery. All 22 stock units and all seeded GameCredit subunits were accounted for.

Pinned Clang 23.1.4 Release passed 13/13 CTests and ten additional `durable_market` repetitions. All four persistence fixtures passed with the non-PIE ASan/UBSan/LSan C++ ledger probe; PostgreSQL, the SQL functions, and locked libraries were not instrumented. No live Nullfield, network order routing, backup/failover, or integrated B6 result is claimed.
