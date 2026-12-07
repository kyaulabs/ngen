# M7-B portable checkpoint and recovery

[Issue #29](https://github.com/kyaulabs/ngen/issues/29) verifies a portable logical checkpoint and committed suffix, not PostgreSQL physical backup or WAL/PITR. The fixture restores a saved vessel position and its tick, plus later GameCredit effects, into an empty private PostgreSQL staging database. It does not recreate a live physics body or wire recovery into Nullfield. [ADR 0010](../../adr/0010-transactional-persistence.md) remains Proposed for the full persistence and recovery design.

## What a cut contains

The first migration owns balances, journal receipts, the outbox, and the recipient inbox. `002_recovery.sql` adds a stream ID and cursor. Transfer, delivery and acknowledgment advance the cursor in their original SQL transaction. The row lock on the cursor lasts through commit; distinct operations cannot allocate a later cursor while an earlier transaction remains open. Rollback does not consume a cursor. Operation IDs remain unordered retry keys. A replay that makes no new business change does not append an event.

A `ngen-checkpoint-1` artifact contains a stable ledger read and one vessel's position in integer millimetres at a supplied tick. Callers must select that sample at their own completed-tick barrier; the adapter does not synchronize a live simulation to SQL. A `ngen-tail-1` artifact names the same stream, its starting cursor and inclusive final cursor, and includes committed events only. Durable replay advances balances and delivery state, not the saved simulation tick. At most 4,096 records per checkpoint table and 4,096 tail events are allowed; the CLI admits regular files up to 4 MiB each. A limit requires a new cut or a different recovery design; there is no unattended archival or pruning here.

## Stage and restore

Use PostgreSQL 18.7 and the [verified build setup](durable-transfer.md#verify-the-checkpoint). Run on two owned databases through a private Unix socket. The following commands assume `PG_BIN` points to the pinned binaries, `SOCKET` to a private socket directory, `OWNER` to the schema owner, and `source_fixture` and `staging_fixture` to databases created for this exercise. Restrict staging access and leave gameplay stopped. The standard clock-writing worker role must not own the schema or have direct writes to the recovery tables.

```sh
migration=server/persistence/migrations
psql="$PG_BIN/psql"
# Start from a populated v1 source; apply v2 in a maintenance window.
"$psql" -X -v ON_ERROR_STOP=1 -h "$SOCKET" -U "$OWNER" -d source_fixture -f "$migration/002_recovery.sql"
# Run a trusted capture on a completed position sample (tick, vessel, X/Y/Z mm).
python3 tools/ledger_recovery.py --psql "$psql" --socket "$SOCKET" --role "$OWNER" \
  --database source_fixture checkpoint 120 7 -8100 0 22 > checkpoint.json
# Run durable commands on the source, then capture the outcome suffix.
python3 tools/ledger_recovery.py --psql "$psql" --socket "$SOCKET" --role "$OWNER" \
  --database source_fixture tail checkpoint.json > tail.json
"$psql" -X -v ON_ERROR_STOP=1 -h "$SOCKET" -U "$OWNER" -d staging_fixture -f "$migration/001_ledger.sql"
"$psql" -X -v ON_ERROR_STOP=1 -h "$SOCKET" -U "$OWNER" -d staging_fixture -f "$migration/002_recovery.sql"
python3 tools/ledger_recovery.py --psql "$psql" --socket "$SOCKET" --role "$OWNER" \
  --database staging_fixture restore checkpoint.json tail.json
```

Keep the artifacts private and verify their provenance and checksums before restore. Format and stream checks detect mix-ups, not forgery of both artifacts. Treat the successful returned cursor as a staged cut, not a writer promotion. If a migration fails, the transaction leaves the original schema and receipts in place. Restore refuses nonempty staging and rolls back data and trigger changes on any invalid event. If the outcome of a restore is unclear, inspect that staging database before retrying, or recreate **only** the disposable staging database and import the trusted pair. Do not downgrade a live ledger by discarding its cursor or restore over the source. Staging uses its own stream ID and starts from cursor zero; importing history never publishes it a second time. Moving a live writer would need a separate authorization and fencing decision.

## Verified

`ctest --preset persistence-release -R '^(durable_transfer|portable_recovery)$'` ran in a private network namespace. The original regression first failed because the portable contract was missing; the import hardening test also reproduced a blocked read from a FIFO before rejecting it by file type. The restore check ran an actual v1 transfer, deliberately failed a schema upgrade and verified its rollback, then upgraded successfully. An observer captured the same checkpoint while a new transfer's commit was blocked; killing the worker and backend left no cursor gap. A later transfer with a smaller operation ID, plus its delivery and acknowledgment, produced cursors 1–3. Restoring them yielded the saved position at tick 120, the original receipt, a single notification, the correct balances, and the original pending outbox notice. A mismatched stream, unsupported format, missing event, incorrect receipt and late cursor gap were refused. A late failure left staging empty and its triggers enabled. Worker replay after staging returned the original receipt and did not re-emit imported notifications.

Pinned Clang 23.1.4 Release passed all 11 native CTests, and the recovery test passed five successive repetitions. Both PostgreSQL tests passed with a non-PIE Clang 23.1.5 ASan/UBSan/LSan worker build; PostgreSQL and locked dependencies were not instrumented. The shared cursor deliberately serializes durable commit ordering; this checkpoint does not claim a latency budget or integrated B6 result. It does not prove physical backup, a full-world restore, failover, or host-loss durability.
