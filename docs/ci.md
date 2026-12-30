# CPU checks

[CPU foundation](../.github/workflows/cpu.yml) runs on every pull request, on `main` and `develop` pushes, and on manual dispatch. A newer revision cancels an older run of the same PR. Branch pushes and publication runs do not cancel each other. Use **Run workflow** for a fresh full matrix, including when diagnosing a suspect result. Normal dependency and compiler caches still apply.

`policy` checks every revision, including Gitleaks over full history, commitlint and the reviewed diff, formatting, workflow lint, script contracts and creator MCP. `required` fails if planning or policy failed, or if selected native work did not succeed. A skipped matrix is valid only for an explicit empty plan. Use `required` as the stable check name for branch rules, not a variable set of matrix jobs.

## Native selection

The [planner](../tools/ci_plan.py) compares the base to the actual checked-out merge, counting both sides of a rename. Only allowlisted Markdown changes on the integration path can omit all native work based on paths alone. Other changes always select Debug, Release, ASan/UBSan and TSan core jobs. Standalone Lua quests run with core Release.

| Changed inputs | Additional builds |
|---|---|
| Transport, pilot authority, prediction, replication, fleet | Transport Release with physics, fleet, relocated SDK, encounter recovery, handoff, direct reconnect and a [B8 fault and busy-receiver smoke test](../tests/region_trials.py) on private PostgreSQL and loopback. CI does not run the reserved timing trials. |
| Database migrations and regional store fixtures | Both transport and persistence Release |
| Other persistence sources | Private PostgreSQL Release and locally built flight and faction probes |
| Physics, navigation, travel, encounter | Flight, renderer, transport and persistence |
| Renderer, audio, shaders, graphical flight | Renderer Debug and ASan |
| Shared asset reader and engine tools | Renderer and offline assets |
| Offline importer and creator player | Assets Debug and ASan |
| Shared core, builds, CI, unclassified files, missing base or empty diff | Full matrix |

The full matrix has 13 native jobs. Each job analyzes its own compile database with [two tidy workers](../tools/ci_tidy.sh); the asset diagnostic verifier remains separate. An integration PR with multiple changes runs the union. PRs into `main` run every configuration.

## Reuse and release gates

Each eligible PR lane records a successful final step bound to the tested Git tree, PR number, both parents, hosted image version and architecture. The tree includes the workflow, compiler and tool pins, dependency locks, profiles and recipes. The topic tree alone is not proof that its merge was tested.

On a protected push, the planner verifies the signed merge and exactly one associated merged same-repository PR by `kyaulabs-bot`, the approval by `kyau` at that head, and a successful `cpu.yml` PR run. Every selected lane must have its own matching execution step. A `main` → `develop` back-merge checks the original promotion PR directly. A prior skip cannot serve as new execution evidence. The plan summary records the source run or lists the jobs to execute. Missing, incomplete or mismatched evidence causes fresh execution. No PR binaries or cache entries are evidence of passing tests.

Caches use GitHub's ref isolation. PR writes stay on the PR merge ref. An uncached default-branch push builds all configurations to seed future runs. Native keys separate image, architecture, preset, subsystem, recipes, locks, profiles and workflow. Keep only Conan package storage, tool downloads, Lua and PostgreSQL installation prefixes and bounded compiler caches, never account configuration, database contents or release payloads. A new image, changed inputs or eviction can make a run cold.

The [publisher](releasing.md) still waits for `cpu.yml` **push** success on the exact `main` SHA. Source packaging, checksums, release preflight, review and the signed back-merge remain separate gates.

## Timing comparison

For [PR #283](https://github.com/kyaulabs/ngen/pull/283), the preceding 12 successful first-attempt CPU runs had a median elapsed time of 37m 32.5s. GitHub-hosted Ubuntu 24.04 results below use the run attempt's start and finish, not the time a client spent polling. Warm means rerunning the same revision on the same PR ref.

| Configuration | Cold | Warm |
|---|---:|---:|
| [One policy job and caches](https://github.com/kyaulabs/ngen/actions/runs/49937878202), `a80ad41` | 43m 25s | 18m 05s |
| [Independent suites and parallel analysis](https://github.com/kyaulabs/ngen/actions/runs/49948091849), `115add0` | 17m 28s | 8m 11s |

Both stages ran all configurations. These are single pairs, not guarantees about a different image, load, cache population or future change. They measure workflow duration, not aggregate runner minutes or an end-to-end release.
