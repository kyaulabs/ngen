# Interrupted checkpoint publication

This records the [v0.54.1 reference](https://github.com/kyaulabs/ngen/tree/v0.54.1). The later [launcher recovery rehearsal](launcher-recovery.md) moves the retry copy and storage writers to the launcher. The file contract below still applies.

On 2026-12-21 the Linux [two-pilot rehearsal](../../../tests/encounter_loopback.cpp) stopped at tick 2 with both [ship and station contacts](contact-restart.md) active and a chain attack pending. Four storage attempts failed or lacked confirmation. The fifth confirmed the original 8,604 bytes. Neither pilot could rejoin until the old server exited and the replacement verified that checkpoint.

## What survived

The stopped server kept the result of its one terminal `stop()`. The trusted launcher held the expected tick and latest digest independently. After listener shutdown, the launcher authorized each attempt separately. The stopped server reaped each disposable writer before reporting its result.

| Attempt | Fault | Result |
|---|---|---|
| 1 | Injected file sync failure | No final file. The source kept the checkpoint. |
| 2 | Writer killed with `SIGKILL` after file sync, before rename | Only staging remained. The next writer discarded it. |
| 3 | Lost reply after successful directory sync | The complete file was visible but publication was unconfirmed. |
| 4 | Lost reply again | The writer compared every byte, synced the directory again and still could not confirm publication. |
| 5 | No fault | Exact bytes and an acknowledged directory sync allowed the source to exit. |

The launcher waited for successful source exit before provisioning the replacement. Both pilots reauthenticated in reverse order, recovered exact motion and rejected their old leases. Harm and defense occurred at tick 3, collateral at 4, police arrival at 302 and attacker loss at 542. The [PostgreSQL rehearsal](../../../tests/pilot_restart.py) reconciled the lost transfer reply before publication. It still found one fill, one transfer and balances 91/44 after restart. Checkpoint and database commits remain separate.

## File contract

The [fixture](../../../tests/sdk_consumer/maintenance.hpp) uses a fresh private directory for one checkpoint and one writer at a time. It writes `.pilot.pending` with mode `0600`, requires a complete write, file sync and successful close, then uses `renameat2` with `RENAME_NOREPLACE` to publish `pilot`. A retry never restores from staging. It can confirm an existing final file only if it is a regular file owned by the caller with private permissions, one link, the expected size and identical contents. Directory sync must still succeed. A conflicting file or unexpected writer outcome aborts the rehearsal without admitting a replacement.

These are disposable test directories, not a persistent store. The [single-pilot consumer](../../../tests/sdk_consumer/multiplayer.cpp) shares the file helper, not the two-pilot retry sequence. No installed API, wire message or checkpoint format changed. This assumes a surviving launcher, stopped source and trusted local filesystem. It does not cover losing the source before confirmation, a failed `stop()`, permanent I/O errors, hostile same-UID processes, power loss, parent-directory durability or automatic failover. There is no fallback to an older save or fresh ships.

## Verification

Use the [transport build](pilot-restart.md#reproduce), run `./pilot_authority_tests '[publication]'` from the build directory, then run `net_sessions` under CTest in isolated loopback. The [combined rehearsal](encounter-restart.md#verification) adds PostgreSQL.

- The original direct write exposed a partial final file under `RLIMIT_FSIZE`. Early retries failed on abandoned staging and an unconfirmed rename. The [four native cases](../../../tests/encounter_restart.cpp) passed 58 assertions, including truncating the abandoned file after killing and reaping its writer, two real directory-sync refusals via `O_PATH`, a conflicting valid save at the same tick, truncation and both link types.
- Separate static review found that a second failure could discard the only retained copy. The one-retry process failed that regression. Static recheck passed after isolating the writers; it did not execute tests.
- Linux x86-64 Clang 23.1.4 Release passed 26/26 CTests, 4/4 relocated SDK checks and both PostgreSQL 18.7 rehearsals. Clang 23.1.7 ASan/UBSan with leak detection passed seven selected CTests and the two-pilot rehearsal. The database and persistence probe were not instrumented.
