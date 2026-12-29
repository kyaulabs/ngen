# Recover an encounter after the source exits

[M10-B #46](https://github.com/kyaulabs/ngen/issues/46) saves both pilots, their contact group and the protected-space encounter at one completed flight tick. The source stops. PostgreSQL stores the snapshot and blocks further ship and cargo commands at that epoch. **The destination does not own the region yet.** [M10-C](https://github.com/kyaulabs/ngen/issues/47) must commit that decision separately.

## Capture

The trusted host stops accepting input, finishes or reconciles outstanding durable operations and calls [`EncounterAuthority::quiesce`](../../../apps/server/encounter_authority.hpp) on the owner thread. Supply positive PostgreSQL `bigint` values for the region, source epoch and unique transfer ID. A valid request is terminal even if recording fails. Do not release a result from the final step merely because capture succeeded.

The owner chose to finish queued flight on the source. Each seat accepts at most the next tick. If either seat has input, even zero thrust, advance **both** ships and combat once. Otherwise save the current tick. Revocation clears pending input. Ordinary maintenance `stop()` still discards unapplied input.

`NER` v1 is 8,802 bytes. Its 198-byte prefix contains the version, transfer key, source frame ID and epoch, and each seat's lease version, active flag and last applied input for that lease. An empty input slot is all zeroes. The [native `NEC` v2 record](../M6/contact-restart.md) supplies the source authority, tick, ordered identities and vessels, combat commands in acceptance order, field and executable fingerprints, and Jolt state. Replaying the commands reconstructs the trace and crime sequences, including pending collateral. Earlier thrust is represented by solver state, not an unbounded command log.

## Publish and recover

Apply [migration 011](../../../server/persistence/migrations/011_region_snapshot.sql) after [010](region-fence.md). Grant the trusted source login execution of `ngen_region_v1.publish`, not table access. The coordinator retains the expected key, tick and SHA-256 independently. The hash checks integrity, not provenance.

1. Publish the exact payload and digest using the current writer login in a dedicated `READ COMMITTED` transaction with `fsync` and `synchronous_commit` on. Do not change these settings before commit. The region lock waits for previously admitted writes. Pending destruction blocks publication. The store checks both headers, size, digest, transfer key, tick and enrolled actors. Only the trusted native reader can verify the executable, field, vessel bindings and solver state.
2. Inserting a snapshot seals both member rows against later commands from that epoch, including commands already waiting. Rollback removes the seal and snapshot together. Exact retries return `stored`; changed bytes or a second transfer for that epoch conflict. A `stored` result alone is **not** an acknowledgement. Wait for successful commit and verify the matching receipt from a separate transaction. On uncertainty withhold acknowledgement and reconcile the exact publication. The global station book stays separate.
3. Retrieve the committed bytes by transfer ID. Verify the receipt and digest before `recover`. Use the same trusted Linux host, runtime, executable, ordered field and seats, and a strictly newer encounter instance. Never send arbitrary bytes to the native solver. Source commands, frame stamp and leases are history only. The new world grants fresh control; the recovered command is not applied a second time.

## Verification

With the [private PostgreSQL build](../M7/durable-transfer.md#verify-the-checkpoint) and `transport-release` prepared, run the combined check from the repository root. Set `PG_BIN` to the pinned PostgreSQL 18.7 binaries.

```sh
cmake --build --preset transport-release --target region_snapshot_probe --parallel 1
unshare --user --map-current-user --net python3 -B tests/region_snapshot.py \
  "$PG_BIN" server/persistence/migrations build/transport-release/region_snapshot_probe
```

The [combined fixture](../../../tests/region_snapshot.py) resolved one cargo withdrawal, then published region 7, epoch 1, transfer 81. A second connection saw no receipt before commit. A waiting ship lock initially succeeded behind publication; sealing the members changed its result to `stale`. A later deposit also failed. Both ships retained their inventories and a station listing still succeeded.

The [source](../../../tests/region_snapshot.cpp) finished both commands at tick 3 and received the matching digest only after commit. The supervisor waited for source exit, stopped PostgreSQL immediately, restarted it and read the record back. A fresh process recovered vessels 42 and 43, the shared ship and station contacts, one crime and the reserved chain effect. Motion, contacts, hulls and ordered crimes matched an uninterrupted control through tick 123. Trace 1 caused one collateral hit at tick 4. The ownership row still named `north` at epoch 1.

On 2026-12-29 UTC, Linux x86-64 Clang 23.1.4 Release passed 28/28 transport-build CTests, 24/24 persistence CTests and 4/4 relocated SDK checks. Clang 23.1.7 ASan/UBSan with leak detection passed nine selected checks. Separate TSan passed `pilot_authority` and `region_motion`. The combined check passed in all three configurations. PostgreSQL was not instrumented. These TSan results do not cover the [existing network warning](../M6/encounter-crash.md).

The persistence-only `region_snapshot` CTest uses a synthetic envelope, never a solver input. `region_motion` tests the native round trip. Separate static review identified that neither alone established fresh-process recovery; the transport CI job now runs the combined check. This is not independent distributed-systems acceptance, a transferable save format, host-loss recovery, a live handoff or evidence for the B8 pause target.
