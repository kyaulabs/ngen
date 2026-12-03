# ADR 0009: Use authoritative snapshots and local flight prediction

- Status: Proposed
- Date: 2026-11-02
- Decision owner: Sean Bruen
- Adoption gate: M6; exact scope follows the audited repository

## Context

Manual piloting needs responsive feedback, while inventories, combat and control ownership require server authority.

## Proposed decision

Use GNS as a bounded transport adapter. Add account/server authentication, protocol versioning, input sequences, control versions, snapshot/frame/authority epochs, baselines and per-client budgets. Predict the controlled ship using the flight model and reconcile to authoritative snapshots. Schedule relevant state by spatial/sensor/ownership/combat interest. Separate unreliable simulation updates from reliable lifecycle/receipt messages. Bulk asset transfer cannot block gameplay.

## Alternatives

Client authority fails economic/combat integrity. Whole-world physics lockstep creates unnecessary determinism/latency obligations. MsQuic remains an alternative if GNS fails a measured requirement, not a simultaneous production transport.

## Consequences

Encryption does not identify a game account by itself. The project owns replication and denial-of-service limits. Visual control switches may be immediate while authoritative handover waits for validation.

## Acceptance and reconsideration

B5 32-client adverse-network trace, malformed packet corpus, reconnect/replay tests and bandwidth measurements. Increase CCU only after bounded memory/queues and latency tails pass. Add lag-compensated weapons only with an explicit abuse/tolerance policy.

## M6-B scope: short-lived certificates

For the isolated M6-B fixture, the owner selected GNS certificates for both
transport identity and game admission instead of separate signed tickets.
Use one explicit project root and provision short-lived native leaves out of
band. A client pins its expected server identity; a listener checks its own
allowlist after GNS verifies the certificate. A fresh challenge on that
connection completes admission; it grants no game command authority.

This choice does not select a production issuer, account service, public
listener, revocation service or hosting. The fixture is Linux loopback only.
Keep this ADR Proposed for the broader M6 design. See the
[M6-B verification](../evidence/M6/authenticated-loopback.md).

## M6 integration defaults

Keep the measured loopback trust boundary: short-lived leaves, the configured root, the expected server identity and an explicit client allowlist. Renew the listener under the same root and identity; a peer must reconnect to use a fresh leaf. Revocation drops queued input and a replacement lease never accepts old input. Do not delay these checks to the [1 Hz rules clock](0006-commands-and-time.md#m6-integration-candidate).

Reuse the tested bounds for the first integrated run: 64 pending client prediction inputs; one bounded interest view per recipient with 44–116 application payload bytes, no more than four records, and space for controlled and immediate-threat records before nearby records. If critical records cannot fit, refuse the publication instead of silently trimming them. An absent baseline requests a full view; never install a partial delta. Keep bulk assets off the gameplay connection. These bounds are fixture defaults, not an authority policy for what clients may see or proof of bandwidth isolation.

Review the composed setup under revocation and reconnect, saturation and backpressure, and missing or reordered baselines. Reuse [M6-E](../evidence/M6/interest-replication.md) and [M6-F](../evidence/M6/adverse-network.md) as baseline evidence, not a substitute for review of the integrated paths. Do not change transport reliability, expose public listeners or introduce production accounts as part of this baseline.

## Evidence

See the [detailed specification and primary sources](../planning/simulation-network-persistence.md). This record contains a proposed NGEN decision, not a claim that its tests passed. Record accepted/rejected status, approver, revision and test evidence only after the stated gate.
