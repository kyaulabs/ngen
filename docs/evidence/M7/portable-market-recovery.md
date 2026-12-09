# Portable station market recovery

Step [35a / #133](https://github.com/kyaulabs/ngen/issues/133) needs the committed fill, not just its payment. The ledger-only restore kept the payment and balances but left the staging market empty; retry returned `denied`. The owner chose to extend portable recovery rather than substitute a database dump. This producer fixture does not complete the Nullfield handoff.

Migration `007_market_recovery.sql` adds an opt-in format and leaves the ledger-only and property formats intact:

| Artifact | Contents |
|---|---|
| `ngen-market-checkpoint-1` | The existing ledger checkpoint and transient vessel pose, the market cursor and audit-prefix fingerprint, and total available plus held stock. |
| `ngen-market-tail-1` | The existing commit-ordered ledger suffix and complete bounded market state read in the **same** end-cut statement. Includes inventory, both listing books, immutable command requests and original receipts. |

A matching tail is required even if captured with no later writes. Restore replays the ledger tail but imports market state at the tail's end; resubmitting the fills would try to pay again. Staging validates the cut, audit prefix, stock conservation, account ownership, cash/stock holds, listing remainders, and the amounts and accounts on each fill's ledger postings. Its market cursor continues from the imported records; its ledger uses a new stream and cursor zero. Imported events do not emit fresh notifications. A late failure rolls back both schemas, the vessel pose and trigger changes. The saved pose and tick remain at the checkpoint, not the tail's end.

Run capture and restore with a trusted database owner and verified artifacts, over an explicitly selected private Unix socket. Fingerprints detect mismatched inputs; they are not signatures or a substitute for source provenance and authenticated checksums. Keep provisioned market actors fixed and use supported commands after seeding. The format permits at most 4,096 records per table and 4,096 ledger events in the suffix; the CLI also limits each artifact to 4 MiB. Capture refuses a source with manufacturing history because it consumes ore outside the market audit. This format does not include property, industry or faction state, live physics, writer promotion, physical backup/PITR, or host-loss guarantees.

## Verify

Build [PostgreSQL 18.7 and the persistence probe](durable-transfer.md#verify-the-checkpoint). Apply migrations through `007_market_recovery.sql` in the source and separate empty staging databases before use. The operator fixes the `--psql`, `--socket` and owner `--role` for every invocation; `--database` names the source for `market-checkpoint TICK VESSEL X_MM Y_MM Z_MM` and `market-tail CHECKPOINT`, and the empty staging target for `market-restore CHECKPOINT TAIL`. Save the capture outputs as the two artifacts; `market-restore` reports the source ledger cursor applied. Use a current physical pose sample only at the trusted caller boundary.

```sh
sh tools/prepare.sh persistence-release
cmake --preset persistence-release -DNGEN_POSTGRES_BIN="$PG_BIN"
cmake --build --preset persistence-release
unshare --user --map-current-user --net ctest --preset persistence-release \
  -R '^market_recovery$' --output-on-failure --no-tests=error
```

The initial test failed with `AssertionError: portable market recovery is missing`. A follow-up test caught an edited fill remainder being accepted; restore now derives each receipt and final listing remainder from ordered requests and checks each fill against its posting. During an uncommitted fill, both captures still saw the old market and ledger; disconnect published neither. The committed station test restored both buy and sell fills, 22 stock units across station/vessel/holds, balances 87/43/45, one delivered and one pending notice, and tick 120. After restart, both fills returned their original receipts. A standalone debit could not spend the restored buy hold; cancellation released the restored sell hold. Mismatched cuts, an edited receipt, manufactured stock and excessive buy holds left staging empty with its capture trigger enabled.

Pinned Clang 23.1.4 Release passed 15/15 CTests, including six private PostgreSQL contracts, and ten extra recovery repetitions. All six contracts passed with the non-PIE Clang 23.1.5 ASan/UBSan/LSan C++ worker probe; PostgreSQL and its SQL are not instrumented by this check. Release policy 19/19, actionlint and staged checks passed. Game staging, independent recovery review and integrated B6 remain open.
