# M9-B: fleet admission under pressure

[Signed source `c5b765d`](https://github.com/kyaulabs/ngen/commit/c5b765d71d2be09d8fcaa9d47dafad85eb4be78b), tree `b56bab593bf4f92ab81865dff335fd97c554057d`. The [M9-A manifest](../../../benchmarks/fleet/manifest.hpp), seed, physical domain and activity rates did not change. This checks [#40](https://github.com/kyaulabs/ngen/issues/40), not the B7 performance target.

## What happens at the limit

| Resource | Observed behavior |
|---|---|
| 1,000 mobile and 5,000 static bodies | The [world](../../../tests/physics.cpp) refused another clear hull and another static box. It still stepped and rebased. The ordinary default remains 128 bodies. |
| 128 distance constraints | Link 129 failed without pinning the extra body. The previous link survived; the world still stepped. |
| Native contacts | A **separate** 132-body overlapping pile (8,646 possible pairs) exceeded native update capacity. The first step returned `capacity`, then frame access, admission and stepping returned `closed`. No partial tick was published. This is a terminal failure, not a rollback or a measured safe density. |
| 10,000 damaging pulses | Each pilot slot owns ten places across generations. No borrowing, eviction or deferred shot. `fire` checks owner and current body before capacity. A replacement cannot displace its predecessor's shots. |
| 32 observers | Each follows a reserved primary slot. A 33rd cannot displace one. A 65th candidate or four mandatory records in a 92-byte view refused the entire update. Correcting the same tick delivered the controlled ship and both threats. |
| 64 worker commands, including unread completions | A full worker returned `busy` before accepting the loss. The caller retained the exact request and retried after polling one completion. Admission was not a durable receipt. |

The [fleet tests](../../../tests/fleet.cpp) pressed every pilot and requested one excess view before each of 60 region steps **per density**. All 60,000 shots and 60 views were refused. Each step's totals matched an unpressured control, as did the final positions and per-pilot activity. Then `Refill::hold` stopped automatic refills for one second. Both runs ended with 30,000 hits plus misses and zero outstanding shots. A separate partial drain left 9,768 live; only a pilot with room could admit another shot. All 10,001 resolved.

The drain is outside the [reference run](seeded-fleet.md). The normal 12-second sparse and dense result lines matched M9-A exactly, including 120,000 resolutions each, 10,000 still live and 30,760 / 67,480 hits from retired sources. Repulsion still slows travel without spending shields or hull.

## One loss, one wreck

The [replay driver](../../../tests/economy_worker.py) captured `fighter_loss slot=200 generation=1 observed=80` from the dense scenario. Tick 80 is the first observed region boundary after that fighter's loss, not a wall-clock timestamp. Only this fixture maps slot 200 to private actor 3 with two cargo units and uses operation `80 × 1000 + 200 = 80200`.

The [worker test](../../../tests/economy_worker.cpp) filled the queue with 63 submissions of one lock and a deposit. The lock fenced cargo, so the deposit was stale. Destruction was refused, admitted after one poll and refused again while full. Replaying after recovery and salvage returned the original loss receipt. PostgreSQL recorded one destruction for two units, one now-empty generation-1 wreck, seven station units and zero aboard. A second distinct salvage was refused. The initial driver check caught the old hard-coded operation 3002 instead of 80200.

The fleet itself never opens a database. The standalone persistence test uses the pinned observation; supplying the fleet executable captures it afresh. This does not persist every replacement, atomically commit a physics tick with a database change, or prove live game integration.

## Verification

Use the [Linux toolchain](../../build-toolchain.md) and [private PostgreSQL prerequisites](../M7/durable-transfer.md#verify-the-checkpoint). Use a new server build directory or point `pg` at an existing verified 18.7 installation.

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release
cmake --build --preset transport-release --parallel 1 --target fleet_tests physics_tests
ctest --preset transport-release -R '^(physics|fleet)$' --no-tests=error -V
sh tools/prepare.sh persistence-release
sh tools/prepare_postgres.sh "$PWD/build/m9-postgres"
pg="$PWD/build/m9-postgres/prefix/bin"
cmake --preset persistence-release -DNGEN_POSTGRES_BIN="$pg"
cmake --build --preset persistence-release --parallel 1 --target economy_worker_tests
unshare --user --map-current-user --net python3 -B tests/economy_worker.py \
  build/persistence-release/economy_worker_tests "$pg" server/persistence/migrations \
  build/transport-release/fleet_tests
```

Linux 7.3.7-hardened1-1-hardened, i7-1185G7, Clang 23.1.4 C++20 Release, Jolt 5.6.0, Catch2 3.16.0, PostgreSQL 18.7. Combined Release 25/25, relocated SDK 4/4, persistence 22/22. Eleven fleet cases passed 141,722 assertions. The live-capture worker replay passed in Release and Clang 23.1.5 non-PIE ASan/UBSan with leak detection. Eight targeted instrumented tests passed without skips or sanitizer diagnostics. PostgreSQL, Python and dependency archives were not instrumented. Format, scoped tidy and 39 automation checks passed.

Independent tools-disabled Pi review passed before the final enum-size and optional-access tidy corrections (report SHA-256 `85c437595b6d296bfa66e422f71c53f6fbb16dfe81bed7dd01c25d0ac7d71a6e`). Both fleet builds and both direct replays passed after those corrections. Static review is not a second execution or human acceptance. No sustained timing, memory headroom, fighter control, regional dilation or integrated M9 claim.
