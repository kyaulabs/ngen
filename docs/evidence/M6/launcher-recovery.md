# Restart after losing the stopped server

This records the [v0.55.0 reference](https://github.com/kyaulabs/ngen/tree/v0.55.0). The later [startup retry](startup-retry.md) also interrupts the first replacement in the before-write case.

On 2026-12-22 the Linux [two-pilot rehearsal](../../../tests/encounter_loopback.cpp) resumed an encounter after the stopped server was killed **before the first write** and, in a separate run, **after rename but before confirmation**. The trusted launcher already held the complete checkpoint. When the sender died after sending only the digest, the launcher refused the handoff.

## Recovery boundary

1. The server finishes tick 2 with a pending chain attack and active [ship and station contacts](contact-restart.md). It calls `stop()` once, closes the listener and sends the digest and 8,604 checkpoint bytes over a private `SOCK_SEQPACKET` socket. These are not client messages.
2. The [host launcher](../../../tests/encounter_handoff.hpp) requires two exact-length packets and verifies the digest before permitting storage. The outer supervisor retains the expected tick and latest digest independently of the file. The source is trusted: a digest cannot authenticate an untrusted sender. An incomplete handoff is not recoverable. Never substitute earlier bytes or new ships.
3. The host launcher keeps the bytes and reaps each disposable writer. All three runs include a file sync failure, a killed writer and two lost directory sync replies. The fifth attempt confirms the original bytes under the [file contract](checkpoint-publication.md#file-contract). The orderly source waits for confirmation. Killing the source either before attempt one or after attempt three no longer loses the retry copy.
4. The launcher requires confirmed publication **and** `waitpid` evidence of an orderly acknowledged exit or `SIGKILL` before starting the replacement. Socket closure alone is insufficient. The replacement verifies the checkpoint against the independently retained digest, roster, field, tick and executable before opening its listener. The authority instance advances from 11 to 12.

In all three runs, both pilots reauthenticated in reverse order, recovered exact motion and both contacts, and could not reuse old leases. Fresh control, primary harm and defense occurred at tick 3, collateral at 4, police arrival at 302 and attacker loss at 542. The rival and bystander retained 80 hull each. Exactly two crimes remained.

The [PostgreSQL rehearsal](../../../tests/pilot_restart.py) uses the before-write interruption. It reconciled a lost transfer reply before allowing storage and checked receipts after database restart before readmission. One fill and one transfer left balances 91/44. The database and encounter checkpoint are not an atomic transaction.

## Verification

Use the [transport build](pilot-restart.md#reproduce). Run `./pilot_authority_tests '[publication]'` in the build directory and `net_sessions` under CTest in isolated loopback. The [combined rehearsal](encounter-restart.md#verification) adds PostgreSQL.

- The old launcher held only the digest and lost the encounter when its source died. A first revision also failed when the source died during retries because it required a successful final notification. The launcher now checks actual exit status after publication.
- A packet one byte too long originally passed because `recv` returned the size of the copied prefix. The [Linux fixture](../../../tests/sdk_consumer/local_process.hpp) now requests the full packet length with `MSG_TRUNC`. The [six publication cases](../../../tests/encounter_restart.cpp) passed 74 assertions, including digest-only death, short and oversized packets and a different valid save at the same tick.
- Linux x86-64 Clang 23.1.4 Release passed 26/26 CTests, 4/4 relocated SDK checks and both PostgreSQL 18.7 rehearsals. Clang 23.1.7 ASan/UBSan with leak detection passed seven selected CTests and the two-pilot rehearsal. The database and persistence probe were not instrumented. Separate static review found no blocker; it did not run the tests.

This is a planned stop with one authority, a surviving launcher and trusted local storage. The orderly source's 12-second acknowledgement timeout covers the entire retry sequence, not three seconds per attempt added together. Timeouts abort the rehearsal; there is no downtime guarantee. This does not recover a running server, lost launcher or host, bypass a failed `stop()`, or provide live migration, cross-build restore or Nullfield integration. No installed API or checkpoint format changed.
