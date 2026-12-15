# M8-A: direct aggression and travel

In the [two-pilot fixture](../../../game/security/encounter.hpp), **the pilot who acts cannot leave the system for 60 simulation seconds**. A surviving victim who has not acted can leave on the same tick. If the victim responds, that action starts the victim's own timer, even when the response is lawful. Taking damage never refreshes either timer.

## Rule boundary

One authority owns both fixed seats, the [arena](../M5/fixture-combat.md), and the [two systems](../../../game/travel/system_manifest.cpp). It retains the same `Encounter` object across reconnects and system changes. The host binds each authenticated pilot to a `Control` and replaces that binding on reconnect. This is a local handle, not a credential. The pilot supplies only the expected tick, encounter and rule revision, plus the destination for travel. Identity, location, permission, damage and the clock are not client choices.

The owner resolves commands in order, at most one accepted action per pilot per 60 Hz tick. The sole aggression source is a direct strike against the other pilot in the same system. A protected first strike without a grant inflicts normal damage and records the actor, victim, system and boundary before returning. The victim can defend against the original actor in that encounter. Reconnecting preserves defense. Ending the encounter or moving either pilot starts a new encounter and clears both defense and the pair's explicit permission, not the case or the travel restriction. A grant change invalidates old commands. Lawless combat creates no protected case.

Every accepted strike restarts **only the actor's** timer. The authoritative crossing checks the manifest route, the live vessel and elapsed ticks since that pilot's last strike. A strike on tick `t` blocks travel through `t + 3599`; `t + 3600` is eligible. Using elapsed ticks avoids deadline overflow. A rejection cannot consume the action or refresh the timer. Eight direct offenses fit without eviction. A ninth crime is refused before damage, leaving existing evidence intact.

## Verification

[Public tests](../../../tests/encounter.cpp) reproduced an unrecorded first strike, a replaced binding that could still act, premature pursuit, unrestricted retaliation travel, lawless crime, a stale grant, duplicate damage and travel by a destroyed vessel before the respective fixes. The final tests also cover grant revocation, departure and return, explicit encounter end, case capacity, timer refresh and tick exhaustion.

```sh
sh tools/prepare.sh flight-release
cmake --preset flight-release -DNGEN_INSTALL_SDK=ON
cmake --build --preset flight-release
ctest --preset flight-release --no-tests=error --output-on-failure
python3 -B tests/sdk_consumer.py build/flight-release release --flight
```

Linux x86-64, Clang 23.1.4/libstdc++, C++20, CMake 4.4.5, Ninja 1.13.2 and the locked Flight graph: 16/16 Release CTests and two relocated consumers passed. The local out-of-tree consumer run needed `--toolchain build/flight-release/conan_toolchain.cmake`. The encounter ran 206 assertions in 11 cases. Clang 23.1.5 Debug with non-PIE ASan/UBSan/LSan passed encounter, combat and travel. Format, scoped clang-tidy and actionlint passed. The encounter executable linked only standard runtimes. No rule code or headers were installed into the SDK.

A separate tools-disabled Pi session (`openai-codex/gpt-6.2-astra`) reviewed the source, dependencies, owner rules and tests. It found no blocking defect under the trusted host-binding assumption. This was static agent review, not human approval or a test rerun. Report SHA-256: `34f243f4e656b508149faf3060718f26fe078d40d7132bc151c5a3976ce65baf`.

`cross` represents a committed change of system, not a running flight or a change to every `Journey` consumer. M8-A alone did not implement police response or restart. The [M8-B follow-up](police-response.md) adds both at fixture scope. The travel timer does not determine when a crime expires. Live Nullfield admission, indirect aggression and integrated M8 performance remain separate.
