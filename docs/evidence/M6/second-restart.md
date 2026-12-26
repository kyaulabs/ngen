# Two planned stops in one encounter

On 2026-12-26 the same two authenticated pilots rejoined at ticks 2 and 3. Between stops, both flew under fresh control. A projectile hit the rival and the rival returned fire in self-defense. The second checkpoint preserved both hits and the pending collateral strike. **The launcher did not resume the earlier checkpoint after either pilot acted.**

| Tick | [Linux loopback rehearsal](../../../tests/encounter_loopback.cpp) |
|---|---|
| 2 | Instance 11 handed off the pending attack. The [launcher survived source loss](launcher-recovery.md), confirmed storage and [reaped instance 12 before admission](startup-retry.md). Instance 13 restored both pilots. |
| 3 | Both pilots applied sequence 1. Each had 80 hull after the primary hit and defense. The bystander still had 100. One crime, a police dispatch at tick 2 and the reserved collateral hit remained. Instance 13 stopped and provided a new checkpoint. |
| 3 after restore | Instance 14 verified the same combat state and [active ship and station contacts](contact-restart.md). Both pilots recovered their exact positions, rotations and linear and angular velocities. They rejected leases from 11 and 13 and controls marked with abandoned instance 12. |
| 4 | Both pilots applied fresh sequence 1 again. The bystander lost 20 hull once. The second crime named the original attacker and projectile. |
| 302 / 542 | Police arrived and destroyed the attacker on the original schedule. The rival and bystander still had 80 hull. Exactly two crimes remained. |

Each terminal stop used a separate private directory. The supervisor kept the completed tick and verified digest independently of storage and required a different digest at the second stop. Both publications exercised the [four storage faults](checkpoint-publication.md#what-survived). The launcher required confirmation and reaped the source before starting the next authority. The first directory was removed before instance 14 started. Failure after admission does not authorize rollback.

The [PostgreSQL rehearsal](../../../tests/pilot_restart.py) restarted the database after each source exit. Retrying fill 711 and transfer 712 returned the original receipts, with two units still for sale at four each, unchanged inventories and balances 91/44. The journal still held exactly those two payments after tick 4. These are separate durable operations, not an atomic flight and ledger save.

## Verification

Run `net_sessions` in the [isolated transport build](pilot-restart.md#reproduce) and the [combined rehearsal](encounter-restart.md#verification). The one-stop controls remain. The two-stop case extends the before-write source interruption.

- The previous rehearsal exited without `stopped 3`; the old server also rejected the second maintenance request. Both checks now pass. The [file helper](../../../tests/sdk_consumer/maintenance.hpp) makes the failed-open branch explicit for static analysis. All 74 publication assertions passed before and after that change.
- Linux x86-64 Clang 23.1.4 Release passed 26/26 CTests, 4/4 relocated SDK checks and both PostgreSQL 18.7 rehearsals. Clang 23.1.7 ASan/UBSan with leak detection passed seven selected tests and the two-pilot rehearsal. The database and persistence probe were not instrumented. Separate static review found no blocker and did not run tests.

This is a bounded same-executable reference with a surviving trusted launcher and storage. It does not recover an unexpected loss after admission, transfer a live owner, establish host-loss recovery or integrate Nullfield. The installed SDK, wire protocol and checkpoint formats are unchanged.
