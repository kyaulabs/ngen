# ADR 0010: Commit economic effects transactionally

- Status: Proposed
- Date: 2026-11-02
- Decision owner: Sean Bruen
- Adoption gate: M5/M7; exact scope follows the audited repository

## Context

Concurrent trades, rewards, destruction and offline manufacturing must survive retries and crashes without duplication.

## Proposed decision

At M5 use a local transaction/save adapter with the same economic invariants. Introduce PostgreSQL at M7 for durable online state, with a worker boundary for database I/O, unique command IDs/digests, stored results and a transactional outbox. Inventory, money, fees, reservations and order state commit together. Use checked integer subunits and immutable balanced postings. Use row locks/consistent lock order or SERIALIZABLE with bounded whole-transaction retries, with a documented invariant proof. Acknowledge durable success only after commit.

## Alternatives

Updating cached balances then asynchronously saving invites loss/duplication. Per-frame SQL blocks simulation. Exactly-once transport is not assumed; at-least-once delivery plus durable idempotency provides one business effect.

## Consequences

Database outages suspend value-changing actions. Destruction can enter a locked pending-durability state; loot/control/resale must not escape that state before its operation resolves. Checkpoint poses and acknowledged economics have distinct RPOs.

## Acceptance and reconsideration

B6 generated concurrent sequences, crash-at-boundary tests, duplicate/reordered outbox delivery, order cancel/fill and death/salvage races, backup/PITR restoration. Adopt stronger replication only after its durability/fencing assumptions are proven.

## M7-B recovery choice

For the bounded staging drill, the owner selected a portable application
checkpoint and a commit-ordered logical tail. The checkpoint retains the
transient position and its tick. Replaying later durable outcomes changes
balances and delivery state without advancing the saved tick. Operation IDs
remain unordered retry keys; a transactional cursor carries commit order.
Physical backup and WAL/PITR remain separate operational evidence, not a
substitute for this logical restore. See the [staging drill](../evidence/M7/portable-recovery.md).

## M7-C market choice

The owner selected separate fixed-price buy and sell listings, not automatic
matching. A sell listing holds stock; a buy listing holds spendable GameCredit.
An explicit fill commits stock, the payment journal, outbox and receipt as one
transaction. See the [station market fixture](../evidence/M7/atomic-station-market.md).

## M7-D offline clock choice

The owner selected capped elapsed credit after a large forward gap. Store the
full observed timestamp, so a new command cannot reclaim discarded time. A
backward reading earns no progress and does not lower the watermark. Persist
clock anomalies with the job receipt. See the [manufacturing fixture](../evidence/M7/offline-manufacturing.md).

## Step 35a market recovery choice

Extend portable recovery for a station trade rather than substituting a database
dump. Capture the market projection at the same end cut as the ordered ledger
tail. Restore both in one staging transaction and validate the saved holds,
receipts and payments without submitting the fills again. Refuse sources with
manufacturing history until its stock changes are covered. See the
[market staging fixture](../evidence/M7/portable-market-recovery.md).

## Evidence

See the [detailed specification and primary sources](../planning/simulation-network-persistence.md). This record contains a proposed NGEN decision, not a claim that its tests passed. Record accepted/rejected status, approver, revision and test evidence only after the stated gate.
