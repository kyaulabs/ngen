# M7-F lawless faction outpost

[Issue #33](https://github.com/kyaulabs/ngen/issues/33) models one NPC outpost in one lawless sector. The owner chose **operational control**, not a sector deed. A group keeps its sector and station titles and its station's existing access grant. The protected starter sector stays under NPC jurisdiction and cannot host this fixture.

`game/factions/outpost.*` passes the durable phase and one observation to a bounded first-party Lua rule. The result is a proposal: hold, produce, establish or withdraw. Hold writes nothing. Only a trusted authority may report the loss of the outpost. Migration `006_faction.sql` validates the proposal against current state and the expected version, commits its receipt with the transition, and returns the same receipt on a matching retry. Actor attribution, event provenance and transaction commit belong to the host. There is no SQL access from Lua and no direct public client command.

| Version | State | Career contract |
|---|---|---|
| 0 | Waiting for three available station ore | None |
| 1 | Supplying one existing manufacturing job | None |
| 2 | Established after the job issues one part | Patrol |
| 3 | Lost; the consumed part is not returned | Relief patrol |

The production order uses the existing manufacturing lock and reserves ore once. Establishment commits the one output to the outpost; the manufacturing output row stays as issuance history. There is no other part-consuming path in this fixture. The career authority associates the authored recruit's PvE result with the contract version. A loss earns nothing. An unclaimed patrol result delivered after loss is stale. A clear of the active relief patrol gets one nontransferable commendation, not ore or GameCredit. Repeated completion of the same awarded contract returns its original receipt. A failed or stale report does not consume the active contract.

The Lua and encounter process is separate from private PostgreSQL. The fixture drives the existing native Survey encounter through its audited victory/loss paths; it is not a player session, integrated game UI, live NPC battle, or proof that a production authority verifies client claims. It is intentionally limited to one outpost, one recruit, one supply job and one expansion followed by one loss. No retrying faction scheduler, arbitrary expansion, property transfer, separate backup/restore for faction state or live Nullfield adoption is included. ADRs [0010](../../adr/0010-transactional-persistence.md) and [0013](../../adr/0013-bounded-gameplay-scripting.md) remain Proposed.

## Verify

Use the [pinned Linux toolchain](../../build-toolchain.md), the [Lua 5.5.1 build](../M5/quest-rule-boundary.md), and the [private PostgreSQL build](durable-transfer.md#verify-the-checkpoint). `PKG_CONFIG_PATH` locates the Lua 5.5.1 package file; `PG_BIN` points to PostgreSQL 18.7's `bin` directory.

```sh
sh tools/prepare.sh release
sh tools/prepare.sh persistence-release
cmake --preset release -DNGEN_BUILD_QUEST_SCRIPT=ON
cmake --preset persistence-release -DNGEN_POSTGRES_BIN="$PG_BIN"
cmake --build --preset release --target faction_rule_probe
cmake --build --preset persistence-release --target durable_transfer_probe
unshare --user --map-current-user --net python3 -B tests/faction_outpost.py \
  build/release/faction_rule_probe build/persistence-release/durable_transfer_probe \
  "$PG_BIN" server/persistence/migrations
```

The first composition run failed with `AssertionError: durable faction outpost is missing`. Five final Release runs each refused protected placement and premature establishment, observed ore shortage then reservation, and disconnected a session before its installation committed. Restart preserved the original supply job. Two competing installation keys yielded one `ok` and one `stale`; eight matching retries agreed. After territory loss, eight concurrent relief completions produced one row, and reboot replay kept it once. Property capture and GameCredit balances matched their opening values. Restricted roles could not cross the strategic/career write boundary or update the outpost table.

Pinned Clang 23.1.4 passed 13/13 quest-enabled Release and 14/14 independent persistence CTests. Clang 23.1.5 non-PIE ASan/UBSan/LSan passed the two focused Lua/Survey CTests and the composition drill with instrumented C++ probes. PostgreSQL and uninstrumented dependency libraries are not covered by that claim. Local format, scoped clang-tidy, actionlint and 19 release policy tests passed. No integrated B6, host-loss durability, or human gameplay acceptance is claimed.
