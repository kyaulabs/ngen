# M6-C: authoritative pilot input on loopback

The opt-in Linux pilot server joins the [authenticated session](authenticated-loopback.md) to one native `flight::Flight` domain. The host assigns one authenticated identity to one vessel before listening. The fixture is a source-tree composition, not an installed SDK component or an extension of the offline `ngen_server` CLI. It adds no public listener, campaign or save integration, or Nullfield dependency.

## Command and reply contract

V1 uses exact-size, little-endian messages. Byte 0 is the type, byte 1 the version (`1`), and byte 3 is reserved and must be zero. Integers are unsigned 64-bit. Axes, quaternion and velocities use IEEE binary32; position uses binary64. GNS sends reliable, ordered frames. The application accepts 1–128 bytes at the transport boundary and consumes no more than one frame per peer per poll. A successful send queues bytes, not proof of delivery.

| Type | Bytes | Byte 2 | Body in wire order |
|---|---:|---|---|
| `0x40` input | 68 | Brake (`0` or `1`) | Authority instance, admission serial, vessel, target tick, sequence, three thrust axes, three rotation axes |
| `0x41` snapshot | 124 | Zero | Same lease tuple, server tick, last applied sequence, frame and epoch, position, XYZW quaternion, linear velocity, angular velocity |
| `0x42` receipt | 20 | Verdict | Server tick, input sequence (`0` if undecodable) |

A lease names the server instance, authenticated admission and vessel. The authority instance is a nonzero random 64-bit value, fresh on server open, not a credential. The listener assigns a new admission serial on reconnect; it takes identity from the verified leaf, not the frame. The old admission cannot reclaim its revoked seat. The server also rejects old lease bytes carried by a new connection.

Only finite axes in `[-1, 1]` are accepted. The target tick must be the next native tick, the sequence must be greater than the last applied value under the lease, and only one input can be staged. The server refuses malformed, denied, replayed, wrong-tick and busy inputs without advancing simulation. An applied receipt is emitted only after the native step succeeds. Snapshots give the native pose and velocities after the step, and the current state on admission. On disconnect or expiry the server drops staged input before stepping again. With no fresh input it coasts rather than reusing thrust. There are no wire commands for setting pose, damage, balances or ownership. A valid snapshot sent by a client is not a command.

## Verification

Install the [pinned Linux tools](../../build-toolchain.md) and `iproute2`. The profile adds the existing Jolt 5.6.0 headless-double recipe to the locked GNS graph. Initial dependency installation may use the network. Tests run in a new namespace with only loopback enabled.

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release
cmake --build --preset transport-release
unshare --user --map-root-user --net sh -eu -c \
  'ip link set lo up; exec ctest --preset transport-release --output-on-failure --no-tests=error'
```

Before implementation the codec and authority contract tests failed to link. A subsequent revocation regression failed when a revoked admission could grant itself a new lease; requiring a newer admission made it pass. The codec tests cover all input truncations, an extended frame, invalid headers and zero identifiers, NaN/infinite/out-of-range axes, and 4,096 fixed-seed byte mutations. The authority test sends 256 wrong-vessel and wrong-tick pairs, checks the one-input bound, and rejects staged and completed replay. It compares an applied tick with the pose and velocity from a separately stepped native flight domain. Reconnect and simulated restart cases reject stale leases even when some lease fields match.

The two-process UDP test preserves the M6-B admission cases. The pilot case receives the host-selected vessel, refuses a client snapshot and duplicate staged input, advances an explicit owner tick, and receives the applied receipt and native snapshot. Reconnect preserves flight state and refuses the previous lease. Local Linux x86-64 with Clang 23.1.5 passed 17 Release CTests; the three protocol/session/authority tests also passed ASan/UBSan/LSan in a non-PIE build with locked Release third-party archives. The fresh feature-source extraction passed the three tests using pinned Clang 23.1.4, CMake 4.4.5, Ninja 1.13.2 and Conan 2.34.0. With GNS and OpenSSL discovery disabled, the base build passed all nine CTests. The [signed integration's CPU matrix](https://github.com/kyaulabs/ngen/actions/runs/46795696479) passed 4/4, including the pinned loopback tests on Clang 18.

This does not establish a fixed online tick/snapshot cadence, prediction, adverse-network behavior, global UDP work bounds, production PKI or multiplayer capacity. [ADR 0006](../../adr/0006-commands-and-time.md) and [ADR 0009](../../adr/0009-authoritative-networking.md) remain Proposed for the broader design.
