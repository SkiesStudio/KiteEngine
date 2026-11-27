# Milestone 25 — Visual Diagnostics, Wind & Navigation Plan

**Status:** Proposed; packages released per explicit user instruction.
**Baseline:** Completed [M17 Core Systems](../MILESTONE_17_CORE_SYSTEMS/PLAN.md) (`EntityStateComponent`, `SceneEventBus`, `PhysicsScene`), [M19 Animation](../MILESTONE_19_ANIMATION/PLAN.md), and current `Engine/Scene` / `Engine/RHI` / `Editor` architecture (leaving `Engine/Scene` vs `SceneRenderer` split deferred).
**Supporting Architectural Document:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
**Handoffs:** Feeds runtime telemetry into [M25 Performance Rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md), provides `WindField` for future `Plugins/Weather`, and provides `Engine/Navigation` for future `Plugins/AI`.

---

## 1. Executive Summary

Milestone 25 delivers two foundational phases agreed upon before expanding into optional gameplay plugins (`AI`, `Weather`, `Networking`):
1. **Stage 1 — Visual Profiling, Debugging & Wind (`M25-01`–`M25-04`):** Interactive CPU/GPU frame profiling, memory/draw-call telemetry, unified viewport debug overlays in `Editor/`, and a lightweight `WindField` / `EnvironmentState` in `Engine/Scene` shared across `Renderer`, `VFX`, `Audio`, and `Physics`.
2. **Stage 2 — Core Navigation (`M25-05`–`M25-08`):** A dedicated `Engine/Navigation` module powered by Recast & Detour, baking NavMeshes from `Scene`, `Physics`, and `Plugins/Terrain`, with runtime pathfinding/crowd avoidance and Editor bake/debug tooling.

---

## 2. Completed Work Packages

*(None yet — Milestone 25 is an unreleased, proposed milestone).*

---

## 3. Checklist (Phase 54)

### Phase 54.1: CPU/GPU Profiling & Visual Debug Overlay (Stage 1)
- [ ] **M25-01: CPU Scoped Profiler & Memory Telemetry (`Engine/Core`)** — Implement lightweight RAII `AXLE_PROFILE_SCOPE` instrumentation, lock-free/per-thread sample collection into a fixed-frame ring buffer, and allocator/subsystem memory counters.
- [ ] **M25-02: GPU Pass Timings & RHI Counters (`Engine/RHI`, `Engine/Renderer`)** — Expose per-pass GPU timestamp query resolution across D3D12/Vulkan/GL backends alongside draw-call, triangle, and transient VRAM usage counters.
- [ ] **M25-03: Editor Profiler Panel & Unified Debug Draw (`Editor/`)** — Build interactive frame-time timeline (16.6 ms / 8.3 ms reference lines), CPU/GPU pass breakdown table, and viewport Debug Draw toggles (Physics colliders via `PhysicsDebug`, bounds, wireframe).

### Phase 54.2: Wind & Environment State (Stage 1)
- [ ] **M25-04: `WindField` & `WindZoneComponent` (`Engine/Scene`)** — Add global wind parameters (direction, base speed, gust/turbulence) and local `WindZoneComponent` volumes with a read-only query API consumed by `Renderer` (foliage/shaders), `VFX`, `Audio`, and `Physics`.

### Phase 54.3: `Engine/Navigation` Core & Baking Pipeline (Stage 2)
- [ ] **M25-05: `Engine/Navigation` Module & Recast/Detour Integration** — Create the `Engine/Navigation` CMake target (pure runtime, zero `Editor/` dependency) integrating Recast & Detour and defining `NavMeshAsset` / `NavigationWorld` lifecycle.
- [ ] **M25-06: Walkable Geometry Extraction & Tiled NavMesh Bake** — Collect static render meshes, `Physics` colliders, and `Plugins/Terrain` surfaces through `Scene` / `PluginServices` interfaces to build tiled NavMeshes with configurable agent radius, height, step height, and max slope.

### Phase 54.4: Runtime Pathfinding, Crowd & Editor Tooling (Stage 2)
- [ ] **M25-07: Pathfinding, Crowd Avoidance & Dynamic Obstacles** — Implement `FindPath`, `RaycastNavMesh`, `NavAgentComponent`, `NavObstacleComponent`, and off-mesh links; expose navigation queries to `ScriptableEntity` and `PluginServices` (ready for `Plugins/AI`).
- [ ] **M25-08: Editor NavMesh Baker & Viewport Overlay (`Editor/`)** — Add NavMesh bake settings panel, incremental tile rebuild trigger, and walkable-surface / active-path debug rendering in the Editor viewport.

---

## 4. Review and Evidence Requirements

- **Stage 1 Exit Criteria:**
  - CPU & GPU profiler overhead stays negligible when collapsed/disabled; Editor Profiler displays live per-pass timings and draw-call counts in Debug/Release.
  - `WindField` queries return deterministic wind vectors at any world position and drive at least one `VFX` or `Renderer` consumer test.
- **Stage 2 Exit Criteria:**
  - Headless unit tests in `Tests/` verify NavMesh generation, `FindPath` obstacle avoidance, dynamic obstacle updates, and `Terrain` surface baking without requiring a GPU/window.
  - Editor viewport visualizes baked NavMesh tiles and agent paths cleanly.
