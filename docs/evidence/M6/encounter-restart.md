# Planned restart during a two-pilot encounter

This records the [v0.53.0 reference](https://github.com/kyaulabs/ngen/tree/v0.53.0). The later [shared contact restart](contact-restart.md) replaces its independent flight domains and rejects its v1 encounter files.

On 2026-12-20 two authenticated pilots stopped at tick 2 with a chain projectile pending. After the original server exited, the same clients reconnected in reverse order. Each recovered its own vessel, position, quaternion and both velocities exactly. Both old leases were denied. Both new leases applied sequence 1 at tick 3.

The [server reference](../../../apps/server/encounter_authority.hpp) couples two obstacle-free flight domains to **one** protected-space encounter. They share a clock, combat history and police response, not a collision world. Combat uses the fixed arena rather than flight positions. The bystander is not a third network pilot. This is not a new installed SDK interface, a Nullfield save or an M10/M13 acceptance result.

## What happened

The [loopback rehearsal](../../../tests/encounter_loopback.cpp) used two client processes, one server at a time and a surviving launcher. The listener supplied both identities. The pilots flew and turned in opposite directions. Flight inputs went over authenticated loopback; the host scripted combat through the current leases, not a new wire message.

| Tick | Result |
|---|---|
| 2 | Pilot 7 (vessel 42) attacked pilot 8 (vessel 43). One crime, police dispatched, collateral slot reserved. Neither hit had landed. |
| 2 after restart | No motion or combat time advanced during maintenance. Both pilots retained full hull. The pending attack and its reservation survived. |
| 3 | Pilot 8 lost 20 hull. Return fire cost pilot 7 20 hull and was classified as self-defense, with no police response against pilot 8. |
| 4 | The bystander lost 20 hull. The second case named pilot 7 and the original projectile. |
| 302 / 542 | Police arrived, then destroyed pilot 7 with four 20-point penalties. Pilot 8 and the bystander still had 80 hull each. Exactly two cases remained. |

The [optional PostgreSQL rehearsal](../../../tests/pilot_restart.py) mapped the pilots to actors 1 and 2. A docked fill preceded flight. Before publishing the checkpoint the driver reconciled a transfer whose worker lost the commit reply. After server exit it restarted PostgreSQL 18.7 and checked both receipts before reopening admission. Operations 711 and 712 produced exactly two journal rows for eight and one subunits. Balances were 91/44; two units remained for sale at four each. The encounter came from the flight checkpoint, not a substitute police probe. The database and checkpoint are **not** a single atomic transaction.

## Host contract

- Authorize two distinct identities and vessels in fixed player/rival order. Use one owner thread and a fresh nonzero authority instance per startup. The previous instance is excluded, not a durable ownership fence. Grant only peers from the current authenticated listener. Disconnect cancels queued control, not accepted harm.
- Finish a flight step, including both pilots, before admitting combat at that boundary. Police and pending effects precede new combat. Flight input due on a loss tick can have an applied receipt, but the lost pilot gets no controllable snapshot. Loss retires the flight body. A surviving ship can continue even if both pilots disconnect.
- Stop new work. `stop()` is terminal, even on failure. Retain the returned bytes until storage confirms publication. Keep the expected tick and **latest digest separately** in trusted launcher state. Two valid saves at one tick can differ by an accepted attack. A digest supplied alongside untrusted bytes is not authentication.
- The 560-byte little-endian `NEC` v1 file contains two fixed slots, a count and space for 24 accepted actions in admission order. Each slot holds a [live pilot record](pilot-restart.md) or a loss marker binding the identity, vessel, previous instance and tick. Replay uses the same rules build and original actor, target, source, spread and tick. No network lease, staged thrust, payment, physics handle or replication baseline is replayed.
- The launcher waits for file and directory synchronization and successful source exit. It then validates durable effects and provisions the replacement. [Restore](../../../apps/server/encounter_authority.cpp) verifies the expected artifact and replays the encounter before opening any live seat. Refuse the entire restart on failure. Never substitute a new ship. Only readmit after success. The fixture isolates descriptors, not processes running under the same UID.

This requires trusted surviving storage and exclusive startup. It does not restore interacting contact groups, fighter deployment, dynamic rules, wreck inventories or a host lost in a crash. No downtime target or deployment was tested. The [planned maintenance decision](../../adr/0011-regional-scaling-and-fencing.md#planned-maintenance) is unchanged.

## Verification

Use the [transport build and isolated loopback instructions](pilot-restart.md#reproduce). `pilot_authority` runs the [native cases](../../../tests/encounter_restart.cpp); `net_sessions` runs the process restart without PostgreSQL. For the combined check, build the persistence probe and PostgreSQL as in [security replay](../M8/security-replay.md#reproduce), then run as an unprivileged user:

```sh
unshare --user --map-current-user --net --keep-caps sh -eu -c '
  ip link set lo up
  exec setpriv --ambient-caps=-all --inh-caps=-all --bounding-set=-all "$@"' sh \
  python3 -B -W error tests/pilot_restart.py --encounter \
  build/transport-release/net_sessions_tests build/persistence-release/durable_transfer_probe \
  build/security-postgres/prefix/bin server/persistence/migrations
```

Two independent flight saves initially restored motion but no crime. A tick-only check also admitted an earlier save without the attack. The native cases now reject those outcomes, wrong seats, reused authority, stale control, bad lengths and a changed bit in every byte. They also restart between hits, after arrival and after either or both ships are lost.

Separate static review found that a destroyed ship could drift beyond the native position limit and close the survivor's authority. The regression reproduced this after tick 600,500. With the lost flight retired, the survivor reached tick 602,000 and restarted again. Static recheck passed (`edef0eb054e03a721c8a26fe06b40bd6a958cae6c98e21b933139680c6e81a48`); this was not independent execution.

Linux x86-64, Clang 23.1.4 Release: 26/26 transport-configuration CTests, 4/4 relocated SDK tests and both database rehearsals passed. Clang 23.1.5 ASan/UBSan with leak detection passed five focused native tests and the two-pilot rehearsal. The persistence probe and database were not instrumented. No new dependency or performance measurement.
