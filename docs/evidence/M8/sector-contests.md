# M8-D: lawless sector contests

Only an occupied **lawless sector** can change hands by force. The [registry](../../../server/persistence/migrations/009_sovereignty.sql) accepts a verified result for the active challenge or the owner's surrender to that challenger. It does not compute the winner. Taking a sector never seizes a station, planet, moon, inventory or grant. Private facilities can still change hands by agreement. Grants survive all title changes until the new owner explicitly revokes them.

## Contract

Apply migration 009 after the [M7-G property registry](../M7/durable-property.md), as the same schema owner. The fixture uses migrations 001–009. The original `ngen_property_v1.apply` still handles registrar awards, voluntary transfers, grants, revocation and extraction. Keep database work outside simulation ticks. Use bound `bigint` arguments, bounded transactions and separate trusted roles with schema `USAGE` and only the required `EXECUTE` grants. Clients never connect to PostgreSQL or supply the actor, registrar or verified outcome.

| Function in `ngen_property_v1` | Caller and effect |
|---|---|
| `challenge(operation, actor, sector, version)` | The title worker binds an authenticated individual or group other than the owner. The first accepted operation ID identifies the contest. A second challenger gets `busy`. |
| `surrender(operation, owner, sector, version, contest)` | The title worker binds the current owner. Title passes directly to the recorded challenger; there is no recipient argument or vacancy. |
| `resolve(operation, registrar, sector, version, contest, winner)` | Only the arbiter reports the independently verified result. The sector registrar must identify the current owner or challenger as winner. A defense closes the contest without changing title. |
| `starter_access(actor, sector)` | The host supplies the protected starter sector from the manifest. A registered individual can use the NPC route independently of private access grants. This gives no facility or extraction rights. |

Never grant the private `contest` function, direct table writes or staging operations to either worker. The registrar is not a contestant credential. The host must verify the result before calling `resolve`; the database verifies its binding, not the combat evidence.

The property head lock orders contests with the existing title and resource history. The latest contest event for that sector and title version determines whether it remains open. A voluntary transfer invalidates the old challenge. A previous defense cannot decide a new challenge at the same version. The first committed title change wins. Reusing an operation with the original arguments returns its saved receipt, not the current owner. A different actor is denied and changed arguments conflict. Never report success before commit.

Migration 009 extends the owner-only `ngen-property-1` replay to handle both ordinary and contest commands. Install 009 on staging before restoring contests. Older readers reject that history. The registry still stops at 4,096 events, including grants and extraction. No slots are reserved for future outcomes: a pending challenge at exhaustion cannot close in this fixture. Do not deploy this as an unbounded title service.

## Evidence

[The private PostgreSQL test](../../../tests/sector_contest.py) used a real competing challenge, a defense, six duplicate winning results, surrender and a race between another result, surrender and voluntary transfer. The sector advanced to version 4 exactly once. Independent station, planet and moon transfers reached version 2. Seven of twelve moon units and two of nine sector units were issued once. A concurrent two-unit fill moved eight subunits and left balances 108/27. The private starter station changed owner and revoked its grant without disabling the NPC route.

Four operations each faced immediate shutdown before and after commit. All eight restarts preserved the expected table contents and exact receipts. A changed historical receipt rolled back the staging restore. A valid restore retained a pending challenge on sector 12, owner 4, version 6. Surrender in staging moved title to challenger 5 at version 7. Seven sector units and five moon units remained. This is local recovery on surviving storage, not live Nullfield adoption, host-loss recovery, surface simulation or integrated M8 acceptance.

```sh
sh tools/prepare_postgres.sh "$PWD/build/sector-postgres"
sh tools/prepare.sh persistence-release
cmake --preset persistence-release -DNGEN_POSTGRES_BIN="$PWD/build/sector-postgres/prefix/bin"
cmake --build --preset persistence-release
unshare --user --map-current-user --net ctest --preset persistence-release \
  --output-on-failure --no-tests=error
```

Linux x86-64, Clang 23.1.4, C++20/libstdc++, CMake 4.4.5, Ninja 1.13.2, Python 3.14 and PostgreSQL 18.7. Release passed 22/22 CTests and five additional sector runs. The pinned compiler lacked the ASan runtime. A separate Clang 23.1.5 non-PIE ASan/UBSan/LSan worker build passed all 13 persistence tests. PostgreSQL and the Python driver were not instrumented. Actionlint and 19 release-policy tests passed.

A separate tools-disabled Pi source review found no blocking defect under the trusted-authority assumptions. It identified the history limit above. This was not a human review or a test rerun. Report SHA-256 `fd7f125b706d144c5fd121265911dae635d43401e84744385b9a0df543b324c8`.
