# ADR 0019: Draw a distant nebula behind the flight scene

- Status: Accepted (M11-E design and measurement budget only)
- Decision owner: Sean Bruen
- Date: 2026-12-19

## Context

The flight scene clears unoccupied space to black. A distant cloud should give a turning pilot a visual reference without obscuring the ship or moving when a local physics origin changes. The [M4 crossing](../evidence/M4/flight-acceptance.md) supplies the reference replay.

## Decision

Use one opt-in Vulkan 1.3 draw in the existing linear HDR pass. Project a cool luminous cloud with a dark dust lane from world direction, not camera translation. Render only at clear depth, after opaque and masked surfaces and before blended exhaust. Do not write depth or claim valid surface motion. Use a fixed amount of shader work, no history, extra targets, external textures or new device features. The original shader follows NGEN's [AGPL v3](../../LICENSE); use the existing offline Slang toolchain. Leave the effect off by default.

Target the X1 Iris Xe under Linux/Wayland at 1280×720. Compare at least three warmed trials per condition. Retain the [B1 limits](../planning/benchmarks-risks.md), at most 2 ms added GPU p95 with the effect on and at most 5% p95 regression in unaffected scenes. Check occlusion, camera movement, disocclusion, origin changes, resize, overdraw and memory. Keep flight captures private for owner review.

## Alternatives

A local fly-through volume needs scene placement, depth integration and a larger budget. A screen-space image would move with the pilot. Neither meets this request.

## Consequences

The cloud has no local parallax, scattering on nearby hulls or effect on simulation. A bad result can be disabled without changing assets or saves. Design approval does not establish measured performance, art acceptance, other platforms or approval of the broader renderer proposals.
