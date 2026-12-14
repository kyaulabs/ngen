# B6 reserved-host latency run

**[All six trials passed](acceptance.md#reserved-host-measurement)** on the owner-reserved Linux x86-64 VM. The [target](../../planning/benchmarks-risks.md) is p95 ≤100 ms at 100 mixed commands/s through the [economy worker](economy-worker.md) and PostgreSQL on one host. Neither CI nor the development laptop is the reference host. The commands below describe a native rerun; the [measured container](acceptance.md#environment-and-limits) used Docker network isolation and disk-backed storage.

## Prepare

Reserve at least 40 minutes after setup. Before measuring, record the host designation, CPU model and effective core quota/affinity, RAM and limits, local disk and write-cache policy, filesystem, OS, power limits, governor, clock and thermal conditions. Record VM topology if applicable. Keep other workloads off the host and prevent suspend. Retain this configuration for all six trials; do not select a host or discard a run based on its speed.

Use the exact [reviewed revision](transaction-review.md), not the older 0.42.0 archive. From a directory on local disk:

```bash
set -euo pipefail
umask 077
revision=7953fd70e84a27e1fa9519c7e040fdec8f3c1c7b
git clone --branch develop --single-branch https://github.com/kyaulabs/ngen.git ngen-b6
cd ngen-b6
git switch --detach "$revision"
```

Keep this runbook open and use the same Bash shell throughout. Follow the [pinned toolchain guide](../../build-toolchain.md). Install `bison`, `flex`, a C compiler, `make`, `curl`, `tar`, `bzip2` and util-linux with `unshare` and `findmnt`. Run as an unprivileged user with user/network namespaces and `/proc` available. Dependency preparation can require network access; the measurement runs offline.

```bash
sh tools/prepare.sh persistence-release
sh tools/prepare_postgres.sh "$PWD/build/m7-postgres-18.7"
pg="$PWD/build/m7-postgres-18.7/prefix/bin"
cmake --preset persistence-release -DNGEN_POSTGRES_BIN="$pg" -DNGEN_SANITIZER=
cmake --build --preset persistence-release --target economy_latency_probe
unshare --user --map-current-user --net ctest --preset persistence-release \
  -R '^economy_latency_smoke$' --no-tests=error -V
```

The smoke test **must detect a slowdown**. It defers the first measured post's commit by 200 ms, then requires a backlog and p95 above 100 ms in both schedules. It runs 20 warmup and 80 measured commands per schedule, discards its traces and does not qualify the host.

## Measure

Continue in the same Bash shell. Put `record` on the reserved local disk with at least 2 GiB free. The example uses `build/`. Check its actual backing device: the runner rejects common memory filesystems, but cannot verify the hardware or reservation. Do not use a RAM disk, network mount or production data directory.

```bash
test "$(git rev-parse HEAD)" = "$revision"
test -z "$(git status --porcelain)"
probe="$PWD/build/persistence-release/economy_latency_probe"
record=$(mktemp -d "$PWD/build/b6-run.XXXXXXXX")
printf 'Private evidence: %s\n' "$record"
{
  date -u
  git rev-parse HEAD 'HEAD^{tree}'
  uname -srm
  LC_ALL=C lscpu
  grep -E '^(MemTotal|SwapTotal):' /proc/meminfo
  grep '^Cpus_allowed_list:' /proc/self/status
  findmnt -no FSTYPE --target "$record"
  clang++ --version
  python3 --version
  "$pg/postgres" --version
  grep -E '^(CMAKE_BUILD_TYPE|NGEN_SANITIZER):' build/persistence-release/CMakeCache.txt
  sha256sum "$probe" "$pg/postgres" conan-persistence.lock profiles/persistence \
    tests/economy_latency.{cpp,py} server/persistence/migrations/*.sql
} > "$record/host.txt"
cp build/persistence-release/compile_commands.json "$record/"
rc=0
unshare --user --map-current-user --net python3 -B tests/economy_latency.py \
  "$probe" "$pg" "$PWD/server/persistence/migrations" --full "$record/trials" \
  2>&1 | tee "$record/run.log" || rc=$?
date -u >> "$record/host.txt"
printf 'exit=%s\n' "$rc" | tee -a "$record/run.log"
test "$rc" -eq 0
```

Each trial starts an empty private PostgreSQL 18.7 cluster with data and WAL under `trials/` and a short private Unix socket under `/tmp`. No listener or external connection string is needed. The fixture provisions migrations 001–008 and stock before timing. It requires `fsync`, `full_page_writes` and synchronous commit. It stops and removes each disposable cluster, retaining its settings, server log and trace.

## Interpret the result

- **One worker:** three trials, one command every 10 ms. **Two workers:** three more trials, a pair due every 20 ms, one per connection. Eight of every ten pairs target the same station lock on both connections. This is offered contention, not a count of observed lock waits. Do not pool schedules or trials.
- Each trial offers 3,000 warmup commands (30 s), then 30,000 measured commands (300 s), with no pause or reset. The fixed 20-command cycle needs no seed: six buy/sell post, partial fill and cancel operations, four cargo moves, two opposing transfers, four factory samples and four vessel loss/recovery/salvage transitions. Factory time is synthetic. Each operation has a fresh ID. Setup, warmup, retries and refusals do not count as measured first commits.
- A successful trial verifies all 33,000 receipts by operation order and checks balances, inventory, closed orders, history counts, journal totals, pending outbox, live generation, empty wrecks and issued parts. There is no retry loop. The first admission failure or transaction refusal stops the run with its sequence and error; missing or inconsistent results also fail. Keep failures, timeouts and outliers. Never treat an incomplete set as a pass.
- Each headerless CSV has `sequence,worker,submitted_ns,received_ns,outstanding`. IDs start at `100000 + sequence`. Times use a monotonic origin after connection setup. For zero-based sequence `i` and worker count `w`, arrival is `(i // w) * w * 10000000` ns. Latency runs from **scheduled arrival to owner receipt after commit**, including late dispatch, queueing and polling. Deadlines never slide with replies. The owner requests sleeps of up to 100 µs with outstanding work. Depth is per worker after admission, including unread completions, capped at 64.
- `trials/results.json` reports nearest-rank p50/p95/p99/max, dispatch lag, depth, last receipt, probe RSS and high-water RSS, trace hashes and the p95 range per schedule. RSS comes from Linux `/proc` before teardown, not allocation counts or PostgreSQL memory. `within_target` requires **all six** measured p95 values ≤100,000,000 ns. A timing miss writes the report and exits nonzero.

Return the reviewed source SHA, sanitized host description, any interruptions, exit status and `results.json`. Keep raw logs, compile commands and CSVs private for cross-checking. This measures local worker service, not network or game latency, outbox delivery, the [million-command corpus](economy-corpus.md) or host-loss recovery. The [first review](transaction-review.md) covered the protocol. A [separate assessment](acceptance.md#independent-assessment) covered the results.
