# Milestone 24 — Advanced Scene Rendering Architecture

## 1. Shared material and route unification

Reuse [M16's Studio and graph publication contracts](../MILESTONE_16_RAY_TRACING/ARCHITECTURE.md#material-graph-studio) for authoring, diagnostics, preview, native persistence and raster/RT advanced surface nodes, and [M21's dependency & cooker pipeline](../MILESTONE_21_COOKER/ARCHITECTURE.md) for canonical asset resolution and packaging (Prefab Variants and Scene Undo/Redo are owned by `M21-00`).

Use the shared compiler and M15 material/surface evaluation across Preview, Scene (`Engine/SceneRendering` extracted in `M23-A0`), and Runtime. Verify accepted opaque, cutout and refractive graphs across M23's final Clustered Forward+, Visibility Buffer and Forward fallback policies. Route graphs or resource combinations outside the visibility contract cleanly onto their matching Forward route and surface the effective route in Studio diagnostics.

## 2. Reflection probes and decal volumes

- **Reflection Probes (`M24-01`):** Reuse M15 probe ownership, codecs and range/placement tools while validating capture and indirect-specular sampling against M23's Clustered Forward+ / Visibility Buffer and M16 RT receiver paths. Treat octahedral encoding as a versioned render/cache generation with a comparable cubemap quality/memory/lifetime reference and effective-route diagnostics before promotion.
- **Decal Volumes (`M24-02`):** Decals carry a stable asset/material reference, authored transform, projection bounds and explicit sort order; extraction resolves eligible receivers, resources and bounded per-view draw work once on M23's finalized opaque/surface receiver contract (`Visibility Buffer` + `Forward` fallback) and preserves M16 RT receiver consistency. Keep composition, layer/receiver masks and ordering semantics consistent across supported passes, tracking pass resources and descriptor lifetime through frame completion.

## 3. Handoff

Ship reproducible fixtures for a basic Material Graph, an advanced transparent/refractive graph, overlapping reflection probes (cubemap and evaluated octahedral candidate), and layered decal volumes across M23's visibility/clustered/Forward routes and packaged Runtime. Establish workflow state equivalence across save/reopen and capture equivalent rendering inputs across the supported paths for [M26 production default qualification](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md).
