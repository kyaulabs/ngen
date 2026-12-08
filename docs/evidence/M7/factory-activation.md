# M7-E factory and tender activation

[Issue #32](https://github.com/kyaulabs/ngen/issues/32) converts one stationary factory and its assigned tender between strategic and detailed representation. The owner chose this fixture instead of a moving fleet. The native site uses the lawless system's berth from the existing [two-system fixture](../M4/flight-acceptance.md). It does not require the rendered demo, private assets or a player-controlled ship.

`game/world/factory_activation.*` has one owner thread. Its strategic view retains the assigned factory, vessel, mission and manufacturing job IDs. The first admitted observer prepares a local Jolt world with one fixed factory box and one fixed tender box at their berth-relative poses. It publishes an owned snapshot only after both bodies exist. A second observer and a duplicate notification reuse that instance. Capacity is two concurrent observers; a third request fails without changing residency. The last departure retires both bodies and returns the same strategic keys. A departure tagged with an older native instance cannot close a new one. An invalid tender placement leaves the strategic view untouched even if the factory body was already prepared.

The caller resolves proximity, authorization and fresh nonzero visit IDs; this fixture does not add an interest or lease service. Neither representation owns a copy of stock, job progress or output. The [factory worker](offline-manufacturing.md) still applies elapsed time and issues the part in the original PostgreSQL job. The mission remains an authored identity in this fixture; no mission progression, mutable tender motion, regional writer migration, or live Nullfield hook is added. [ADR 0011](../../adr/0011-regional-scaling-and-fencing.md) remains Proposed.

## Verify

Use the [pinned Linux toolchain](../../build-toolchain.md) and the [private PostgreSQL build](durable-transfer.md#verify-the-checkpoint). `PG_BIN` points at its PostgreSQL 18.7 binary directory. Build the physics and persistence probes separately; the activation binary does not link PostgreSQL, and the ledger worker does not link Jolt.

```sh
sh tools/prepare.sh flight-release
sh tools/prepare.sh persistence-release
cmake --preset flight-release
cmake --preset persistence-release -DNGEN_POSTGRES_BIN="$PG_BIN"
cmake --build --preset flight-release --target factory_activation_tests factory_activation_probe
cmake --build --preset persistence-release --target durable_transfer_probe
ctest --preset flight-release -R '^factory_activation$' --output-on-failure --no-tests=error
unshare --user --map-current-user --net python3 -B tests/factory_activation.py \
  build/flight-release/factory_activation_probe build/persistence-release/durable_transfer_probe \
  "$PG_BIN" server/persistence/migrations
```

The native test first failed because entering did not publish detail. The completed test verified exact positions, admission idempotency, capacity, stale departure, and failure without publication on an invalid tender placement. Five Release runs of the composition fixture each exercised eight activations with two overlapping visits per activation. All 16 visits saw the same factory, tender, mission and job keys. A job reserved three units once, advanced while both detailed and strategic, and issued one part while detailed. Every collapse retained nine available ore at its station and the same job; each later activation saw the same output. This is a scripted native/PostgreSQL fixture, not multiplayer networking or an integrated B6 run.

Pinned Clang 23.1.4 Release passed 15/15 Flight CTests, both relocated SDK consumers, and 14/14 independent persistence CTests. The native activation CTest and composed drill passed with non-PIE ASan/UBSan/LSan C++ probes. PostgreSQL and the separately built dependency libraries are not claimed as instrumented by these checks. Local format, scoped clang-tidy, actionlint, and dynamic-link checks passed. The probe has no presentation or PostgreSQL runtime dependency.
