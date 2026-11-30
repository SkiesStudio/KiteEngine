# Milestone 24 — Advanced Scene Rendering (Decals, Reflection Probes & Route Unification) Plan

**Status** — Proposed. Full M24 release follows M23-I3 and M16 RT-08D acceptance.
**Phase 53** — Advanced scene rendering and final route unification.
**Architecture** — [Scene rendering and route unification](ARCHITECTURE.md).
**Inputs** — [M15 U11-E raster baseline and reflection probes](../MILESTONE_15_LIGHTING_MATERIALS/PLAN.md), [M16 Material Graph Studio and core RT](../MILESTONE_16_RAY_TRACING/PLAN.md), [M21 packaged products](../MILESTONE_21_COOKER/PLAN.md), and [M23 visibility, clustered lighting and graph routing](../MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md).

## 1. Product boundary

Integrate reflection probes, projected decal volumes, and accepted Material Graphs with the final M23 renderer. Use the same receiver and material contracts for raster and the applicable M16 RT consumers.

### Release dependencies

1. **M23-I3** accepts the native and raster fallback routes, final opaque receiver inputs, per-sample history validity, and effective route reporting. M23 uses its RT-Off acceptance matrix.
2. **M16 RT-08D** accepts core hardware shadows, reflections, and their raster fallbacks on the M23 receiver contract. The optional RT-09 GI scope has its own release and acceptance.
3. **M24** integrates and verifies the three checkpoints below. An explicitly released raster-only checkpoint may start after M23-I3. Its live RT checks stay marked `DEFERRED (pending M16 RT)` and remain part of full M24 acceptance.

M16 owns Material Graph authoring, acceleration structures, and RT hit shading. M18 owns Canvas2D. M21 owns Prefab Variants, scene transactions, dependency collection, and packaging. M24 uses those authoring and asset paths for probes, decals, and materials. [M16 Material Graph Studio](../MILESTONE_16_RAY_TRACING/PLAN.md#material-graph-studio) · [M18 Canvas2D](../MILESTONE_18_CANVAS2D/PLAN.md) · [M21 Cooker](../MILESTONE_21_COOKER/PLAN.md)

## 2. Checkpoints and acceptance

- [ ] **M24-01 · Reflection probe integration and octahedral evaluation.** Verify Box/Sphere placement, gizmos, scene/prefab persistence, capture, parallax correction, blending, and indirect-specular sampling against the M15 cubemap reference. Exercise overlapping probes, failed capture or replacement, and existing capture re-entry guards. Evaluate octahedral storage at comparable roughness and angular quality on D3D12 and Vulkan. Freeze image tolerances, the minimum resident VRAM saving, and the conversion/sampling cost budget before the promotion run. Record measured results and the decision. Cubemap is the baseline and fallback. Octahedral promotion requires passing the comparison and exercising replacement and fallback.
- [ ] **M24-02 · Projected decal volumes.** Deliver box volumes with Inspector placement, material selection, receiver masks, clipping, ordered overlap, and scene/prefab save/reopen. Verify the same material channels on opaque and alpha-tested receivers across Visibility Buffer and Forward. Check a forced capability downgrade, missing material, out-of-bounds projection, overflow, reload, and descriptor/resource retirement. Validate the camera-visible receiver with RT Off and active M16 effects. Verify that secondary RT hits use the existing hit material. Cook the fixture through M21 and verify the decal and its dependencies load in packaged Runtime.
- [ ] **M24-03 · Integrated scene rendering and route acceptance.** Run the matrix below on the final integrated source. Exercise the accepted M16 opaque, cutout, and refractive graphs, including unsupported visibility combinations that fall back to Forward. Verify authored state, actual effective routes, layer ordering, reflection fallback, image parity, and graph/resource generations. Cover asset replacement, invalid input, resize, and device reset. Archive requirements, commands, results, tolerances, adapter/backend, and captures in `docs/reviews/` for consolidated review.

## 3. Verification matrix

Run the native matrix on physical D3D12 and Vulkan in Debug and Release. Use the same scene, camera path, and materials for comparable routes. Record strict native validation results and the effective route and reason for each case.

| Case | Views and material coverage | Required evidence |
|---|---|---|
| Visibility and Forward, RT Off | Editor Scene/Game and loose and packaged Runtime. Use eligible opaque content for indexed and Task/Mesh visibility where supported, opaque/cutout Forward receivers, and refractive graphs on their Forward route. Request CPU Forward and exercise forced visibility and multisample downgrades. | Decal masks, clipping and overlap agree for matching receivers. Probe and material output meets frozen image tolerances. Unsupported graph or decal combinations select their declared fallback. |
| Core RT effects and raster fallback | Editor Scene/Game and packaged Runtime. Use the same fixture with accepted M16 shadow/reflection modes, an off-screen reflection hit, and forced RT fallback. | Camera-visible materials use the decal-modified receiver. Secondary-hit material policy is visible in a deterministic fixture. Probe/SSR/planar fallback follows the existing reflection selection and preserves applicable raster output. |
| Material Studio and capture views | Material Studio Preview with the accepted graphs and native probe/planar captures with the declared M23 view policies. Include a failed capture and a missing receiver input. | Preview material output and diagnostics match the expected route. Capture re-entry guards and complete-generation publication hold. Unsupported decal configurations render the base surface and report the reason. |
| OpenGL 4.5 compatibility | Editor Scene and packaged Runtime on supported Forward materials. Load the same authored scene, including native features. | Existing Forward material and lighting behavior is preserved. Native decal/RT capability fallbacks are reported, and authored scene/material data round-trips. |

Freeze fixture inputs, expected routes, and image tolerances before scoring. Use exact checks for persisted fields, receiver ownership, masks, ordering, and effective routes. Record feature GPU time and committed/transient memory alongside correctness results. Hand the fixtures, thresholds, route matrix, and measurements to [M26](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md).
