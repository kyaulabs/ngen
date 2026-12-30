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

## M10 reference scope

The owner subsequently selected handoff of **one intact encounter** between two simulation processes. Move both pilots, shared contacts and combat together. Keep the global economy separate. The [first fence](../evidence/M10/region-fence.md) protects the enrolled ships and their cargo in PostgreSQL. It does not replace the single-process server or infer a throughput requirement from the local measurements.

For the [migration snapshot](../evidence/M10/region-snapshot.md), stop accepting input. The owner chose to finish the one queued flight tick on the source. If neither pilot has input, do not advance the encounter. Keep applied commands, source leases and the frame stamp as history, not fresh permission to act. Acknowledge the exact record only after PostgreSQL commits it. Publication stops further ship and cargo changes in that epoch without granting the destination ownership. This step alone does not commit a transfer.

The [ownership decision](../evidence/M10/region-handoff.md) references that committed snapshot and consumes one epoch on either outcome. The owner chose to keep a healthy source process waiting. If the destination fails before commitment, the source rebuilds the stopped encounter in the same process, with a new authority and fresh controls, only after the registry confirms cancellation. A lost decision reply is not a cancellation. Once the destination owns the region, never return to the source on that transfer. The decision itself does not reroute clients.

The owner chose [direct reconnect](../evidence/M10/region-routing.md), not a relay. Wait for the committed decision, then authenticate each pilot to the selected server and rebuild motion and interest baselines for the same vessel. Keep the original connection's route with delayed messages. Reusing a server identity on cancellation does not revive its previous epoch. [B8 and independent distributed-systems re-review](../evidence/M10/acceptance.md) passed for this same-host scope. The owner selected a separate dense B7 fleet inside the receiving process, not a split of the incoming contact group. The result does not adopt the broader proposal.

## Planned maintenance

The owner accepts a visible stop for maintenance. Keep one authoritative process. For the [single-pilot checkpoint](../evidence/M6/pilot-restart.md), finish the current tick, retire control, reconcile outstanding durable effects and confirm storage before exit. A trusted launcher waits for the old process to exit before starting its replacement. Restore the same tick and vessel, not the old lease. Refuse admission if the cut cannot be verified.

This avoids the need for a live handoff during a planned stop. It depends on exclusive startup, a surviving launcher and trusted storage. A new pilot lease does not fence database writers. This decision neither adopts the distributed proposal nor changes M13 entry.

## Proposed recovery after server process loss

For the [two-pilot loss target](../planning/simulation-network-persistence.md#server-process-loss), the owner selected full state in the surviving launcher for evaluation. Unlike a checkpoint plus an input log, this need not reproduce intermediate Jolt contacts. It costs a complete capture and transfer for each newly confirmed state. It does not replace the synchronized files used for planned maintenance.

1. Capture one immutable [encounter record](../evidence/M6/contact-restart.md) on the owner thread after a complete change and before releasing any corresponding confirmation. Do not call terminal `stop()` during play. Protect the initial state, each confirmed shared step and any later confirmed action at the same tick. One record can cover both pilots' replies for the same state.
2. Use a private channel bound to the authorized server. Allow one outstanding record. Bind source instance, strictly increasing publication number, completed tick and digest. Reject gaps, reordering, tick regression, overflow, wrong source or inconsistent bytes. The digest checks integrity, not identity.
3. Validate the incoming record separately from the last accepted one. The launcher replaces the retained bytes and their trusted metadata together before acknowledging that exact publication. Only a matching acknowledgement permits the server to release the covered results. On failure or uncertainty, withhold confirmation and pause; never skip a publication to catch up.
4. If the reply is lost, the launcher may hold a newer state than either pilot saw. Use the latest accepted state, not the last observed client reply. Confirm process exit, reconcile committed effects and verify the record under the same executable, runtime, field and roster before reopening with a fresh authority and leases. If coverage is uncertain, [stay offline](../evidence/M6/crash-refusal.md). Never use a consumed maintenance checkpoint as fallback.

The [local timing screen](../evidence/M6/launcher-timing.md) found waits longer than a flight period. In the [asynchronous comparison](../evidence/M6/launcher-async.md), keeping one unsent record behind the single outstanding request reduced late flight steps under injected delays. It did not reduce late confirmations. The probe paused before the next change when both slots were full. The [server-loss rehearsal](../evidence/M6/encounter-crash.md) then restored both pilots after six active interruptions, including a lost reply after retaining the defense. These results do not adopt a production queue size, timeout or recovery service. The proposal covers neither launcher nor machine loss and does not change M10/M13 entry.

## Evidence

See the [detailed specification and primary sources](../planning/simulation-network-persistence.md). This record contains a proposed NGEN decision, not a claim that its tests passed. Record accepted/rejected status, approver, revision and test evidence only after the stated gate.
