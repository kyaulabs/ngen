# M7-A durable GameCredit transfer

[Issue #28](https://github.com/kyaulabs/ngen/issues/28) covers one closed-loop GameCredit transfer. Its PostgreSQL adapter is opt-in, server-side only, and synchronous on a caller-owned persistence worker. No SQL runs in flight or rule ticks; the base, offline and installed SDK targets do not link it. This checkpoint does not wire transfers into Nullfield, add production database provisioning, start markets or add settlement. [ADR 0010](../../adr/0010-transactional-persistence.md) remains Proposed for the wider design.

The trusted server supplies the actor separately from the request. The first committed request binds its operation ID to the full canonical tuple (actor, debit account, credit account, signed integer subunits). A matching retry returns the stored balances from that receipt, not current balances. Another actor cannot read it, and a different request from the same actor conflicts. Rejected requests do not reserve operation IDs. Database connection configuration and credentials belong to the trusted worker, not to game input.

## Transaction and outbox

Apply `server/persistence/migrations/001_ledger.sql` once to an owned database. Provision accounts separately. The transfer worker must be the only application writing balances and journal entries; operations in this slice cannot change account owners. See the test fixture for a role with column-level balance updates and no schema ownership, journal updates, deletes, or account provisioning rights. This is not protection against a database administrator or a compromised worker. Do not route arbitrary client input to the internal relay methods.

At `READ COMMITTED`, a transaction-scoped advisory lock reserves the operation's negative key, so a retrier reads the previous commit before checking funds. Negatives in the one-key PostgreSQL advisory lock namespace are reserved for this adapter in its database. Lock the two existing account rows in ascending ID order. Check debit ownership, available funds and credit overflow before updating either row. A single journal row represents `-amount` and `+amount`, so the postings balance by construction. Both balances, the journal receipt and an outbox row commit in one SQL transaction. Only committed success returns a receipt. Each API call makes one attempt with lock and statement timeouts; a loss during commit returns uncertain, not a failed or successful transfer. Reopen and retry the exact tuple when the outcome is uncertain. Do not invent a replacement operation ID.

The relay reads a pending credit notice. In a separate transaction the consumer checks the notice against the journal and records one durable recipient notification in the inbox under that operation ID. It does not change the balance again. Only after that record commits can acknowledgment mark the outbox delivered. A crash can repeat delivery, not its business effect; this does not promise exactly-once message transport. A missing database suspends value mutations. Operation receipts, outbox acknowledgments and notifications are retained; retention and external delivery are outside this checkpoint.

## Verify the checkpoint

Use the [pinned Linux toolchain](../../build-toolchain.md), `bison`, `flex`, a C compiler, `make`, and `unshare` with user and network namespaces. Run as an unprivileged user. `prepare_postgres.sh` verifies and builds PostgreSQL 18.7 under the requested new directory; it does not install or start a system service. The older planning candidate was 18.6; this check uses the measured patch version only. The separate Conan lock adds libpqxx 8.0.2, libpq 17.11 and their dependencies to the optional client graph. The profile disables ambient GSSAPI/PAM and other undeclared host integrations without changing the default lock.

```sh
sh tools/prepare.sh persistence-release
sh tools/prepare_postgres.sh "$PWD/build/m7-postgres-18.7"
cmake --preset persistence-release -DNGEN_POSTGRES_BIN="$PWD/build/m7-postgres-18.7/prefix/bin"
cmake --build --preset persistence-release
unshare --user --map-current-user --net ctest --preset persistence-release
```

The first native test failed because no transfer committed; the outbox test then failed because no committed notice was exposed. The corrected CTest uses a new private socket-only cluster (`fsync` on; worker transactions use synchronous commit). It verifies exact receipts, cross-actor refusal, changed requests, insufficient funds and overflow. Eight concurrent copies commit once; two competing debits that would overdraw together yield one success. An external observer sees rollback after killing the worker and backend inside a deferred commit trigger. Killing after commit and before response preserves the original receipt. The same boundaries are exercised for delivery; killing after acknowledgment, then immediately stopping and restarting PostgreSQL, preserves one notification, its delivered flag, and the receipt. Reconstructing the funded account balances from the journal matches live balances, with their total unchanged.

Linux x86-64: pinned Clang 23.1.4 Release passed 10/10 native CTests. The non-PIE Clang 23.1.5 ASan/UBSan/LSan build passed the private PostgreSQL contract (dependency archives and server not instrumented). Separately, two native Flight/physics tests and two relocated consumers passed with PostgreSQL and libpqxx discovery disabled. Process/cluster crash on the same storage is the durability boundary. This is not a power-loss, host-loss, failover, backup/restore, latency or milestone-wide B6 result.
