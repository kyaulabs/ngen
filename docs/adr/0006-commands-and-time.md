# ADR 0006: Make commands and time explicit

- Status: Proposed
- Date: 2026-11-02
- Decision owner: Sean Bruen
- Adoption gate: M1/M3/M6; exact scope follows the audited repository

## Context

Offline play, prediction, replay testing and eventual regional time dilation need stable command semantics without an early network implementation.

## Proposed decision

Use typed ordered commands with identity/sequence, simulation ticks and bounded results/events. Offline session authority and server authority share game semantics. Keep the flight and game-rule clocks separate. Start with the owner-selected M6 integration candidate below. Rendering interpolates immutable snapshots. Use separate simulation, monotonic wall and durable-economy clock types. Control leases and gameplay permissions are versioned server facts.

## Alternatives

Frame-delta gameplay ties rules to GPU speed. Direct UI/ECS mutation bypasses validation. Cross-platform whole-world deterministic lockstep is not the networking design; deterministic fixtures are narrower and useful.

## Consequences

Fixed-step rates remain proposed until flight/contact tests pass. AI/strategic planning can run less frequently. Command persistence is selective; no event-sourced copy of every rendered frame is required.

## Acceptance and reconsideration

M1 repeated command fixture, M3 mode-switch/momentum tests, M6 reconciliation and stale-control rejection. Clock-jump/restart/time-dilation tests prove each domain uses its declared clock. Revisit rates only with recorded latency/fidelity/cost evidence.

## M1 scope accepted by the implementation request

The 2026-11-04 request approves fixed simulation ticks, ordered value commands and immutable published snapshots. The fixture uses a nominal 60 ticks/second; explicit `step()` calls alone advance it. Commands must target the next tick and have strictly increasing nonzero sequence numbers. A tick applies its batch transactionally; arithmetic overflow discards that batch without advancing state or the clock, and consumed sequences cannot be replayed. Publication is a bounded value copy with read-only accessors; consumers retain the copy, not a borrowed span into a destroyed snapshot. This is not a concurrent shared-snapshot channel. Unit conversion truncates fractional millimetres toward zero and rejects nonfinite/out-of-range input. Flight rates, durable clocks and network semantics remain proposed. See [M1 evidence](../evidence/M1/README.md).

## M6 integration candidate

Use **1 Hz for periodic game rules** such as mission timers and coarse world updates. At normal speed, each rules tick follows 60 completed 60 Hz simulation quanta in its authority domain. This does not use wall-clock seconds, count per-ship work as extra elapsed time, or advance unfinished steps. The earlier 30 Hz game-tick candidate is not the integration default.

Pilot input, authoritative flight and contacts stay on the 60 Hz clock. Session polling, expiry and lease revocation do not wait for the rules tick. A tick is not permission to change economic state or report a durable result before commit. Network and save formats are unchanged by this decision.

Start with **10 Hz controlled snapshots** and **4 Hz interest updates**, as in the measured [M6-F fixture](../evidence/M6/adverse-network.md). Keep exact-next-tick admission as the default v1 path. For the integrated adverse-network test, explicitly enable the tested 16-flight-tick window and eight-tick client lead; the fixture's shared monotonic start is not cross-host synchronization. Do not infer a live-service deadline, bandwidth or capacity guarantee.

The 32-client result verifies the flight/network fixture, not the 1 Hz rules clock. Before accepting M6, verify the rules clock alongside direct flight in the composed headless/client setup, including that rules run once per simulated second and lease revocation still takes effect before the next flight step. Repeat the adverse-network scenario and compare applied-control rate, free-flight and contact corrections, tick work, queue peaks and reconnect recovery with the measured baseline. Document the security/replication review separately; this scoped choice does not change the ADR status.

## M9-E clock split

The owner selected three clocks for the regional fixture. Monotonic elapsed time drives transport, heartbeats and lease expiry even when no simulation work is due. The region advances in fixed pairs of 60 Hz flight quanta. Movement, fire, repair, mining, police, travel locks and periodic rules all follow completed simulation time. One rules boundary still requires 60 completed quanta. Durable industry keeps the [M7 observation and catch-up rules](0010-transactional-persistence.md#m7-d-offline-clock-choice), independent of battle speed.

A slower battle can span more factory work, not more repairs at equal simulated time. See the [regional admission decision](0011-regional-scaling-and-fencing.md#m9-e-regional-clock). This scope does not adopt the broader ADR.

## Evidence

See the [detailed specification and primary sources](../planning/simulation-network-persistence.md). This record contains a proposed NGEN decision, not a claim that its tests passed. Record accepted/rejected status, approver, revision and test evidence only after the stated gate.
