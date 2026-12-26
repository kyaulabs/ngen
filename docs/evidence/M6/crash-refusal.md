# Refusing rollback after pilot admission

On 2026-12-26 the [Linux reference launcher](../../../tests/encounter_loopback.cpp) refused to restart from an intact tick-2 checkpoint after both pilots had confirmed tick 3. **The encounter stayed offline.** The rehearsal did not recover the unsaved tick.

The launcher consumes permission to start from a checkpoint **before** authorizing admission. Only a new confirmed publication and source exit can renew that permission. The rehearsal compares three outcomes:

| Interruption | Result |
|---|---|
| [Before admission](startup-retry.md) | Instance 12 verified the checkpoint but never received permission to listen. After reaping 12, the launcher started 13 from tick 2. |
| [Planned stop after admission](second-restart.md) | Instance 13 supplied a new checkpoint at tick 3. Instance 14 restored it and both pilots flew at tick 4. |
| Crash after admission | Instance 13 died at tick 3 before handing off any checkpoint bytes. The launcher refused the original tick and digest. No instance 14 started. |

Both authenticated clients checked their applied receipts and motion snapshots before the supervisor triggered `SIGKILL`. The server had verified the primary hit, self-defense and pending collateral. The launcher required `waitpid` to confirm the signal. When the supervisor resubmitted the original tick and digest, the launcher reread the file and checked its digest before returning zero (no authority) over private IPC. Each candidate reports its own start before loading state, separately from the launcher's restore confirmation. The supervisor required a clean launcher exit with no further reports.

## Verification

Run `net_sessions` in the [isolated transport configuration](pilot-restart.md#reproduce). The original launcher aborted with an invalid IPC report instead of explicitly refusing the request. Separate static review identified two gaps in the first passing test: a digest-only handoff and a candidate started and reaped without forwarding readiness could both go unnoticed. Temporary builds reproduced both gaps. The final rehearsal rejected both faults and a third build that retained startup permission after admission. Static recheck passed.

Linux x86-64 Release passed 26/26 CTests and 4/4 relocated SDK checks. ASan/UBSan with leak detection passed seven selected tests. The [PostgreSQL rehearsal](../../../tests/pilot_restart.py) passed with Release and instrumented session binaries. It exercises the **planned** stops, not the crash. The database and persistence probe were not instrumented.

This check assumes a surviving trusted launcher and storage. It adds no crash recovery, durable ownership fence, live migration or Nullfield integration. The installed SDK, network messages and checkpoint formats are unchanged.
