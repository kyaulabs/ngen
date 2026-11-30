# Native Flight SDK consumer

This is the NGEN prerequisite [#191](https://github.com/kyaulabs/ngen/issues/191) for the separate Nullfield handoff [#131](https://github.com/kyaulabs/ngen/issues/131). It verifies native contact and crossings through an installed SDK, not the playable Nullfield game.

On the initial `flight-release` install, the external Core control built and passed. The same standalone project requested `Flight` and stopped at `find_package`: the package set `NGEN_FOUND` to false. This reproduced the missing public boundary before implementation.

After the change, the test installs and relocates SDK output, copies its source to a separate directory, and configures with the producer's matching toolchain. The base consumer runs with Jolt and graphics packages disabled. The Flight consumer runs with graphics packages disabled and includes no private headers. It uses authored split coordinates and synthetic boxes, without assets, a display, network, or game services.

- Direct input changes the contact body's pose and velocity on exactly the next tick. Pending intent and direct flight cannot capture the berth; a settled tactical approach can. Cancelling entry keeps the source domain and tick.
- Committed travel retires the source contact body. Missing, stale, oversized and occupied destination profiles do not advance the tick or publish a body. The same arrival command succeeds once the matching clear site is supplied, with a new contact domain at the held tick. An exact duplicate is rejected.
- The resulting vessel reaches the destination wall and stops near X = 2 m under tactical control, after the caller's obstacle array has gone out of scope. It can settle back at the berth and traverse a return route to an explicitly empty prepared site.

Linux x86-64 / Clang 23.1.5 / libstdc++: 14 native CTests and both installed consumer cases passed in each of Release, Debug and non-PIE ASan/UBSan/LSan, with no display or network. A separate base-only SDK also passed its consumer and refused required `Renderer` and `Flight`. The Release Flight consumer's dynamic link table listed only the C/C++ runtimes and libm. The locked graph uses `conan-physics.lock` with Jolt `5.6.0@ngen/headless-double`; no lock or dependency changes were needed.

Reproduce with the [Flight SDK commands](../../creator-sdk.md#native-flight-and-crossings). This does not export or test the flagship renderer integration, Surveyors rules, saves, UI or assets as SDK contracts. It does not close #131 or start M6-A.
