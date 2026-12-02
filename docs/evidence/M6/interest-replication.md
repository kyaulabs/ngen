# M6-E: budgeted interest replication

The opt-in Linux fixture sends one recipient's filtered view over an [authenticated loopback session](authenticated-loopback.md). It leaves the v1 [pilot input and snapshot codec](pilot-authority.md) unchanged. The host owns entity IDs, candidate authorization, immediate-threat classification and the recipient's byte budget. Radius is an interest rule, not an access-control rule. A channel belongs to one admission and one fixed coordinate frame; discard it on reconnect, reassignment or rebase.

## Budget and recovery

A publication considers up to 64 candidates with signed frame-local millimetre coordinates in `[-10^9, 10^9]`. It reserves space for the controlled ship and every immediate threat, even outside the configured radius. If those records alone exceed the budget, publication fails without advancing the channel. Otherwise, nearby records fill the remaining slots by distance and then entity ID. The wire order is ascending ID. The caller can choose 44–116 payload bytes per publication, admitting one to four records at 24 bytes each after the 20-byte header. Feedback is a separate 12-byte message. These are application payload limits, not wire-byte or bandwidth promises.

A delta is sent only when the recipient acknowledged the latest published view and the delta is smaller than a full view. It can add, replace or remove an entity. Until fresh feedback arrives, subsequent publications are full; losing an acknowledgment cannot strand the client behind repeated deltas from an older base. A valid delta naming an absent baseline leaves the current view intact and returns a refresh request. The next publication is full. The receiver validates all records and the controlled ID before installing the complete result. Older snapshots cannot roll back a view.

The gameplay path has no bulk frame type, queue or asset-send operation. Keep asset transfers on an independent channel or in the asset cache; do not put them in this GNS connection's reliable queue. The bounded fixture demonstrates priority under a saturated **replication payload** budget, not bandwidth isolation when two transports share a saturated network link.

All integer fields are little-endian:

- `0x43` state: tag, version `1`, `0` full or `1` delta, record count, unsigned 64-bit tick and baseline tick (`0` for full). Each record has a nonzero unsigned 64-bit entity ID, three signed 32-bit coordinates, one kind (`0` remove with zero coordinates, `1` controlled, `2` threat, `3` nearby), then three reserved zero bytes.
- `0x44` feedback: tag, version `1`, `0` applied or `1` refresh, a reserved zero byte, and the unsigned 64-bit published tick. Only the admitted recipient's current publication accepts feedback. Feedback neither changes world state nor selects future candidates.

## Verification

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release
cmake --build --preset transport-release --target replication_tests net_sessions_tests
unshare --user --map-root-user --net sh -eu -c \
  'ip link set lo up; exec ctest --preset transport-release -R "^(replication|net_sessions)$" --output-on-failure --no-tests=error'
```

The interest test first failed when the selector returned an empty view; the channel test first failed without serialized frames. A delayed-feedback regression caught two consecutive deltas from a retired baseline. Falling back to a full view after an unacknowledged publication fixed it. The final native tests cover enter and leave, missing baseline recovery, truncations, invalid IDs and feedback, and 80 saturated publications with 64 candidates sharing a 68-byte budget. Each retains the controlled ship and changing threat; refusing an over-budget critical set leaves that tick available to retry.

The real two-process UDP fixture filters 64 candidates to three records under a 92-byte budget, discards an acknowledged client baseline, requests a refresh, and installs the replacement view without retaining the departed entity. Linux x86-64 with Clang 23.1.5 passed 19 Release CTests and both replication/session CTests under ASan/UBSan/LSan, with locked Release third-party archives. The two targeted tests also passed from fresh source on pinned Clang 23.1.4, CMake 4.4.5, Ninja 1.13.2 and Conan 2.34.0. The [exact signed integration's CPU matrix](https://github.com/kyaulabs/ngen/actions/runs/46934662143) passed 4/4 via workflow dispatch after GitHub did not start the `develop` push run. The default SDK and offline server do not acquire replication dependencies. No live client cadence, priority under shared-link contention, production visibility policy, or 32-client acceptance is claimed. ADR 0009 remains Proposed for the broader design.
