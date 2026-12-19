# Planned restart for one pilot

On 2026-12-19 the [installed Multiplayer consumer](../../../tests/sdk_consumer/multiplayer.cpp) stopped one moving, rotating vessel at tick 2, saved it, waited for the server process to exit and started a new server. The same client authenticated again. Its first snapshot matched the saved tick, position, rotation and both velocities exactly. An input with the former authority's lease was denied. The new lease applied sequence 1 at tick 3. Prediction reconciled with zero position correction.

This is a [single-process maintenance decision](../../adr/0011-regional-scaling-and-fencing.md#planned-maintenance), not migration. The old server and the new one never run together. A trusted launcher survives. No downtime target, host-loss guarantee, Nullfield adoption or M10/M13 acceptance follows.

## What survives

- The [host](../../../apps/server/pilot_authority.cpp) saves one direct-flight vessel with the standard ship definition and no static obstacles. The little-endian `NPC` version 1 record holds identity, vessel, previous authority instance, completed tick, position, quaternion and linear and angular velocities. Its SHA-256 detects accidental corruption, not forgery or substitution by another valid save. The game must retain the latest trusted artifact and its independent tick and seat binding.
- Successful `stop()` closes control and stepping. It does not write a file or confirm an economic operation. The fixture stops listening, writes a new private file, synchronizes it and its directory, and waits for successful process exit. On failure, do not readmit or start a fresh vessel. Retain the bytes for a storage retry. There is no automatic rollback to an earlier tick.
- `restore()` builds a new native flight domain from the saved motion without advancing the simulation. The previous instance is an exclusion check, not a credential. No peer, pending thrust, lease, input sequence, physics handle or replication baseline carries over. The host supplies the input window. The client opens a new predictor. No v1 network message changed.

The [optional rehearsal](../../../tests/pilot_restart.py) maps pilot 7 and vessel 42 to test actor 1. Its surviving driver coordinates independent PostgreSQL and encounter probes at two barriers. Before file publication it records the final tick's offense and reconciles a transfer whose worker lost the commit reply. After server exit it restarts PostgreSQL, replays the encounter log and checks both original receipts before permitting a new listener.

| Check | Observed |
|---|---|
| Station fill 711 | Two units for eight GameCredit subunits. Two units still held for sale. Retry returned the original receipt. |
| Transfer 712 | Retrying the original request recovered one payment of one subunit. Balances 91/44; exactly two journal rows including the fill. |
| Protected-space strike | One offense and a travel hold at ticks 2 and 3. The separate encounter replay reached arrival at 302 and resolution at 602. |

The ledger, encounter log and flight file are **not** one atomic save. The driver retains the expected log length and tick. The drill does not test loss of the driver, concurrent writers, autonomous crash recovery, ongoing contact groups or a live game economy. The ordinary SDK test needs no database.

## Reproduce

Use [the Linux toolchain](../../build-toolchain.md) and an unprivileged account. From the source root:

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release -DNGEN_INSTALL_SDK=ON
cmake --build --preset transport-release --parallel 1
unshare --user --map-root-user --net sh -eu -c '
  ip link set lo up
  ctest --preset transport-release --no-tests=error --output-on-failure
  python3 -B tests/sdk_consumer.py build/transport-release release --flight --multiplayer'
```

For the cross-configuration drill, first build `police_probe`, `durable_transfer_probe` and PostgreSQL 18.7 as in [the security replay](../M8/security-replay.md#reproduce). Use a fresh install prefix. Keep the current non-root UID for PostgreSQL; bring up only isolated loopback, then drop the namespace capabilities.

```sh
b=$PWD/build/transport-release
cmake --install "$b" --prefix "$b/restart-sdk"
version=$(awk -F= '/^CMAKE_PROJECT_VERSION:STATIC=/{print $2}' "$b/CMakeCache.txt")
cmake -S tests/sdk_consumer -B "$b/restart" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$b/conan_toolchain.cmake" -DWITH_MULTIPLAYER=ON \
  -DSDK_VERSION="$version" -DSDK_PREFIX="$b/restart-sdk"
cmake --build "$b/restart" --parallel 1 --target consumer
unshare --user --map-current-user --net --keep-caps sh -eu -c '
  ip link set lo up
  exec setpriv --ambient-caps=-all --inh-caps=-all --bounding-set=-all "$@"' sh \
  python3 -B -W error tests/pilot_restart.py "$b/restart/consumer" \
  build/flight-release/police_probe build/persistence-release/durable_transfer_probe \
  build/security-postgres/prefix/bin server/persistence/migrations
```

## Verification

Before the change, reopening reset the native tick and the consumer reported `server restart lost completed flight`. An older intact save also passed until restore required the host's expected tick. The [native tests](../../../tests/pilot_authority.cpp) cover stopping with queued input, disconnected flight, incorrect binding, wrong tick, wrong size, a changed bit at every byte and refusal with obstacles. Prediction does not advance the confirmed sequence until reconciliation; the initial comparison incorrectly expected it to.

Linux x86-64, C++20, Clang 23.1.4 Release: 26/26 transport-configuration CTests, 4/4 relocated SDK tests and the optional rehearsal passed. Non-PIE Clang 23.1.5 ASan/UBSan with leak detection passed four focused native tests, both installed Multiplayer tests and the same rehearsal with the instrumented consumer. The probes and PostgreSQL were not instrumented in that rehearsal. No hardware timing was taken.

A separate tools-disabled static review identified inherited maintenance pipes in the test child. A failing descriptor check reproduced it. The endpoint processes now detach from those pipes before use. Static recheck passed (`dc642a9d3bad23f608a5161d4293c795bd3f98da037cb32b6e6e1cdc0be75e0c`); it was not independent test execution.
