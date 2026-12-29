# Recovering a two-pilot encounter after server death

The [Linux loopback rehearsal in v0.59.0](https://github.com/kyaulabs/ngen/blob/v0.59.0/tests/encounter_loopback.cpp) recovered both pilots at tick 3 after six separate `SIGKILL` interruptions. No confirmed flight or combat progress was lost in those runs. Three more interruptions with missing or conflicting recovery evidence left the encounter offline. This tests the [server-only loss target](../../planning/simulation-network-persistence.md#server-process-loss) with a surviving trusted launcher, host and storage, not automatic failover.

## What survived

The launcher retained publication 4 for tick-3 flight and publication 5 for the later defense at the same tick. It killed authority 11 without calling `stop()`, verified the signal with `waitpid` and checked for unexpected send reports. Only a matching independently held ticket permitted one replacement. Authority 12 verified the record, contacts and combat state and secured its own initial state before admission. Both pilots reauthenticated in reverse order. Authority 12 denied each old lease and applied sequence 1 under each fresh lease at tick 4.

| Interruption | Retained | Tick-3 sends in order (µs) | Both readmitted (ms) |
|---|---:|---|---:|
| Flight retained, reply withheld | 4 | None | 71.132 |
| First receipt queued, no delivery wait | 4 | 133 | 71.626 |
| First pilot confirmed | 4 | 84, 144 | 49.288 |
| Both pilots confirmed | 4 | 191, 251, 275, 305 | 46.844 |
| Defense retained, reply withheld | 5 | 68, 108, 133, 154 | 67.659 |
| Defender confirmed | 5 | 190, 219, 358, 400; defense 51 | 70.477 |

These are individual local Release observations on 2026-12-27, not latency or downtime guarantees. Flight times start at step completion; defense starts at action completion. The server reported each successful reliable queue operation to the launcher: receipt then snapshot for pilot 7, then the same for pilot 8, then a fixture-only defense marker for pilot 8. The barriers between sends add delay. Queueing does not prove delivery. The receipt-only kill did not wait for either client. The delivered cases checked the actual frames. Readmission runs from the launcher's kill request through both fresh join snapshots, not through the next control.

- Publication 4 restored player/rival/bystander hulls 100/80/100. The rival could still defend. Publication 5 restored 80/80/100 without repeating defense, even when the server never received its acknowledgement. The defender checked the connection for 100 ms during that hold and saw no early marker.
- Both ships' positions, orientations, linear and angular velocities and ship/ship and ship/station contact flags matched a separate uninterrupted physics control from tick 3 through 123. Both received thrust and opposite torques through tick 4, then coasted. The control supplied no recovery data.
- One collateral hit at tick 4 produced the second crime, attributed to the original projectile. Police arrived at 302 and the attacker died at 542. The rival and bystander remained at 80 hull. After tick 4 these were local checks, not additional client confirmations.
- An all-zero ticket representing missing evidence, the genuine earlier flight ticket and the current serial with the earlier digest each produced explicit refusal, no replacement start and a clean launcher exit. The launcher still held its bytes in all three cases; the supervisor did not go silent. The [older maintenance checkpoint](crash-refusal.md) remains ineligible after admission.

## Confirmation boundary

[EncounterAuthority::capture()](../../../apps/server/encounter_authority.hpp) copies the completed state on its owner thread without retiring control. It shares the [native v2 format](contact-restart.md) with terminal `stop()`. Capture alone does not make a result safe to send. Native restore still requires trusted bytes, the same executable, runtime, ordered seats and field. A checksum is not authentication.

The [reference queue](../../../tests/encounter_retention.hpp) allows one record on private `SOCK_SEQPACKET` and one local record with its results. It checks space before mutation. The initial record precedes join snapshots. The shot at tick 2 queues behind flight; the launcher then withholds the shot reply until the server stages tick 3. Only the exact source, serial, tick and digest release the corresponding result. A full queue prevents another change. A failed publication or acknowledgement closes the queue. The supervisor retains the expected ticket separately from the launcher's bytes.

The optional [PostgreSQL rehearsal](../../../tests/pilot_restart.py) dropped both replies after fill 711 and transfer 712 committed. After the confirmed-defense crash and reap, it retried the original requests before permitting replacement. Both receipts matched, the journal contained exactly 711 for eight and 712 for one, balances were 91/44, inventories matched and two units remained listed at four. Both pilots rejoined in 277.329 ms in that Release run, including reconciliation. This is not an atomic ledger and flight transaction.

## Verification

In the [isolated transport build](pilot-restart.md#reproduce), run `net_recovery`, `net_sessions` and `pilot_authority`. For PostgreSQL 18.7 use the [combined command](encounter-restart.md#verification) with `--recovery` instead of `--encounter`. The latter still checks planned stops.

- Linux x86-64 Clang 23.1.4 Release: 27/27 CTests, 4/4 relocated SDK checks. ASan/UBSan with leak detection: 8/8 selected tests. Planned and crash database drills passed with both session builds. PostgreSQL and the persistence probe were not instrumented. The single-pilot planned drill also passed.
- Initial failures exposed terminal capture, a blocked second record, continued publication after a bad reply, no replacement after one pilot confirmed, and missing later-action and reconciliation boundaries. After static review, temporary builds sent defense early, changed control thrust or compared just the recovery serial. Each failed the drill. A 5.5-second pause before readmission failed the former four-second barrier and passed with the bounded database wait. Static recheck passed.
- Separate TSan `[live-cut]` tests passed (60 assertions). **TSan did not pass the network tests.** With `halt_on_error=1`, both `net_sessions` and `net_recovery` stopped at a potential lock-order inversion in GameNetworkingSockets 1.6.1 during connection setup/polling. The prior `c077e0c` session sources reproduced it with the same libraries. `BInitConnection` takes the table lock for a new connection; lookup uses the reverse order with a timed `TryLock`. No deadlock was observed, and no warning was suppressed.

The queue, interruption barriers, marker and replacement policy are test fixtures. This is not a live game service, cross-build save, launcher or host recovery, or M10/M13 acceptance. The installed SDK and pilot protocol are unchanged.

## Defense still queued on the server

Two additional `net_recovery` runs stopped at **11:4**. The launcher held tick-3 flight without replying. The server staged the rival's defense in its second slot, saw the attacker's hull fall to 80 and refused another step. Neither pilot received a result during a 100 ms check. The launcher received no defense record or send report before it reaped the server.

Both runs restored hulls **100/80/100** at tick 3. The original projectile still hit the bystander once at tick 4, and police arrived at 302. Only the rival's fresh scripted choice after rejoining changed the outcome:

| Choice | Attacker hull at tick 4 | Attacker lost at tick | Both readmitted (ms) |
|---|---:|---:|---:|
| Defend again | 80 | 542 | 72.488 |
| Hold fire | 100 | 602 | 73.836 |

These are individual local Linux Release observations on 2026-12-29 UTC. Unlike a lost reply for **11:5**, a defense held only by the old server did not survive. Neither case changes the pilot protocol or tests database recovery.

## Two consecutive losses

The [extended rehearsal](../../../tests/encounter_loopback.cpp) keeps the six single-crash cases and kills the first replacement in a separate run. Both pilots stayed in the same encounter. The launcher verified each `SIGKILL` with `waitpid` before starting the next authority.

1. Authority 11 died after both pilots confirmed tick 3, before the defense. Its last publication was **11:4** (authority:serial).
2. Authority 12 restored tick 3 and retained its own initial state. It protected the defense as **12:2** before the defender received the marker. Both pilots applied new controls and received tick 4. One collateral hit left all three hulls at 80. The launcher killed 12 with **12:3** retained.
3. Authority 13 restored tick 4 with the second crime attributed to the original projectile. Both pilots reauthenticated, saw the same motion, tried both dead servers' leases and received denials. Fresh sequence 1 advanced each ship to tick 5. Both decoded snapshots matched the authority. Motion and contacts matched uninterrupted flight from tick 4 through 124, with thrust and opposing torques through tick 5, then coasting. Police still arrived at 302 and destroyed the attacker at 542. Exactly two crimes remained.

In a separate refusal run, the supervisor offered **11:4** after 12 died. Its larger serial did not make it newer. The launcher refused it, started no third authority and exited cleanly.

The [PostgreSQL variant](../../../tests/pilot_restart.py) instead killed 11 **after** confirmed defense (**11:5**). Authority 12 did not fire again. Its second publication (**12:2**) covered tick 4. After each death, before authorizing the next server, the driver retried fill 711 and transfer 712 with their original arguments. Both receipts, the two journal entries, inventory, listing and balances 91/44 matched. PostgreSQL stayed up.

| Local Release run, 2026-12-29 UTC | Flight sends (µs) | Defense send (µs) | Both readmitted (ms) |
|---|---|---:|---:|
| Loopback, 11:4 | 183, 229, 258, 289 | — | 75.446 |
| Loopback, 12:3 | 85, 92, 96, 99 | 161 | 53.572 |
| PostgreSQL, 11:5 | 124, 216, 245, 302 | 54 | 97.276 |
| PostgreSQL, 12:2 | 189, 193, 195, 297 | — | 101.857 |

These are single observations using the clocks above. On 12 the defense preceded flight; on 11 it followed flight. The launcher recorded each successful send separately. Only 11 paused between sends. Database readmission includes reconciliation. No downtime bound follows.

Use the same `net_recovery` and `--recovery` commands above. Linux Release passed 27/27 CTests and selected ASan/UBSan with leak detection passed 8/8. Planned and crash PostgreSQL checks passed with both session builds, without instrumenting the database or persistence probe. Both network TSan tests again stopped at the lock-order warning above. Static review exposed a gap in the client check: a temporary build sent tick-4 velocity in one tick-5 snapshot and passed. Comparing the decoded motion caught the fault. The corrected run and static recheck passed.
