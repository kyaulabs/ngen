# M7-G durable property rights

[Issue #71](https://github.com/kyaulabs/ngen/issues/71) adds a bounded PostgreSQL registry for stations, planets, moons and sectors. It does not add a gameplay endpoint, change the flight SDK, or claim integrated M7 acceptance.

## Title, rights and jurisdiction

`server/persistence/migrations/003_property.sql` adds `ngen_property_v1` without modifying the GameCredit ledger or its recovery stream. An owner seeds principals (individual, group or NPC) and the parcel catalog before admitting commands. The parent links describe containment, not ownership. An NPC registrar awards an unowned title; the current owner can transfer it. Neither operation changes child titles, grants, stock, or sector jurisdiction. A protected sector's title stays with its NPC registrar. There is no command that changes the protected flag or the registrar.

A current title owner can issue or revoke an `access` or `resource` grant. Each `(asset, subject, kind)` has its own version; a revoked row retains its version. Access does not confer extraction. Extraction needs an active resource grant even for an owner; it decrements that parcel's finite stock and records an issue in the receipt. Grants survive title transfer and remain active until explicit revocation. There is no wall-clock lease, restocking, resource inventory or law-enforcement system in this slice. The host must use the access rows when deciding whether to admit gameplay, and must keep the protected start path separate from private facility grants.

## Command boundary

The trusted authority binds the authenticated actor, resolves group or NPC authority outside SQL, and calls `ngen_property_v1.apply(operation, actor, asset, action, version, subject, kind, amount)` with bound parameters. Clients do not connect to PostgreSQL. Grant the worker schema `USAGE` and `EXECUTE` on `apply(bigint,bigint,bigint,text,bigint,bigint,text,bigint)` only. Add read-only grants on `entitlement` and the required parcel columns if the host needs to inspect rights or titles. The worker does not own the schema, write tables directly, edit the catalog, or run capture/restore.

| Action | Actor | Expected version | Set these remaining arguments; pass `NULL` for the others |
|---|---|---|---|
| `claim` | NPC registrar | `0` (unowned) | `subject`: new owner |
| `transfer` | Current owner | Title version | `subject`: new owner |
| `grant` / `revoke` | Current owner | Grant version (`0` if absent) | `subject`: recipient, `kind`: `access` or `resource` |
| `extract` | Resource grantee | Resource grant version | `amount`: positive integral units |

Use a short transaction with bounded lock/statement timeouts and synchronous commit. Publish success only after commit, outside the simulation tick. If commit is uncertain, resubmit the same request and operation ID. Matching successful retries return the original receipt even after a title transfer or revocation; a changed request with the same ID conflicts, and a different actor gets no copy of the receipt. Refusals do not consume an operation ID or move stock. The registry row lock serializes changes and makes the audit cursor follow commit order, independently of the retry ID. After 4,096 committed commands, new commands return `capacity`, but existing receipts remain replayable. There is no audit eviction or claim of a production throughput budget.

## Restore drill

Use PostgreSQL 18.7 on an owned Unix socket. Apply the property migration to the source (after the ledger migrations when using both) and to a separate empty staging database. Keep gameplay stopped on staging; verify artifact provenance and checksums before import. As the schema owner, run:

```sh
umask 077
python3 tools/ledger_recovery.py --psql "$PG_BIN/psql" --socket "$SOCKET" --role "$OWNER" \
  --database source_fixture property-checkpoint > property.json
python3 tools/ledger_recovery.py --psql "$PG_BIN/psql" --socket "$SOCKET" --role "$OWNER" \
  --database staging_fixture property-restore property.json
```

The artifact contains the original seed catalog and the full ordered command audit up to one statement snapshot. The tool accepts up to 4 MiB; each of the principal, parcel and history arrays is limited to 4,096 records. Verify the seeded catalog is within these bounds before admitting writes. Staging recomputes title, grants, and stock from the seed; each recomputed receipt and cursor must match. Any mismatch rolls back everything. Do not distribute replay results as live resource awards. A property cut is independent of the [GameCredit checkpoint and tail](portable-recovery.md); no shared cursor, simultaneous world cut, live failover, or writer promotion is implied. Replay checks consistency, not the authenticity of a jointly altered catalog and audit.

## Verified

The PostgreSQL fixture ran all three migrations and retained the original GameCredit receipt and cursor. Separate connections raced two claims, two transfers, competing extractions, and eight identical retries. Exactly one claim and one competing transfer succeeded. Duplicate attempts issued eight units only once; two subsequent three-unit attempts against four remaining units yielded one success and one refusal, leaving one unit. The test verified access alone could not extract, grants survived transfer, a former owner could not revoke, and an immediate PostgreSQL restart preserved receipts.

The staged cut kept the same title version, one remaining unit, one audit entry for the retried issue, two revoked grants, and one active access grant. A bad final receipt left staging empty. Red tests reproduced admission past the restore budget and two incompatible zero-event baselines committing under an old Repeatable Read snapshot. Both now fail closed. At capacity the cut remains exportable and the original receipt replayable.

Pinned Clang 23.1.4 Release passed 12/12 CTests, with five additional successful `durable_property` repetitions, all in a private network namespace. The three persistence CTests passed again with the C++ ledger probe built under non-PIE ASan/UBSan/LSan. PostgreSQL, the SQL functions and locked dependency binaries were not sanitizer-instrumented.
