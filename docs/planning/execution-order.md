# NGEN execution order

Use this file when asked to continue the roadmap. It gives one single-stream
order for every remaining issue on [NGEN Roadmap Project #4][board], with creator
work interleaved into the flagship milestones rather than postponed until the end.
**Handoff** rows mark work moving into the Space MMO repo or an independently
deployed service. Letter suffixes insert those checkpoints without renumbering
existing steps.

Reference snapshot: **2026-11-17**, repository baseline `7dfe1c2f`, twelve open
milestones and **67 open issues / 67 Todo cards**. Membership was checked against
actual issues and project cards, not cached milestone counters. The accepted
M1–M3 foundation and published source-only 0.1.0/0.1.1 are the baseline; do not
restart them or relabel historical evidence. Individual ADR statuses remain intact.

The linked issues own each task's outcome, dependencies, proposed source areas and
acceptance evidence. [Milestones](milestones.md) owns integrated acceptance;
[creator scope](creator-toolchain.md) defines C1/C2 boundaries. This file adds an
execution sequence, not replacement requirements, new tracker records or a blanket
implementation/spending/deployment authorization. This planning request starts no
engine, game or MCP implementation.

## Current position

| Field | Value |
|---|---|
| Last verified step | **62 — [M13-A #61](https://github.com/kyaulabs/ngen/issues/61)**: [private Nullfield Linux x86-64 install](https://github.com/kyaulabs/ngen/issues/61#issuecomment-8214048144). The SDL client, headless server and local launcher use NGEN 0.32.1 EXACT. The [M10 handoff](../evidence/M10/acceptance.md) and [M11-E nebula](../evidence/M11/distant-nebula.md) passed separately and are not in this kit. |
| Release scope | [Game-only](../adr/0012-optional-currency-settlement.md#game-only-release-scope): keep the internal economy and exclude external deposits and withdrawals. M12 (57–61, including 57a) is deferred. |
| Maintenance | The owner allows planned restarts. The [single-pilot checkpoint](../evidence/M6/pilot-restart.md) and [two-pilot shared contact restart](../evidence/M6/contact-restart.md) passed at reference scope. Both pilots [resumed twice](../evidence/M6/second-restart.md) using a new checkpoint after acting. When the active server died without a new checkpoint, the launcher [refused rollback](../evidence/M6/crash-refusal.md). This is not crash recovery, a live game or an M10 transfer. |
| Recovery target | [Zero confirmed progress lost](simulation-network-persistence.md#server-process-loss) if only the server process dies. The launcher, host and storage must survive. The [two-pilot rehearsal](../evidence/M6/encounter-crash.md) recovered all confirmed progress at six interruption points and across [two consecutive losses](../evidence/M6/encounter-crash.md#two-consecutive-losses). This is not a production guarantee. |
| Next step | **63 — [M13-B #62](https://github.com/kyaulabs/ngen/issues/62)**: define the production account and session boundary before review. The candidate has only a local development issuer. No production identity service, binary publication or deployment is authorized. M11-A–D remain deferred. |

Resume request: **“Read `docs/planning/execution-order.md` and continue from the
next incomplete step.”** A later implementation request supplies the work scope;
within that authorization, continue normally without per-command approval prompts.

## How to follow the order

1. Refresh the next issue, its discussion, project status and actual checkout.
   Confirm linked dependencies and entry decisions from evidence, not just a
   closed-card count. Reuse working code instead of implementing it twice.
2. Work in ascending step order. These are scheduling choices among valid
   dependencies, not a change to GitHub's dependency graph. In particular, full
   C1/C2 completion before M6 is the chosen schedule; the existing hard creator
   prerequisite for M5 is C1-A/B.
3. Before each implementation, map the issue's proposed paths to the actual code,
   select its public test seam and use the project's real native commands. Future
   tool/API names and test targets must not be invented in advance. Follow TDD,
   applicable checks, review and normal signed/approved Git Flow.
4. Mark a row complete only after its actual acceptance and required integration
   checks. Update the current-position fields and add a brief source/PR/evidence
   link in the progress record. A merged PR alone does not close a milestone.
5. At each checkpoint, complete the integrated scenario and required reviews from
   `milestones.md` before crossing its dependent entry gate. Preserve resource,
   licensing, offline/headless and source-bound hardware/evidence limits.
6. If a prerequisite or task changes, record the blocker and revise the order
   visibly. Do not silently skip it, weaken a check or expand scope. A later
   independent task may be rescheduled with an explained dependency-safe update.

`[ ]` means uncompleted work, not permission to execute it. At optional steps,
record **selected**, **deferred** or **rejected**; do not mark unperformed work done.
On resumption, the next incomplete step means the first incomplete **applicable**
row. Explicitly deferred/rejected optional rows are not eligible for the current
release, even though their boxes remain unchecked. No dates, team size, paid
services or capacity promise are implied.

## 01–10: SDK baseline, precision and astronomical travel

Start with a minimal external engine consumer; do not freeze provisional world or
coordinate APIs before the M4 precision decision. Reuse the current inspector and
asset/build paths. Establish human-usable operations before exposing them to MCP.

| Step | Done | Issue | Outcome |
|---|---|---|---|
| 01 | [x] | [C1-A #72](https://github.com/kyaulabs/ngen/issues/72) | Expose the minimal consumable engine SDK boundary. |
| 02 | [x] | [C1-B #73](https://github.com/kyaulabs/ngen/issues/73) | Create, validate, build/cook/test/run/package one standalone project. |
| 03 | [x] | [M4-A #11](https://github.com/kyaulabs/ngen/issues/11) | Implement canonical cell/offset coordinates and explicit nonrotating frame transforms. |
| 04 | [x] | [M4-B #12](https://github.com/kyaulabs/ngen/issues/12) | Transfer one local physics domain between origins at a tick barrier. |
| 05 | [x] | [C1-C #74](https://github.com/kyaulabs/ngen/issues/74) | Author and save a bounded reusable 3D scene. |
| 05a | [x] | [M4-F #97](https://github.com/kyaulabs/ngen/issues/97) | Simulate and render a bounded cosmetic particle fixture across a live origin transfer. |
| 05b | [x] | [M4-G #98](https://github.com/kyaulabs/ngen/issues/98) | Produce and read back GPU motion vectors across frame epochs. |
| 06 | [x] | [M4-C #13](https://github.com/kyaulabs/ngen/issues/13) | Verify combined rendering and prediction history after M4-F/G. |
| 07 | [x] | [M4-D #14](https://github.com/kyaulabs/ngen/issues/14) | Implement one committed warp trajectory with entry/transit/exit states. |
| 08 | [x] | [C1-D #55](https://github.com/kyaulabs/ngen/issues/55) | Connect owned play/inspection/reload and remove one measured authoring bottleneck. |
| 09 | [x] | [C2-A #77](https://github.com/kyaulabs/ngen/issues/77) | Select/pin a local MCP protocol/SDK and expose scoped discovery/read operations. |
| 10 | [x] | [M4-E #15](https://github.com/kyaulabs/ngen/issues/15) | Stream connected authored/procedural system manifests with prefetch, proxies and bounded eviction. |

**Before 01/02/09:** record the scoped ADR 0018 decisions; do not ratify unrelated
proposals or build a speculative universal plugin/command framework.
**Before 03:** the owner accepted the scoped ADR 0003 arithmetic contract and
entry model. **Before 04:** agree on contact tolerances and the representative
1 km fixture. The analytic evidence does not accept live origin transfers.
**Before 06:** finish and verify both M4-F and M4-G. Keep their rendering
and GPU readback separate from the existing CPU-projected motion evidence.
**After 10:** close M4's integrated two-system traversal, origin/history, streaming
failure and budget gates. Verify the fixture’s one protected system and one lawless
system, including protected NPC starts and no sector overrides. This is manifest
data, not an assertion that M8 police are implemented.

## 11–22: Miniature offline game, usable creators and complete local MCP

Use the game to exercise real authoring needs. The non-space sample independently
checks that the engine is reusable. MCP is an adapter to C1 operations, not a second
validation path or a shortcut to host/production authority.

| Step | Done | Issue | Outcome |
|---|---|---|---|
| 11 | [x] | [M5-A #16](https://github.com/kyaulabs/ngen/issues/16) | Apply one local inventory/currency transfer through an idempotent transaction kernel. |
| 12 | [x] | [M5-B #17](https://github.com/kyaulabs/ngen/issues/17) | Make a mining command reserve and transfer a bounded resource yield. |
| 13 | [x] | [M5-C #18](https://github.com/kyaulabs/ngen/issues/18) | Resolve the two fixture weapons against hull/component health through one damage path. |
| 14 | [x] | [C2-B #78](https://github.com/kyaulabs/ngen/issues/78) | Apply project/source/scene edits through validated creator operations. |
| 15 | [x] | [M5-D #19](https://github.com/kyaulabs/ngen/issues/19) | Transition a destroyed fixture ship into one wreck and one repeatable starter recovery entitlement. |
| 16 | [x] | [M5-E #20](https://github.com/kyaulabs/ngen/issues/20) | Permit the fixture market transaction through a docking state machine. |
| 17 | [x] | [C2-C #79](https://github.com/kyaulabs/ngen/issues/79) | Run bounded authorized build/cook/test/package jobs. |
| 18 | [x] | [M5-F #21](https://github.com/kyaulabs/ngen/issues/21) | Run and save one bounded first-party faction/career quest through the playable loop. |
| 19 | [x] | [C1-E #75](https://github.com/kyaulabs/ngen/issues/75) | Publish redistributable space/non-space samples and task-oriented SDK documentation. |
| 20 | [x] | [C1-F #76](https://github.com/kyaulabs/ngen/issues/76) | Accept an independently used creator workflow and packaged non-space game. |
| 21 | [x] | [C2-D #80](https://github.com/kyaulabs/ngen/issues/80) | Inspect/control only an owned development playtest. |
| 22 | [x] | [C2-E #81](https://github.com/kyaulabs/ngen/issues/81) | Prove game creation and abuse containment through real MCP messages. |
| 22a | [x] | [M6 handoff #131](https://github.com/kyaulabs/ngen/issues/131) | Nullfield's clean-checkout offline run passed against NGEN v0.24.0. The exact tested tree reached Nullfield `main`; #131 closed automatically. |

**Before 17/21:** establish explicit project execution authority, proven host
isolation, bounded owned jobs and development sessions. No credential inheritance,
unrestricted shell, live shard or implicit network/spending/publication grant.
**After 18:** [M5 offline acceptance](../evidence/M5/acceptance.md) records the
saved windowed loop, one-hour B4 run, recorded owner playthrough and independent
live gameplay/economy review. The recordings, saves and raw playtest logs stay
local. Teaching security rules is not a substitute for M8 enforcement.

**Sequencing exception:** The owner authorized step 19 while the M5 review was
pending. C1-E depends on C1-A–D, not M5 acceptance. This did not waive M5's
review requirement for step 22a.
**After 20:** accept the independently used C1 workflow and supported sample/package
results. **After 22:** accept C2's real protocol/authoring/build/play and abuse/cleanup
checks. A scripted MCP client is protocol evidence, not fabricated AI-host usage.
C1/C2 releases can ship independently of MMO production, when separately authorized.

## 23–28: Authoritative multiplayer

After M5 and full C1/C2 acceptance, finish **22a before 23**: prove the offline
slice from a clean Space MMO checkout, promote the tested change to the game's
`main` and verify #131 closure before assembling its server. Game design and
website work can start earlier. Keep transport and database dependencies out of
the offline game and generic engine path.

| Step | Done | Issue | Outcome |
|---|---|---|---|
| 23 | [x] | [M6-A #22](https://github.com/kyaulabs/ngen/issues/22) | Run the M5 simulation in one [headless server process](../evidence/M6/headless-server.md); match the offline receipts and saved state. |
| 24 | [x] | [M6-B #23](https://github.com/kyaulabs/ngen/issues/23) | Authenticate bounded loopback sessions with short-lived certificates over pinned GNS 1.6.1. |
| 25 | [x] | [M6-C #24](https://github.com/kyaulabs/ngen/issues/24) | Apply one bounded pilot input per native tick and publish authoritative snapshots and receipts on loopback. |
| 26 | [x] | [M6-D #25](https://github.com/kyaulabs/ngen/issues/25) | Predict one locally controlled ship and replay only still-future inputs after an authoritative correction. |
| 27 | [x] | [M6-E #26](https://github.com/kyaulabs/ngen/issues/26) | In the authenticated loopback fixture, keep critical records within each recipient's payload budget and refresh missing baselines. |
| 28 | [x] | [M6-F #27](https://github.com/kyaulabs/ngen/issues/27) | Run 32 authenticated loopback clients for 30 minutes under delay, loss and reordering; retain the harness and per-peer results. |
| 28a | [x] | [M6 handoff #132](https://github.com/kyaulabs/ngen/issues/132) | Nullfield's client and headless server passed the [integrated loopback acceptance][m6-handoff] on the same installed NGEN v0.32.1 SDK; the reviewed build reached `main`. |

**28a gate:** Nullfield verified authority, sessions, reconciliation and the
adverse-network scenario at the [selected cadence](../adr/0006-commands-and-time.md#m6-integration-candidate).
It used the installed [launcher-owned issuer](../evidence/M6/loopback-dev-issuer.md)
and [sustained-flight prediction fix](../evidence/M6/pilot-snapshot-range.md).
Acceptance covers single-host loopback with independent flight domains, not
public deployment, larger player counts or cross-platform determinism.

## 29–35: Durable economy, property and faction simulation

Property follows the durable transfer/checkpoint foundation, before faction and
sovereignty work builds on it. Keep asset title separate from jurisdiction and the
server process's authority to write state.

| Step | Done | Issue | Outcome |
|---|---|---|---|
| 29 | [x] | [M7-A #28](https://github.com/kyaulabs/ngen/issues/28) | Commit one durable GameCredit transfer with balanced journal, receipt and transactional outbox. |
| 30 | [x] | [M7-B #29](https://github.com/kyaulabs/ngen/issues/29) | Restore a versioned vessel position and later committed GameCredit outcomes into empty staging. |
| 31 | [x] | [M7-G #71](https://github.com/kyaulabs/ngen/issues/71) | Persist versioned property titles and explicitly revocable resource/access rights for stations, planets, moons and sectors. |
| 32 | [x] | [M7-C #30](https://github.com/kyaulabs/ngen/issues/30) | Settle explicit fixed-price buy and sell fills atomically under contention. |
| 33 | [x] | [M7-D #31](https://github.com/kyaulabs/ngen/issues/31) | Complete one offline manufacturing job from reserved ore with capped elapsed time. |
| 34 | [x] | [M7-E #32](https://github.com/kyaulabs/ngen/issues/32) | Repeatedly activate and retire one factory and tender detail scene shared by overlapping visits. |
| 35 | [x] | [M7-F #33](https://github.com/kyaulabs/ngen/issues/33) | Supply, establish and lose one lawless NPC outpost; change the career contract without changing title or jurisdiction. |
| 35a | [x] | [M7 handoff #133](https://github.com/kyaulabs/ngen/issues/133) | Nullfield's [paired restore][m7-handoff] preserved an acknowledged fill, inventory, holds and balances through a staging restart. The signed promotion auto-closed #133. |

**M7 gate:** [Accepted](../evidence/M7/acceptance.md) for the bounded economy,
recovery on surviving storage and local worker service. The [full corpus](../evidence/M7/economy-corpus.md)
predates the queue. The later [worker trials](../evidence/M7/economy-latency.md)
measured neither end-to-end game latency nor host-loss protection. The offline
game and installed SDK still do not require PostgreSQL.

## 36–40: Protected-space law, NPC police and lawless sovereignty

Protected space is punitive, not invulnerable. Lawless combat does not authorize
forged commands or economic duplication. Starter NPC jurisdiction remains binding.

| Step | Done | Issue | Outcome |
|---|---|---|---|
| 36 | [x] | [M8-A #34](https://github.com/kyaulabs/ngen/issues/34) | Classify direct aggression and lock the acting pilot's inter-system travel for 60 simulation seconds. |
| 37 | [x] | [M8-B #35](https://github.com/kyaulabs/ngen/issues/35) | Dispatch on the first offense, arrive after five simulation seconds and resolve by ten or earlier ship loss. |
| 38 | [x] | [M8-C #36](https://github.com/kyaulabs/ngen/issues/36) | Attribute indirect aggression and enforce explicit anti-exploit rules. |
| 39 | [x] | [M8-D #37](https://github.com/kyaulabs/ngen/issues/37) | Commit one player claim/capture/transfer through property and sovereignty rules. |
| 40 | [x] | [M8-E #38](https://github.com/kyaulabs/ngen/issues/38) | Run an adversarial security/sovereignty replay. |

**After 40:** [M8 accepted](../evidence/M8/acceptance.md) for the bounded replay and 32-client timing fixture. The separate security/game-rule review passed. No tested unauthorized mutation succeeded; the protected victim could still lose a ship.

## 41–46: Measured fleet scale and time dilation

| Step | Done | Issue | Outcome |
|---|---|---|---|
| 41 | [x] | [M9-A #39](https://github.com/kyaulabs/ngen/issues/39) | Encode the complete fleet workload as a seeded scenario. |
| 42 | [x] | [M9-B #40](https://github.com/kyaulabs/ngen/issues/40) | Apply explicit admission and saturation policy at every bounded fleet resource. |
| 43 | [x] | [M9-C #41](https://github.com/kyaulabs/ngen/issues/41) | Deploy one controllable fighter and transfer pilot control through a versioned lease. |
| 44 | [x] | [M9-D #42](https://github.com/kyaulabs/ngen/issues/42) | Remove the largest measured fleet bottleneck without changing semantics. |
| 45 | [x] | [M9-E #43](https://github.com/kyaulabs/ngen/issues/43) | Advance fixed simulation steps at an announced regional time scale. |
| 46 | [x] | [M9-F #44](https://github.com/kyaulabs/ngen/issues/44) | Execute the integrated fleet and overload soak on recorded hardware. |

**After 46:** [M9 accepted](../evidence/M9/acceptance.md) for the fixed manifest, bounded admission and measured dilation on the reserved guest. Independent performance and gameplay reviews passed at that scope. No live game, maximum capacity or distributed authority claim.

## 47–51: Fenced regional handoff

**Entry check:** [one-owner capacity](../evidence/M9/independent-regions.md) met the
combined 25 ms p99 budget with one full B7 fleet but not two. This is not a
host limit. [Local scheduling](../evidence/M9/local-scheduling.md) met every
30 Hz deadline with both schedules. Only separate local owners consistently
kept each owner's work within budget. Keep interacting ships together.
**Selected by the owner:** transfer [one intact encounter](../adr/0011-regional-scaling-and-fencing.md#m10-reference-scope)
between two simulation processes. Keep both pilots, contacts and combat together.
Use PostgreSQL to protect ship and cargo changes. The global economy stays
separate. This does not replace single-process operation for ordinary play.

| Step | Done | Issue | Outcome |
|---|---|---|---|
| 47 | [x] | [M10-A #45](https://github.com/kyaulabs/ngen/issues/45) | Enforce monotonically increasing region epochs at all authoritative write boundaries. |
| 48 | [x] | [M10-B #46](https://github.com/kyaulabs/ngen/issues/46) | Publish one durably recoverable migration snapshot at an exact tick boundary. |
| 49 | [x] | [M10-C #47](https://github.com/kyaulabs/ngen/issues/47) | Implement prepare/quiesce/commit/resume for one region transfer. |
| 50 | [x] | [M10-D #48](https://github.com/kyaulabs/ngen/issues/48) | Route clients across the committed owner change without resetting identity. |
| 51 | [x] | [M10-E #49](https://github.com/kyaulabs/ngen/issues/49) | Execute 10,000 fault-injected transfers and a dense-boundary scenario. |

**After 51:** accept fencing, durable handoff/recovery, partition and measured-pause
evidence with the required distributed-systems review. Two processes do not prove
five-figure concurrency.

## 52–56: Conditional M11 graphics selection

**Owner selection:** defer the pass graph, GPU culling, upscaling and advanced
lighting. Bring #54 forward because its dependency is the accepted M4 crossing,
not migration or another M11 feature. Keep the default Vulkan path available.

**Decision checkpoint:** explicitly select or defer each feature using measured
benefit/platform/licensing evidence. Unselected work does not block the game-only
path. If selected, execute the applicable rows in the order below and accept their
basic-path/resource regressions before M13. If deferred/rejected, record the choice
without checking its box or claiming its feature passed. Earlier research is
possible, but rescheduling requires an explicit dependency-safe update to this file.

| Step | Done | Issue | Outcome |
|---|---|---|---|
| 52 | [ ] | [M11-A #50](https://github.com/kyaulabs/ngen/issues/50) | Adopt a pass graph only after a fixed-schedule versus proven-library comparison. |
| 53 | [ ] | [M11-B #51](https://github.com/kyaulabs/ngen/issues/51) | Move one measured culling/LOD workload to GPU-generated indirect draws. |
| 54 | [ ] | [M11-C #52](https://github.com/kyaulabs/ngen/issues/52) | Integrate one selected DLSS/DLAA/FSR backend through a stable input contract. |
| 55 | [ ] | [M11-D #53](https://github.com/kyaulabs/ngen/issues/53) | Add one selected GI or ray-traced effect with a tested basic lighting path. |
| 56 | [x] | [M11-E #54](https://github.com/kyaulabs/ngen/issues/54) | Add one bounded nebula/volumetric effect to the astronomical scene. |

## 57–61: Conditional M12 settlement decision

**Owner decision (2026-12-19):** the game-only release excludes external currency
transfers. Keep the rows below unchecked. No settlement service or repository is
needed for this scope. If the owner later selects M12, follow the order below;
legal work, custody, experiments, spending and public transfers each require
separate authorization.

| Step | Done | Issue | Outcome |
|---|---|---|---|
| 57 | [ ] | [M12-A #56](https://github.com/kyaulabs/ngen/issues/56) | Obtain a written feasibility decision for the exact token and custody model. |
| 57a | [ ] | [M12 handoff #134](https://github.com/kyaulabs/ngen/issues/134) | Record the optional settlement service boundary and decide its repo placement at M12. |
| 58 | [ ] | [M12-B #57](https://github.com/kyaulabs/ngen/issues/57) | Specify one deposit/withdrawal state machine against the accepted ledger. |
| 59 | [ ] | [M12-C #58](https://github.com/kyaulabs/ngen/issues/58) | Execute one pinned chain/token adapter in an isolated test environment. |
| 60 | [ ] | [M12-D #59](https://github.com/kyaulabs/ngen/issues/59) | Validate the selected signer/custody boundary and emergency procedure. |
| 61 | [ ] | [M12-E #60](https://github.com/kyaulabs/ngen/issues/60) | Assemble independent contract/custody/legal findings into a release decision. |

**Before 57:** verify the required M0 policy/rights facts and authority for legal
work/costs. **Before 57a:** verify M7 acceptance and M12-A feasibility. **Before
58–61:** if separately selected, record the service/repo boundary and pass the
applicable legal, security and experiment gates. A no-go or deferral does not block
the game-only path. Public funds/transfers are never authorized
by a checked planning box. Record no-transfer scope or accepted selected-M12
findings before the M13 entry checkpoint.

## 62–67: Production hardening and authorized rollout

Enter after M10, full C1/C2 and selected release features pass their existing gates.
M12 is required only if external transfers ship. Freeze and name the exact release
scope; do not let optional experiments drift into it without acceptance.

| Step | Done | Issue | Outcome |
|---|---|---|---|
| 62 | [x] | [M13-A #61](https://github.com/kyaulabs/ngen/issues/61) | Produce an installable client/server release candidate from the reviewed commit. |
| 63 | [ ] | [M13-B #62](https://github.com/kyaulabs/ngen/issues/62) | Close the production account/session and abuse-control threat model. |
| 64 | [ ] | [M13-C #63](https://github.com/kyaulabs/ngen/issues/63) | Prove recovery within the selected durability and availability objectives. |
| 65 | [ ] | [M13-D #64](https://github.com/kyaulabs/ngen/issues/64) | Establish capacity and cost for the first launch population. |
| 66 | [ ] | [M13-E #65](https://github.com/kyaulabs/ngen/issues/65) | Rehearse monitoring, staged rollout and rollback with the release candidate. |
| 66a | [ ] | [M13 handoff #135](https://github.com/kyaulabs/ngen/issues/135) | Record the MMO project's release and rollback owner, pinned engine version and transfer scope. |
| 67 | [ ] | [M13-F #66](https://github.com/kyaulabs/ngen/issues/66) | Approve the exact release scope and perform only the authorized rollout. |

**Before 67:** finish **66a** and obtain the existing independent reviews,
operating budget/coverage, explicit rollout authorization and M12 public-transfer
permission if applicable.
A plan, successful rehearsal or target population is not permission to deploy or
claim measured capacity. Close M13 only with its actual release/operations evidence.

## Progress record

Keep this short: completed step or explicit optional-selection decision, source/PR,
actual verification and remaining blocker. Update the current position above when
work advances. Do not use this log instead of the issue's complete acceptance.

| Step / decision | Source or PR | Accepted evidence / remaining blocker |
|---|---|---|
| Planning baseline | `7dfe1c2f`; live Project #4 checked 2026-11-17 | Sequence recorded against the live issue and milestone contracts. |
| 01 — C1-A | [PR #87](https://github.com/kyaulabs/ngen/pull/87), `93c7339`; [SDK guide](../creator-sdk.md) | Relocated headless and graphical consumer tests passed; validated Wayland first light passed. Push and PR checks passed on the feature tip. The [integration push](https://github.com/kyaulabs/ngen/actions/runs/44173501462) failed the merge-body line-length rule; the [manual workflow on the same SDK merge](https://github.com/kyaulabs/ngen/actions/runs/44174740056) passed 4/4 with its normal dispatch range. This does not clear the original message failure. No release or Windows SDK claim. |
| 02 — C1-B | [Issue #73](https://github.com/kyaulabs/ngen/issues/73); [starter guide](../creator-project.md) | Linux x86-64/Clang 23 Release: fresh source archive extracted, cooked, configured against an installed SDK, built, tested and run. Malformed schema, asset/build failure and non-overwriting package behavior verified in the native asset suite. Existing asset and runtime limits remain unchanged. No public binary, Windows, or general editor/MCP claim. |
| 03 — M4-A | [Issue #11](https://github.com/kyaulabs/ngen/issues/11); [ADR 0003](../adr/0003-hierarchical-coordinates.md); [precision evidence](../evidence/M4/precision-entry.md) | Approved coordinate contract exercised in six C++ cases, including 10,000 analytic round trips. Existing contact screening is separate: the 1 km single box was rejected. No live rebase, 1 km contact pass, or renderer change. |
| 04 — M4-B | [Issue #12](https://github.com/kyaulabs/ngen/issues/12); [live transfer evidence](../evidence/M4/live-origin-transfer.md) | 10,000 translations each for 10 m, 100 m and two-section 1 km hulls. Contact states matched the controls; position, tether length and velocity stayed within the approved limits. No renderer/prediction or inter-world transfer claim. |
| 05 — C1-C | [Issue #74](https://github.com/kyaulabs/ngen/issues/74); [scene authoring guide](../creator-scene.md) | Linux CLI edits, validates, saves, reloads and exports a bounded scene. Undo/redo and rejected stale, invalid and failed writes verified; the archived scene's referenced asset cooks and runs in the starter. No GUI, runtime scene interpretation, owned play/reload or MCP claim. |
| 05a — M4-F | [Issue #97](https://github.com/kyaulabs/ngen/issues/97); [particle evidence](../evidence/M4/cosmetic-particles.md) | The bounded pool followed live Jolt frames, and the synthetic GPU fixture matched fixed-origin/default HDR readbacks on Intel. The accepted flight preset and its mesh exhaust are unchanged. |
| 05b — M4-G | [Issue #98](https://github.com/kyaulabs/ngen/issues/98); [motion attachment evidence](../evidence/M4/motion-vector-attachment.md) | Opt-in Vulkan output shares mesh depth and mask tests. A live Jolt rebase matched the fixed-origin GPU bytes; all valid pixels stayed within 0.25 px. No upscaler or combined M4-C acceptance. |
| 06 — M4-C | [Issue #13](https://github.com/kyaulabs/ngen/issues/13); [combined history evidence](../evidence/M4/combined-frame-history.md) | Aligned poses and retained physical navigation across 120 live rebases. Near/far HDR, shadow and motion readbacks matched in a separate combined GPU fixture, including visible particles. No automatic origin scheduling, warp or network prediction. |
| 07 — M4-D | [Issue #14](https://github.com/kyaulabs/ngen/issues/14); [bounded warp evidence](../evidence/M4/bounded-warp.md) | A headless one-way journey crossed 36 cells and resumed real Jolt contacts only at the prepared, clear destination. Entry cancels before commitment; repeated arrivals preserve the existing body. No streaming or interactive warp. |
| 08 — C1-D | [Issue #55](https://github.com/kyaulabs/ngen/issues/55); [board playtest](../creator-play.md) | Owned Linux play/inspect/reload preserves the active snapshot on failed cooks and shares saved revision checks. Four transform edits use one cook instead of four. No project code executes. |
| 09 — C2-A | [PR #112](https://github.com/kyaulabs/ngen/pull/112); [creator MCP guide](../creator-mcp.md) | Real Linux stdio client read SDK/schema resources and metadata for one launcher-granted project. No writes, execution or listener. |
| 10 — M4-E | [PR #128](https://github.com/kyaulabs/ngen/pull/128); [flight acceptance](../evidence/M4/flight-acceptance.md) | File-backed two-system flight kept queuing frames through faults. GPU residency and corrected collision preceded arrival. Healthy and recovered runs stayed within the fixed frame gate; no production catalog or interactive warp. |
| 11 — M5-A | [PR #137](https://github.com/kyaulabs/ngen/pull/137); [local market evidence](../evidence/M5/local-market.md) | The offline buy/sell fixture conserved inventory and credits; replay, conflict, rejection and saturation passed. [Integration CPU](https://github.com/kyaulabs/ngen/actions/runs/45096798487) covered the signed merge. No persistence or integrated M5 acceptance. |
| 12 — M5-B | [PR #140](https://github.com/kyaulabs/ngen/pull/140); [bounded mining evidence](../evidence/M5/bounded-mining.md) | Concurrent and repeated claims preserved ore and cargo bounds. The explicit finite replenishment fixture conserved 13 units. See [integration CPU](https://github.com/kyaulabs/ngen/actions/runs/45119163774). No persistence or integrated M5 acceptance. |
| 13 — M5-C | [PR #143](https://github.com/kyaulabs/ngen/pull/143); [fixture combat evidence](../evidence/M5/fixture-combat.md) | Both weapons used the same first-contact damage path. All accepted projectiles resolved through saturation and shooter loss. See [integration CPU](https://github.com/kyaulabs/ngen/actions/runs/45222049044). No moving-target or integrated M5 acceptance. |
| 14 — C2-B | [PR #146](https://github.com/kyaulabs/ngen/pull/146); [validated edit evidence](../evidence/C2/validated-edits.md) | Real stdio preview and apply shared CLI operations and rejected stale, malformed and out-of-scope edits. See [integration CPU](https://github.com/kyaulabs/ngen/actions/runs/45270750062). No build/play grant or full C2 acceptance. |
| 15 — M5-D | [PR #149](https://github.com/kyaulabs/ngen/pull/149); [wreck/recovery evidence](../evidence/M5/wreck-recovery.md) | Loss and salvage kept surviving cargo with one owner under contention. Repeated recovery granted empty starters without sellable items. See [integration CPU](https://github.com/kyaulabs/ngen/actions/runs/45311770489). No durable wrecks or integrated M5 acceptance. |
| 16 — M5-E | [PR #152](https://github.com/kyaulabs/ngen/pull/152); [docking market evidence](../evidence/M5/docking-market.md) | The current docked ticket alone admitted trade. Abort and departure closed access; re-docking preserved vessel, cargo and receipts. See [integration CPU](https://github.com/kyaulabs/ngen/actions/runs/45343735796). No live contacts or integrated M5 acceptance. |
| 17 — C2-C | [PR #155](https://github.com/kyaulabs/ngen/pull/155); [owned job evidence](../evidence/C2/owned-jobs.md) | Real local stdio ran isolated cook/build/test/package. Stale and overlapping jobs were denied; cancelled work left no populated scope or archive. See [integration CPU](https://github.com/kyaulabs/ngen/actions/runs/45476150988). No playtest control or full C2 acceptance. |
| 18 — M5-F | [PR #158](https://github.com/kyaulabs/ngen/pull/158); [saved Surveyors evidence](../evidence/M5/saved-survey.md) | Both headless routes kept ore and credits conserved on loss, recovery, sale and replay. See [integration CPU](https://github.com/kyaulabs/ngen/actions/runs/45542583248). This checkpoint was headless; see the integrated gate above for current status. |
| 19 — C1-E | [PR #178](https://github.com/kyaulabs/ngen/pull/178); [sample guide](../../samples/README.md) | Both samples built and ran against an installed SDK and packaged their public sources, marker and license. The board layout passed owned play. [Integration CPU](https://github.com/kyaulabs/ngen/actions/runs/45917255343) passed 4/4. |
| 20 — C1-F | [Creator acceptance](../evidence/C1/creator-acceptance.md); [bootstrap fix #181](https://github.com/kyaulabs/ngen/pull/181) | A separate, owner-approved Pi walkthrough reproduced the modified 64 mm board from its source package and verified the corrected toolchain setup in a fresh checkout and empty Conan cache. No independent human or M5 sign-off is claimed. |
| 21 — C2-D | [PR #184](https://github.com/kyaulabs/ngen/pull/184); [owned playtest evidence](../evidence/C2/owned-playtest.md) | Separate board-only grant exercised start, inspect, reload and stop over stdio. Stale/foreign sessions were denied and teardown left the other client running. [Integration CPU](https://github.com/kyaulabs/ngen/actions/runs/46051254950) passed 4/4. No live control at this checkpoint. |
| 22 — C2-E | [PR #187](https://github.com/kyaulabs/ngen/pull/187); [integrated stdio evidence](../evidence/C2/creator-workflow.md) | A scripted client created, edited, tested, played and packaged a fresh board under separate grants. Stale identities, a bounded request burst and cancellation passed. [Integration CPU](https://github.com/kyaulabs/ngen/actions/runs/46112542176) passed 4/4. No AI-host usability or M5 acceptance is claimed. |
| 22a — Nullfield playable verification | [Acceptance evidence](https://github.com/kyaulabs/ngen/issues/131#issuecomment-7285818194); [Nullfield PR #3](https://github.com/kyaulabs/nullfield/pull/3); [Nullfield promotion #4](https://github.com/kyaulabs/nullfield/pull/4) | A clean Nullfield checkout at `dadd25e8f22b295dae5c479eb3280b9c2657e9ff` used the installed [NGEN v0.24.0](https://github.com/kyaulabs/ngen/releases/tag/v0.24.0) Flight and Assets SDK. Release and instrumented CTests each passed 3/3. Automated keyboard input drove the actual offline SDL window through victory, loss/recovery/salvage, and save/reopen with unchanged receipts and save bytes on replay. This was not a human review. Signed `main` merge `686c6607d6f544f3082e69c667bb32a8e607c20b` preserved the exact tested tree. Verified #131 auto-closure as completed and its Roadmap status as Done. |
| 23 — M6-A | [Headless server evidence](../evidence/M6/headless-server.md) | One process ran the full Surveyors charter offline, with eight native arrivals. Its receipts and save matched the reopen-per-command offline CLI. No graphics dependencies, listener or multiplayer acceptance. |
| 24 — M6-B | [Authenticated loopback evidence](../evidence/M6/authenticated-loopback.md) | Isolated real UDP accepted the pinned server and approved client, rejected invalid or expired identity, stale responses and excess peers, and verified reconnect and shutdown. No public endpoint or game protocol. |
| 25 — M6-C | [PR #203](https://github.com/kyaulabs/ngen/pull/203); [pilot authority evidence](../evidence/M6/pilot-authority.md) | Native flight applied only valid leased intent, rejected forged state and replay, and preserved flight state on reconnect under a new lease. [Integration CPU](https://github.com/kyaulabs/ngen/actions/runs/46795696479) passed 4/4. No prediction or wider multiplayer acceptance. |
| 26 — M6-D | [PR #206](https://github.com/kyaulabs/ngen/pull/206); [pilot prediction evidence](../evidence/M6/pilot-prediction.md) | Free-flight and wall traces converged with deterministic loss and reordering, without duplicate server actions or changes to v1 input admission. [Integration CPU](https://github.com/kyaulabs/ngen/actions/runs/46826550435) passed 4/4. No live network timing or multiplayer capacity claim. |
| 27 — M6-E | [PR #209](https://github.com/kyaulabs/ngen/pull/209); [replication evidence](../evidence/M6/interest-replication.md) | Saturated replication kept the controlled ship and immediate threats within 68 payload bytes. Authenticated UDP recovered a missing baseline and removed a leaver. [Dispatched exact integration CPU](https://github.com/kyaulabs/ngen/actions/runs/46934662143) passed 4/4. No shared-link or 32-client acceptance. |
| 28 — M6-F | [PR #212](https://github.com/kyaulabs/ngen/pull/212); [adverse-network evidence](../evidence/M6/adverse-network.md) | All 32 clients converged after 30 minutes of adverse loopback and seven renewals. Free-flight p95 correction was 0.155 m; about one in five scheduled inputs did not apply. [Integration CPU](https://github.com/kyaulabs/ngen/actions/runs/47008461364) passed 4/4. This was the engine fixture; see 28a for game verification and review. |
| 28a — Nullfield M6 acceptance | [Final #132 evidence][m6-handoff]; Nullfield [#7](https://github.com/kyaulabs/nullfield/pull/7) integrated, [#8](https://github.com/kyaulabs/nullfield/pull/8) promoted signed `d9f9a5b4b1e3b6997738658bb9363297f7812b9d` to `main`, and [#9](https://github.com/kyaulabs/nullfield/pull/9) back-merged with no file changes. | Exact tested runtime `e0d7c4cfbe7f9233fc8cabcdeff2548c13a6306a` used NGEN **0.32.1 EXACT** (signed `7c3f1198aace3ff3c6e0417d2dfb44599b06d5b6`). The SDL client completed 125 s of sustained flight with reconciliation at Z = −11,383 m, without clipping or ignoring errors. Offline passed without networking; headless passed without graphics. The corrected 30-minute run converged 32/32, rejected 224/224 old leases and missed zero measured tick deadlines at 60/1/10/4 Hz. Separate Pi security/replication review passed; not human sign-off. See the [game build and review record][m6-game-evidence] for commands and hashes. GitHub closed #132 as Completed after promotion (Roadmap Done). The earlier undiagnosed v0.32.0 reconciliation failure remains unattributed. |

| 29 — M7-A | [PR #228](https://github.com/kyaulabs/ngen/pull/228); [durable transfer evidence](../evidence/M7/durable-transfer.md) | One opt-in PostgreSQL transaction commits the transfer, journal receipt and outbox. Concurrent retries preserve one balance mutation; kill/restart and redelivery preserve one recipient notification. Default and offline SDKs remain independent of PostgreSQL. No clean staging restore, host-loss or integrated B6 claim. |

| 30 — M7-B | [PR #231](https://github.com/kyaulabs/ngen/pull/231); [staging restore evidence](../evidence/M7/portable-recovery.md) | The portable checkpoint retained its saved tick and position; a commit-ordered tail reconstructed the correct balance, receipts, delivery and acknowledgment in empty staging. Failed migration and malformed import rolled back. Imported history did not re-emit notifications. No physical backup, live writer promotion or integrated B6 claim. |

| 31 — M7-G | [PR #234](https://github.com/kyaulabs/ngen/pull/234); [property rights evidence](../evidence/M7/durable-property.md) | PostgreSQL serialized conflicting claims, transfers and resource issues. Explicit grants survived title transfers without changing child titles or protected NPC jurisdiction. Restart and isolated replay preserved the title, grants, stock and audit receipts. No live game adoption, shared ledger cut or integrated M7 claim. |

| 32 — M7-C | [PR #237](https://github.com/kyaulabs/ngen/pull/237); [station market evidence](../evidence/M7/atomic-station-market.md) | Separate fixed-price books held credits and stock. Fills conserved all seeded credits and 22 stock units across competing fills, cancellation, inventory moves and disconnects. Retry preserved the original receipt; the committed notice was delivered once. No live adoption, whole-market staging restore or integrated M7 claim. |

| 33 — M7-D | [PR #240](https://github.com/kyaulabs/ngen/pull/240); [offline manufacturing evidence](../evidence/M7/offline-manufacturing.md) | The station reserved three ore and issued one part after 10 seconds of credited elapsed time. Backward readings added nothing; an 88-second gap credited four seconds only. Contention, rollback and restart preserved stock and the original receipt. No multi-site scheduler, factory staging restore, live adoption or integrated B6 claim. |

| 34 — M7-E | [PR #243](https://github.com/kyaulabs/ngen/pull/243); [factory activation evidence](../evidence/M7/factory-activation.md) | Eight native activations shared one scene per pair of visits. Every collapse kept the same factory, tender, mission and job IDs. One job advanced in both representations and issued one part. No moving fleet, live Nullfield adoption or integrated B6 claim. |

| 35 — M7-F | [PR #246](https://github.com/kyaulabs/ngen/pull/246); [faction outpost evidence](../evidence/M7/faction-outpost.md) | Lua proposals reserved three ore through one durable job. One resulting part supplied the outpost. Loss made an unclaimed patrol result stale; relief paid one commendation under concurrent replay. Titles, access and GameCredit stayed unchanged. No live adoption, integrated B6 or M7 closure. |

| 35a — producer prerequisite | [PR #249](https://github.com/kyaulabs/ngen/pull/249); [portable market recovery](../evidence/M7/portable-market-recovery.md) | NGEN's paired format restored inventory, listings, holds, ledger outcomes and exact receipts from one cut into empty staging. |

| 35a — Nullfield market restore | [Final #133 evidence][m7-handoff]; [runbook][m7-game-evidence]; [independent recovery review][m7-recovery-review] (no blockers); signed [promotion #11](https://github.com/kyaulabs/nullfield/pull/11). | Tested revision `7939251a6dbce85f495df6a2d57ac6a00ebb4941` and signed `main` promotion `ed8dd4948153d2bbd7f06d3e06b6e89a3e2dcdae` share tree `77fe3ab90c091a56fd818cc75aefff1260807365`. Nullfield verified the NGEN v0.40.0 source checksums and signed promotion `8bdc034c01c8a771ca2dabeadee509972fc7de52`; two private PostgreSQL 18.7 clusters used migrations through `007_market_recovery.sql`. The game worker acknowledged scripted docked fill `711` only after commit. After paired restore and abrupt staging restart, the exact retry returned two units for eight GameCredit subunits. Tick 120, vessel 7001's pose, balances 92/43, inventory and holds survived, with one payment and one durable inbox effect. The source remained intact and neither database was promoted. Flight/Multiplayer remains NGEN **0.32.1 EXACT**; offline passed 3/3 and headless passed 3/3 on rerun without PostgreSQL. GitHub closed #133 as Completed (Roadmap Done). This did not test a lost commit response, host loss, PITR or external notification delivery. That handoff alone did not establish M8 readiness. |

| B6 prerequisite | [PR #253](https://github.com/kyaulabs/ngen/pull/253); [durable wrecks](../evidence/M7/durable-wrecks.md) | A pending loss locked vessel stock across restart. A short mixed race conserved ore and credits through salvage, manufacturing and reordered notices. [Integration CI](https://github.com/kyaulabs/ngen/actions/runs/48948358071) passed. Combined recovery was still pending at that checkpoint. |

| B6 — integrated M7 acceptance | [Recovery](https://github.com/kyaulabs/ngen/pull/256), [corpus](https://github.com/kyaulabs/ngen/pull/257), [worker](https://github.com/kyaulabs/ngen/pull/258), [benchmark](https://github.com/kyaulabs/ngen/pull/261), [review](https://github.com/kyaulabs/ngen/pull/262) and [evidence index](../evidence/M7/acceptance.md) | Reconstructed 1,088,615 first commits. At `7953fd7` all six reserved-VM trials passed at 100 commands/s, worst p95 14.270 ms. Separate Pi reviews recommended acceptance for the declared scope. |

| 36 — M8-A | [Encounter source](../../game/security/encounter.cpp) and [evidence](../evidence/M8/encounter.md) | The victim could leave immediately. Every accepted strike restarted only the actor's 3,600-tick lock. Reconnecting preserved defense; leaving or ending the encounter ended defense without erasing the case. Police and restart remain M8-B work. |

| 37 — M8-B | [Encounter source](../../game/security/encounter.cpp) and [response drill](../evidence/M8/police-response.md) | The offense at tick 41, arrival at 341 and loss at 641 survived three process and PostgreSQL restarts. Two bounded responses drained with a full case log. This is not live game persistence. |

| 38 — M8-C | [Attribution](../../game/security/encounter.cpp), [flight](../../game/flight/flight.cpp) and [evidence](../evidence/M8/indirect-aggression.md) | Permission stayed with each original opponent. Drone handoff and restart preserved one collateral case against the original pilot. Buffered box contacts deflected ships without collision damage. |

| 39 — M8-D | [Sector contests](../../server/persistence/migrations/009_sovereignty.sql) and [evidence](../evidence/M8/sector-contests.md) | Only a lawless sector can be captured. The verified outcome, surrender and voluntary transfer raced for one title change. Eight restarts and staging replay retained grants, child rights and resource accounting. |

| 40 — M8-E | [Replay](../../tests/security_replay.py) and [evidence](../evidence/M8/security-replay.md) | Three restarts retained five cases, two wrecks, one title change, one extraction and one commendation. Missing the last acknowledged crime failed recovery. This is not the integrated timing gate. |

| After 40 — M8 | [Integrated evidence](../evidence/M8/acceptance.md) and [peer results](../evidence/M8/security-peers.csv) | All 32 clients converged. No late finishes in 108,000 steps. The protected instances delivered 48,000 police views; the lawless instances delivered none. This is not a shared fleet or production service. |

| 41 — M9-A | [Seeded scenario](../../benchmarks/fleet/scenario.cpp) and [activity checks](../evidence/M9/seeded-fleet.md) | Both densities kept 200 primary ships, 800 additional fighters and 10,000 damaging pulses active. Each resolved 120,000 pulses and published 1,536 views. Dense traffic slowed travel without contact damage. No B7 timing or capacity claim. |
| 42 — M9-B | [Admission checks](../../tests/fleet.cpp) and [overload evidence](../evidence/M9/fleet-admission.md) | Each density refused 60,000 excess shots and 60 observers without changing the control run. All admitted shots drained. One observed fighter loss produced one wreck through queue saturation and retry. No sustained capacity claim. |
| 43 — M9-C | [Fighter authority](../../apps/server/fighter_authority.cpp) and [lease checks](../evidence/M9/fighter-lease.md) | One versioned seat controlled a carrier or fighter, never both. Tested loss, recall, disconnect and range fallback. Camera preview does not grant control. No live network or latency claim. |
| 44 — M9-D | [Sweep patch](../../recipes/joltphysics/patches/single-sweep-child.patch) and [X1 traces](../evidence/M9/fleet-profile.md) | Across six paired trials per density, median whole-run wall time fell 20.12% sparse and 14.93% dense. One dense pair regressed. Public replay hashes matched. Not the B7 soak. |
| 45 — M9-E | [Scheduler and playback](../../engine/simulation/region_clock.cpp) and [clock checks](../evidence/M9/regional-clock.md) | Both fleets matched at 720 flight ticks after 12/24/48 injected wall seconds. Factory progress and lease expiry stayed independent; repair and support followed the destination. No CPU or soak claim. |
| 46 — M9-F | [Runner](../../benchmarks/fleet/soak.cpp) and [integrated evidence](../evidence/M9/acceptance.md) | Apollo full-speed p99 14.756 ms sparse / 16.618 ms dense. Six fixed and one overload run each lasted 30 minutes. CPU per wall second fell at both slower rates. All drains reconciled. One real overload peer, 32 simulated views. |
| 56 — M11-E | [Shader](../../shaders/pbr.slang) and [X1 evidence](../evidence/M11/distant-nebula.md) | Owner accepted the optional solar backdrop in motion. Added GPU p95 below 0.76 ms. Default captures matched the previous build. No other M11 effect selected. |
| Before 57 — M12 deferred | [Game-only scope](../adr/0012-optional-currency-settlement.md#game-only-release-scope) | In-game trades and transfers remain in scope. No external settlement, feasibility finding or M12 completion. M13 still requires M10. |
| Independent maintenance check | [Decision](../adr/0011-regional-scaling-and-fencing.md#planned-maintenance) and [restart drill](../evidence/M6/pilot-restart.md) | One moving vessel resumed after process exit and authenticated readmission. The separate database and encounter probes preserved the receipts and offense. No roadmap dependency changed. |
| Active encounter restart | [Two-pilot rehearsal](../evidence/M6/encounter-restart.md) | Two independent flight domains resumed at one tick with a shared pending attack. Reverse-order readmission preserved self-defense, both hits and the police response. No shared collision recovery or distributed ownership. |
| Active repulsion restart | [Shared-world rehearsal](../evidence/M6/contact-restart.md) | Two ships and a station retained both contacts on the same executable. Motion matched uninterrupted flight through 120 more steps, including a separate cut at ship loss. No live handoff or cross-build restore. |
| Interrupted publication | [Storage retry rehearsal](../evidence/M6/checkpoint-publication.md) | The stopped server kept one checkpoint through a file sync failure, a killed writer and two lost directory sync replies. Only confirmation and source exit allowed replacement. No host-loss recovery. |
| Launcher recovery | [Source loss rehearsal](../evidence/M6/launcher-recovery.md) | The launcher retained the verified checkpoint through source loss before writing or during retries. Digest-only loss blocked recovery. Both contacts, the attack and separate economic receipts survived a complete handoff. |
| Startup retry | [Pre-admission interruption](../evidence/M6/startup-retry.md) | The launcher reaped instance 12 before restoring the same checkpoint as 13. Both pilots rejected controls marked 12. Combat and payments occurred once. |
| Second planned restart | [Two stops in one encounter](../evidence/M6/second-restart.md) | After flight and defense at tick 3, instance 13 stopped. Instance 14 restored the new checkpoint. Both contacts, the pending hit and the separate payment receipts survived. |
| Crash after admission | [Rollback refusal](../evidence/M6/crash-refusal.md) | After both pilots confirmed tick 3, instance 13 died without a new checkpoint. The launcher refused the intact tick-2 save and stayed offline. |
| Process-loss decision | [Confirmation boundary and acceptance drill](simulation-network-persistence.md#server-process-loss) | Protect shared progress before sending confirmation to either pilot. Prediction may roll back. This decision does not select a recovery mechanism or complete M13-C. |
| Launcher timing | [Proposed design](../adr/0011-regional-scaling-and-fencing.md#proposed-recovery-after-server-process-loss) and [paired trials](../evidence/M6/launcher-timing.md) | The full-state probe preserved both trajectories. Four of 10,800 gated steps spent longer than a 60 Hz period on the post-capture publication round trip. No live recovery or hardware acceptance. |
| Asynchronous retention | [Two-slot comparison](../evidence/M6/launcher-async.md) | With delayed replies, late loop finishes fell from 72 to 18 in 10,800 steps per mode. Both modes sent results late for 72 steps. Stale and missing replies blocked the affected results. No crash or reconnect test. |
| Active server loss | [Crash and readmission](../evidence/M6/encounter-crash.md) | Both pilots resumed from flight or later defense at tick 3. Motion and contacts matched through tick 123. Lost payment replies reconciled before admission. Separate network TSan runs flagged a GNS lock-order warning, also reproduced with prior session sources. |
| Consecutive active losses | [Replacement server crash](../evidence/M6/encounter-crash.md#two-consecutive-losses) | Authorities 11 and 12 died at ticks 3 and 4. Both pilots resumed on 13 with fresh controls. Contacts and motion matched through tick 124. The launcher refused the original server’s ticket after the second crash. |
| 47 — M10-A | [Region fence](../evidence/M10/region-fence.md) | PostgreSQL rejected stale ship and cargo mutations for both pilots, including an old command waiting across reassignment. No live transfer yet. |
| 48 — M10-B | [Region snapshot](../evidence/M10/region-snapshot.md) | After the source exited and PostgreSQL restarted, a fresh process recovered both pilots at tick 3. Contacts, motion and combat matched uninterrupted flight through tick 123. Ownership did not change. |
| 49 — M10-C | [Region handoff](../evidence/M10/region-handoff.md) | The registry committed the move or cancellation against tick 3. Only the selected owner resumed at tick 4. A healthy source stayed in process on cancellation. No client routing or B8 acceptance. |
| 50 — M10-D | [Direct reconnect](../evidence/M10/region-routing.md) | Both pilots reauthenticated in reverse order after move or cancellation. They kept their vessels and rejected delayed source replies. Network TSan stopped at the existing GNS warning. |
| 51 — M10-E | [B8 and distributed-systems review](../evidence/M10/acceptance.md) | Apollo completed 10,000 faulted moves and 4,000 cancellations. All three healthy p95 pauses were below 218 ms. The dense receiver met every deadline. Independent review passed after 1,000 additional local grant retries without advance notice. |
| 62 — M13-A | [Private candidate verification](https://github.com/kyaulabs/nullfield/blob/ab9a6b7d57031aabc76e8c5406ec090df8be092a/docs/linux-loopback.md#verified-private-package) (requires access) | Signed Nullfield [promotion #14](https://github.com/kyaulabs/nullfield/pull/14) `18b92a18b4d605ae357ef6bbb173cbe1a48da9fb` passed 4/4 Release tests. A clean install without the SDK matched both clients to the server after reconnect and completed an SDL dummy flight. The signed record pins the archive, compiler and dependency inventory. No cooked assets, live market, production accounts or public binaries. |

[board]: https://github.com/orgs/kyaulabs/projects/4/views/3
[m6-handoff]: https://github.com/kyaulabs/ngen/issues/132#issuecomment-7464863658
[m6-game-evidence]: https://github.com/kyaulabs/nullfield/blob/d9f9a5b4b1e3b6997738658bb9363297f7812b9d/docs/m6-v0.32.1-verification.md
[m7-handoff]: https://github.com/kyaulabs/ngen/issues/133#issuecomment-7601359518
[m7-game-evidence]: https://github.com/kyaulabs/nullfield/blob/ed8dd4948153d2bbd7f06d3e06b6e89a3e2dcdae/docs/m7-market-recovery.md
[m7-recovery-review]: https://github.com/kyaulabs/nullfield/pull/10#pullrequestreview-6288740858
