# M6-A: headless Surveyors reference server

`ngen_server` runs one bounded Surveyors charter in a single Linux process. It owns the existing `Voyage` for the whole command batch, including the save lock and live contact domains. `quest_voyage` opens the same simulation one command at a time. Both use the same headless adapter and explicitly prepared, empty source and destination collision profiles. No renderer, asset cooker, display service, or demo asset is required.

## Reproduce

Use the [pinned Linux tools](../../build-toolchain.md), the locked `flight-release` graph, and [Lua 5.5.1](../M5/quest-rule-boundary.md) visible to `pkg-config`. Dependency setup may require the network; execution does not.

```sh
sh tools/prepare.sh flight-release
cmake --preset flight-release -DNGEN_BUILD_QUEST_SCRIPT=ON
cmake --build --preset flight-release --target ngen_server quest_voyage
unshare --user --map-root-user --net env -u DISPLAY -u WAYLAND_DISPLAY \
  ctest --preset flight-release -R '^server_cli$'

charter=$(mktemp -d)
server=build/flight-release/ngen_server
"$server" "$charter" batch 0 learn 1 join 2 venture 3 mine 4 lose 5 recover 6 salvage 7 sell
"$server" "$charter" status
"$server" "$charter" batch 5 recover 7 sell
```

The local entry point accepts `status` or up to 64 `REVISION ACTION` pairs per `batch`. Syntax errors are rejected before opening the save. A gameplay error stops at the failed command; earlier accepted actions remain committed. Exact retries return historical receipts, and the adapter does not publish a travel action until the native voyage admits arrival. The batch is not a transaction or a wire protocol.

## Verification

- Red: the existing offline CLI played the scenario, but the external test could not start `ngen_server`. Green: a single server process matched every offline receipt and checkpoint and produced a byte-identical save. The test played four sorties (two victories and two recoveries), observed eight native arrivals, and reopened revision 22 with vessel 3, 66 credits, an empty hold/wreck and an exhausted belt. Recovery and sale retries returned receipts 6 and 8 without another crossing or changes to the save bytes, inode, or modification time.
- A malformed or oversized batch did not touch the save directory. A syntactically valid batch stopped at its first gameplay rejection, preserving the accepted prefix and allowing a subsequent process to resume.
- All 21 headless CTests passed in Release and strict non-PIE ASan/UBSan/LSan on Linux x86-64, Clang 23.1.5, libstdc++, the locked Jolt 5.6 graph and Lua 5.5.1 (instrumented in the sanitizer run). SDL, Vulkan and VMA discovery were disabled. Tests ran without display variables in a fresh network namespace. The Release executable's ELF dependency table listed only `libm`, `libstdc++`, `libgcc_s` and `libc`.

This is NGEN's reusable reference test for the existing M5 simulation. Nullfield's game and later server composition remain in Nullfield. There is no listener, authentication, account system, replication, database, deployment, 30 Hz timing decision or M6 multiplayer acceptance here.
