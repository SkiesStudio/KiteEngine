# Milestone 25 — Visual Diagnostics, Wind & Navigation Architecture

**Status:** Proposed (`Phase 54.0`–`54.5` — `5` Release Waves / `11` Batches `M25-A0`..`M25-E2` / `24` Atomic Checkpoints `M25-A0.1`..`M25-E2.3`, covering `20` Canonical Requirements `C25-01`..`C25-20`, preserving traceability to historical identifiers `M25-01`..`M25-08`).  
**Baseline:** Post-M22/M23 `main` — `Engine/SceneRendering` & `Engine/MaterialGraphCompiler` already extracted (`M23-A0`), `RHISceneRenderer` already owns multi-slot NRI `QueryType::TIMESTAMP` pools + [`RenderDiagnostics`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp) exposed through [`RenderService::GetLastFrameDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L115), [`ScenePhase.hpp`](../../../Engine/Scene/include/Kite/ScenePhase.hpp) tracks `SimulationPhaseTimings`, [`RenderWorld::DebugLines`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L402) renders cross-API debug lines, M20 VFX includes [`ParticleForceField::DirectionalWind`](../../../Engine/VFX/include/Kite/ParticleForceField.hpp#L43) and GPU compute simulation, M21 provides unified `SceneComponentCodec` + `SectionedBinaryContainer` (`KTDC` v3) + `DerivedCacheStore` + `KTPK` v2 + `Engine/Cooker`, M22 provides `SimulationScale`/`Dormancy`/`SceneScheduler`/`SDK::SimulationScaleServiceId = 3`, and [Milestone 27](../MILESTONE_27_PHYSICS/ARCHITECTURE.md) defines `PhysicsHandles`, `PhysicsStepTelemetry`, `SurfaceTagId`, and `SDK::PhysicsServiceId = 4`.  
**Handoffs:** Supplies complete CPU/GPU/VRAM telemetry to [M26 Performance Rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md) (`C26-03`), `WindField` + `SDK::EnvironmentServiceId = 6` to future `Plugins/Weather`, and `Engine/Navigation` + `SDK::NavigationServiceId = 5` to future `Plugins/AI`.  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Refactoring Principles & Resolved Baseline Gaps

The original M25 concept note predated M21–M23 and contained structural contradictions with KiteEngine's enforced layering. This architecture resolves **6 critical design gaps**:

1. **Eliminate Cyclic Dependency in `Engine/Navigation` (`C25-11`):**
   - *Prior flaw:* Putting `Engine/Navigation -> Engine/Scene` creates a circular dependency because `Engine/Scene` (`Level 3`) must own `NavAgentComponent`, `SceneNavigationBridge`, `SceneComponentCodec`, and `ScriptableEntity` integration.
   - *Resolution:* Place **`Engine/Navigation` (`Kite::Navigation`) at `Level 1`** in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json), linking **ONLY `Kite::Core` + `ThirdParty/recastnavigation`** (pure CPU, zero `Scene`, zero `Physics`, zero `Renderer`, zero `Editor`). `Engine/Scene` (`Level 3`) links `Kite::Navigation` to host ECS components and bridges, while `Engine/Cooker` (`Level 5`) links `Kite::Navigation` to cook offline `.kitenav` (`KTDC` `NAVM`) binaries.

2. **Extend Existing Diagnostics & Timestamp Infrastructure Instead of Duplicating It (`C25-04`–`C25-07`):**
   - [`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L181-L208) already allocates multi-slot NRI `QueryType::TIMESTAMP` pools + host-readback buffers and populates `RenderDiagnostics`. M25 expands that existing pipeline across **all M15–M24 passes**, adds OpenGL `GL_TIMESTAMP` asynchronous readback + pipeline/VRAM aliasing counters, and retires legacy M01 [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp) fields (`BoxPosition`/`SpherePosition`) into a full `ProfilerPanel` strictly consuming `Core` Profiler + `RenderService::GetLastFrameDiagnostics()` (never bypassing `RenderService`, obeying `m14_boundary_rules`).

3. **Unify CPU + GPU `WindField` & Deterministic Timebase (`C25-08`–`C25-10`):**
   - Unify global wind and local `WindZoneComponent` volumes across CPU VFX (`ParticleForceFieldManager` in `Engine/VFX`), GPU VFX compute (`M20`), Material Graph (`SceneWind` node in `Engine/MaterialGraphCompiler`), Physics aerodynamic drag, and Audio wind intensity—driven strictly by deterministic fixed-tick simulation time so M22/M27 determinism is preserved.

4. **Production Navigation Requirements (`DetourTileCache`, Multi-Agent, Cooker, Scale, Physics) (`C25-12`–`C25-20`):**
   - Vendor `Recast`, `Detour`, **`DetourTileCache`** (required for runtime `NavObstacleComponent` carving without full triangle re-voxelization), and `DetourCrowd`.
   - Support multiple agent footprints (`NavAgentProfile` / `NavAgentTypeId`), configurable `NavAreaId` costs (mapped optionally from M27 `SurfaceTagId` + `NavModifierVolumeComponent`), async tiled baking on `enkiTS`, `KTDC` `NAVM` (`.kitenav`) cooking & strict VFS loading in `Engine/Cooker`/`KiteRuntime`, `CharacterController` steering handoff in `FixedControls`, and M22 `Dormancy`/`SceneScheduler` throttling.

5. **ABI & Boundary Preservation (`C25-10`, `C25-18`):**
   - Preserve `KITE_SCRIPT_ABI_VERSION == 5` (all new `ScriptableEntity` wind/navigation helpers are **non-virtual**; navigation events publish via `SceneEventBus`).
   - Preserve `SDK::Version == 1` in [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp); expose versioned POD tables via `PluginHostApi::get_service` as **`SDK::NavigationServiceId = 5`** (`NavigationService`) and **`SDK::EnvironmentServiceId = 6`** (`EnvironmentService`).

6. **Strict `scripts/architecture_rules.json` Enforcement (`C25-11`):**
   - Add `Navigation` (`Engine/Navigation`) to `Level1_Hardware_Services` (`allowed_target_links: ["Kite::Core", "Recast", "Detour", "DetourTileCache", "DetourCrowd"]`), add `Kite::Navigation` to `allowed_target_links["Scene"]` and `allowed_target_links["Cooker"]`, forbid `Navigation -> Scene/Physics/Renderer/UI/Editor`, and ban `Recast.h` / `Detour*.h` includes in `UI`, `Scripts`, and `Runtime`.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M25 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` | `Core`: Lock-free thread-local CPU Scoped Profiler (`KITE_PROFILE_*`), `240`-frame `ProfilerFrameRingBuffer`, `MemoryTelemetryRegistry`, Chrome Trace JSON exporter, `KITE_ENABLE_PROFILER` shipping compile-out, `SectionedBinaryContainer` (`KTDC`) + LZ4 compression shared with `Navigation`. `SceneData`: remains data/codec-interface only. | `<imgui.h>`, `<Jolt/*>`, `Recast.h`, `Detour*.h`, `RHI`, `Scene`, `Editor` |
| **Level 1** | `RHI`, `Navigation`, `Physics` | **`Navigation` (`Kite::Navigation`):** Pure-CPU `NavAgentProfile`, `NavAreaId`, `NavQueryFilter`, `NavGeometryInput`, deterministic async `Recast`/`DetourTileCache` tile baker, `NavMeshTileCache` (using LZ4 via `Kite::Core`), `NavigationWorld` (`dtNavMesh`, `dtTileCache`, `dtNavMeshQuery` pool, `dtCrowd`), debug poly extraction. **`RHI`:** VRAM budget/allocation queries + `RHITransientResources` aliasing counters. **`Physics`:** `PhysicsStepTelemetry` & `SurfaceTagId` provider consumed at `Level 3`. | **`Navigation` must exclude:** `Scene`, `Physics`, `Renderer`, `RHI`, `Cooker`, `UI`, `Editor`, `Terrain` |
| **Level 2** | `Asset`, `Renderer`, `VFX`, `MaterialGraphCompiler`, `PluginSDK` | **`Asset`:** `AssetKind::NavMesh` / `AssetType::NavMesh` (`.kitenav`), `NavMeshAsset` metadata & dependency enumeration. **`Renderer`:** Extended `RenderDiagnostics` / `RenderFrameDiagnostics`, `RenderWindZoneGPU` + `RenderWindEnvironment` on `RenderWorld`, `ViewportDebugDrawSettings`. **`VFX`:** `WindField` bridge to `ParticleForceFieldManager` + GPU compute wind constants. **`MaterialGraphCompiler`:** `SceneWind` node lowering. **`PluginSDK`:** POD `SDK::NavigationServiceId = 5` & `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`). | `Scene`, `Navigation` direct linkage from `PluginSDK`, `<imgui.h>`, `Editor` |
| **Level 3** | `Scene`, `PhysicsDebug` | **`Scene`:** `WindField`, `GlobalWindComponent`, `WindZoneComponent`, `NavigationComponents.hpp` (`NavMeshVolume`, `NavModifierVolume`, `NavAgent`, `NavObstacle`, `NavLink`), `SceneNavigationBridge` (walks `MeshInstance3D` + static Physics + `TerrainGeometryProvider` callback + `FixedControls` steering before `CharacterController` + M22 dormancy + `SceneEventBus`), Level-0/3 `SceneComponentCodec` registrations, non-virtual `ScriptableEntity` helpers (`ABI v5`). | Direct `Plugins/Terrain` header includes (use pluggable provider callback), `<imgui.h>`, `Editor`, `RHISceneRenderer.hpp` |
| **Level 4** | `SceneRendering`, `PluginServices`, `Terrain` | **`SceneRendering`:** Full M15–M24 pass GPU timestamps in `RHISceneRenderer`, OpenGL `GL_TIMESTAMP` async ring in `SceneRenderer`, pipeline/VRAM aliasing telemetry behind `RenderService`, `SceneExtraction` packing `RenderWorld::Wind` and debug lines. **`PluginServices`:** Implements `SDK::NavigationServiceId = 5` & `SDK::EnvironmentServiceId = 6`. **`Terrain`:** Registers heightfield walkable geometry & `SurfaceTagId` provider for `SceneNavigationBridge`. | `<imgui.h>`, `Editor` |
| **Level 5** | `Cooker`, `KiteCooker`, `UI`, `Editor`, `Runtime`, `Scripts` | **`Cooker` (`Kite::Cooker` links `Kite::Navigation`):** `NavigationCooker` emitting `KTDC` `NAVM` `.kitenav` into `DerivedCacheStore` + `KTPK` v2, plus `AssetLinter` rules `N001`–`N004`. **`UI` & `Editor`:** `ProfilerPanel` (replacing legacy `DebugPanel` fields), `ViewportDebugDrawSettings` overlay, `NavMeshBakerPanel` (async bake/progress/cancel). **`Runtime`:** Strict VFS `.kitenav` loading with zero runtime Recast bake. | Forbidden includes (`architecture_rules.json`): `Recast.h` / `Detour*.h` banned in `UI`, `Scripts`, `Runtime`; `RHISceneRenderer.hpp` / `SceneRenderer.hpp` banned in `Editor`, `UI`, `Runtime`, `Scripts` |

---

## 3. Architecture & Data-Flow Diagrams

### 3.1 Unified CPU/GPU Profiling, Telemetry & Debug Draw Architecture

```mermaid
flowchart TB
    subgraph Producers ["Engine Telemetry Producers"]
        CoreScopes["Core CPU Scopes (Main + enkiTS Workers)"] --> Ring["ProfilerFrameRingBuffer (240 Frames)"]
        MemReg["MemoryTelemetryRegistry (CPU + VMA/D3D12MA + Arena + Transient)"] --> Ring
        SimPhases["Scene SimulationPhaseTimings + PhysicsStepTelemetry"] --> Ring
        RHITimestamps["RHISceneRenderer NRI Timestamps + GL_TIMESTAMP"] --> Diag["RenderDiagnostics (RenderService)"]
    end

    Ring --> ProfUI["UI::ProfilerPanel (Timeline, Flamegraph, Pass Table, Memory)"]
    Diag --> ProfUI
    Diag --> M26["M26 Benchmark Scorecard (C26-03)"]
    Ring --> Chrome["Chrome Trace JSON Export (Perfetto)"]

    subgraph DebugOverlay ["Unified Viewport Debug Draw"]
        DbgCfg["ViewportDebugDrawSettings"] --> SceneDbg["Scene / Wind / Nav Debug Line Emitters"]
        SceneDbg --> RWLines["RenderWorld::DebugLines"]
        PhysDbg["PhysicsDebug (RHI / GL)"] --> Service["RenderService Viewport Overlay"]
        RWLines --> Service
    end
```

### 3.2 Unified Wind & Level-1 `Engine/Navigation` Data Flow

```mermaid
flowchart LR
    subgraph WindFlow ["Unified Deterministic Wind (M25-C1..C2)"]
        WindComp["GlobalWind + WindZoneComponent"] --> WindEval["WindField::Sample (Fixed-Tick SimTime)"]
        WindEval --> VFXWind["CPU/GPU VFX + MaterialGraph SceneWind + Physics/Audio"]
        WindEval --> EnvSDK["SDK::EnvironmentServiceId = 6 (Plugins/Weather)"]
    end

    subgraph NavFlow ["Level-1 Navigation + Level-3 Bridge (M25-D1..E2)"]
        Sources["Static Meshes + Physics (SurfaceTagId) + Terrain Callback + NavModifierVolume"] --> Bridge["SceneNavigationBridge (Level 3)"]
        Bridge -->|"NavGeometryInput"| NavMod["Kite::Navigation (Level 1: Recast, Detour, TileCache, Crowd)"]
        NavMod -->|"Offline Bake / Cooker"| KTDC["KTDC NAVM (.kitenav in DerivedCache / KTPK v2)"]
        KTDC -->|"Strict VFS Load"| NavMod
        NavMod -->|"Crowd Steering (FixedControls)"| CharCtrl["CharacterController / ScriptableEntity / SDK::NavigationServiceId = 5"]
        M22Scale["M22 Dormancy / SceneScheduler"] -->|"Suspend / Throttle Agents"| Bridge
    end
```

---

## 4. Detailed Subsystem Contracts & C++ Specifications

### 4.1 CPU Scoped Profiler & Memory Telemetry (`Engine/Core`) (`C25-01`–`C25-03`)

- **Instrumentation Macros (`Engine/Core/include/Kite/Profiler.hpp`):**
  - `KITE_PROFILE_FRAME()` — marks main-thread frame boundary and commits thread-local buffers.
  - `KITE_PROFILE_SCOPE(name)` / `KITE_PROFILE_SCOPE_CAT(name, category)` — RAII scope emitting `(uint64_t StartNs, uint64_t EndNs, const char* Name, const char* Category, uint32_t ThreadId, uint16_t Depth)`.
  - `KITE_PROFILE_THREAD(name)` — registers thread labels (automatically bound for `enkiTS` worker threads in `JobSystem`).
  - `KITE_PROFILE_COUNTER(name, int64_t value)` — records numeric frame counters (e.g., `DueTasks`, `ActiveBodies`, `CrowdAgents`).
  - **Shipping Compile-Out:** Controlled by CMake option `KITE_ENABLE_PROFILER` (default `ON` for Editor/Tests, `OFF` when Shipping `KITE_BUILD_EDITOR=OFF KITE_BUILD_TESTS=OFF` unless forced). When `0`, all macros expand to `((void)0)`.
  - **Zero-Allocation Hot Path:** Each thread owns a lock-free fixed-capacity POD ring buffer (`8,192` scopes/frame default) using `std::chrono::steady_clock` / QPC timestamps; disabled fast-path checks a single `std::atomic<bool>` (`< 50 ns` overhead). Overflow increments `DroppedEvents` safely without blocking.
- **`ProfilerSession` & `240`-Frame Ring Buffer:**
  - `BeginFrame()` / `EndFrame()` merges committed thread-local slabs + ingests `SimulationPhaseTimings` (from `Scene`) + `PhysicsStepTelemetry` (from M27) into `ProfilerFrameSnapshot` inside a `240`-frame ring buffer.
  - `ExportChromeTraceJson(const std::filesystem::path& outPath)`: writes standard Chrome Trace Event Format (`"ph":"X"`, `"ts"`, `"dur"`, `"pid":1`, `"tid"`, `"cat"`, plus `"M"` `thread_name` metadata) readable directly by `chrome://tracing` and Perfetto UI.
- **`MemoryTelemetryRegistry` (`Engine/Core/include/Kite/MemoryTelemetry.hpp`):**
  - Thread-safe atomic counter registry grouping allocations by subsystem domain (`Core`, `Scene/ECS`, `PhysicsTempAllocator`, `AnimationScratch`, `VFXPools`, `NavigationTiles`, `RHI_VRAM_Committed`, `RHI_VRAM_Budget`, `UnifiedGeometryArena`, `RHITransientUnaliased`, `RHITransientAliased`).

### 4.2 GPU Pass Timings, OpenGL Parity & Pipeline/VRAM Telemetry (`C25-04`, `C25-05`)

- **Extend Existing NRI Timestamp Infrastructure ([`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp)):**
  - Wrap every active M15–M24 pass in `BeginGPUTimestampPass(name)` / `EndGPUTimestampPass()` (increasing `MaxGPUTimestampQueries` if needed, minimum `64` queries / `32` passes per frame): `ShadowPass`, `HiZGeneration`, `GPUFrustumCull`, `ClusterLightCulling`, `VisibilityBuffer`, `VisBufferResolve`, `ForwardOpaque`, `SkeletalSkinning`, `DecalPass`, `ReflectionCapture/SSR/DDGI`, `VFXSimulation`, `VFXTranslucent`, `PostProcess`, `PhysicsAndDebugOverlay`.
  - Keep non-blocking multi-slot `Readback` lease polling (`ConsumeReadyGPUTimestamps()`) matching NRI/D3D12/Vulkan fence epochs.
- **OpenGL Parity (`SceneRenderer.cpp`):**
  - Add asynchronous triple-buffered `glQueryCounter(..., GL_TIMESTAMP)` rings populating `RenderService::m_GLDiagnostics` through the exact same `RenderDiagnostics` struct (returning `DiagnosticValidity::Unavailable` cleanly if `GL_ARB_timer_query` is absent).
- **Extend [`RenderDiagnostics.hpp`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp):**
  - Add to `RenderPassDiagnostic`: `uint64_t TrianglesRendered = 0;`, `uint64_t PrimitivesSubmitted = 0;` (sourced from GPU indirect/draw counters or CPU draw counts + optional NRI `PIPELINE_STATISTICS`).
  - Add to `RenderFrameDiagnostics`: `uint64_t TotalTriangles = 0;`, `uint64_t VRAMCommittedBytes = 0;`, `uint64_t VRAMBudgetBytes = 0;`, `uint64_t TransientUnaliasedBytes = 0;`, `uint64_t TransientAliasedBytes = 0;`, `float TransientAliasingRatio = 1.0f;` (populated from [`RHITransientResources::GetAllocatedBytes()`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp#L70) & `RHITransientAliasingProbe`), plus rolling 120-frame `p50`/`p95`/`p99`/`max` frame-time summary.
  - All consumers (`Editor`, `UI`, M26 Benchmark Scorecard `C26-03`) read exclusively through [`RenderService::GetLastFrameDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L115).

### 4.3 Editor `ProfilerPanel` & Unified Viewport Debug Draw (`C25-06`, `C25-07`)

- **Retire Legacy `DebugPanel` -> `ProfilerPanel` (`Engine/UI`):**
  - Remove stale M01 fields (`BoxPosition`, `SpherePosition`, `IsBoxActive`, `IsSphereActive`, `IsChaseCamera`) from [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp) / [`DebugPanel.cpp`](../../../Engine/UI/src/DebugPanel.cpp) and introduce `ProfilerPanel` (keeping or aliasing clean window toggle):
    1. **Frame Timeline Bar Chart:** Rolling 240-frame histogram with horizontal reference lines at `16.67 ms` (60 FPS) and `8.33 ms` (120 FPS), click-to-select & inspect historical frame, Pause/Resume capture, and "Export Chrome Trace (.json)" button.
    2. **CPU Flamegraph / Hierarchical Scope Table:** Per-thread breakdown (Main Thread + `enkiTS` Workers) showing inclusive/self ms, call count, and % of frame budget.
    3. **GPU Pass Table:** Reads `RenderService::GetLastFrameDiagnostics()` showing `Pass Name`, `CPU ms`, `GPU ms`, `Validity` badge (`Valid`/`Unavailable`), `DrawCalls`, `Dispatches`, `Triangles`, plus `EffectiveRouteReport`.
    4. **Memory & Subsystem Counters Tab:** `MemoryTelemetryRegistry` breakdown (VRAM Budget vs Committed, Transient Aliasing Ratio, Physics `TempAllocator` peak, Navigation TileCache RAM, M22 Significance Tier counts).
- **Unified Viewport Debug Draw (`ViewportDebugDrawSettings` in `Engine/Renderer`):**
  - Centralizes toggles in Editor toolbar / overlay menu: `ShowPhysicsDebug` (+ `PhysicsDrawSettings`), `ShowEntityBounds`, `ShowLightVolumes`, `ShowReflectionProbes`, `ShowDecalVolumes`, `ShowWindFieldGrid`, `ShowNavMeshPolys`, `ShowNavMeshTileBorders`, `ShowNavMeshObstacles`, `ShowNavOffMeshLinks`, `ShowNavAgentPaths`.
  - All non-physics overlays emit lines into [`RenderWorld::DebugLines`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L402) during `SceneExtraction` so D3D12, Vulkan, and OpenGL render them uniformly through `RenderService` with zero ImGui/backend leakage.

### 4.4 Unified `WindField` & `WindZoneComponent` (`C25-08`–`C25-10`)

- **ECS Components (registered in Level-0/3 `SceneComponentCodec`, supporting `.kitescene`, Prefab Variants, Undo/Redo, and `EntityStateComponent`):**
  - `GlobalWindComponent`: `glm::vec3 Direction{1, 0, 0}`, `float BaseSpeed = 2.0f`, `float TurbulenceStrength = 0.5f`, `float TurbulenceFrequency = 0.75f`, `float GustStrength = 1.5f`, `float GustFrequency = 0.25f`, `bool Enabled = true`.
  - `WindZoneComponent`: `enum class WindZoneShape : u8 { Directional, Spherical, Box }`, `enum class WindZoneMode : u8 { Additive, Override, Vortex }`, `enum class WindFalloff : u8 { None, Linear, InverseSquare }`, `glm::vec3 Direction{1, 0, 0}`, `float Strength = 5.0f`, `float Radius = 10.0f`, `glm::vec3 HalfExtents{5.0f}`, `WindFalloff Falloff = WindFalloff::Linear`, `float Turbulence = 0.3f`, `float GustFrequency = 0.4f`, `float GustAmplitude = 0.5f`, `int32_t Priority = 0`, `u32 AffectLayerMask = 0xFFFFFFFFu`.
- **Deterministic Fixed-Tick Evaluator (`WindField` in `Engine/Scene`):**
  - `WindSample WindField::Sample(const glm::vec3& worldPos, double simTimeSeconds, u32 layerMask = 0xFFFFFFFFu) const`: evaluates global baseline + active `WindZoneComponent` volumes sorted deterministically by `(Priority, UUID)` using pure analytic trigonometric/value-noise turbulence (zero wall-clock calls, zero `rand()`).
- **GPU Bridge (`RenderWorld::Wind`):**
  - Define POD structs in `Engine/Renderer/include/Kite/WindRenderTypes.hpp`:
    - `struct alignas(16) RenderWindZoneGPU` (`64 bytes`: `PosAndRadius`, `DirAndStrength`, `HalfExtentsAndFalloff`, `FlagsShapeModeTurbulenceGust`).
    - `struct alignas(16) RenderWindEnvironment` (`GlobalDirAndSpeed`, `GlobalTurbulenceAndGust`, `float SimTimeSeconds`, `uint32_t ActiveZoneCount`, `RenderWindZoneGPU Zones[16]`).
  - `SceneExtraction` packs active zones nearest camera / highest priority into `RenderWorld::Wind` every frame.
  - **M16 Material Graph Integration:** Add `SceneWind` node (`WindDirection`, `WindSpeed`, `WindVector` outputs) in [`MaterialGraph.hpp`](../../../Engine/Asset/include/Kite/MaterialGraph.hpp) / `MaterialGraphCompiler` reading `RenderWindEnvironment` in vertex/surface HLSL (enabling foliage/cloth vertex sway).
  - **M20 GPU VFX Integration:** Bind `RenderWindEnvironment` into `VFXGpuSim` compute constant buffer so GPU particles react directly to scene wind without manual per-emitter duplication.
- **CPU Consumer Bridges:**
  - `SceneVFXSystem`: maps `WindField` into [`ParticleForceFieldManager`](../../../Engine/VFX/include/Kite/ParticleForceField.hpp#L57) (`ForceFieldType::DirectionalWind` / `Vortex`), eliminating duplicate wind authoring on emitters when `FollowSceneWind = true`.
  - `ScenePhysicsBridge` (opt-in): applies wind drag force `WindDragCoefficient` on lightweight dynamic `RigidBody3D` entities inside active wind zones during `FixedControls`.
  - `SceneAudioBridge`: exposes sampled wind speed at listener position for ambient wind modulation.
- **Scripting & Plugin SDK Contracts:**
  - Non-virtual `ScriptableEntity::SampleWind(const glm::vec3& worldPos) const` (preserves `KITE_SCRIPT_ABI_VERSION == 5`).
  - Versioned **`SDK::EnvironmentServiceId = 6`** (`struct EnvironmentService` POD table, preserving `SDK::Version == 1`): `SampleWind(user, owner, scene, pos3, outVelocity3)` and `SetWeatherWindOverride(user, owner, scene, dir3, speed, gust)` for future `Plugins/Weather`.

### 4.5 `Engine/Navigation` Core (`Level 1`, `ThirdParty/recastnavigation`) (`C25-11`–`C25-14`)

- **ThirdParty Vendoring (`ThirdParty/recastnavigation`):**
  - Vendor & pin `recastnavigation` (Zlib license) with `UPSTREAM_PIN.txt` (matching [`ThirdParty/meshoptimizer/UPSTREAM_PIN.txt`](../../../ThirdParty/meshoptimizer/UPSTREAM_PIN.txt)) compiling ONLY static `Recast`, `Detour`, `DetourTileCache`, and `DetourCrowd` (no `RecastDemo`, no `Tests`, no SDL).
- **Module Boundary (`Engine/Navigation`):**
  - Links ONLY `Kite::Core` + `Recast` + `Detour` + `DetourTileCache` + `DetourCrowd`. Zero includes from `Scene`, `Physics`, `Renderer`, `Asset`, `UI`, or `Editor`.
- **Core Types & API (`Engine/Navigation/include/Kite/Navigation/`):**
  - **`NavAgentProfile`:** `uint16_t AgentTypeId = 0`, `std::string Name = "Humanoid"`, `float Radius = 0.35f`, `float Height = 2.0f`, `float MaxClimb = 0.4f`, `float MaxSlopeDeg = 45.0f`, `float CellSize = 0.2f`, `float CellHeight = 0.1f`, `int32_t TileSizeVoxels = 48`, `int32_t MaxTiles = 4096`, `int32_t MaxPolysPerTile = 1024`.
  - **`NavAreaId` & `NavQueryFilter`:** Built-in area IDs (`0=Null/Blocked`, `1=Walkable`, `2=Road`, `3=Grass`, `4=Mud`, `5=Water`, `6=Jump`, `7=Door`, `8..63=Custom`), `uint16_t` poly capability flags, `float AreaCosts[64]`.
  - **`NavGeometryInput` & `NavOffMeshLinkInput`:** Flat CPU soup (`std::vector<glm::vec3> Positions`, `std::vector<uint32_t> Indices`, `std::vector<uint8_t> TriangleAreas`, `BoundsMin/Max`, deterministic sort/hash) + off-mesh jump/ladder connectors.
  - **`NavMeshTileCache`:** Wraps `dtNavMesh` + `dtTileCache` using an LZ4 `dtTileCacheCompressor` adapter backed by `Kite::Core` (`ThirdParty/lz4`), supporting compressed tile layer rebuilds for `dtTileCacheObstacleRef` (`Cylinder` and oriented `Box`) without raw mesh revoxelization.
  - **`NavigationWorld`:** Manages one `NavMeshLayer` (`dtNavMesh` + `dtTileCache` + `dtNavMeshQuery` thread-safe query pool + `dtCrowd`) per `AgentTypeId`.
    - Path & Spatial Queries: `FindPath` (corridor + straight-path waypoints + partial-path flag), `RaycastNavMesh`, `FindNearestPoint`, `FindRandomPoint`, `FindRandomPointAroundCircle`, `ExtractDebugMesh(outLines, outTriangles)`.
    - **Async Tiled Baker (`NavMeshBaker`):** Splits world bounds into deterministic `(tx, ty)` tiles, dispatches tile rasterization & `dtTileCache` layer compression across `Kite::JobSystem` worker threads using `OperationOwner` for safe cancellation and atomic `CompletedTiles / TotalTiles` progress.

### 4.6 `KTDC` `NAVM` Binary Asset, `NavigationCooker` & `AssetLinter` (`C25-15`)

- **Container Format (`.kitenav`, `AssetKind::NavMesh` / `AssetType::NavMesh`):**
  - Built on M21 [`SectionedBinaryContainer`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp) (`Magic = "KTDC"`, `DomainFourCC = "NAVM"`):
    - `META` (`KTDC_SECTION_MANDATORY`, schema v1): `{ uint32_t FormatVersion; uint32_t AgentLayerCount; uint64_t InputGeometryHash; float BoundsMin[3]; float BoundsMax[3]; }` followed by serialized `NavAgentProfile` table + default `AreaCosts`.
    - `TILE` / `TCAC` (`KTDC_SECTION_MANDATORY`, schema v1): serialized `dtTileCache` params + compressed `dtTileCacheLayerHeader` tiles (or `dtMeshHeader` static tiles when `EnableDynamicObstacles == false`).
- **Cooker & Strict VFS (`Engine/Cooker/include/Kite/NavigationCooker.hpp`):**
  - `Engine/Cooker` links `Kite::Navigation` (pure CPU). Cooks scene/volume navmeshes deterministically into `DerivedCacheStore` keyed by SHA-256 `(GeometrySoupHash, ModifiersHash, OffMeshLinksHash, AgentProfilesHash)` and packs `.kitenav` into `KTPK` v2.
  - `KiteRuntime` loads `.kitenav` directly via `FileSystem::ReadBinaryFile` under `StrictPackageMode(true)` with **zero runtime Recast baking**.
- **`AssetLinter` Rules (`N001`–`N004`):**
  - `N001` (Error): Scene contains `NavMeshVolumeComponent` or `NavAgentComponent` in Shipping profile but referenced `.kitenav` asset is missing/unbaked.
  - `N002` (Warning): Baked `.kitenav` `InputGeometryHash` is stale relative to current scene geometry.
  - `N003` (Warning): `NavLinkComponent` start or end endpoint fails projection onto walkable NavMesh within `Radius`.
  - `N004` (Warning): `NavAgentComponent::AgentTypeId` references an unconfigured `NavAgentProfile`.

### 4.7 ECS Navigation Components, `SceneNavigationBridge`, M22/M27 & ABI Contracts (`C25-16`–`C25-19`)

- **ECS Components (`Engine/Scene/include/Kite/NavigationComponents.hpp` — zero Recast/Detour headers; Level-0/3 `SceneComponentCodec` + Prefabs + Undo/Redo):**
  - `NavMeshVolumeComponent`: `glm::vec3 HalfExtents{50.0f}`, `std::vector<NavAgentProfile> AgentProfiles`, `u32 GeometrySourceMask` (`StaticMeshes | StaticPhysics | Terrain`), `bool EnableDynamicObstacles = true`, `std::string CookedAssetPath`, `UUID CookedAssetUUID`.
  - `NavModifierVolumeComponent`: `enum class NavVolumeShape : u8 { Box, Sphere, Cylinder }`, `glm::vec3 HalfExtents{2.0f}`, `float Radius = 2.0f`, `float HalfHeight = 1.0f`, `u8 AreaId = 4` (e.g., Mud/Blocked), `bool IncludeInBake = true`.
  - `NavAgentComponent`: `u16 AgentTypeId = 0`, `float Radius = 0.35f`, `float Height = 2.0f`, `float MaxSpeed = 4.0f`, `float MaxAcceleration = 12.0f`, `float StoppingDistance = 0.25f`, `bool AutoBrake = true`, `enum class NavDriveMode : u8 { CharacterControllerInput = 0, DirectTransform = 1, VelocityOnly = 2 }`, `float AreaCostOverrides[64]`, runtime state (`TargetPosition`, `HasTarget`, `PathStatus`, `RemainingDistance`, `DesiredVelocity`, `InternalCrowdId`).
  - `NavObstacleComponent`: `enum class NavObstacleShape : u8 { Cylinder = 0, Box = 1 }`, `float Radius = 0.5f`, `glm::vec3 HalfExtents{0.5f}`, `float Height = 2.0f`, `bool CarveNavMesh = true`, `float MoveThreshold = 0.1f`.
  - `NavLinkComponent`: `glm::vec3 StartOffset{0, 0, -1}`, `glm::vec3 EndOffset{0, 0, 1}`, `float Radius = 0.5f`, `bool Bidirectional = true`, `u8 AreaId = 6` (`Jump`), `u32 UserTag = 0`, `bool Enabled = true`.
- **`SceneNavigationBridge` Geometry Extraction & Fixed-Tick Execution:**
  - **Walkable Geometry Extraction:** Collects static `MeshInstance3D` (skipping `EditorOnly` in runtime/cook), static Physics shapes (mapping M27 `SurfaceTagId` -> default `NavAreaId`), `NavModifierVolumeComponent`s, `NavLinkComponent`s, and `Plugins/Terrain` heightfield meshes via a registered `TerrainGeometryProvider` callback (preserving strict zero `Scene -> Plugins/Terrain` reverse dependency).
  - **Fixed-Tick Ordering (`Scene::ExecuteFixedControlsPhase`, strictly BEFORE `SceneCharacterBridge::OnFixedUpdate` and `PhysicsScene::Step`):**
    1. `SyncDynamicObstacles`: updates moved `NavObstacleComponent`s (`dtTileCache`) and ticks bounded `dtTileCache::update` rebuild budget per tick.
    2. `UpdateCrowdAndAgents`: updates `dtCrowd`, reads steering `DesiredVelocity`, and when `DriveMode == CharacterControllerInput` writes normalized `MoveDirection` + target speed onto `CharacterControllerComponent`—**never fighting Jolt physics by writing `TransformComponent` directly**! Publishes `"Navigation.PathComplete"`, `"Navigation.PathFailed"`, and `"Navigation.OffMeshLinkEntered"` on `SceneEventBus`.
  - **M22 Simulation Scale Integration:** Entities entering `SimulationTier::Dormant` detach from `dtCrowd` (`O(1)` suspension, keeping 10k distant NPCs out of Detour Crowd) and re-attach + re-path on wake; `Near`/`Far` tiers throttle repath frequency via `SceneScheduler`.
- **ABI-Safe Scripting & Plugin SDK Contracts:**
  - Non-virtual helpers on `ScriptableEntity` (`FindNavPath`, `RaycastNavMesh`, `SampleNavMeshPoint`, `SetNavDestination`, `StopNavAgent`, `GetNavAgentState`) preserving `KITE_SCRIPT_ABI_VERSION == 5`.
  - Versioned **`SDK::NavigationServiceId = 5`** (`struct NavigationService`, `SDK::Version == 1` preserved): `FindPath`, `Raycast`, `FindNearestPoint`, `FindRandomPoint`, `SetAgentDestination`, `StopAgent`, `GetAgentState` with full owner/thread/scene validation for future `Plugins/AI`.

### 4.8 Editor NavMesh Baker & Viewport Overlay (`Engine/UI`, `Editor`) (`C25-20`)

- **NavMesh Baker UI (`NavMeshBakerPanel` / `EntityInspector`):**
  - Edit `NavAgentProfile` list, `GeometrySourceMask`, area cost presets; trigger asynchronous `Bake NavMesh` (showing live tile progress bar + Cancel button via `OperationOwner`), `Rebuild Dirty Tiles`, and `Clear`; display tile count, polygon count, TileCache memory KB, and `Stale Bake` warning when scene geometry changed since last bake.
- **Viewport Debug Visualization:**
  - Controlled via `ViewportDebugDrawSettings`: renders walkable polygons tinted by `NavAreaId`, tile grid borders, `NavObstacle` carve volumes, `NavLinkComponent` arcs/arrows, and live `NavAgent` active path waypoints & desired-velocity vectors through `RenderWorld::DebugLines`.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| `KITE_ENABLE_PROFILER=0` (Shipping) | All `KITE_PROFILE_*` macros compile out to no-ops with zero CPU/memory overhead. |
| Thread-local profiler slab overflows in spike frame | Drop excess events, increment `DroppedEvents` counter in `ProfilerFrameSnapshot`, never allocate on hot path or block workers. |
| GPU backend lacks timestamp support (e.g., restricted GL/driver) | Mark `DiagnosticValidity::Unavailable` cleanly on frame & passes; Profiler UI displays `"N/A"` without throwing errors. |
| Cooked `.kitenav` missing or corrupt in Strict VFS Runtime | Log structured diagnostic, disable navigation queries cleanly (`PathStatus::Unavailable`), never invoke Recast baking at runtime. |
| User cancels mid-bake in Editor `NavMeshBakerPanel` | `OperationOwner::Invalidate()` signals workers to abort before committing partial tiles; previous valid NavMesh (if any) or clean empty state is retained safely. |
| `NavAgentComponent` + `CharacterControllerComponent` enabled together | `SceneNavigationBridge` runs before `SceneCharacterBridge` and supplies `MoveDirection` only; `CharacterController` retains full authoritative Jolt collision & gravity ownership. |
| `NavAgent` enters M22 `Dormant` tier | Detach from `dtCrowd` cleanly; preserve destination intent and re-register + repath on wake. |
