# B6 transaction and recovery review

**PASS for transaction and recovery correctness.** On 2026-12-13 a separate Pi session (`openai-codex/gpt-6.2-astra`) reviewed [commit `7953fd7`](https://github.com/kyaulabs/ngen/commit/7953fd70e84a27e1fa9519c7e040fdec8f3c1c7b), tree `510beb3a930239f63b61b4fb1254c594ed85be28`. The reviewer reported: “I found no blocking contradiction under the documented trusted-authority, operation-ID, provisioning and same-storage assumptions.”

The reviewer received 52 tracked files: [ADR 0010](../../adr/0010-transactional-persistence.md), the ledger and worker, migrations 001–008, recovery tooling, native factory and faction code, the corresponding fixtures and M7 evidence. This was an independent source and evidence review with tools disabled, not a test rerun, human sign-off or GitHub approval. The original report's SHA-256 is `46373f9380ba4eda4e5299109c4b0df7cc0df8dff293a43531939612a0606e82`.

| Area | Basis for the recommendation |
|---|---|
| [Transfers and notifications](durable-transfer.md) | Operation and account locks order competing writes. Balances, journal and outbox commit together. Redelivery cannot credit the balance again, and acknowledgment requires the inbox effect. |
| [Stock and vessel loss](durable-wrecks.md) | Fills, cargo, production and salvage serialize on station state. Buy holds remain funded, a job issues one part, and salvage empties the source wreck in the same transaction that credits the live vessel. |
| [Property](durable-property.md) and [factions](faction-outpost.md) | Extraction checks the grant and version before issuing finite resources. Property restore replays the catalog and checks receipts. The outpost uses a committed job and allows one reward per eligible contract version. Native detail and Lua proposals do not issue independent rewards. |
| [Worker outage](economy-worker.md) | The 64 slots include active work and unread replies. A lost commit response suspends dispatch. The outage drill observed one uncertain payment, 63 unavailable results and one payment after exact reconciliation. |
| [Recovery](economy-pitr.md) | Portable market import does not pay fills again. Mixed recovery instead used read-only WAL replay at a named target. All 26 tables matched and the later payment was absent. |
| [Corpus and crash matrix](economy-corpus.md) | Receipt comparison and commit-ordered balance reconstruction covered 1,088,615 first commits. The separate matrix interrupted 25 commands on each side of commit. The full corpus predates the queue and does not establish a million-command worker run. |

The reviewer noted that [portable market recovery](portable-market-recovery.md) checks aggregate stock and the audit prefix, not each actor's opening holdings. Use a trusted, verified artifact pair. Keep operation IDs distinct across command kinds, suspend control during unresolved loss and never use a historical receipt as fresh authorization. The review does not establish host-loss durability or writer promotion.

The reviewer checked the [latency protocol](economy-latency.md), not a host result. Scheduled arrival through owner receipt includes dispatch lag and queueing. Review all six reserved-host trials separately before recording an integrated M7 verdict. [Step 36](../../planning/execution-order.md#current-position) remains blocked.
