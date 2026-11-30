# M5 offline acceptance

**Accepted for the bounded offline Surveyors charter.** The [six implementation tasks](../../planning/milestones.md#m5--complete-the-miniature-offline-universe) are complete. The owner accepted a separate Pi session playing the live window as meeting the independent gameplay and economy review requirement. This was an AI playtest, not a human review or a substitute for formal PR approval.

| Gate | Evidence |
|---|---|
| Saved windowed loop | The [windowed voyage](windowed-voyage.md) exercises live flight, two-system crossings and the berth-gated market. The [saved voyage](saved-voyage.md) records native replay and save-publication checks. |
| One-hour B4 run | The [technical soak](b4-soak-results.md) recorded 782 arrivals and 391 sales/reopens with no invariant failures. The maximum host queue gap was 85.221 ms against the 200 ms budget; market p95 was 1.050 µs against 20 ms; settled RSS did not grow and tracked graphics resources stayed flat. |
| Recorded owner playthrough | Two private clips show onboarding, flight, loss, recovery, salvage, sale and reload. Reload restored checkpoint 8, vessel 2, 27 credits, an empty hold and no new crossing or payout. |
| Independent gameplay and economy | On 2026-11-28 UTC a separate Pi session used flight inputs and panel actions on a fresh save. It played four sorties in the live Linux/Wayland window, without a scripted voyage or CLI progression. Read-only status and historical receipt checks corroborated the outcome. |

The live review alternated loss/recovery and victory, starting with 10 credits and 12 ore in the belt. Each sortie paid a 2-credit departure fee and sold three ore at the station. The first sale paid 19 credits, including one 4-credit charter bonus. Subsequent sales paid 15, so an ordinary victory or recovery netted **13 credits**. A replacement starter had an empty hold and paid nothing; salvage returned only the ore already mined. Loss required extra actions and a replacement vessel but had little lasting cost in this fixture.

Historical sale and recovery requests returned the original receipts (8 and 6); status output stayed byte-identical before and after both retries. After four sales the belt was exhausted and no further sortie was offered. Reload restored revision 22, vessel 3, 66 credits, 12 station ore and an empty hold and wreck, with zero new arrivals. A departure attempt before the ship settled at berth was refused without charging the fee.

The playtest used the same local Release `flight_demo` as the owner recording (SHA-256 `70c00bad3a94a26a7ae1b3720040613a586bd67ad8cfd535d81236e02d6c73a2`, source digest matched to signed `f72c7d2`). It ran at 1280×720 on Intel Iris Xe with Sway/Wayland, muted and network-isolated. Review logs and the charter corroborate these results; the logs, recordings, saves and private assets remain local.

Two non-blocking usability findings carry forward: itemize the ordinary sale and the one-time bonus, and show when the berth has settled and departure is ready. This acceptance covers no live policing, spatial combat or mining, multiplayer, persistent economy or broader balance. The next checkpoint is [the separate-repo offline handoff](https://github.com/kyaulabs/ngen/issues/131) against a pinned NGEN release, before server work.
