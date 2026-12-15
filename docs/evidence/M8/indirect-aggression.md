# M8-C: indirect aggression and ship separation

The [encounter](../../../game/security/encounter.cpp) holds the pilot who ordered an action responsible, not the drone's later owner or a ship caught in the effect. A permitted attack can still trigger police if it harms a third pilot. All three pilots can take damage. Ship contact is different: a repulsion field interferes with navigation, not hull health.

## Attribution

The trusted owner binds controls, validates the action and advances simulation time. Three fixed ships occupy the fixture. The explicit grant covers only the original pair. Defense applies only against the pilot who offended against that victim. Departure ends the departing pilot's rights, not an unrelated pair's. Explicit encounter end clears all current rights. Neither event rewrites an admitted action.

- A direct offense or an unlawful order dispatches [police](police-response.md) immediately, even if the target escapes. A hostile tractor order counts as aggression. Passive bumps, a pushed ship and inert debris do not generate damage or new aggression. Tractor movement and encounters are tested separately; the rule fixture does not drive a flight controller.
- A drone or projectile order records the original actor, action, system, rule boundary and verdict for each potential victim. The owner can reassign the drone, changing its future controller and invalidating old commands. It cannot reassign past actions. These are scripted effects, not autonomous drones, trajectory reconstruction or intent inference.
- On the next tick, a hit removes up to 20 hull. Splash reaches the third ship on that tick; a chained explosion reaches it one tick later. Only a live third ship present in the system at admission is eligible. A missed primary cannot start either effect. A lost or departed target cannot be hit, even after returning. Illegal collateral opens its own case at actual harm. Police run before due effects, then the owner can admit new input.
- The **actor's** [60-second travel lock](encounter.md) restarts on acceptance and on each tick of actual harm. A miss, refusal, duplicate or damage received does not refresh it. An uninvolved victim can leave immediately. The ship's transfer hold also covers an outstanding reservation for a possible collateral crime.

Eight non-evicting indirect traces, eight cases and three response slots bound this fixture. Each case links to its causal trace, or zero for a direct strike. Admission reserves possible collateral cases and checks representable deadlines before mutation. The owner resolves at most two future effect ticks before jumping to the requested time. The log does not silently recycle slots or promise unlimited play.

## Navigation

[Flight](../../../game/flight/flight.cpp) selects a [buffered Jolt domain](../../../engine/physics/world.cpp) for both authored and restored ships. Dynamic boxes have an 8 cm field and 0.25 restitution, with inertia computed from the original box. The engine's ordinary contact domain remains unchanged. The field dissipates approach speed while allowing tangential motion. Pushing straight into an obstacle can reduce forward travel to nearly zero; the pilot has to steer around it. There is no automatic route planner.

The old fast station approach put the hull about 2 cm inside the station. The new [flight checks](../../../tests/flight.cpp) show a rebound before hull contact at 96 m/s normal speed while retaining 4 m/s tangential speed. [Two ships](../../../tests/physics.cpp) approaching at 100 m/s each rebound. A separate sustained push against another ship and a fixed object keeps the hulls apart and reduces the pushing ship's speed below 0.3 m/s. [Arrival](../../../tests/travel.cpp) rejects a berth with only 6 cm clearance. A restored ship may already be resting against the field, but its rotated physical hull must be clear. Reset retains the initial motion and placement policy.

These are bounded box tests, not a proof of separation for arbitrary angular motion, speeds, mesh shapes, fleets or compound hulls. Static obstacles use the Flight path; the moving pair uses a shared physics domain. No live Nullfield integration or installed API addition is implied. Use matching authority and prediction builds for the changed contact behavior.

## Verification

[Encounter tests](../../../tests/encounter.cpp) cover handoff, pair-specific defense, primary escape, secondary harm, lawless travel expiry, stale controls, full records and impossible deadlines. The [private PostgreSQL drill](../../../tests/police_restart.py) retained the three direct restarts and added two more. A legal order, handoff and logout at tick 91 preceded primary harm at 92. An uncommitted secondary at 93 was discarded. Replay produced one collateral case against the original pilot at 93, arrival at 393 and ship loss at 693. Exact retries and another restart preserved one trace, one case and 80 hull for both victims. This is an ordered test log, not a production persistence or title-transfer protocol.

```sh
sh tools/prepare.sh flight-release
cmake --preset flight-release -DNGEN_INSTALL_SDK=ON
cmake --build --preset flight-release
ctest --preset flight-release --output-on-failure --no-tests=error
python3 -B tests/sdk_consumer.py build/flight-release release --flight
sh tools/prepare_postgres.sh "$PWD/build/police-postgres"
unshare --user --map-current-user --net python3 -B tests/police_restart.py \
  build/flight-release/police_probe "$PWD/build/police-postgres/prefix/bin"
```

Linux x86-64, Clang 23.1.4, C++20/libstdc++, locked Flight dependencies, CMake 4.4.5 and Ninja 1.13.2. With optional Lua 5.5.1 and SDK installation enabled, Release passed 23/23 CTests, including 667 encounter assertions in 29 cases. Both relocated SDK checks and separate transport authority and prediction tests passed. Clang 23.1.5 non-PIE Debug ASan/UBSan/LSan passed physics, flight, travel, encounter, combat and lifecycle. Both builds passed the restart drill. PostgreSQL 18.7 was not instrumented. Format, scoped clang-tidy, actionlint and 19 release-policy tests passed.

Local i7-1185G7 Release microtiming: seven permitted tractor actions, then measure admission of an eighth trace (permitted drone chain), another pilot's refused ninth trace and advance from tick 8 through 610. Three runs of 1,000 warmups plus 10,000 measured samples each gave nearest-rank p95s of 156/78/79 ns, 130/65/65 ns and 344/167/169 ns respectively. Maximum observed call: 9,026 ns. These include clock overhead but not physics, a whole tick, replication or integrated M8 performance.

Separate tools-disabled Pi source reviews found two defects: an embedded restored hull and a valid resting pose that could not reset. Both reproduced and were fixed. The follow-up review passed (SHA-256 `7b34be68d0462fcadd501df734c465c9860451c16d68318e62230a0ec40dc287`). The subsequent solver-produced resting-pose regression passed as well. This was static agent review, not human acceptance or independent execution.
