# Point-in-time recovery of a mixed economy

`tests/economy_pitr.py` restores six PostgreSQL schemas together. The verified base alone returned the old balances **100/35**. Replaying archived write-ahead log (WAL) records to `ngen_b6` recovered **93/50**, not the later **92/51**. All 26 fixture tables matched the source at the target, including receipts, stock holds and delivery state.

Use the [private PostgreSQL 18.7 setup](durable-transfer.md#verify-the-checkpoint), including its `pg_basebackup`, `pg_verifybackup` and `pg_waldump` binaries. Run as an unprivileged user:

```sh
unshare --user --map-current-user --net ctest --preset persistence-release \
  -R '^economy_pitr$' --no-tests=error -V
```

1. Create an isolated, socket-only source and an empty staging directory. Seed the saved tick and position, grant resource access, reserve factory inputs, post a sell order and lock a pilot's vessel. Take a physical base backup with a SHA-256 manifest and streamed WAL. Verify it before changing the staging configuration.
2. On the source, settle the loss, recover, salvage, trade and make a separate transfer. Deliver one notice and leave the other pending. Extract five units from a deposit of twelve, change its title and revoke access. Complete the factory job, establish an outpost and award one commendation. Destroy the replacement ship and leave another loss pending.
3. With the fixture writers idle, sample all 26 tables, write a named restore point and commit another payment, operation `959`. Switch WAL segments, wait for archival and immediately stop the source. Start only the staging copy with archive recovery enabled. Require read-only recovery paused at the exact target log sequence number, not just a server accepting connections.
4. Compare the rows to the saved sample. The restored listing holds two units. One wreck is empty, another has two units, and a different pilot is still pending. The factory issued one part. The resource grant is inactive at version 2 and seven units remain. The saved tick is still 120. Operation `959` is absent by design.

Pinned Clang 23.1.4 Release passed 17/17 CTests and five additional point-in-time recovery runs. Eight PostgreSQL contracts passed with a non-PIE Clang 23.1.5 ASan/UBSan/LSan C++ worker probe. PostgreSQL and its utilities were not instrumented.

This is a small same-host drill using disposable local storage, not a production archive policy. The staging copy shares the source cluster identity and never becomes a writer. The test does not measure archival lag, host loss, failover, time to restore a large database or the million-command workload. The [portable market format](portable-market-recovery.md) remains separate and still excludes manufacturing and enrolled ships. [ADR 0010](../../adr/0010-transactional-persistence.md) remains Proposed.
