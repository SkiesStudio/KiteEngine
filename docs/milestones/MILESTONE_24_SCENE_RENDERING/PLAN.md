# Milestone 24 — Advanced Scene Rendering (Decals, Reflection Probes & Route Unification) Plan

**Status** — Proposed. Release by checkpoint after M23 acceptance.
**Phase 53** — Advanced scene rendering and final route unification.
**Architecture** — [Scene rendering and route unification](ARCHITECTURE.md).
**Inputs** — Accepted [M15 lighting and probes](../MILESTONE_15_LIGHTING_MATERIALS/PLAN.md), [M16 Material Graph Studio and RT](../MILESTONE_16_RAY_TRACING/PLAN.md), [M21 packaged products](../MILESTONE_21_COOKER/PLAN.md), [M23 visibility, clustered lighting and graph routing](../MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md).

## 1. Product boundary

Deliver final-architecture scene rendering features—reflection probe integration/octahedral evaluation, decal volumes, and cross-route Material Graph verification—**once** cleanly on top of M23's finalized Clustered Forward+ / Visibility Buffer passes and M16's Ray Tracing pipeline, avoiding double-implementation on pre-M23 paths.

Scope allocation with other milestones:
- [M16 Material Graph Studio](../MILESTONE_16_RAY_TRACING/PLAN.md#material-graph-studio) owns interactive Material Graph authoring and advanced surface nodes (former `M24-01`/`M24-02`).
- [M18 Canvas2D](../MILESTONE_18_CANVAS2D/PLAN.md) owns in-game UI authoring and runtime layout.
- [M21 Phase 50.0 (`M21-00`)](../MILESTONE_21_COOKER/PLAN.md) owns nested Prefab Variants and Editor Scene Undo/Redo transactions (former `M24-05`).

## 2. Checkpoints and acceptance

- [ ] **M24-01 · Reflection probe integration & octahedral evaluation.** *(Formerly `M24-03`).* Revalidate M15 Box/Sphere placement, capture, gizmos and scene/assembly persistence against M23's Clustered Forward+ and Visibility Buffer routes. Preserve working cubemap capture and sampling. Keep octahedral encoding as a scoped checkpoint within this requirement, with a measured memory/quality decision, parity fixture and explicit migration/fallback decision before promoting it.
- [ ] **M24-02 · Decal volumes on final Clustered / Visibility / Forward routes.** *(Formerly `M24-04`).* Deliver authored volumes or mesh-projected decals with persisted placement/material, reliable clipping, overlap ordering, and declared receiver/raster route policy cleanly integrated once onto M23's Clustered Forward+ / Visibility Buffer / Forward fallback and M16 RT receiver passes. Verify transforms, failure handling, M21 dependency enumeration and packaged Runtime.
- [ ] **M24-03 · Integrated scene rendering & route acceptance.** *(Formerly `M24-06`).* Rebuild graph/scene/product tests, Editor and Runtime in Debug/Release. Verify strict native D3D12/Vulkan Editor and detached Runtime fixtures, applicable OpenGL compatibility, graph generations, invalid input and asset replacement. Exercise M16 Studio's advanced graphs alongside overlapping probes and decals across all supported M23 routes and their declared Forward fallback. Archive command/results, artifacts and requirement dispositions in `docs/reviews/` for consolidated final review.

Publish the verified scene rendering, material-graph and packaged route matrix for [M26](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md). Use equivalent image inputs with recorded tolerances and exact comparisons for canonical authored scene and graph state where applicable.
