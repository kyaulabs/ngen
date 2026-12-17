# M9-C: one pilot, two hulls

[Signed source `1c241f3`](https://github.com/kyaulabs/ngen/commit/1c241f38975b78019f3d79cc20e8ae1702705772), tree `427a142215e2b3cb4fd2f40170d2e3f73baf0cb2`. [#41](https://github.com/kyaulabs/ngen/issues/41) checks a reference pair, not a live Nullfield session or a change to the [seeded fleet](seeded-fleet.md).

The [server](../../../apps/server/fighter_authority.cpp) steps a 48 × 16 × 16 m, 160,000 kg carrier and one 4 × 2 × 2 m, 1,000 kg fighter in the same buffered Jolt world at 60 Hz. Deployment checks a stationary entry 32 m along domain +X from the carrier. It leaves the pilot on the carrier. The host supplies a unique authority instance, the seat and vessel IDs, and an authenticated peer. The peer cannot select a loss or issue a lease.

Every accepted action advances the seat version, clears pending input and resets the applied sequence. One next-tick command can be staged. A receipt means the command actually ran, not just that it entered the queue. The unpiloted body coasts without thrust, braking or automatic attacks. Contact can still change motion.

| Owner event | Result checked by the [native tests](../../../tests/fighter.cpp) |
|---|---|
| Switch with queued thrust, then switch back | Only the newly leased hull takes fresh input. A delayed switch from the same vessel under its old version is still stale. |
| Leave the 1,000 m link | Centre distance is inclusive in three dimensions. The crossing command belongs to the fighter; the same step publishes a new carrier lease. The fighter remains deployed. Sequence 1 on the next lease belongs to the carrier. |
| Recall | At most 50 m. Beyond that, the request fails without changing control. Recovery returns control to the carrier. Redeployment creates a new body generation that ignores delayed loss of the previous body. |
| Fighter destroyed before or after switching | Loss matches a live body generation. The carrier gets a fresh lease. A destroyed fighter cannot be relaunched; there is no replacement inventory. |
| Carrier destroyed before or after disconnect | No more control or grant. A surviving fighter keeps stepping. Disconnect alone revokes input, not either body. A fresh admission starts on the carrier. |

These races use both orders of competing events at the owner barrier, not concurrent mutation. A separate thread could not switch or revoke control. The fixture uses direct flight controls and the existing input and snapshot codecs. Actions and loss notifications are typed host calls. The applied lease travels alongside the receipt in the host result, not in a new wire format.

## Camera and acknowledgment

The [client](../../../game/client/prediction/fighter.cpp) precomputes both direct camera frames from a trusted, same-barrier subscription. A local preview reads a cached frame. It does not change the confirmed lease. The test withheld an encoded switch acknowledgment, checked the old lease, then delivered the acknowledgment. A delayed response could not restore the recalled fighter. The host must discard the subscription on disconnect or carrier loss.

Review found that a fighter coasting beyond the camera's 16,384 m local envelope blocked carrier updates. A 12,000-step regression reproduced it. Sampling the mount around each hull's centre and restoring the translation in double precision kept both frames available. Review also found that the post-step lease could misidentify the crossing input. The failing check passed after the server retained the input's own lease before switching.

No network latency or display time was measured. Acknowledgment still requires delivery. No live switch transport, prediction handoff, rendering, asset streaming, installed SDK extension, regional dilation or integrated M9 acceptance is claimed.

## Verification

```sh
sh tools/prepare.sh transport-release
cmake --preset transport-release
cmake --build --preset transport-release --parallel 1 --target pilot_authority_tests
build/transport-release/pilot_authority_tests '[fighter]'
ctest --preset transport-release -R '^pilot_authority$' --no-tests=error -V
```

Linux 7.3.7-hardened1-1-hardened, i7-1185G7, Clang 23.1.4 C++20 Release, Jolt 5.6.0 and Catch2 3.16.0. The 12 fighter cases passed 4,464 assertions. Combined Release passed 25/25, Flight with Lua 23/23 and relocated SDK checks 4/4. Clang 23.1.5 non-PIE ASan/UBSan with leak detection passed 7/7 selected tests: physics, flight, travel, fleet, pilot authority, pilot prediction and replication. No skips or sanitizer diagnostics. Both fleet activity lines matched M9-A. Format, scoped tidy, ShellCheck, actionlint and 39 automation tests passed.

Independent tools-disabled Pi review reported both issues above. Its recheck passed (SHA-256 `87864fe3464795a8f6e014d75316f295909c379c7cabaf4e3eda94997983de58`). This was static inspection, not independent execution or human acceptance.
