# Installed loopback development issuer

[Nullfield #132](https://github.com/kyaulabs/ngen/issues/132#issuecomment-7386977192) found an installed-SDK blocker in v0.31.0: the transport required a signed leaf but provided no supported way to issue one. [NGEN #219](https://github.com/kyaulabs/ngen/issues/219) adds `ngen::net::dev::Issuer` in `net/dev/issuer.hpp`, linked through `NGEN::multiplayer` on the existing Linux graph. No dependencies, private wire headers, port permissions or transport settings are added.

The trusted launcher generates one ephemeral Ed25519 root and copies an allowlist of one or fewer listener identities and at most 32 client identities. It chooses the role and nonzero identity independently of the endpoint. The issuer accepts only the pinned GNS public-key request, sets the fixture application scope, and signs a leaf valid for 1–300 seconds by the host clock. Endpoints receive the public root and the signed leaf, not a root key. GNS retains each endpoint key and still verifies signatures, identity, lifetime, application scope and proof of possession. The API has no IPC service, persisted key material, account store or public networking.

## Verify the installed boundary

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release -DNGEN_INSTALL_SDK=ON
cmake --build --preset transport-release --target ngen_simulation ngen_multiplayer_sdk dev_issuer_tests net_sessions_tests
unshare --user --map-root-user --net sh -eu -c '
  ip link set lo up
  ctest --preset transport-release -R "^(dev_issuer|net_sessions)$" --output-on-failure --no-tests=error
  exec python3 tests/sdk_consumer.py build/transport-release release --flight --multiplayer
'
```

The first issuer test failed because the launcher could not create an issuer. Native tests now permit the authorized pair and refuse role or identity substitutions, invalid grants, zero/negative/oversized lifetimes, truncations, trailing fields and zero public keys. Insufficient leaf storage and rejected requests leave the output unchanged.

The exact-version [relocated consumer](../../../tests/sdk_consumer/multiplayer.cpp) starts separate endpoint processes before generating the private root in the trusted parent. The two private channels carry public root bytes, bounded requests and signed leaves; subjects and lifetimes are assigned by the parent, not by endpoint messages. The test links only `NGEN::multiplayer` and includes no GNS or OpenSSL headers. It authenticates a client using a 300-second leaf, applies and reconciles a pilot tick, and receives critical interest records. The listener renews its six-second leaf with the original root and identity. The old client stays connected immediately after renewal, then expires under the original negotiated leaf. A new admission receives an authoritative snapshot and cannot reuse the old pilot lease. No certificate blobs or keys are logged.

Linux x86-64 with Clang 23.1.5: all 21 transport Release CTests and the three relocated consumers passed. Three native tests and all three relocated consumers passed in a non-PIE instrumented Release build with ASan/UBSan and locked Release dependency archives. A separately configured Flight SDK producer and relocated consumer passed using the physics-only lock, with GNS and OpenSSL discovery disabled. This resolves the installed credential prerequisite, not the Nullfield game composition, integrated cadence, security/replication review, or 30-minute game run. ADR 0009 remains Proposed.
