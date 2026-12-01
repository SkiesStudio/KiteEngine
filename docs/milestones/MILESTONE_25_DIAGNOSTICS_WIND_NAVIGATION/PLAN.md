# Milestone 25 — Visual Diagnostics, Wind & Navigation Plan

**Status:** Proposed — execution starts only at the explicitly released wave, batch, or checkpoint range.  
**Execution Structure:** **5 Release Waves / 11 Batches (`M25-A0`..`M25-E2`) / 24 Atomic Checkpoints (`M25-A0.1` → `M25-E2.3`)** across Phases `54.0`–`54.5`, covering all **20 canonical requirements (`C25-01`..`C25-20`)** and mapping all historical roadmap items (`M25-01`..`M25-08`).  
**Baseline:** Post-M22/M23 `main` — `Engine/SceneRendering` & `Engine/MaterialGraphCompiler` extracted (`M23-A0`), `RHISceneRenderer` NRI timestamp pools + [`RenderDiagnostics`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp) + [`RenderService::GetLastFrameDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L115), `SimulationPhaseTimings` ([`ScenePhase.hpp`](../../../Engine/Scene/include/Kite/ScenePhase.hpp)), [`RenderWorld::DebugLines`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L402), M20 VFX [`ParticleForceField`](../../../Engine/VFX/include/Kite/ParticleForceField.hpp), M21 `SceneComponentCodec` + `KTDC` v3 `DerivedCacheStore` + `KTPK` v2 + `Engine/Cooker`, M22 `SimulationScale`/`Dormancy`/`SceneScheduler`/`SDK::SimulationScaleServiceId = 3`, and [Milestone 27 Physics](../MILESTONE_27_PHYSICS/PLAN.md) (`PhysicsStepTelemetry`, `SurfaceTagId`, `SDK::PhysicsServiceId = 4`).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary, Historical Mapping & Cross-Milestone Handoffs

Milestone 25 delivers **Stage 1 (Diagnostics, GPU Telemetry & Unified Wind)** and **Stage 2 (`Engine/Navigation` + Runtime Crowd + Offline `.kitenav` Cooking)** cleanly aligned with KiteEngine's enforced layering (`Level 0`–`Level 5`) and existing M17–M23/M27 contracts:

1. **Wave 0 (`M25-A0`–`A1`, Phase `54.0`) — CPU Scoped Profiler & Memory Telemetry (`M25-01`):** Lock-free thread-local CPU scopes (`KITE_PROFILE_*`) across Main + `enkiTS` worker threads, `240`-frame ring buffer, `SimulationPhaseTimings` & M27 `PhysicsStepTelemetry` integration, `MemoryTelemetryRegistry`, Chrome Trace JSON export, and `KITE_ENABLE_PROFILER=0` shipping compile-out.
2. **Wave 1 (`M25-B1`–`B2`, Phase `54.1`) — Complete GPU Telemetry, `ProfilerPanel` & Unified Debug Draw (`M25-02`, `M25-03`):** Expand existing `RHISceneRenderer` NRI timestamp coverage across all M15–M24 passes, add OpenGL `GL_TIMESTAMP` async parity, expose triangle/VRAM/transient-aliasing telemetry through `RenderService` for M26 `C26-03`, retire legacy `DebugPanel` fields into `ProfilerPanel`, and unify viewport debug overlays via `ViewportDebugDrawSettings` + `RenderWorld::DebugLines`.
3. **Wave 2 (`M25-C1`–`C2`, Phase `54.2`) — Unified Deterministic `WindField` (`M25-04`):** Add `GlobalWindComponent` + `WindZoneComponent` (Level-0/3 `SceneComponentCodec`), fixed-tick deterministic `WindField::Sample`, GPU `RenderWindEnvironment` on `RenderWorld` (M16 Material Graph `SceneWind` node + M20 GPU VFX), CPU VFX/Physics/Audio bridges, non-virtual `ScriptableEntity::SampleWind` (`ABI v5`), and `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`).
4. **Wave 3 (`M25-D1`–`D3`, Phase `54.3`) — Level-1 `Engine/Navigation`, Geometry Extraction & `.kitenav` Cooking (`M25-05`, `M25-06`):** Vendor & pin `ThirdParty/recastnavigation` (`Recast`, `Detour`, `DetourTileCache`, `DetourCrowd`), create **Level-1 `Engine/Navigation`** (`Kite::Navigation`, zero `Scene`/`Physics` reverse dependencies), add multi-agent `NavAgentProfile` + `NavAreaId` + async tiled baker, extract walkable geometry via `SceneNavigationBridge` (`Mesh` + static Physics + `NavModifierVolume` + `TerrainGeometryProvider`), cook `KTDC` `NAVM` `.kitenav` in `Engine/Cooker`, and enforce `AssetLinter` `N001`–`N004`.
5. **Wave 4 (`M25-E1`–`E2`, Phases `54.4`–`54.5`) — Crowd, Dynamic Obstacles, M22/M27 Coordination & Editor Tooling (`M25-07`, `M25-08`):** Implement ECS Nav components + `DetourTileCache` obstacles + `DetourCrowd` steering into `CharacterController` (`FixedControls`), M22 Dormancy/Logic LOD suspension, `ScriptableEntity` helpers (`ABI v5`), `SDK::NavigationServiceId = 5`, `NavMeshBakerPanel` + viewport overlay, and full verification across `Debug`/`Release`.

### Historical Package Mapping

| Historical ID | Expanded M25 Checkpoints | Canonical Req IDs |
|---|---|---|
| `M25-01` (CPU Scoped Profiler & Memory) | `M25-A0.1`..`M25-A1.2` | `C25-01`..`C25-03` |
| `M25-02` (GPU Pass Timings & RHI Counters) | `M25-B1.1`..`M25-B1.2` | `C25-04`, `C25-05` |
| `M25-03` (Editor Profiler & Debug Draw) | `M25-B2.1`..`M25-B2.3` | `C25-06`, `C25-07` |
| `M25-04` (`WindField` & `WindZoneComponent`) | `M25-C1.1`..`M25-C2.2` | `C25-08`..`C25-10` |
| `M25-05` (`Engine/Navigation` Core & Recast/Detour) | `M25-D1.1`..`M25-D1.2` | `C25-11`, `C25-12` |
| `M25-06` (Walkable Extraction, Tiled Bake & Cook) | `M25-D2.1`..`M25-D3.2` | `C25-13`..`C25-15` |
| `M25-07` (Pathfinding, Crowd, Obstacles & SDK) | `M25-E1.1`..`M25-E2.1` | `C25-16`..`C25-19` |
| `M25-08` (Editor Baker UI, Overlay & Closure) | `M25-E2.2`..`M25-E2.3` | `C25-20`, `C25-01`..`C25-20` |

**Cross-Milestone Handoffs:** Feeds `C26-03` telemetry into [`MILESTONE_26_PERFORMANCE_ROLLOUT`](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md), connects `SurfaceTagId` / `PhysicsStepTelemetry` / `CharacterController` steering with [`MILESTONE_27_PHYSICS`](../MILESTONE_27_PHYSICS/PLAN.md), and exposes clean C-ABI services for future `Plugins/Weather` (`EnvironmentServiceId = 6`) and `Plugins/AI` (`NavigationServiceId = 5`).

---

## 2. Release Waves & Atomic Checkpoint Schedule

### Wave 0 — CPU Scoped Profiler & Memory Telemetry (`M25-A0.1`..`M25-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-A0.1** | `C25-01` | `Engine/Core` (`Profiler.hpp/.cpp`, `JobSystem.cpp`), `CMakeLists.txt` | Implement lock-free thread-local CPU scopes (`KITE_PROFILE_*`) across Main + `enkiTS` workers, `< 50 ns` disabled fast path, and `KITE_ENABLE_PROFILER` compile-out for Shipping. |
| **M25-A0.2** | `C25-02` | `Engine/Core` (`Profiler.hpp/.cpp`), `Engine/Scene` (`Scene.cpp`) | Add `240`-frame `ProfilerFrameRingBuffer`, ingest `SimulationPhaseTimings` + `PhysicsStepTelemetry` snapshots, and implement `ExportChromeTraceJson`. |
| **M25-A1.1** | `C25-03` | `Engine/Core` (`MemoryTelemetry.hpp/.cpp`), `Engine/RHI`, `Engine/SceneRendering` | Implement `MemoryTelemetryRegistry` collecting CPU subsystem allocators + RHI VRAM budget/committed + `UnifiedGeometryArena` + `RHITransientResources` aliasing metrics. |
| **M25-A1.2** | `C25-01`..`C25-03` | `Tests/CMakeLists.txt`, `Tests/src/Test_ProfilerCore.cpp` | Add `KiteProfilerCoreTests` (`ProfilerCoreUnitTests`) verifying multi-thread worker scopes, overflow safety, Chrome Trace JSON schema, and `KITE_ENABLE_PROFILER=0` parity. |

### Wave 1 — GPU Pass Timings, `ProfilerPanel` & Unified Debug Draw (`M25-B1.1`..`M25-B2.3`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-B1.1** | `C25-04` | `Engine/SceneRendering` (`RHISceneRenderer.cpp`, `Passes/*`) | Extend existing `RHISceneRenderer` NRI timestamp pools to cover all M15–M24 passes (`Shadow`, `HiZ`, `Cull`, `ClusteredLight`, `VisBuffer`, `Resolve`, `Forward`, `Skinning`, `Decals`, `Reflections/DDGI`, `VFX`, `Post`, `Debug`). |
| **M25-B1.2** | `C25-04`, `C25-05` | `Engine/Renderer` (`RenderDiagnostics.*`), `Engine/SceneRendering` (`SceneRenderer.cpp`, `RenderService.cpp`) | Add async OpenGL `GL_TIMESTAMP` ring (`Unavailable` fallback) + `TrianglesRendered`, `PrimitivesSubmitted`, VRAM & `TransientAliasingRatio`, and `p50`/`p95`/`p99`/`max` stats on `RenderService::GetLastFrameDiagnostics()`. |
| **M25-B2.1** | `C25-06` | `Engine/UI` (`DebugPanel.*` / `ProfilerPanel.*`), `Editor/` | Retire legacy M01 `DebugPanel` fields; build `ProfilerPanel` timeline (`16.67 ms` / `8.33 ms` lines), historical frame click inspection, Pause/Resume, and Chrome Trace export button. |
| **M25-B2.2** | `C25-06` | `Engine/UI` (`ProfilerPanel.*`), `EditorLayer.cpp` | Add CPU hierarchical flamegraph/tree, GPU pass breakdown table (CPU ms, GPU ms, Draws, Tris, Validity), and Memory/VRAM + M22/M27/M25 counters consuming solely via `RenderService` & `Core`. |
| **M25-B2.3** | `C25-07` | `Engine/Renderer` (`ViewportDebugDrawSettings.hpp`), `Engine/SceneRendering`, `Editor/` | Unify viewport debug toggles (`Bounds`, `Lights`, `Probes`, `Decals`, `Physics`, `Wind`, `NavMesh`) routing non-physics lines cleanly through `RenderWorld::DebugLines`. |

### Wave 2 — Unified `WindField` (CPU + GPU) (`M25-C1.1`..`M25-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-C1.1** | `C25-08` | `Engine/Scene` (`WindComponents.hpp`, `WindField.*`, `SceneComponentCodecs.cpp`) | Implement `GlobalWindComponent`, `WindZoneComponent`, deterministic fixed-tick `WindField::Sample`, and Level-0/3 `SceneComponentCodec` (Scene, Prefab Variants, Undo/Redo). |
| **M25-C1.2** | `C25-09` | `Engine/Renderer` (`WindRenderTypes.hpp`, `RenderWorld.hpp`), `SceneExtraction.cpp`, `MaterialGraphCompiler`, `Engine/VFX` | Pack `RenderWindEnvironment` (`16` GPU zones) on `RenderWorld`; add M16 Material Graph `SceneWind` node and M20 GPU VFX Compute wind sampling. |
| **M25-C2.1** | `C25-09` | `Engine/Scene` (`SceneVFXSystem.cpp`, `ScenePhysicsBridge.cpp`, `SceneAudioBridge.cpp`), `Engine/SceneRendering` | Bridge `WindField` into CPU `ParticleForceFieldManager` (`DirectionalWind`/`Vortex`), opt-in `RigidBody3D` wind drag, `SceneAudioBridge` wind parameter, and Wind Debug Grid overlay. |
| **M25-C2.2** | `C25-10` | `ScriptableEntity.*`, `PluginSDK.hpp`, `PluginServices.cpp`, `Tests/src/Test_WindField.cpp` | Add non-virtual `ScriptableEntity::SampleWind` (`ABI v5`), `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`), and `KiteWindFieldTests` (`WindFieldUnitTests`). |

### Wave 3 — Level-1 `Engine/Navigation`, Geometry Extraction & Cooking (`M25-D1.1`..`M25-D3.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-D1.1** | `C25-11` | `ThirdParty/recastnavigation`, `Engine/Navigation`, `CMakeLists.txt`, `scripts/architecture_rules.json` | Vendor & pin `recastnavigation` (`Recast`, `Detour`, `DetourTileCache`, `DetourCrowd`, `UPSTREAM_PIN.txt`); add Level-1 `Kite::Navigation` linking only `Kite::Core` + Recast/Detour; enforce `architecture_rules.json` bans. |
| **M25-D1.2** | `C25-12` | `Engine/Navigation` (`NavTypes.hpp`, `NavMeshTileCache.*`, `NavigationWorld.*`) | Implement `NavAgentProfile` (multi-agent), `NavAreaId` (`0..63`), `NavQueryFilter`, `NavMeshTileCache` (LZ4 via `Kite::Core`), and `NavigationWorld` queries (`FindPath`, `RaycastNavMesh`, `FindNearestPoint`, `FindRandomPoint`). |
| **M25-D2.1** | `C25-13` | `Engine/Navigation` (`NavMeshBaker.*`) | Implement deterministic parallel Recast/TileCache tiled baker on `Kite::JobSystem` with `OperationOwner` cancellation and atomic tile progress tracking. |
| **M25-D2.2** | `C25-14` | `Engine/Scene` (`SceneNavigationBridge.*`), `Plugins/Terrain` | Implement `CollectWalkableGeometry` extracting static `MeshInstance3D` (pruning `EditorOnly`), static Physics (`SurfaceTagId -> NavAreaId`), `NavModifierVolume`, `NavLink`, and `TerrainGeometryProvider` callback. |
| **M25-D3.1** | `C25-15` | `Engine/Asset` (`AssetDSL.hpp`, `AssetTypes.hpp`), `Engine/Cooker` (`NavigationCooker.*`), `Runtime/` | Add `AssetKind::NavMesh` (`KTDC` `NAVM` `.kitenav`), `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2), and strict VFS `.kitenav` runtime loader with zero runtime Recast baking. |
| **M25-D3.2** | `C25-15` | `Engine/Cooker` (`AssetLinter.cpp`), `Tests/` | Add `AssetLinter` rules `N001`–`N004` (missing Shipping `.kitenav`, stale geometry hash, unprojected `NavLink`, invalid `AgentTypeId`) verified in `KiteCookerLintTests`. |

### Wave 4 — Crowd, Dynamic Obstacles, M22/M27 Integration, Editor & Closure (`M25-E1.1`..`M25-E2.3`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-E1.1** | `C25-16` | `Engine/Scene` (`NavigationComponents.hpp`, `SceneComponentCodecs.cpp`, `PrefabComposer.cpp`, `SceneTransactionHistory.cpp`) | Implement `NavMeshVolumeComponent`, `NavModifierVolumeComponent`, `NavAgentComponent`, `NavObstacleComponent`, `NavLinkComponent` with Level-0/3 codec, Prefab Variants, and Undo/Redo support. |
| **M25-E1.2** | `C25-17`, `C25-19` | `Engine/Scene` (`SceneNavigationBridge.cpp`, `Scene.cpp`, `SceneCharacterBridge.cpp`) | Implement `SyncDynamicObstacles` (`DetourTileCache`), `UpdateCrowdAndAgents` (`FixedControls` before `CharacterController` steering handoff + `SceneEventBus` events), and M22 Dormancy / `SceneScheduler` throttling. |
| **M25-E2.1** | `C25-18` | `ScriptableEntity.*`, `PluginSDK.hpp`, `PluginServices.cpp` | Add non-virtual `ScriptableEntity` Nav helpers (`ABI v5`) and `SDK::NavigationServiceId = 5` (`NavigationService` POD table preserving `SDK::Version == 1`) with owner/thread/scene validation. |
| **M25-E2.2** | `C25-20` | `Engine/UI` (`NavMeshBakerPanel.*`, `EntityInspector.cpp`), `Editor/` | Build Editor NavMesh Baker UI (agent profiles, async Bake/Cancel/Clear, progress bar, stale warning) and Viewport NavMesh Debug Overlay (area-colored polys, tile borders, obstacles, links, agent paths). |
| **M25-E2.3** | `C25-01`..`C25-20` | `Tests/CMakeLists.txt`, `Tests/src/Test_NavigationCore.cpp`, `docs/reviews/` | Deliver `KiteNavigationCoreTests` (`NavigationCoreUnitTests`) + all Wave 0–4 regression & architecture gates in Debug/Release and archive `docs/reviews/M25_CLOSURE_REPORT.md`. |

---

## 3. Granular Phase Checklists (`Phase 54.0`–`54.5`)

### Phase 54.0 — CPU Scoped Profiler & Memory Telemetry (`Wave 0`)
- [ ] **M25-A0.1 (`C25-01`) — Thread-Local CPU Scoped Profiler & Shipping Toggle:**
  - Create `Engine/Core/include/Kite/Profiler.hpp` and `Engine/Core/src/Profiler.cpp` implementing `KITE_PROFILE_FRAME`, `KITE_PROFILE_SCOPE`, `KITE_PROFILE_SCOPE_CAT`, `KITE_PROFILE_THREAD`, `KITE_PROFILE_COUNTER`, and `KITE_ENABLE_PROFILER`.
  - Register worker thread names automatically inside [`JobSystem.cpp`](../../../Engine/Core/src/JobSystem.cpp).
  - **Acceptance:** Zero heap allocations during steady-state `Begin/EndScope`; `< 50 ns` overhead when runtime-disabled; `KITE_ENABLE_PROFILER=0` compiles out completely.
- [ ] **M25-A0.2 (`C25-02`) — Ring Buffer, Phase Aggregation & Chrome Trace Export:**
  - Aggregate thread-local slabs at frame end into a `240`-frame `ProfilerFrameRingBuffer`, ingesting [`ScenePhase.hpp`](../../../Engine/Scene/include/Kite/ScenePhase.hpp) `SimulationPhaseTimings` and M27 `PhysicsStepTelemetry`.
  - Implement `ProfilerSession::ExportChromeTraceJson(path)`.
  - **Acceptance:** Exported JSON parses cleanly with valid `"X"`/`"M"` records across main and worker threads.
- [ ] **M25-A1.1 (`C25-03`) — `MemoryTelemetryRegistry`:**
  - Add `Engine/Core/include/Kite/MemoryTelemetry.hpp` tracking subsystem CPU allocations, Physics `TempAllocator`, RHI VRAM budget/committed (`RHIDevice`), `UnifiedGeometryArena`, and [`RHITransientResources`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp) aliasing bytes.
  - **Acceptance:** Allocations and frees across Engine subsystems update atomic counters accurately with zero race conditions.
- [ ] **M25-A1.2 (`C25-01`..`C25-03`) — `KiteProfilerCoreTests`:**
  - Add `Tests/src/Test_ProfilerCore.cpp` (`ProfilerCoreUnitTests`) testing concurrent `enkiTS` worker scopes, slab overflow drop accounting, ring-buffer wraparound, and JSON export.
  - **Acceptance:** Passes headlessly in both `Debug` and `Release`.

### Phase 54.1 — GPU Pass Timings, `ProfilerPanel` & Unified Debug Draw (`Wave 1`)
- [ ] **M25-B1.1 (`C25-04`) — Full M15–M24 Pass GPU Timestamp Coverage:**
  - Expand `RHISceneRenderer` ([`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp)) `MaxGPUTimestampQueries` (>= 64) and wrap every M15–M24 render pass with `BeginGPUTimestampPass`/`EndGPUTimestampPass` resolved asynchronously per fence slot.
  - **Acceptance:** `RenderService::GetLastFrameDiagnostics().Passes` reports non-zero GPU durations on D3D12/Vulkan without stalling GPU submissions.
- [ ] **M25-B1.2 (`C25-04`, `C25-05`) — OpenGL `GL_TIMESTAMP` Parity & M26 Telemetry Counters:**
  - Add asynchronous triple-buffered `GL_TIMESTAMP` queries to `SceneRenderer.cpp` with `DiagnosticValidity::Unavailable` fallback when unsupported.
  - Extend [`RenderDiagnostics.hpp`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp) with `TrianglesRendered`, `PrimitivesSubmitted`, VRAM counters, `TransientUnaliasedBytes`/`TransientAliasedBytes`/`TransientAliasingRatio`, and rolling `p50`/`p95`/`p99`/`max` frame stats exposed on [`RenderService`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp).
  - **Acceptance:** `RenderUnitTests` validates counter population and `Unavailable` fallback cleanly.
- [ ] **M25-B2.1 (`C25-06`) — `ProfilerPanel` Timeline & Capture Controls (`Engine/UI`):**
  - Remove legacy M01 fields from [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp) and build `ProfilerPanel` with `240`-frame bar timeline (`16.67 ms` / `8.33 ms` guides), Pause/Resume, frame selection, and Chrome Trace export action.
  - **Acceptance:** `Editor` builds and runs cleanly with zero direct `RHISceneRenderer.hpp` / `SceneRenderer.hpp` includes (`check_architecture.py` passes).
- [ ] **M25-B2.2 (`C25-06`) — Flamegraph, GPU Pass Table & Memory/Scale Telemetry (`Engine/UI`):**
  - Add hierarchical CPU scope flamegraph/table, GPU pass breakdown table, and Memory/VRAM + M22/M27/M25 counters inside `ProfilerPanel`.
  - **Acceptance:** Selecting any historical frame displays synchronized CPU scopes, GPU pass timings, and VRAM counters.
- [ ] **M25-B2.3 (`C25-07`) — Unified `ViewportDebugDrawSettings` & Overlay:**
  - Add `ViewportDebugDrawSettings` in `Engine/Renderer` and emit Entity Bounds, Light/Probe/Decal gizmos, Physics, Wind, and NavMesh debug lines uniformly through [`RenderWorld::DebugLines`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L402).
  - **Acceptance:** Viewport Debug toggles operate identically across D3D12, Vulkan, and OpenGL compatibility paths.

### Phase 54.2 — Unified Deterministic `WindField` (`Wave 2`)
- [ ] **M25-C1.1 (`C25-08`) — `WindField`, Components & Codecs:**
  - Implement `GlobalWindComponent`, `WindZoneComponent` (`Directional`/`Spherical`/`Box`, `Additive`/`Override`/`Vortex`, `Falloff`), deterministic fixed-tick `WindField::Sample`, and Level-0/3 `SceneComponentCodec` registrations.
  - **Acceptance:** Scene YAML, Prefab Variants, `Scene::Copy`, and `SceneTransactionHistory` Undo/Redo preserve all wind fields deterministically.
- [ ] **M25-C1.2 (`C25-09`) — GPU `RenderWindEnvironment`, Material Graph & GPU VFX:**
  - Add `RenderWindZoneGPU` (`64B`) and `RenderWindEnvironment` (`16` zones) onto `RenderWorld` packed by `SceneExtraction`.
  - Add `SceneWind` node in `Engine/MaterialGraphCompiler` and bind `RenderWindEnvironment` into M20 GPU VFX compute simulation.
  - **Acceptance:** Generated Material Graph shader and M20 GPU particle compute sample deterministic scene wind vectors.
- [ ] **M25-C2.1 (`C25-09`) — CPU VFX, Physics, Audio & Wind Debug Grid:**
  - Bridge `WindField` into [`ParticleForceFieldManager`](../../../Engine/VFX/include/Kite/ParticleForceField.hpp#L57) (`SceneVFXSystem`), opt-in `RigidBody3D` wind force (`ScenePhysicsBridge`), `SceneAudioBridge`, and `ViewportDebugDrawSettings::ShowWindFieldGrid`.
  - **Acceptance:** CPU particles and dynamic bodies respond to `WindZoneComponent` falloff and priority rules accurately.
- [ ] **M25-C2.2 (`C25-10`) — Script Helper, `SDK::EnvironmentServiceId = 6` & `KiteWindFieldTests`:**
  - Add non-virtual `ScriptableEntity::SampleWind` (`KITE_SCRIPT_ABI_VERSION == 5`), register `SDK::EnvironmentServiceId = 6` in [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp) & [`PluginServices.cpp`](../../../Engine/PluginServices/src/PluginServices.cpp) (`SDK::Version == 1`), and pass `Tests/src/Test_WindField.cpp` (`WindFieldUnitTests`).
  - **Acceptance:** Dual deterministic runs produce bit-identical `WindSample` sequences; compiled plugin DLL calls `EnvironmentService` successfully.

### Phase 54.3 — Level-1 `Engine/Navigation`, Geometry Extraction & `.kitenav` Cooking (`Wave 3`)
- [ ] **M25-D1.1 (`C25-11`) — Vendor `recastnavigation` & Create Level-1 `Engine/Navigation`:**
  - Vendor & pin `ThirdParty/recastnavigation` with `UPSTREAM_PIN.txt` (`Recast`, `Detour`, `DetourTileCache`, `DetourCrowd`).
  - Create `Engine/Navigation/CMakeLists.txt` (`Kite::Navigation`) linking ONLY `Kite::Core` + Recast/Detour static targets; update [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) placing `Navigation` at `Level1_Hardware_Services` and banning `Recast.h`/`Detour*.h` from `UI`, `Scripts`, `Runtime`.
  - **Acceptance:** `check_architecture.py` passes with `0` violations; `Kite::Navigation` compiles cleanly without `Scene`/`Physics`/`Renderer`.
- [ ] **M25-D1.2 (`C25-12`) — Core Navigation Types, `NavMeshTileCache` & `NavigationWorld`:**
  - Implement `NavAgentProfile` (multi-agent profiles), `NavAreaId` (`0..63`) & `NavQueryFilter`, `NavGeometryInput`, `NavMeshTileCache` (LZ4 via `Kite::Core`), and `NavigationWorld` (`FindPath`, `RaycastNavMesh`, `FindNearestPoint`, `FindRandomPoint`, `ExtractDebugMesh`).
  - **Acceptance:** Headless unit test builds a multi-agent tile cache, finds shortest straight path around static blocks, and extracts debug polygon geometry.
- [ ] **M25-D2.1 (`C25-13`) — Deterministic Async Tiled Baker:**
  - Implement `NavMeshBaker` rasterizing tiles concurrently across `Kite::JobSystem` workers with `OperationOwner` cancellation and atomic progress counters.
  - **Acceptance:** Baking the same deterministic input yields byte-identical tile hashes across worker counts; mid-bake cancellation returns safely with zero dangling tasks.
- [ ] **M25-D2.2 (`C25-14`) — `SceneNavigationBridge` Walkable Extraction:**
  - Extract static `MeshInstance3D` (honoring `EditorOnly`), static Physics colliders (`SurfaceTagId -> NavAreaId`), `NavModifierVolumeComponent`, `NavLinkComponent`, and `Plugins/Terrain` heightfields via pluggable `TerrainGeometryProvider` callback.
  - **Acceptance:** Terrain + Mesh + Physics box + Mud `NavModifierVolume` bake into one contiguous NavMesh with distinct area costs (`Scene` keeps zero direct dependency on `Plugins/Terrain`).
- [ ] **M25-D3.1 (`C25-15`) — `KTDC` `NAVM` `.kitenav`, `NavigationCooker` & Strict VFS:**
  - Add `AssetKind::NavMesh` / `AssetType::NavMesh` (`.kitenav` using `SectionedBinaryContainer` `KTDC` `NAVM` `META` + `TILE`/`TCAC`), implement `NavigationCooker` (`Engine/Cooker` linking `Kite::Navigation`), cache in `DerivedCacheStore`, pack in `KTPK` v2, and load in strict VFS `KiteRuntime` without runtime baking.
  - **Acceptance:** Packaged `KiteRuntime` loads `.kitenav` strictly from `Data.kitepak` with zero Recast bake invocations.
- [ ] **M25-D3.2 (`C25-15`) — `AssetLinter` Navigation Rules (`N001`–`N004`):**
  - Implement `N001`–`N004` in [`AssetLinter.cpp`](../../../Engine/Cooker/src/AssetLinter.cpp) and add cases to `KiteCookerLintTests`.
  - **Acceptance:** Missing `.kitenav` in Shipping profile triggers `N001` Error and non-zero `KiteCooker` exit code; stale hash & unprojected `NavLink` trigger `N002`/`N003` Warnings.

### Phase 54.4 — Runtime Crowd, Dynamic Obstacles, M22/M27 & SDK (`Wave 4`)
- [ ] **M25-E1.1 (`C25-16`) — ECS Navigation Components & Codecs:**
  - Create `Engine/Scene/include/Kite/NavigationComponents.hpp` (`NavMeshVolume`, `NavModifierVolume`, `NavAgent`, `NavObstacle`, `NavLink`) with zero Recast/Detour headers, registered in Level-0/3 `SceneComponentCodec`, Prefabs, and `SceneTransactionHistory`.
  - **Acceptance:** `SceneCodecUnitTests`, `PrefabVariantUnitTests`, and `SceneUndoUnitTests` pass full round-trip on all 5 components.
- [ ] **M25-E1.2 (`C25-17`, `C25-19`) — `DetourTileCache` Obstacles, `CharacterController` Steering & M22 Dormancy:**
  - Run `SceneNavigationBridge::SyncDynamicObstacles` and `UpdateCrowdAndAgents` in `Scene::ExecuteFixedControlsPhase` **before** `SceneCharacterBridge::OnFixedUpdate` and `PhysicsScene::Step`.
  - Drive `CharacterControllerComponent::MoveDirection` when `DriveMode == CharacterControllerInput`; publish `"Navigation.PathComplete"`, `"Navigation.PathFailed"`, and `"Navigation.OffMeshLinkEntered"` via `SceneEventBus`.
  - Suspend/detach `SimulationTier::Dormant` agents from `dtCrowd` and throttle `Near`/`Far` replans via `SceneScheduler`.
  - **Acceptance:** Dropping a `NavObstacleComponent` box carves the live `dtTileCache` and reroutes `DetourCrowd` agents around it while `CharacterController` honors Jolt stairs/slopes; dormant agents consume zero crowd CPU ticks and resume paths on wake.
- [ ] **M25-E2.1 (`C25-18`) — Script Helpers & `SDK::NavigationServiceId = 5`:**
  - Add non-virtual `ScriptableEntity` helpers (`FindNavPath`, `RaycastNavMesh`, `SampleNavMeshPoint`, `SetNavDestination`, `StopNavAgent`, `GetNavAgentState`) preserving `KITE_SCRIPT_ABI_VERSION == 5`.
  - Register POD `SDK::NavigationServiceId = 5` in `PluginSDK.hpp` & `PluginServices.cpp` preserving `SDK::Version == 1`.
  - **Acceptance:** Real compiled plugin DLL queries `NavigationService` and drives an entity path with full thread/scene validation.

### Phase 54.5 — Editor Tooling & Final Verification (`Wave 4`)
- [ ] **M25-E2.2 (`C25-20`) — Editor `NavMeshBakerPanel` & Viewport Overlay (`Engine/UI`, `Editor`):**
  - Build `NavMeshBakerPanel` (agent profiles, async Bake + progress bar + Cancel, dirty tile rebuild, Clear, stale-geometry alert) and Viewport NavMesh Debug Overlay (area-colored polys, tile borders, dynamic obstacle cutouts, off-mesh links, agent paths).
  - **Acceptance:** Editor compiles with zero `Recast.h`/`Detour*.h` includes; async bake cancels safely without UI freeze or leaks.
- [ ] **M25-E2.3 (`C25-01`..`C25-20`) — `KiteNavigationCoreTests` & Full Gate Closure:**
  - Add `Tests/src/Test_NavigationCore.cpp` (`NavigationCoreUnitTests`) covering multi-agent bake, `KTDC` `NAVM` roundtrip, `Terrain` bake, dynamic obstacle carving, crowd avoidance, `CharacterController` steering, M22 dormancy, and `SDK::NavigationServiceId = 5`.
  - Run Debug & Release CTest gates + `check_architecture.py` + `verify_runtime_export.py` under watchdog and publish `docs/reviews/M25_CLOSURE_REPORT.md`.
  - **Acceptance:** 100% pass across `KiteProfilerCoreTests`, `KiteWindFieldTests`, `KiteNavigationCoreTests`, and all existing regression suites in Debug & Release.

---

## 4. Canonical Requirement Traceability Matrix (`C25-01`..`C25-20`)

| Req ID | Legacy ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|---|
| `C25-01` | `M25-01` | Lock-free thread-local CPU scopes (`KITE_PROFILE_*`), enkiTS workers, `< 50 ns` disabled, `KITE_ENABLE_PROFILER=0` | `M25-A0.1` | §4.1 | `ProfilerCoreUnitTests` | Pending |
| `C25-02` | `M25-01` | `240`-frame ring buffer, `SimulationPhaseTimings` + `PhysicsStepTelemetry`, Chrome Trace JSON export | `M25-A0.2` | §4.1 | `ProfilerCoreUnitTests` | Pending |
| `C25-03` | `M25-01` | `MemoryTelemetryRegistry` (CPU allocators, Physics `TempAllocator`, RHI VRAM, Arena, Transient aliasing) | `M25-A1.1`, `M25-A1.2` | §4.1 | `ProfilerCoreUnitTests` | Pending |
| `C25-04` | `M25-02` | Full M15–M24 NRI `QueryType::TIMESTAMP` coverage (`RHISceneRenderer`) + async `GL_TIMESTAMP` parity | `M25-B1.1`, `M25-B1.2` | §4.2 | `RenderUnitTests` | Pending |
| `C25-05` | `M25-02` | `RenderDiagnostics` triangles/primitives, VRAM, `TransientAliasingRatio`, `p50`/`p95`/`p99`/`max` via `RenderService` (`C26-03`) | `M25-B1.2` | §4.2 | `RenderUnitTests` | Pending |
| `C25-06` | `M25-03` | `ProfilerPanel` (timeline 16.67/8.33 ms, frame inspect, Chrome Trace export, flamegraph, pass table, memory) | `M25-B2.1`, `M25-B2.2` | §4.3 | `ArchitectureBoundaryChecks` | Pending |
| `C25-07` | `M25-03` | Unified `ViewportDebugDrawSettings` & `RenderWorld::DebugLines` across D3D12/Vulkan/GL | `M25-B2.3` | §4.3 | `RenderUnitTests` | Pending |
| `C25-08` | `M25-04` | `GlobalWindComponent`, `WindZoneComponent`, deterministic fixed-tick `WindField::Sample`, Level-0/3 codecs | `M25-C1.1` | §4.4 | `WindFieldUnitTests`, `SceneCodecUnitTests` | Pending |
| `C25-09` | `M25-04` | `RenderWindEnvironment` (`16` GPU zones), Material Graph `SceneWind`, M20 GPU/CPU VFX, Physics, Audio, Debug Grid | `M25-C1.2`, `M25-C2.1` | §4.4 | `WindFieldUnitTests`, `VFXCoreTests` | Pending |
| `C25-10` | `M25-04` | Non-virtual `ScriptableEntity::SampleWind` (`ABI v5`) & `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`) | `M25-C2.2` | §1.5, §4.4 | `WindFieldUnitTests`, `PluginServicesTests` | Pending |
| `C25-11` | `M25-05` | Vendored `recastnavigation` + Level-1 `Engine/Navigation` (`Kite::Navigation`) + `architecture_rules.json` bans | `M25-D1.1` | §1.1, §2, §4.5 | `ArchitectureBoundaryChecks` | Pending |
| `C25-12` | `M25-05` | Multi-agent `NavAgentProfile`, `NavAreaId` (`0..63`), `NavQueryFilter`, `NavMeshTileCache` (LZ4), `NavigationWorld` queries | `M25-D1.2` | §4.5 | `NavigationCoreUnitTests` | Pending |
| `C25-13` | `M25-06` | Deterministic multi-threaded Recast/TileCache async baker (`JobSystem` + `OperationOwner` cancel/progress) | `M25-D2.1` | §4.5 | `NavigationCoreUnitTests` | Pending |
| `C25-14` | `M25-06` | `SceneNavigationBridge::CollectWalkableGeometry` (`Mesh`, static Physics `SurfaceTagId`, `NavModifier`, `Terrain` callback) | `M25-D2.2` | §4.7 | `NavigationCoreUnitTests`, `TerrainPluginTests` | Pending |
| `C25-15` | `M25-06` | `KTDC` `NAVM` `.kitenav`, `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2 strict VFS), `AssetLinter` `N001`–`N004` | `M25-D3.1`, `M25-D3.2` | §4.6 | `NavigationCoreUnitTests`, `KiteCookerLintTests` | Pending |
| `C25-16` | `M25-07` | ECS Nav components (`NavMeshVolume`, `NavModifierVolume`, `NavAgent`, `NavObstacle`, `NavLink`) + Level-0/3 codecs/Prefabs/Undo | `M25-E1.1` | §4.7 | `SceneCodecUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests` | Pending |
| `C25-17` | `M25-07` | `DetourTileCache` dynamic obstacle carving, `DetourCrowd` avoidance, `FixedControls` steering -> `CharacterController`, `SceneEventBus` | `M25-E1.2` | §4.7 | `NavigationCoreUnitTests`, `SharedRuntimePhasesUnitTests` | Pending |
| `C25-18` | `M25-07` | Non-virtual `ScriptableEntity` Nav helpers (`ABI v5`) & `SDK::NavigationServiceId = 5` (`SDK::Version == 1`) | `M25-E2.1` | §1.5, §4.7 | `NavigationCoreUnitTests`, `PluginServicesTests` | Pending |
| `C25-19` | `M25-07` | M22 `Dormancy` crowd detach/reattach & `SceneScheduler` replan throttling | `M25-E1.2` | §4.7 | `NavigationCoreUnitTests`, `M22ScaleScorecardTests` | Pending |
| `C25-20` | `M25-08` | Editor `NavMeshBakerPanel` (async bake/cancel/stale alert) & Viewport NavMesh Debug Overlay | `M25-E2.2`, `M25-E2.3` | §4.8 | `ArchitectureBoundaryChecks` | Pending |

---

## 5. Dedicated Test Suites, Watchdog Commands & AI Implementer Handoff Protocol

### 5.1 Dedicated Headless CPU Test Targets (`Tests/CMakeLists.txt`)

1. **`ProfilerCoreUnitTests` (`KiteProfilerCoreTests` / `Tests/src/Test_ProfilerCore.cpp`):** Multi-threaded `enkiTS` worker scope recording, slab overflow drop accounting, `240`-frame ring wraparound, `MemoryTelemetryRegistry`, Chrome Trace JSON output validation, and `KITE_ENABLE_PROFILER=0` parity.
2. **`WindFieldUnitTests` (`KiteWindFieldTests` / `Tests/src/Test_WindField.cpp`):** `GlobalWindComponent` + `WindZoneComponent` (`Directional`/`Spherical`/`Box`/`Vortex`, priority & falloff), fixed-tick determinism, `RenderWindEnvironment` GPU packing (`<= 16` zones), CPU `ParticleForceFieldManager` unification, `ScriptableEntity::SampleWind` (`ABI v5`), and `SDK::EnvironmentServiceId = 6` plugin DLL query.
3. **`NavigationCoreUnitTests` (`KiteNavigationCoreTests` / `Tests/src/Test_NavigationCore.cpp`):** Multi-agent Recast bake & determinism across worker counts, cancel safety via `OperationOwner`, `KTDC` `NAVM` cook + `DerivedCacheStore` + `KTPK` v2 strict VFS restore, `FindPath` / `RaycastNavMesh` / `NavAreaId` costs, `DetourTileCache` dynamic obstacle carving/restoration, `DetourCrowd` avoidance, `CharacterController` steering handoff in `FixedControls`, M22 `Dormancy` crowd suspend/wake, `Terrain` heightfield geometry extraction, and live `SDK::NavigationServiceId = 5` plugin DLL test.

### 5.2 Mandatory Watchdog Verification Commands (Debug & Release)

```powershell
# 1. Build Wave Test Targets & Regression Gates (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteProfilerCoreTests KiteWindFieldTests KiteNavigationCoreTests KiteRenderUnitTests KiteSceneCodecUnitTests KitePrefabVariantUnitTests KiteSceneUndoUnitTests KiteSharedRuntimePhasesUnitTests KiteVFXCoreTests KiteM22ScaleScorecardTests KitePluginServicesTests KiteCookerLintTests KiteTerrainPluginTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteProfilerCoreTests KiteWindFieldTests KiteNavigationCoreTests KiteRenderUnitTests KiteSceneCodecUnitTests KitePrefabVariantUnitTests KiteSceneUndoUnitTests KiteSharedRuntimePhasesUnitTests KiteVFXCoreTests KiteM22ScaleScorecardTests KitePluginServicesTests KiteCookerLintTests KiteTerrainPluginTests

# 2. Architecture Boundary Check (must pass with 0 violations)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py

# 3. CTest Execution (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "ProfilerCoreUnitTests|WindFieldUnitTests|NavigationCoreUnitTests|ArchitectureBoundaryChecks|RenderUnitTests|SceneCodecUnitTests|PrefabVariantUnitTests|SceneUndoUnitTests|SharedRuntimePhasesUnitTests|VFXCoreTests|M22ScaleScorecardTests|PluginServicesTests|KiteCookerLintTests|TerrainPluginTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "ProfilerCoreUnitTests|WindFieldUnitTests|NavigationCoreUnitTests|ArchitectureBoundaryChecks|RenderUnitTests|SceneCodecUnitTests|PrefabVariantUnitTests|SceneUndoUnitTests|SharedRuntimePhasesUnitTests|VFXCoreTests|M22ScaleScorecardTests|PluginServicesTests|KiteCookerLintTests|TerrainPluginTests"

# 4. Shipping Runtime Export Gate (when Wave 0 Shipping toggle, Wave 3 Cooker, or Wave 4 completes)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py
```

### 5.3 AI Implementer Handoff Protocol

1. **Read First:** Read [`ARCHITECTURE.md`](ARCHITECTURE.md), this `PLAN.md`, [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md), and [`CODEX_GEMINI_EXCHANGE.json`](../../agents/CODEX_GEMINI_EXCHANGE.json) before modifying code.
2. **Release Boundaries:** Implement ONLY the explicitly released Wave/Batch/Checkpoint range without pulling forward later waves or disturbing unrelated workspace changes.
3. **Boundary & ABI Discipline:** Keep `Kite::Navigation` strictly at `Level 1` (`Kite::Core` + Recast/Detour only); keep `KITE_SCRIPT_ABI_VERSION == 5` and `SDK::Version == 1`; never leak `Recast.h`/`Detour*.h` into `UI`/`Scripts`/`Runtime` or `RHISceneRenderer.hpp` into `Editor`/`UI`; verify via `check_architecture.py`.
4. **Watchdog & Evidence Integrity:** Wrap every build/test/lint/export command in `scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` across both `Debug` and `Release`, stage files explicitly (never `git add -A`), update checkboxes & evidence honestly in this `PLAN.md`, and archive final wave verification in `docs/reviews/`.
