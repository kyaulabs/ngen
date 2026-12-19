# Source-built creator SDK

The SDK, first shipped in 0.2.0, is an opt-in CMake install for a project
that builds against NGEN without adding the flagship or engine checkout to its
build tree. This is the C1-A boundary, not an installable game, a project
editor, or a stable cross-toolchain binary ABI.

To create, cook, run, and source-package a game first, follow the
[board and space docking samples](../samples/README.md). This guide is for
selecting SDK components and linking them from your own CMake project.

With the [primary Linux toolchain](build-toolchain.md) installed,
build a headless SDK and install it into a new, user-owned prefix:

```sh
sh tools/prepare.sh release
cmake --preset release -DNGEN_INSTALL_SDK=ON
cmake --build --preset release
cmake --install build/release --prefix "$PWD/build/sdk-headless"
```

A separate C++20 project can then use the installed package:

```cmake
cmake_minimum_required(VERSION 3.28)
project(MyGame LANGUAGES CXX)
find_package(NGEN CONFIG REQUIRED)
add_executable(my_game main.cpp)
target_link_libraries(my_game PRIVATE NGEN::simulation)
```

Use `#include "simulation/simulation.hpp"` for the fixed-tick simulation API.
The default package exposes `NGEN::core`, `NGEN::jobs`, and `NGEN::simulation`.
It resolves the matching enkiTS and thread dependencies and does not look up SDL,
Vulkan, or VMA. NGEN's headers and libraries relocate together; dependencies are
resolved separately. Configure the consumer using the source build's matching
Conan-generated toolchain, rather than mixing compiler, standard library,
architecture, build type or instrumentation configurations. When upgrading
from the initial C1-A SDK, use a fresh producer build directory: an old
build-root `NGENConfig.cmake` can shadow the installed SDK. Configure the
consumer from the NGEN checkout:

```sh
cmake -S /path/to/my-game -B /path/to/my-game-build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/build/release/conan_toolchain.cmake" \
  -DCMAKE_PREFIX_PATH="$PWD/build/sdk-headless"
cmake --build /path/to/my-game-build
```

For graphics, use `tools/prepare.sh renderer-release` and the `renderer-release`
preset with `-DNGEN_INSTALL_SDK=ON`. Install `build/renderer-release` to a separate
fresh prefix and use that build's matching toolchain. Request the renderer with
`find_package(NGEN CONFIG REQUIRED COMPONENTS Renderer)` and link
`NGEN::renderer`. The component exposes the `render/context.hpp` entry point
and its installed surface, resource and mesh interfaces. Only this request
resolves SDL 3.4, Vulkan 1.3 and VMA 3.3. An install without the renderer reports the missing component if required. Windowed execution needs a supported
SDL/Vulkan device and driver; validation-enabled startup needs the Khronos
validation layer. A queued frame does not prove display scan-out.

The optional `Assets` component exposes `NGEN::assets` and `assets/package.hpp`
when the SDK is built with `NGEN_BUILD_ASSETS=ON`. Only a consumer requesting it
resolves zlib. See the [standalone starter](creator-project.md) for a project
that cooks and loads its own scene without linking a renderer.

## Native flight and crossings

The optional `Flight` component is headless. It exposes one contact vessel at
60 ticks per second, direct piloting, tactical approach and berth-to-berth
travel via `navigation/session.hpp`. Build and verify it on the locked Linux
flight graph:

```sh
sh tools/prepare.sh flight-release
cmake --preset flight-release -DNGEN_INSTALL_SDK=ON
cmake --build --preset flight-release --target ngen_simulation ngen_flight_sdk
python3 tests/sdk_consumer.py build/flight-release release --flight
cmake --install build/flight-release --prefix "$PWD/build/sdk-flight-release"
```

Configure your own project against that prefix and the matching
`build/flight-release/conan_toolchain.cmake`. Request `Flight` explicitly:

```cmake
find_package(NGEN CONFIG REQUIRED COMPONENTS Flight)
target_link_libraries(my_game PRIVATE NGEN::flight)
```

`ngen::navigation::Session` starts at the initial route's source berth. Its
owner stages intents for the **next** tick and calls `step()` at 60 Hz. The
latest pilot input persists until replaced; a `Destination` switches to
Tactical and zero local metres targets the berth. Copied snapshots give the
local pose, orientation, velocity and frame for presentation. Call all session
methods on one thread; snapshots can be copied to other threads.

- The application supplies a route, its collision revision and policy. To arm
  it, call `begin_from_berth` at the **current** tick with a settled Tactical
  vessel at the berth and no unapplied intent. Cancel before commitment to
  keep the source body. Otherwise the next `step()` commits the trip. There
  is no local body in transit or while waiting at exit.
- At exit, call `arrive` at the current tick with the active trip and the
  destination's collision profile. Omit the site while data is not ready; an
  explicit empty site is valid. The profile must match the destination origin
  and revision, fit at most 127 static boxes and leave the berth clear. The
  call borrows the data only during admission. Success publishes a fresh
  native contact body at the same tick; rejected arrivals do not advance the
  tick or consume the command sequence. Resume local piloting or supply a
  return route. Publish game-side effects only after successful arrival.

See the [standalone consumer](../tests/sdk_consumer/flight.cpp) for concrete
commands and a two-way route, and its [verification results](evidence/C1/native-flight-sdk.md).
No asset streaming or I/O happens in `Session`.
Quest rules, markets, saves, vessel identity beyond the session, UI and assets
belong to the game. Requesting `Flight` resolves the matching Jolt 5.6
package without loading networking. `NGEN::detail_*` targets are link details,
not supported entry points.

## Authenticated multiplayer

On Linux, build an optional headless `Multiplayer` SDK against the locked transport graph:

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release -DNGEN_INSTALL_SDK=ON
cmake --build --preset transport-release --target ngen_simulation ngen_multiplayer_sdk
cmake --install build/transport-release --prefix "$PWD/build/sdk-multiplayer-release"
```

Use the matching `build/transport-release/conan_toolchain.cmake` and the installed
prefix. Set `NGEN_PIN` to the installed version and use the same exact pin for
both executables:

```cmake
find_package(NGEN ${NGEN_PIN} EXACT CONFIG REQUIRED COMPONENTS Multiplayer)
target_link_libraries(my_client PRIVATE NGEN::multiplayer)
target_link_libraries(my_server PRIVATE NGEN::multiplayer)
```

The component loads the matching `Flight` runtime, GNS 1.6.1 and OpenSSL 3.5.9.
It does not load graphics. An optional component request stays unavailable if
its dependencies are disabled. The base SDK and `Flight` alone do not load GNS
or OpenSSL.

- `net/transport/session.hpp`: the game owns the listener or client on one
  thread per endpoint. The endpoint generates its key and calls `IssueLeaf`
  with the public request at startup and when the listener explicitly renews.
- `net/dev/issuer.hpp`: a trusted launcher creates an ephemeral Ed25519 root
  with its own role/identity allowlist. It gives endpoints only the public root
  and signed leaves. There is no built-in issuer service, key file or account
  service.
- `net/pilot_session.hpp` and `net/protocol/pilot.hpp`: the host routes input
  using a `Peer` delivered by its own authenticated listener, grants or revokes
  a seat, steps native flight, and sends the resulting snapshots and receipts.
  The client predicts locally and reconciles only to the current server's
  state. Reopen prediction after a lease or frame change. The host may supply
  matching static boxes for the one-vessel direct-flight domain; it does not
  expose a network setter for pose, collision geometry, damage or game state.
  Native pilot snapshots and seeds share an inclusive **±1,000,000 m per
  axis** envelope (`pilot::position_limit_metres`). If an authority step would
  publish beyond it, `step()` returns `Error::overflow` and closes the domain
  without a snapshot or applied receipt. Handle exhaustion as a domain stop;
  there is no automatic frame transition. The wider flight envelope does not
  change authored obstacle placement or the v1 wire format.
- `net/replication/channel.hpp`: the host filters and budgets its authoritative
  candidate set per recipient. Route feedback to that recipient's channel and
  replace it on reconnect. Asset transfers stay off the gameplay connection.

Create `ngen::net::dev::Issuer` in the launcher, not in an endpoint process.
The launcher maps each endpoint's private IPC channel to an approved
`dev::Subject` (`EndpointRole::server` or `EndpointRole::client`, plus a nonzero
identity). Forward only the opaque public request and return only the signed
leaf bytes. The callback returns the leaf length, or zero on failure. Use
`Issuer::root_public_key()` to supply the public root to each endpoint. Do not
fork endpoints after creating the private root, or allow endpoints to choose
which subject their requests sign. The [relocated consumer](../tests/sdk_consumer/multiplayer.cpp)
shows this exchange with no raw GNS or OpenSSL calls.

`Issuer::issue` permits lifetimes from 1 to 300 seconds. Call `Listener::renew`
with the original server subject and root while the existing leaf is valid.
Existing connections still expire under their negotiated leaves; reconnect for
a fresh admission. No key material needs to be stored or shipped. This is a
development loopback issuer, not a production PKI or a sandbox for untrusted
local processes.

For [planned maintenance](evidence/M6/pilot-restart.md) with one vessel in
empty space, stop admission and call `net::PilotAuthority::stop()` on the
owner thread after a completed tick. Success retires that authority, discards
unapplied input and returns a 132-byte `net::pilot::Checkpoint`. A domain with
static boxes returns `Error::invalid` without stopping. Keep the bytes until
storage confirms the save; never accept a checkpoint from a client.

After the old process exits, call `net::PilotAuthority::restore(seat, tick, bytes)`
with the independently authorized seat and expected tick. A different tick
returns `Error::stale`. Do not fall back to `open()` on failure. Reauthenticate,
grant a fresh lease, and reopen prediction and replication from the new baseline.

The game owns tick pacing, the rules clock, identities and permissions, content,
persistence, and the client/server composition. This SDK does not add shared
ship-to-ship contacts, online travel or public networking. See the
[relocated loopback consumer](../tests/sdk_consumer/multiplayer.cpp) and its
[verification evidence](evidence/M6/multiplayer-sdk.md).

The install copies static NGEN archives, explicitly listed headers, package
metadata, the project license, and the VMA or GNS notice when the corresponding
component is built.
It does not install external dependency packages, native implementation
headers, flagship gameplay, demo assets, private fonts, tools, or network/MCP
services.
Use matching locked dependencies and preserve their notices and the NGEN
[AGPL license](../LICENSE). Keep the corresponding source and its build inputs
when redistributing binaries as required by the applicable terms. Building a game
against this SDK does not grant a proprietary licensing exception.

The external verification fixtures are in [`tests/sdk_consumer`](../tests/sdk_consumer).
After an SDK-enabled build, run `python3 tests/sdk_consumer.py build/release release`
(or `build/renderer-release release --renderer`). The test installs into an owned
temporary prefix, relocates it, configures separate consumers and builds/runs the
public APIs with display variables absent. The graphical test exercises linking
and surface selection without needing a GPU; running its consumer with
`--first-light` additionally exercises native window, frame queue and teardown.
Linux x86-64/Clang evidence is separate from any unverified Windows SDK or ABI
claim. See [execution order](planning/execution-order.md) for the next creator task.
