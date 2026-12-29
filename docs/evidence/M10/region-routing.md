# Direct reconnect after a region handoff

For [M10-D #48](https://github.com/kyaulabs/ngen/issues/48), the owner chose automatic reconnect to the committed server, not a relay. The pilots keep their identities and vessels, **not** their connections or control leases. Both client processes stay alive. A pause in control is possible.

## Client contract

The trusted coordinator checks the [ownership decision](region-handoff.md) from a separate transaction. It supplies the verified writer, epoch and digest to the launcher for the prepared transfer. Neither a packet from the previous server nor a timeout can select the next owner. The launcher maps the writer to a fixed server and encounter instance, then provisions a fresh [authenticated loopback connection](../M6/authenticated-loopback.md) for each pilot.

Use one [`RegionRoute`](../../../game/client/region_route.hpp) per authorized region and vessel on the pilot thread. Capture `RegionOwner` from the authenticated connection when receiving a message. Keep that origin with any delayed work. **Never relabel queued bytes with the current route.** The existing v1 interest frames and flight receipts do not identify their owner.

- `pause()` disables prediction and rejects old deliveries. Retain the last interest view for presentation, but discard speculative input.
- `admit()` requires a newer region epoch and encounter instance, the original vessel, fresh controls and the exact completed tick. Install motion and a full interest view from that connection together or neither. Do not roll back behind confirmed motion, an applied receipt or an installed view. A delta cannot seed a new admission.
- `confirm()` matches the connection and the outstanding command, not just its sequence. `reconcile()` and `apply()` reject previous origins. Acknowledge the fresh full view before using [deltas](../M6/interest-replication.md).

## Verification

Use the [snapshot setup](region-snapshot.md#verification), including the private PostgreSQL 18.7 binaries in `PG_BIN`. Enable only loopback in a private network namespace. Drop setup capabilities before starting the database and probe.

```sh
cmake --build --preset transport-release --parallel 1 --target pilot_prediction_tests region_snapshot_probe
ctest --preset transport-release -R '^(pilot_prediction|region_motion)$' --no-tests=error -V
unshare --user --map-current-user --net --keep-caps sh -eu -c '
  ip link set lo up
  exec setpriv --ambient-caps=-all --inh-caps=-all --bounding-set=-all "$@"
' sh python3 -B tests/region_handoff.py "$PG_BIN" server/persistence/migrations \
  build/transport-release/region_snapshot_probe --routing
```

The [coordinator](../../../tests/region_handoff.py) held the decision transaction open while both [pilots](../../../tests/region_routing.cpp) disconnected and requested a fresh route. A separate query still saw `north/1`. Only after commit and verification of the writer, epoch, transfer and digest did the launcher release the winner. The client processes reauthenticated in reverse order. The server derived each seat from the authenticated pilot, not the join order.

| Decision at tick 3 | Direct connection | Result at tick 4 |
|---|---|---|
| Move | `south/2`, server 5, instance 12 | Pilots 1 and 3 controlled vessels 42 and 43 respectively |
| Cancel | `north/2`, server 4, instance 13 in the same process | Same pilots and vessels, fresh leases despite the unchanged server identity |

The fixture delayed dispatch of actual source replies, not UDP delivery. Old motion and interest could not replace the new baselines. Static review caught that the first probe never dispatched the old receipt. A sequence-only handler then reproduced a false confirmation. Both admissions use sequence 1; the retained receipt now leaves the new command pending, and only the winner's receipt clears it. Both clients reconciled tick 4 and applied a delta from the new full view. The server recorded the pending collateral hit. [Native tests](../../../tests/pilot_prediction.cpp) also rejected a later-tick old view, a swapped vessel and a cut behind a receipt received before motion. Static re-review passed.

Linux x86-64, 2026-12-29 UTC: Clang 23.1.4 Release passed 28/28 transport-build CTests, 3/3 regional persistence tests, 4/4 relocated SDK checks, snapshot recovery, four interrupted handoffs and both routing cases. Clang 23.1.7 ASan/UBSan with leak detection passed nine selected tests and both routing cases. Changed probes were rechecked after review. PostgreSQL was not instrumented.

Separate TSan passed `pilot_prediction` and `region_motion` (2/2). **Network TSan failed** before the first transfer on the [existing GameNetworkingSockets 1.6.1 lock-order warning](../M6/encounter-crash.md) in `BInitConnection` and `TryLock` during polling. No warning was suppressed.

This tests one admission per epoch on a single trusted host. It does not install a routing SDK, provide production server discovery, measure uninterrupted presentation or latency, or replace B8 fault testing and distributed-systems review.
