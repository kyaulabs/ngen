# M7 persistence and economy acceptance

**Accepted on 2026-12-14 for the bounded B6 fixture.** The highest of six p95s was 14.270 ms against 100 ms. The separate [correctness run](economy-corpus.md) accounted for more than one million first commits. This clears the M7 entry requirement for [M8-A](https://github.com/kyaulabs/ngen/issues/34).

## Correctness and recovery

- [Transfers](durable-transfer.md), [station orders](atomic-station-market.md), [loss and salvage](durable-wrecks.md) and [offline production](offline-manufacturing.md) commit receipts with the state they change. [Property](durable-property.md) separates title from revocable rights. [Factory activation](factory-activation.md) retains durable identities, and [faction control](faction-outpost.md) changes neither title nor jurisdiction.
- The [seeded corpus](economy-corpus.md) reconstructed **1,088,615 first commits** from 1,176,000 first attempts. It counted 87,385 expected refusals and 3,500 exact retries separately. The checks found no unexplained imbalance, negative player balance, duplicate item or repeated reward. The full run predates the queue. The separate crash matrix interrupted 25 commands on both sides of commit, plus distinct transfer, delivery and acknowledgment drills.
- [Physical recovery](economy-pitr.md) matched all 26 fixture tables at the named WAL target in read-only staging and excluded a later payment. [Portable recovery](portable-recovery.md) retains the saved pose tick. Nullfield's [35a handoff](https://github.com/kyaulabs/ngen/issues/133#issuecomment-7601359518) tested the narrower [market and ledger pair](portable-market-recovery.md), not the mixed physical restore.
- The [64-slot worker](economy-worker.md) kept database waits off simulation ticks during a stalled commit and shutdown. The [independent transaction review](transaction-review.md) found no blocking contradiction under the documented caller and same-storage assumptions. [CI on the measured revision](https://github.com/kyaulabs/ngen/actions/runs/49049601225) passed all four jobs.

## Reserved-host measurement

The owner reserved a separate Linux VM on 2026-12-14. The [B6 schedule](economy-latency.md) ran from 10:31:57 to 11:05:24 UTC, exit 0. Each trial offered **100 commands/s** for 30 seconds of warmup and 300 seconds of measurement. No schedule or trial was pooled. Times below are milliseconds from scheduled arrival to receipt after commit. Depth includes the active transaction and unread results per worker.

| Workers | Trial | p50 | p95 | p99 | Maximum | Max dispatch lag | Depth |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 5.740 | 10.429 | 11.834 | 86.843 | 1.158 | 9 |
| 1 | 2 | 5.654 | 10.630 | 11.984 | 86.709 | 0.915 | 9 |
| 1 | 3 | 5.657 | 10.718 | 12.229 | 93.181 | 2.225 | 10 |
| 2 | 1 | 8.284 | 13.907 | 15.698 | 87.773 | 0.849 | 5 |
| 2 | 2 | 8.620 | 14.219 | 16.189 | 87.204 | 0.899 | 5 |
| 2 | 3 | 8.622 | 14.270 | 16.256 | 93.619 | 1.249 | 5 |

All six p95 values were below **100 ms**. The p95 ranges spanned 0.290 ms for single arrivals and 0.364 ms for paired arrivals. None of the 180,000 measured commands exceeded 100 ms. There were no workload refusals or retries. Each cluster logged two expected setup errors when portable capture refused enrolled ships. Those negative controls preceded timing. All six post-run state checks passed.

A second calculation on the reserved host checked all 198,000 rows, including 18,000 warmup rows. It verified SHA-256 hashes, sequence and lane order, timestamps, outstanding depth, nearest-rank percentiles, maxima and p95 ranges against the [unaltered report](economy-latency-results.json) (SHA-256 `7e9ca64a35ab14d67ad486397c758f2670c11976fffb4fe87c7edc66aff6b658`). Raw CSVs, server logs, settings and the host record remain private alongside the report. Probe high-water RSS ranged from 7,060 to 7,244 KiB. This excludes PostgreSQL and is not an allocation count.

## Environment and limits

- [Source `7953fd7`](https://github.com/kyaulabs/ngen/commit/7953fd70e84a27e1fa9519c7e040fdec8f3c1c7b), tree `510beb3a930239f63b61b4fb1254c594ed85be28`. The clean Linux x86-64 build used Clang 23.1.4, C++20, libstdc++, `-O3 -DNDEBUG`, no sanitizers and `conan-persistence.lock` (SHA-256 `94ca6d4e41a5c44b3f78101c50ea9c54189806c22facc0366f04c5b943f813b2`). Only the prepared probe, fixture inputs and PostgreSQL runtime ran on the reserved host. The measured probe hash is in the report.
- QEMU, Linux 7.2.10-hardened1-3-hardened, Xeon E3-12xx v2 guest CPU, eight vCPUs and about 16 GiB guest RAM. Docker 29.9.2, cgroup v2, CPUs 0–7 without a CPU quota, 6 GiB memory limit, no container swap, 128 PID limit. Two existing services were idle at preflight. Guest samples during the run showed no swap I/O or reported steal time. Physical clock, power and thermal telemetry were unavailable. No GPU was involved.
- The non-root container used a read-only root and inputs, no network, Python 3.14.11 and PostgreSQL 18.7. Image ID `sha256:34b6a9b2a652f4667d985698a9f1affe7ececa0c71b3e6ae72a9f8a9bad237b0`. Docker network isolation replaced the runbook's outer network namespace. Both the injected-delay smoke and the unmodified `--full` driver ran in this environment. Only the latter supplied timings.
- Each fresh cluster used a local Unix socket and a disk-backed ext4 bind mount for data and WAL, not the container layer or tmpfs. The guest reported a virtual disk with write-back caching. `fsync`, synchronous commit and full-page writes were on, with `fdatasync` WAL sync, 128 MiB shared buffers and a 300 s checkpoint timeout. The physical storage and power-loss behavior behind the VM were not tested.

## Independent assessment

After the measurements, a fresh Pi session (`openai-codex/gpt-6.2-astra`) concluded: “PASS — the bounded M7/B6 gate merits acceptance.” It compared the criteria with the ledger and worker, migrations 001–008, drivers, fixtures, evidence, six-run JSON and secondary calculation. It did not execute tests, inspect private traces or observe the reservation. This was an independent agent recommendation, not human sign-off or formal PR approval. Report SHA-256: `e050433de3c869a60ea5c67e3c9ddbc3f18393bef883e12dd46bd982a65e04f5`.

This covers bounded, same-host worker service and recovery on surviving storage. It does not establish external notification delivery, host-loss durability, failover, end-to-end game or network latency, or production capacity. The offline game and installed SDK still do not require PostgreSQL. [ADR 0010](../../adr/0010-transactional-persistence.md) remains Proposed.
