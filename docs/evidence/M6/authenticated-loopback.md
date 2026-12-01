# M6-B: authenticated GNS loopback

NGEN's optional Linux transport authenticates bounded sessions over real GameNetworkingSockets UDP on `127.0.0.1`. The default SDK and the M6-A headless server do not link it. The owner selected short-lived GNS certificates for this fixture, not an additional game ticket. It adds no account system, public endpoint, relay, game command authority or deployment.

## Trust and admission

One thread owns each endpoint and the process owns one GNS runtime. A trusted launcher selects one Ed25519 root and supplies an issuer callback for the endpoint's public certificate request. The issuer decides which role and identity to sign; a request does not assert them. GNS creates and retains the private key. The profile refuses bundled private-key fields, disables unsigned and unencrypted modes (including GNS's separate localhost fallback), requires leaves scoped to the fixture application, and accepts lifetimes of at most five minutes with no clock-skew grace. `poll()` retires expired peers. The host wall clock must be correct; monotonic time bounds unfinished admission.

The client checks the authenticated server identity before answering the challenge. The listener accepts only authenticated IDs on its allowlist. It reserves at most 32 application slots, including unfinished admissions, and one at a time per identity. Only the current connection's fresh random challenge response admits the peer. An old application response cannot admit a reconnect. Transport buffers are bounded per connection; this is not evidence of a global bound on native UDP work before the application gets a callback.

## Build and verify

Install the [pinned Linux tools](../../build-toolchain.md) and `iproute2`. Initial package setup may use the network. The test uses a new network namespace with only loopback enabled; it does not capture packets or log certificate blobs, peer identities, keys or challenge bytes.

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release
cmake --build --preset transport-release --target net_sessions_tests
unshare --user --map-root-user --net sh -eu -c \
  'ip link set lo up; exec ctest --preset transport-release -R "^net_sessions$"'
```

The [locked recipe](../../../recipes/gamenetworkingsockets/conandata.yml) uses [GNS v1.6.1](https://github.com/ValveSoftware/GameNetworkingSockets/releases/tag/v1.6.1) at `d534c19aa760df3fb75fd20db13ba1932b8a5463` and checks the source archive hash, then applies the explicit trust-root and C++20 compatibility patches. Conan Center listed only GNS 1.4.1. The new graph pins OpenSSL 3.5.9 and Protobuf 7.36.2 (including its matching `protoc`), plus their dependencies, in `conan-transport.lock`. ICE, WebRTC, examples, and tools are disabled. The [GNS notice](../../../licenses/gamenetworkingsockets/LICENSE) accompanies the recipe.

The standalone package smoke passed exact-version CMake discovery, static linking and runtime initialization. Before the recipe, discovery failed as expected; before the adapter, the consumer could not link it. The active-peer shutdown test exposed a close-order defect: draining peers before closing the listener restored the disconnect notification.

The multiprocess fixture accepts the pinned server and an approved client. It refuses the wrong server, wrong root, an unapproved client, an expired leaf and excess connections. A reconnect succeeds with a fresh challenge; replay of an earlier response fails. The suite also checks expiry of an admitted peer, shutdown with a connected peer and cleanup after issuer failure. Diagnostics report only the failed stage or aggregate counts.

Linux x86-64, Clang 23.1.5 and Conan 2.34.0: all 10 Release CTests passed in the isolated loopback namespace. The transitively locked third-party archives were built in Release; a separate build instrumented the NGEN adapter and test with ASan/UBSan and passed the same session test. The Release executable links only system runtime and math libraries dynamically. This is not packet-level penetration testing, an external PKI, cross-platform evidence, or M6-C protocol acceptance.
