# M8-E: security and sovereignty replay

[One encounter](../../../tests/security_replay.py) crossed from lawless to protected space. The victim defended lawfully and still lost the ship. Police destroyed only the aggressor. Three forced restarts of the native owner and PostgreSQL preserved five cases, one sector transfer, one extraction, one independent patrol commendation and two wrecks.

## Investigation record

The host binds the attacking seat (ship 1) to principal 3 and the rival (ship 2) to principal 2. Ship 3 is the bystander. Ship numbers are not database principal IDs. The native manifest supplies system security. Property records do not decide combat legality.

| Simulation tick (60 Hz) | Observed outcome |
|---|---|
| 1–2 | Both pilots entered lawless system 2. The attack reduced the rival's hull from 100 to 80 without a case or dispatch. |
| 3601–3602 | The attacker's departure was refused at 3,599 elapsed ticks. Both returned to protected system 1 at 3,600. |
| 3603 | Direct attack, case 1, immediate dispatch. Lawful defense left attacker/rival hull at 80/60 without a second case. |
| 3604 | Case 2: the attacker ordered a drone chain, then handed the drone to the bystander. |
| 3605 | Primary harm and another direct attack (case 3) left the rival at 20. The sector changed hands during enforcement. Restart after encounter receipt 9. |
| 3606–3607 | Collateral damage to ship 3 (case 4, 80 hull) preceded the last direct hit on ship 2 (case 5, zero hull). Both indirect cases named ship 1 and trace 1. After logout the retired binding and an unissued binding both failed against the live bystander. Restart after receipt 13. |
| 3903–4143 | Police arrived five seconds after dispatch. Four 20-point penalties destroyed the already damaged attacker at nine seconds. Neither victim drew a response. Restart after receipt 15. |
| 5000 | Receipt 16 reproduced the same ordered cases, both drone harm ticks and the bystander's remaining hull. |

The title worker could not resolve the contest, report a patrol clear or delete the encounter log. A former owner could not transfer the captured sector. A stale result could not decide it again. The host supplied a separately verified contest result and patrol clearance, not rewards for player losses.

- Lawless sector 10 passed from principal 3 to 2 at version 2. Station 42 remained with principal 3 at version 1. Protected sector 11 stayed with the NPC registrar and the starter route remained open.
- Operation 704 issued five of twelve station units. Retry returned its receipt after revocation. A fresh extraction was denied, then stale after regrant at version 3. Seven units remained. Only principal 2 held the version 2 patrol commendation.
- Each destroyed generation produced one wreck. The rival's was empty. The offender's retained two units. Replaying destruction did not move cargo again. The driver compared [26 economy tables](../../../tests/economy_pitr.py) across the first and last restart and retry checks.

## Reproduce

Use Linux with the [pinned build tools](../../build-toolchain.md), private user/network namespaces and no ambient database. From the source root:

```sh
sh tools/prepare_postgres.sh "$PWD/build/security-postgres"
sh tools/prepare.sh flight-release
cmake --preset flight-release
cmake --build --preset flight-release --target police_probe
sh tools/prepare.sh persistence-release
cmake --preset persistence-release -DNGEN_POSTGRES_BIN="$PWD/build/security-postgres/prefix/bin"
cmake --build --preset persistence-release --target durable_transfer_probe
unshare --user --map-current-user --net python3 -B tests/security_replay.py \
  build/flight-release/police_probe build/persistence-release/durable_transfer_probe \
  build/security-postgres/prefix/bin server/persistence/migrations
```

The [old replay check](../../../tests/police_restart.py) accepted one contiguous row after the test deliberately removed the second acknowledged crime. It now compares the row count with the surviving driver's last acknowledgment before checking sequence numbers and replaying every receipt. It detects a missing suffix but cannot repair it. The [probe](../../../tests/police_probe.cpp) previously rejected a hit in lawless space because it expected a crime, and its trace returned only the first case. It now checks the expected verdict and reports all cases in order. Neither change modifies the game rules or a production database.

Linux x86-64, PostgreSQL 18.7, Python 3.14, C++20. Clang 23.1.4 Release passed 23/23 Flight tests with Lua and 22/22 persistence tests in separate configurations. Non-PIE Clang 23.1.5 ASan/UBSan/LSan passed the encounter test and three property/sector/wreck tests. Both configurations passed the five prior restart interruptions and the three new ones. No selected CTests were skipped. The instrumented probe covered native encounter code, not PostgreSQL, Python or the SQL engine. Both new runs produced identical stdout (SHA-256 `60447d1da37f6f5bf7fe02cf323a28a75444b7ed4b0a3a175601de92f3412d05`). Format, scoped clang-tidy, actionlint and 19 release-policy tests passed.

A separate tools-disabled Pi security/game-rule review found no blocking counterexample within this fixture (report SHA-256 `8e2ef9f787a1255324e0be1eac8bf4de3f309d66eb223807ce0fc41acf155a7a`). It was static review, not human sign-off or an independent test run. The driver survives, owns the 16-row test log and supplies trusted outcomes and lifecycle commands. Encounter and economy writes are separate commits. This does not prove recovery after driver or storage loss, protection from a compromised host, live network authorization, Nullfield adoption or the integrated M8 performance gate.
