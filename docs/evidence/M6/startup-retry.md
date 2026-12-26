# Retry before pilot admission

This records the [v0.56.0 reference](https://github.com/kyaulabs/ngen/tree/v0.56.0). The [second planned stop](second-restart.md) extends the retry case after both pilots regain control.

On 2026-12-25 the Linux [two-pilot rehearsal](../../../tests/encounter_loopback.cpp) killed a replacement **after restore but before opening its listener**. The launcher reaped that process and started one more from the same confirmed checkpoint. Both pilots rejoined at tick 2 and applied their first fresh controls at tick 3.

| Authority instance | What happened |
|---|---|
| 11 | The source stopped at tick 2 and handed the full checkpoint to the [surviving launcher](launcher-recovery.md). The source was killed before the first write. The launcher confirmed publication and reaped the source. |
| 12 | The first replacement verified the checkpoint, both contacts, full hulls, the crime and the pending chain attack. It reported readiness and waited on a private socket. The launcher sent `SIGKILL` instead of authorizing admission and required the corresponding `waitpid` status before retrying. |
| 13 | The second replacement read the same file, checked it against the same trusted digest and repeated the restore checks. Only then did the supervisor authorize the listener and provision fresh credentials. |

The checkpoint names instance 11. It cannot tell the launcher that 12 has already been used. Both pilots rejected their old leases and also tested a control with **only** the new lease's authority changed to 12. Neither attempt consumed sequence 1. Reverse-order admission preserved both vessels' motion and the [ship and station contacts](contact-restart.md). The attack and defense at tick 3, collateral at 4, police arrival at 302 and attacker loss at 542 matched the [original timeline](encounter-restart.md#what-happened). Exactly two crimes remained.

The [PostgreSQL rehearsal](../../../tests/pilot_restart.py) waited for `restored 13` before authorizing admission. Before replacement and after both pilots resumed, the journal contained only fill 711 for eight subunits and transfer 712 for one. Balances stayed 91/44. The database and checkpoint are still separate; neither replacement bills during restore.

Only the first, deliberately interrupted startup can retry. After the launcher releases a candidate, it cannot assume that no pilot acted. A failure then aborts the rehearsal rather than rewinding the encounter. This is not automatic failover, launcher or host recovery, cross-build restore, live migration or Nullfield integration. The installed SDK and checkpoint format are unchanged.

## Verification

Run `net_sessions` in the [isolated transport build](pilot-restart.md#reproduce) and the [combined rehearsal](encounter-restart.md#verification). The orderly and interrupted-publication controls still resume on instance 12. The source-loss-before-write case adds the failed startup.

- Killing the only replacement originally ended the session. Reusing 12 on retry then accepted the abandoned instance for both pilots. The external rehearsal also caught the missing `restored 13` barrier.
- Linux x86-64 Clang 23.1.4 Release passed 26/26 CTests, 4/4 relocated SDK checks and both PostgreSQL 18.7 rehearsals. Clang 23.1.7 ASan/UBSan with leak detection passed seven selected CTests and the two-pilot rehearsal. The database and persistence probe were not instrumented. Separate static review found no blocker and did not run tests.
