# M8-B: bounded NPC response

The [two-pilot encounter](../../../game/security/encounter.cpp) dispatches one NPC unit when it accepts a ship's first protected offense. Dispatch and the crime share a tick. Later offenses add records but do not delay that unit. At 60 Hz the unit arrives 300 ticks later. Five scheduled consequences at one-second intervals use the arena's existing hull accounting. A full-health offender loses the ship by tick `dispatch + 600`. Earlier loss closes the response immediately, even before arrival. The original case stays recorded.

`advance` processes due work before new input. Each ship has one reserved response slot. Even when the clock jumps, the owner examines at most five scheduled instants per ship, not every missed tick. The eight-case limit and the last representable deadline are checked before accepting a new crime. A ninth crime cannot inflict damage or evict a pending response. No police respond to lawful defense, explicitly permitted combat or ordinary lawless combat.

A victim can flee immediately without responding. Disconnect removes control, not the ship. Reconnecting or ending the encounter does not cancel the response. `transfer_hold` rejects an unresolved offender or a lost ship. Crossing checks that hold separately from the [60-second aggression timer](encounter.md). This supersedes the M8-A tests that expected a criminal ship to survive until travel became eligible. Travel expiry remains tested for surviving pilots. The host must check the hold before a title change; this fixture does not perform title transactions or spawn replacement ships.

## Restart

The [restart drill](../../../tests/police_restart.py) commits ordered inputs and native receipts on a private PostgreSQL 18.7 cluster outside simulation ticks. Only committed results count. The test kills the native process and immediately stops PostgreSQL three times: before arrival, during enforcement and after loss. A fresh process replays the committed prefix and compares every receipt before continuing. An exact retry reads the stored receipt without applying another action.

Without replay, the restarted process reported two intact ships and zero cases. With replay, the offense on tick 41 survived the victim's departure and the offender's logout. The first restart discarded a speculative advance from 340 to 641. The unit arrived on tick 341. The next restart retained 40 hull at tick 521. The offender had 20 hull at 640 and zero at 641. The final restart and advance to 5,000 retained one case, the same closure tick and the victim's 80 hull. Nine committed rows fit the 16-row fixture log.

This is a single-writer test log and a fixed direct encounter, not a new production save format, M7 migration, live Nullfield adoption, atomic ownership transfer or protection against storage loss.

## Checks

```sh
sh tools/prepare.sh flight-release
cmake --preset flight-release
cmake --build --preset flight-release
ctest --preset flight-release --no-tests=error --output-on-failure
sh tools/prepare_postgres.sh "$PWD/build/police-postgres"
unshare --user --map-current-user --net python3 -B tests/police_restart.py \
  build/flight-release/police_probe "$PWD/build/police-postgres/prefix/bin"
for run in 1 2 3; do
  build/flight-release/police_probe --timing > "build/police-$run.txt"
done
```

Linux x86-64, Clang 23.1.4, C++20/libstdc++, locked Flight graph, CMake 4.4.5 and Ninja 1.13.2. With Lua 5.5.1 and SDK installation also enabled, Release passed 23/23 CTests and both relocated SDK checks. Encounter passed 331 assertions in 19 cases. Clang 23.1.5 Debug, non-PIE ASan/UBSan/LSan passed encounter, travel, combat and lifecycle. Both native builds passed the restart drill. PostgreSQL was not instrumented. Format, scoped clang-tidy and actionlint passed. The probe links only standard runtimes.

[Local timing probe](../../../tests/police_probe.cpp), i7-1185G7, Linux 7.3.7-hardened1-1-hardened, optimized unsanitized build. Each run used 1,000 warmups then 10,000 samples. Each row records the first strike including dispatch, refusal at full storage, and one advance resolving two pending responses on ships with 20 hull each. Values below are nearest-rank p95 / maximum **nanoseconds**, including clock overhead.

| Run | First strike | Capacity refusal | Advance |
|---:|---:|---:|---:|
| 1 | 127 / 108170 | 28 / 292 | 28 / 3526 |
| 2 | 143 / 10960 | 40 / 118 | 48 / 5420 |
| 3 | 124 / 284 | 28 / 132 | 28 / 92 |

The slowest measured call took 0.10817 ms against a 16.67 ms tick. These are local operations, not full ticks, network latency or an integrated M8 performance pass. Probe SHA-256 `b1cef89dae3f4e44fbabead1bea3bd3a97bebaf218d137dafb970e3f4a7caad0`.

A separate tools-disabled Pi session (`openai-codex/gpt-6.2-astra`) found no blocking defect in the bounded game-rule contract. It reviewed source and tests, not execution or timing. The probe's top-level exception handler was added afterward for clang-tidy. This is not human sign-off. Review SHA-256 `293a11ab467d230c6946b0b82112d9a5928bc6cfb82da2b8596009169a1361b5`.
