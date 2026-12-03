# Installed Multiplayer SDK

NGEN's opt-in Linux `Multiplayer` component exposes the reusable M6 flight/network contracts from a relocated CMake install. A consumer links `NGEN::multiplayer`; no private physics, flight, travel, server, client, Jolt or GNS headers are installed by NGEN. The component uses the existing locked GNS, OpenSSL and Jolt packages. Base and Flight-only consumers do not discover GNS or OpenSSL. An optional request without dependencies does not import partial targets.

The host composes the listener with one `net::PilotAuthority` per controlled vessel, grants seats using its admitted peer events, and owns tick pacing and permissions. `net::PilotPrediction` works from the admitted server's snapshots. Both adapters use the existing native implementations rather than a new flight model. Prediction and authority can use matching static obstacles. Interest filter inputs come from trusted host state. The v1 messages, default next-tick input window and certificate lifetimes are unchanged. The SDK has no public listener, game rules clock, accounts, or Nullfield gameplay composition.

## Verification

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release -DNGEN_INSTALL_SDK=ON
cmake --build --preset transport-release --target ngen_simulation ngen_multiplayer_sdk net_sessions_tests
unshare --user --map-root-user --net sh -eu -c \
  'ip link set lo up; exec python3 tests/sdk_consumer.py build/transport-release release --flight --multiplayer'
```

The first relocated consumer failed `find_package` because `Multiplayer` was missing. The installed consumer now pins the producer version exactly and links only `NGEN::multiplayer`, including both repeat and combined `Flight` discovery. It uses a test-only ephemeral certificate issuer; the runtime composition uses the installed NGEN interfaces. An authenticated listener in a separate process grants the selected vessel. The client sends predicted input, observes the applied tick receipt, reconciles to native motion, and receives critical interest records under a 68-byte budget. On reconnect the old lease is refused. SDL/Vulkan/VMA are disabled for discovery and no graphics libraries are linked. The test does not require a display.

Linux x86-64 with Clang 23.1.5: all 20 transport Release CTests passed, plus three relocated consumers (base, Flight, Multiplayer). The native sessions and adverse smoke and all three relocated consumers passed with ASan/UBSan in a non-PIE Release build with locked Release third-party archives. A fresh feature-source build with pinned Clang 23.1.4, CMake 4.4.5, Ninja 1.13.2 and Conan 2.34.0 passed all three relocated tests. The [signed integration CPU matrix](https://github.com/kyaulabs/ngen/actions/runs/47059142141) passed 4/4, including the relocated SDK on hosted Clang 18. This verifies the consumer boundary for [#132](https://github.com/kyaulabs/ngen/issues/132). It does not re-run the full 32-client scenario or implement or accept the integrated game clock or Nullfield handoff.
