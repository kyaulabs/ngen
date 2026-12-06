# Installed pilot snapshot range

[Nullfield #132](https://github.com/kyaulabs/ngen/issues/132#issuecomment-7451279535) reproduced an SDK fault independently of transport: v0.32.0 authority could encode a moving ship beyond ±8,192 m per axis, but prediction rebuilt the ship using the authored body placement limit and rejected it. The separate SDL report had the same symptom, but did not record the crossing pose. An earlier soak with incomplete diagnostics is not attributed to this fault.

[#223](https://github.com/kyaulabs/ngen/issues/223) separates dynamic snapshot restore from authored placement. The predictor restores the pose and motion in the same frame, without translating or clipping them. Authority publication and prediction seeding share an inclusive ±1,000,000 m per-axis envelope, matching the replication codec's millimetre range. A completed native update outside it returns `Error::overflow`, terminates the authority, and emits neither a snapshot nor an applied receipt. Subsequent calls cannot grant or step that domain. A client rejects an out-of-range seed or correction without mutating prediction. The v1 codec, obstacle placement, offline flight, and rebase limits do not change. This is not automatic online travel or a claim about contact accuracy at every coordinate.

## Verify from an installed SDK

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release -DNGEN_INSTALL_SDK=ON
cmake --build --preset transport-release
unshare --user --map-root-user --net sh -eu -c '
  ip link set lo up
  ctest --preset transport-release -R "^(pilot_authority|pilot_prediction|flight_protocol|net_sessions|replication)$" --output-on-failure --no-tests=error
  exec python3 tests/sdk_consumer.py build/transport-release release --flight --multiplayer
'
```

The installed-only `sdk_pilot_range` test links just `NGEN::multiplayer`. It sends one legal input for each 60 Hz step, checks the applied receipt, and encodes, decodes and reconciles the snapshot every six steps. It uses no display, sockets or pending replay. Against the relocated published v0.32.0 install, it failed after step 5,418 (tick 5,419): x = 8,197.4956155157415 m, vx = 100 m/s, wire encoding succeeded, and both correction and fresh open returned `Error::invalid`. With the fix, all 12,000 steps (200 simulated seconds) passed and finished at tick 12,001, x ≈ 19,167.5 m and vx = 100 m/s. It checks fresh reseeding without pose changes, including at the new edge, and atomic rejection just outside it. The separate native authority test ran legal input to the new limit and verified closure without publishing beyond it.

On Linux x86-64/Clang 23.1.5, 22 Release native tests and four relocated SDK tests passed, including reconnect and replication. Seven targeted native tests and four relocated SDK tests passed in a non-PIE ASan/UBSan Release build (locked dependency archives were not instrumented). This verifies the reusable installed contract, not an updated Nullfield game build or acceptance of step 28a.
