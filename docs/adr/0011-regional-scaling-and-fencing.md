# ADR 0011: Scale regions with explicit clocks and fenced ownership

- Status: Proposed
- Date: 2026-11-02
- Decision owner: Sean Bruen
- Adoption gate: M9/M10; exact scope follows the audited repository

## Context

Large battles and a shared galaxy require load management and later ownership movement without two authoritative writers.

## Proposed decision

Keep one authoritative process through initial multiplayer. Regional time dilation advances fixed simulation ticks less often per wall second; combat-affecting systems share that clock. Interacting contact groups stay together. At M10, prepare destination, quiesce source at end tick T, resolve/record in-flight operations, capture T and its pending operations, verify tick/schema/hash and durably acknowledge the recoverable transfer payload, then atomically transfer owner/epoch with a reference to that payload and resume destination at T+1. At most one valid writer exists for an entity across all epochs at any instant. Every protected recipient validates the fencing epoch atomically with its mutation.

## Alternatives

Lease expiry alone cannot stop a paused old writer. Copying a snapshot while the source keeps advancing loses intervening state. Splitting a dense interacting battle among machines is not automatically safe or economical.

## Consequences

Integrity may require a visible pause under failure. Migration recovery differs before/after ownership commit. Global CCU scales across independent regions; dense battle capacity remains bounded by a declared fixture and admission policy.

## Acceptance and reconsideration

B7 closed-fixture equivalence with identical tick inputs/RNG and controlled external events, plus separate wall-time economy fairness and work/wall-second evidence; B8 10,000 transfers with paused writers, partitions and every crash boundary. New topology requires measured cost/latency and restore evidence, not an aspirational player count.

## M9-E regional clock

The owner selected [separate clocks](0006-commands-and-time.md#m9-e-clock-split) and sustained-load transitions for the single-owner fixture. At 1×, ½× and ¼×, advance 30, 15 and 7.5 region steps per wall second respectively. Never change the integration interval or skip simulation ticks to catch up. Announce the scale for the next interval at a completed boundary. Clients interpolate on this clock, not the factory or lease clock.

Slow by one level only after sustained overload. Require longer sustained headroom at the **faster** rate to recover. At minimum scale, bounded admission still applies. Ships and finished supplies can enter only at destination simulation boundaries with the same capacity and rate per simulated second at every scale. Refuse excess immediately; do not accumulate a wall-time backlog. This does not replace in-flight effects, automatic fixture replacements or existing travel and transfer holds.

This decision is for M9-E only. It neither adopts the full ADR nor selects an M10 ownership protocol.

## M10 entry decision

The owner requested an [independent-region measurement](../evidence/M9/independent-regions.md) before choosing distribution. Two synchronized full fleets exceeded one owner's combined 25 ms p99 budget. In the [local comparison](../evidence/M9/local-scheduling.md), staggering the two fleets met all deadlines but missed that work budget in five of six trials. Two local owners met their individual budgets at higher process CPU cost. This workload alone does not require process handoff. Keep each interacting fleet intact.

If a handoff is required, use the existing optional PostgreSQL store for the reference ownership record rather than introducing a separate agreement service. Check the current owner and increasing region epoch in the same transaction as each protected durable change or message effect. Keep database work outside flight ticks. If ownership cannot be verified, pause external changes. This conditional choice does not implement fencing, authorize deployment or adopt the full proposal.

## Planned maintenance

The owner accepts a visible stop for maintenance. Keep one authoritative process. For the [single-pilot checkpoint](../evidence/M6/pilot-restart.md), finish the current tick, retire control, reconcile outstanding durable effects and confirm storage before exit. A trusted launcher waits for the old process to exit before starting its replacement. Restore the same tick and vessel, not the old lease. Refuse admission if the cut cannot be verified.

This avoids the need for a live handoff during a planned stop. It depends on exclusive startup, a surviving launcher and trusted storage. A new pilot lease does not fence database writers. This decision neither adopts the distributed proposal nor changes M13 entry.

## Evidence

See the [detailed specification and primary sources](../planning/simulation-network-persistence.md). This record contains a proposed NGEN decision, not a claim that its tests passed. Record accepted/rejected status, approver, revision and test evidence only after the stated gate.
