# One committed encounter handoff

[M10-C #47](https://github.com/kyaulabs/ngen/issues/47) moves one two-pilot encounter from `north` to `south` or cancels the move. PostgreSQL decides which process may resume. Both outcomes advance the region epoch from 1 to 2. A lost reply never authorizes a second decision.

## Registry

Install [migration 012](../../../server/persistence/migrations/012_region_handoff.sql) as the same trusted owner as 010 and 011. Keep the fixed [membership and writer logins](region-fence.md). The administrator registers the transfer ID, region, expected epoch and distinct source and destination logins in `ngen_region_v1.handoff`. The coordinator login needs schema usage and `EXECUTE` on `decide`, not direct ownership updates. Reserve `set_writer` for explicit administrative pauses and assignments. Neither simulation login may decide the move.

1. Prepare the destination process. Stop input, finish any accepted flight tick and [publish the snapshot](region-snapshot.md). Verify the exact committed receipt. The destination loads tick 3 without granting control or advancing the world. The source waits.
2. Call `decide(region, epoch, transfer, tick, digest, move)` in a **separate** `READ COMMITTED` transaction with `fsync` and `synchronous_commit` on through commit. The function locks ownership, compares the expected source and epoch, and checks the prepared transfer and committed payload. A matching digest in the publication transaction itself is insufficient. Writer, next epoch, transfer reference and digest change together.
3. Commit, then verify the registry from another transaction before releasing the selected process. Only the matching current outcome is retryable. An opposite, stale or mismatched request returns `stale`. Refuse unsafe settings and wait if the result is uncertain. A retry is not a second startup permit.
4. On cancellation, keep a healthy source process alive, as the owner requested. Its old simulation is terminal. Rebuild from the saved tick with a fresh authority and controls. If the source died before commit, verify exit and restore on the source side. After commit, recover only on the destination side, even if the source still lives.

An explicit pause also advances the epoch. `set_writer` can resume the paused login at a fresh epoch or assign an initially idle region. It cannot move a paused region to a different login. Run administrative changes separately from the handoff; a pause invalidates previous decision retries.

## Verification

After the [snapshot setup](region-snapshot.md#verification), run these checks with `PG_BIN` pointing to the private PostgreSQL 18.7 binaries:

```sh
unshare --user --map-current-user --net ctest --preset persistence-release \
  -R '^region_handoff$' --no-tests=error -V
unshare --user --map-current-user --net python3 -B tests/region_handoff.py \
  "$PG_BIN" server/persistence/migrations build/transport-release/region_snapshot_probe
```

The [registry check](../../../tests/region_handoff.py) first reproduced an ownership change without a snapshot and another inside the publication transaction. Both now fail. A cancellation already waiting on the ownership row returned `stale` after the move committed. An identical retry did not create another epoch. Review caught a blocked resume after explicit pause and a legacy direct update outside the synchronous decision path. The checks now exercise both with a separate coordinator login.

The [native probe](../../../tests/region_snapshot.cpp) and private database ran four cases, each starting from transfer 81 at tick 3:

| Interruption | Only process to resume at tick 4 |
|---|---|
| Destination exited after loading, before commit | Same waiting source process, `north/2` |
| Source exited immediately after move commit | Prepared destination, `south/2` |
| Source exited inside an uncommitted move; registry restarted | Replacement source, `north/2` |
| Move reply went unread, destination exited before release; registry restarted | Replacement destination, `south/2`; original source still waiting |

Both old flight leases were refused. Each pilot's fresh sequence 1 applied once at tick 4. Shared motion, contacts, health and ordered crimes matched uninterrupted flight through tick 123. The original chain caused one collateral hit at tick 4. The old epoch and the losing login could not post the cargo deposit. Only the winner moved one unit.

Linux x86-64, 2026-12-29 UTC: Clang 23.1.4 Release passed 28/28 transport-build and 25/25 persistence CTests. The native motion check, combined snapshot check and all four handoff cases also passed with Clang 23.1.7 ASan/UBSan with leak detection and separately with TSan. PostgreSQL was not instrumented. This does not cover network TSan. Separate static review rechecked the fixes.

This is a trusted, single-coordinator, same-host fixture with an acknowledged snapshot and an exclusive startup decision. It does not handle a missing snapshot, concurrent administrators, post-resume progress recovery, client routing, partitions or host loss. It supplies neither B8 timings nor independent distributed-systems acceptance.
