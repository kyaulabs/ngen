# M6-D: native prediction and reconciliation

The owner kept the [v1 input contract](pilot-authority.md) unchanged. One locally controlled ship predicts motion in a separate native Jolt flight domain; only the server can confirm state or apply commands. This source-tree fixture uses one unchanged lease and frame, the existing direct-flight ship definition, and matching trusted static obstacles. It does not add a live client, public endpoint or installed SDK component.

## Reconciliation contract

The caller supplies snapshots from the currently authenticated server. The predictor creates a fresh local domain from the authoritative position, rotation, linear and angular velocity. The native initializer validates the frame-local position, unit quaternion and Jolt velocity limits before creating the body. It does not set the pose of an existing body or expose a server command. The fixture does not restore contact caches, RCS pulse state or other ships.

A local control advances one predicted tick and yields one normal v1 input. At most 64 unconfirmed ticks are retained. A newer valid snapshot retires every input through its tick. That includes unacknowledged inputs for elapsed ticks: v1 cannot apply them later. Inputs for later ticks replay locally in order from the new baseline. Replay does not send packets or create new command sequences. Invalid snapshots leave the old local state and pending inputs intact. Duplicate or older snapshots, regressing acknowledgments, and snapshots for a different lease or frame cannot roll back the current view. Reopen on a new lease or frame.

## Verification

On Linux x86-64 with Clang 23.1.5, all 18 transport Release CTests passed. A non-PIE ASan/UBSan/LSan build passed the six prediction, physics, flight, protocol, authority and loopback tests using locked Release third-party archives. The prediction contract first failed to link without the implementation; it then verified local response, replay of still-future inputs, rejection of invalid corrections without state loss, clean recovery after reaching the 64-input bound, and restoration of full motion when the server got ahead of prediction. Pinned Clang 23.1.4, CMake 4.4.5, Ninja 1.13.2 and Conan 2.34.0 reproduced the distributions from a fresh feature-source extraction. The [signed integration's CPU matrix](https://github.com/kyaulabs/ngen/actions/runs/46826550435) passed 4/4.

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release
cmake --build --preset transport-release --target pilot_prediction_tests
ctest --preset transport-release -R '^pilot_prediction$' -V --no-tests=error
```

The test runs two 360-tick traces, one in free flight and one against a native static wall, each starting with three predicted ticks ahead of the next server step. This is deterministic message delivery at the v1 codec and native authority boundary, not packet manipulation or a wall-clock network benchmark. Each trace applies 308 inputs, misses 52 (including 21 delivered after their target tick), drops 24 snapshots, and delivers 51 held snapshots after newer ones. Neither a late input nor replay duplicates a server action. Each trace replays 850 still-future inputs locally, counted across corrections, and ends with the predicted pose and velocities equal to the final authoritative state. A separate test advances both domains another tick after restoring nonzero angular and linear motion.

A sample is the Euclidean position difference before and after reconciliation at the same predicted tick. Values below use nearest-rank percentiles in metres; no sample is produced when the server overtakes prediction. The settled subset starts where the wall stops the thrust-driven ship near x = 3 m with `|vx| < 0.2 m/s`; the full wall trace includes its approach.

| Trace | Samples | p50 | p95 | p99 | Max |
|---|---:|---:|---:|---:|---:|
| Free flight | 285 | 0 | 0.00666671 | 0.00833342 | 0.015 |
| Wall fixture, including approach | 285 | 0.000000108378 | 0.000000469625 | 0.00666667 | 0.015 |
| Settled at wall (subset) | 233 | 0.000000144495 | 0.000000409421 | 0.000000469632 | 0.000000722515 |

These numbers do not establish production correction cost, a real-time tick or snapshot rate, unrelated-body determinism, or performance at the M6-F adverse-network and player-count gate. Rebuilding a fresh local domain per correction prioritizes state isolation and verifiability in this fixture; its cost has not been budgeted for live operation. ADRs 0006 and 0009 remain Proposed for the wider design.
