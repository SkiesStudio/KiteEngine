# Milestone 25 — Visual Diagnostics, Profiling & Unified Debug Draw Architecture

**Status:** Proposed (`Phase 54.0`–`54.2` — `2` Release Waves / `5` Batches `M25-A0`..`M25-B2` / `10` Atomic Checkpoints `M25-A0.1`..`M25-B2.4`, covering `7` Canonical Requirements `C25-01`..`C25-07`, preserving traceability to historical identifiers `M25-01`..`M25-03`).  
**Baseline:** Post-M22/M23/M27 codebase — `Engine/SceneRendering` & `Engine/MaterialGraphCompiler` extracted (`M23-A0`), `RHISceneRenderer` already allocates `MaxGPUTimestampQueries = 128` NRI `QueryType::TIMESTAMP` pools + host-readback buffers ([`RHISceneRenderer.hpp`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L539), [`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L181-L208)), `PassRecorder::BeginPass()` already signals `IRenderPassTimestampSink` ([`PassShaderUtils.hpp`](../../../Engine/SceneRendering/src/Passes/PassShaderUtils.hpp#L190-L200)), [`RenderService::GetLastFrameDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L115) exposes [`RenderDiagnostics`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp), [`RHIMemoryManager::QueryVRAMInfo()`](../../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L227) wraps `NRIHelper::QueryVideoMemoryInfo`, [`RHITransientResources`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp#L65-L70) exposes `ProbeAliasing()` & `GetAllocatedBytes()`, [`ScenePhase.hpp`](../../../Engine/Scene/include/Kite/ScenePhase.hpp) tracks `SimulationPhaseTimings`, [`RenderWorld::DebugLines`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L399) renders cross-API debug lines, and M27 [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp) tracks `PhysicsStepTelemetry` counters and 13 physics debug-draw toggles.  
**Scheduling & Handoffs:** Executes **ahead of M28 Nanite, M24 Advanced Scene Rendering, M29 Virtual Shadow Maps, and M26 Performance Rollout** so live CPU/GPU/VRAM profiling and debug overlays directly accelerate Nanite/VSM/Rollout development and feed [`C26-03`](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md). Navigation (`M30`) and Unified Wind (`M31`) are cleanly separated to execute **post-M26 Rollout** alongside `Plugins/AI` and `Plugins/Weather`, plugging into M25's extensible `MemoryTelemetryRegistry` and `ViewportDebugDrawSettings` overlay registry.  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Refactoring Principles & Resolved Baseline Gaps

Audit of the post-M27 codebase identified **5 concrete gaps** in existing diagnostics that M25 resolves directly instead of duplicating infrastructure:

1. **Extend & Fix Existing `RHISceneRenderer` Timestamp Plumbing Instead of Creating Parallel Pools (`C25-04`):**
   - *Baseline reality:* [`RHISceneRenderer.hpp`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L539) already sets `MaxGPUTimestampQueries = 128` (64 pass pairs), and [`PassRecorder::BeginPass()`](../../../Engine/SceneRendering/src/Passes/PassShaderUtils.hpp#L190-L200) already invokes `TimestampSink->OnBeginGraphPass()`.
   - *Baseline gaps fixed by M25:*
     - [`RHISceneRenderer::ConsumeReadyGPUTimestamps()`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L958-L1010) decodes per-pass timings into `m_LastGPUTimingFrame.Passes` **without** populating per-pass `GPUTimeMilliseconds`/`GPUValidity` back onto `RenderFrameDiagnostics::Passes` (it only calls `SetFrameGPUTime`), and writing a completed `N-2` readback onto `slot.Context->Diagnostics()` (which holds frame `N` state) risks cross-frame CPU/GPU skew. M25 tags `GPUTimingFrame` with `FrameIndex`, updates `RenderFrameDiagnostics::Passes` cleanly, and joins GPU readback frames by `FrameIndex` inside the 240-frame `ProfilerFrameRingBuffer`.
     - [`PassRecorder::BeginPass()`](../../../Engine/SceneRendering/src/Passes/PassShaderUtils.hpp#L194) currently calls `EndPass()` with default `0.0` CPU time. M25 records high-resolution CPU pass start/end timestamps inside `PassRecorder` (and standalone passes outside `PassRecorder` such as `VFXSimulationPass`, `VFXViewPreparePass`, `ClusterLightCullPass`, `VisibilityBufferScenePass` sub-stages, and `PhysicsDebugOverlay`) through the **pass-agnostic `IRenderPassTimestampSink` / `RenderPassScheduler` seam**—avoiding hardcoded pass lists so future M28 Nanite, M29 VSM, and M24 Decal passes automatically appear.

2. **Grounded VRAM & Memory Telemetry Without Inventing VMA/D3D12MA (`C25-03`, `C25-05`):**
   - KiteEngine does not expose standalone vendored VMA/D3D12MA headers; NRI encapsulates backend allocators internally and already exposes `NRIHelper::QueryVideoMemoryInfo` via [`RHIMemoryManager::QueryVRAMInfo()`](../../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L227).
   - M25's `MemoryTelemetryRegistry` consumes `RHIMemoryManager::QueryVRAMInfo()` for device-wide `BudgetBytes`/`UsageBytes` (`Unavailable` cleanly on OpenGL) and combines it with lock-free atomic accounting hooks in `Core`, `Scene/ECS`, `PhysicsTempAllocator`, `AnimationScratch`, `VFXPools`, `RHIBuffer`, `RHITexture`, `UnifiedGeometryArena`, and [`RHITransientResources::GetAllocatedBytes()`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp#L70) / `RHITransientAliasingProbe`.

3. **Distinguish CPU-Submitted vs GPU-Rendered Primitive Counts (`C25-05`):**
   - On M23/M28 GPU-driven indirect culling paths, CPU draw submission does not know post-cull triangle counts. M25 explicitly separates `TrianglesSubmitted` / `PrimitivesSubmitted` (always populated from CPU draw/meshlet metadata) from `TrianglesRendered` (populated when optional GPU indirect counters or NRI `PIPELINE_STATISTICS` queries are active; `0` / `Unavailable` otherwise rather than misreporting pre-cull counts).

4. **Preserve & Migrate All 25+ M27 Physics Profiler Counters and 13 Debug Flags (`C25-06`, `C25-07`):**
   - [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp#L26-L55) currently hosts all M27 Physics telemetry (`PhysicsStepTimeMs`, `PhysicsTotalSteps`, `PhysicsManifoldCacheFullCount`, `PhysicsBodyPairCacheFullCount`, `PhysicsContactConstraintsFullCount`, `PhysicsCookedShapeRestores`, `PhysicsShapeCacheEntries`/`Hits`/`Misses`, `PhysicsJobHighWaterMark`, `PhysicsDeterministic`, `PhysicsDoublePrecision`, `PhysicsActiveDebugDraws`, `TotalBodies`, `ActiveBodies`) plus 13 physics debug-draw toggles (`ShowPhysicsWireframe`, `DrawBoundingBoxes`..`DrawCollidersSelectedOnly`).
   - M25 retires ONLY the legacy M01 fields (`BoxPosition`, `SpherePosition`, `BoxVelocity`, `SphereVelocity`, `IsBoxActive`, `IsSphereActive`, `IsChaseCamera`) while migrating **every** M27 physics counter into `ProfilerPanel` and **every** M27 debug toggle into `ViewportDebugDrawSettings`—with zero regression to M27 Editor/Physics workflows.

5. **Strict Boundary & Compile-Out Verification (`C25-01`, `C25-06`):**
   - Obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`m14_boundary_rules`: `UI` and `Editor` consume rendering diagnostics strictly through [`RenderService::GetLastFrameDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L115), never including `RHISceneRenderer.hpp` or `SceneRenderer.hpp`).
   - Verify `KITE_ENABLE_PROFILER=0` compile-out with a dedicated target/TU compiled with `-DKITE_ENABLE_PROFILER=0` plus `verify_runtime_export.py`, not merely relying on default test builds where profiling is enabled.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M25 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core` | Lock-free thread-local CPU Scoped Profiler (`Engine/Core/include/Kite/Profiler.hpp`), `240`-frame `ProfilerFrameRingBuffer`, `MemoryTelemetryRegistry` (`Engine/Core/include/Kite/MemoryTelemetry.hpp`), Chrome Trace JSON exporter (`ExportChromeTraceJson`), `enkiTS` worker thread auto-registration in `JobSystem.cpp`, `KITE_ENABLE_PROFILER` shipping compile-out. | `<imgui.h>`, `<Jolt/*>`, `RHI`, `Renderer`, `Scene`, `Editor` |
| **Level 1** | `RHI`, `Physics` | **`RHI`:** `RHIBuffer`/`RHITexture` atomic byte accounting into `MemoryTelemetryRegistry`, `RHIMemoryManager::QueryVRAMInfo()` integration, `RHITransientResources` unaliased/aliased probe reporting. **`Physics`:** Feeds existing `PhysicsStepTelemetry` & `PhysicsTempAllocator` peak/current bytes into `MemoryTelemetryRegistry` without adding upward edges. | `Renderer`, `Scene`, `UI`, `Editor` |
| **Level 2** | `Renderer`, `Animation`, `VFX` | **`Renderer`:** Extended `RenderDiagnostics` / `RenderPassDiagnostic` / `RenderFrameDiagnostics`, `ViewportDebugDrawSettings` (unified debug toggles + extensible named debug-overlay channel IDs), `RenderWorld::DebugLines`. **`Animation`/`VFX`:** Scoped `KITE_PROFILE_SCOPE` + `MemoryTelemetryRegistry` domain counters (`AnimationScratch`, `VFXPools`). | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor` |
| **Level 3** | `Scene` | Frame/FixedTick/Phase CPU scope instrumentation (`SimulationPhaseTimings` ingestion into `ProfilerSession`), entity/ECS memory counters, debug line emitters for Scene overlays (entity bounds, light volumes, reflection probes) via extensible debug-draw settings. | `<imgui.h>`, `Editor`, `SceneRendering`, `RHISceneRenderer.hpp` |
| **Level 4** | `SceneRendering` | Pass-agnostic GPU timestamp & CPU pass timing instrumentation across all active passes in `RHISceneRenderer` / `PassRecorder` / standalone compute passes, `FrameIndex`-matched `GPUTimingFrame`, OpenGL `GL_TIMESTAMP` async ring in `SceneRenderer.cpp`, rolling 120-frame `p50`/`p95`/`p99`/`max`, VRAM/aliasing counters exposed strictly through `RenderService::GetLastFrameDiagnostics()`, and unified `RenderWorld::DebugLines` extraction. | `<imgui.h>`, `Editor` |
| **Level 5** | `UI`, `Editor`, `Tests` | **`UI` & `Editor`:** Retire legacy M01 `DebugPanel` fields into `ProfilerPanel` (timeline, flamegraph, pass table, memory & migrated M27 physics counters), unified `ViewportDebugDrawSettings` toolbar/menu (migrating all 13 M27 physics flags + extensible overlay channels). **`Tests`:** `KiteProfilerCoreTests` (including dedicated `KITE_ENABLE_PROFILER=0` parity TU), `KiteRenderUnitTests`, `KitePhysicsParityAndLifecycleTests`, `ArchitectureBoundaryChecks`. | `RHISceneRenderer.hpp` / `SceneRenderer.hpp` (`m14_boundary_rules`) |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart TB
    subgraph Producers ["Engine Telemetry Producers"]
        CoreScopes["Core CPU Scopes (Main + enkiTS Workers)"] --> Ring["ProfilerFrameRingBuffer (240 Frames, Keyed by FrameIndex)"]
        MemReg["MemoryTelemetryRegistry (CPU Domains + RHIBuffer/Texture + QueryVRAMInfo + TransientAliasing)"] --> Ring
        SimPhases["Scene SimulationPhaseTimings + M27 PhysicsStepTelemetry"] --> Ring
        RHITimestamps["Pass-Agnostic NRI TimestampSink + PassRecorder CPU + OpenGL GL_TIMESTAMP"] --> Diag["RenderFrameDiagnostics (RenderService::GetLastFrameDiagnostics)"]
        Diag -->|"Matched by FrameIndex (Zero Skew)"| Ring
    end

    Ring --> ProfUI["UI::ProfilerPanel (Timeline, Flamegraph, Pass Table, Memory + Migrated M27 Physics)"]
    Diag --> ProfUI
    Diag --> M26["M26 Benchmark Scorecard (C26-03) & M28/M29 Profiling"]
    Ring --> Chrome["Chrome Trace JSON Export (Perfetto)"]

    subgraph DebugOverlay ["Unified Viewport Debug Draw"]
        DbgCfg["ViewportDebugDrawSettings (Migrated 13 M27 Physics Flags + Extensible Channels)"] --> SceneDbg["Scene / Future M24, M30, M31 Debug Line Emitters"]
        SceneDbg --> RWLines["RenderWorld::DebugLines"]
        PhysDbg["PhysicsDebug (RHI / GL)"] --> Service["RenderService Viewport Overlay"]
        RWLines --> Service
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.3`)

### 4.1 CPU Scoped Profiler & `MemoryTelemetryRegistry` (`Engine/Core`) (`C25-01`–`C25-03`)

- **Instrumentation Macros (`Engine/Core/include/Kite/Profiler.hpp`):**
  - `KITE_PROFILE_FRAME()` — marks main-thread frame boundary, links active `FrameIndex`, and commits thread-local slabs.
  - `KITE_PROFILE_SCOPE(name)` / `KITE_PROFILE_SCOPE_CAT(name, category)` — RAII scope emitting `(uint64_t StartNs, uint64_t EndNs, const char* Name, const char* Category, uint32_t ThreadId, uint16_t Depth)`.
  - `KITE_PROFILE_THREAD(name)` — registers thread labels (automatically bound for `enkiTS` worker threads inside [`JobSystem.cpp`](../../../Engine/Core/src/JobSystem.cpp)).
  - `KITE_PROFILE_COUNTER(name, int64_t value)` — records numeric frame counters (e.g., `DueTasks`, `ActiveBodies`, `VisibleInstances`).
  - **Shipping Compile-Out (`KITE_ENABLE_PROFILER`):** CMake option defaulting to `ON` when `KITE_BUILD_EDITOR=ON` or `KITE_BUILD_TESTS=ON`, and `OFF` for Shipping runtime builds (`KITE_BUILD_EDITOR=OFF KITE_BUILD_TESTS=OFF`) unless explicitly overridden. When `0`, all macros expand to `((void)0)`. A dedicated test target/TU compiled with `KITE_ENABLE_PROFILER=0` validates zero symbol leakage and clean compilation.
  - **Zero-Allocation Hot Path:** Each thread owns a lock-free fixed-capacity POD slab (`8,192` scopes/frame default) using `std::chrono::steady_clock` / QPC timestamps; runtime-disabled fast path checks a single `std::atomic<bool>` (`< 50 ns` overhead). Overflow increments `DroppedEvents` safely without heap allocations or blocking workers.
- **`ProfilerSession` & `240`-Frame Ring Buffer:**
  - `BeginFrame(uint64_t frameIndex)` / `EndFrame()` merges committed thread-local slabs + ingests [`SimulationPhaseTimings`](../../../Engine/Scene/include/Kite/ScenePhase.hpp) + M27 [`PhysicsStepTelemetry`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp#L52-L67) into `ProfilerFrameSnapshot` keyed by `FrameIndex`.
  - `AttachGPUTimingFrame(const GPUTimingFrame& gpuFrame)` joins completed GPU readback results to the **exact matching `FrameIndex`** inside the `240`-frame ring buffer (preventing 1–3 frame GPU readback latency from skewing CPU vs GPU pass columns).
  - `ExportChromeTraceJson(const std::filesystem::path& outPath)`: writes Chrome Trace Event Format (`"ph":"X"`, `"ts"`, `"dur"`, `"pid":1`, `"tid"`, `"cat"`, plus `"M"` `thread_name` metadata) readable directly by `chrome://tracing` and Perfetto UI.
- **`MemoryTelemetryRegistry` (`Engine/Core/include/Kite/MemoryTelemetry.hpp`):**
  - Thread-safe atomic registry tracking live/peak bytes by domain (`Core`, `Scene/ECS`, `PhysicsTempAllocator`, `AnimationScratch`, `VFXPools`, `RHI_Buffers`, `RHI_Textures`, `UnifiedGeometryArena`, `RHITransientUnaliased`, `RHITransientAliased`, plus extensible custom domain slots for future `NavigationTiles` in M30) paired with device-wide `RHIMemoryManager::QueryVRAMInfo()` `BudgetBytes` / `UsageBytes`.

### 4.2 Pass-Agnostic GPU Pass Timings, OpenGL Parity & `RenderDiagnostics` (`C25-04`, `C25-05`)

- **Pass-Agnostic NRI Timestamp & CPU Timing Coverage ([`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp), [`PassShaderUtils.hpp`](../../../Engine/SceneRendering/src/Passes/PassShaderUtils.hpp)):**
  - Retain `MaxGPUTimestampQueries = 128` (`64` pass pairs/frame, expandable cleanly if future M28/M29 pass counts grow) and `3`-slot non-blocking `Readback` lease polling.
  - Measure real per-pass `CPUTimeMilliseconds` inside `PassRecorder::BeginPass`/`EndPass` rather than passing default `0.0`.
  - Route standalone compute/overlay passes outside `PassRecorder` (`VFXSimulationPass`, `VFXViewPreparePass`, `ClusterLightCullPass`, `VisibilityBufferScenePass` sub-stages, `PhysicsDebugOverlay`) through `IRenderPassTimestampSink` so **every** active render pass is timed uniformly and any future M28 Nanite / M29 VSM / M24 Decal pass is instrumented automatically without editing M25 code.
  - Tag `GPUTimingFrame` with `uint64_t FrameIndex` and write decoded per-pass `GPUTimeMilliseconds` & `GPUValidity` into `RenderFrameDiagnostics::Passes` (while syncing historical snapshots into `ProfilerSession` by `FrameIndex`).
- **OpenGL Parity ([`SceneRenderer.cpp`](../../../Engine/SceneRendering/src/SceneRenderer.cpp)):**
  - Add asynchronous triple-buffered `glQueryCounter(..., GL_TIMESTAMP)` rings populating `RenderService::m_GLDiagnostics` through the exact same `RenderDiagnostics` struct (returning `DiagnosticValidity::Unavailable` cleanly if `GL_ARB_timer_query` is absent, and never stalling with `glGetQueryObject(..., GL_QUERY_RESULT)` unless `GL_QUERY_RESULT_AVAILABLE` is true).
- **Extend [`RenderDiagnostics.hpp`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp):**
  - `RenderPassDiagnostic`: add `uint64_t TrianglesSubmitted = 0;`, `uint64_t TrianglesRendered = 0;`, `uint64_t PrimitivesSubmitted = 0;` (where `TrianglesRendered` stays `0` / optional unless GPU indirect readback or NRI `PIPELINE_STATISTICS` is enabled, never misreporting pre-cull counts).
  - `RenderFrameDiagnostics`: add `uint64_t TotalTrianglesSubmitted = 0;`, `uint64_t TotalTrianglesRendered = 0;`, `uint64_t VRAMCommittedBytes = 0;`, `uint64_t VRAMBudgetBytes = 0;`, `uint64_t TransientUnaliasedBytes = 0;`, `uint64_t TransientAliasedBytes = 0;`, `float TransientAliasingRatio = 1.0f;`, plus rolling 120-frame `p50`/`p95`/`p99`/`max` CPU/GPU frame-time summary.
  - All consumers (`Editor`, `UI`, M26 Benchmark Scorecard `C26-03`) read exclusively through [`RenderService::GetLastFrameDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L115).

### 4.3 `ProfilerPanel`, M27 Telemetry Migration & Unified Viewport Debug Draw (`C25-06`, `C25-07`)

- **Migrate `DebugPanel` -> `ProfilerPanel` (`Engine/UI`):**
  - Remove legacy M01 fixture fields (`BoxPosition`, `SpherePosition`, `BoxVelocity`, `SphereVelocity`, `IsBoxActive`, `IsSphereActive`, `IsChaseCamera`) from [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp) / [`DebugPanel.cpp`](../../../Engine/UI/src/DebugPanel.cpp).
  - Preserve and migrate **all 25+ M27 Physics telemetry fields** (`PhysicsStepTimeMs`, `PhysicsTotalSteps`, `PhysicsManifoldCacheFullCount`, `PhysicsBodyPairCacheFullCount`, `PhysicsContactConstraintsFullCount`, `PhysicsCookedShapeRestores`, `PhysicsShapeCacheEntries`, `PhysicsShapeCacheHits`, `PhysicsShapeCacheMisses`, `PhysicsJobHighWaterMark`, `PhysicsActiveDebugDraws`, `PhysicsDeterministic`, `PhysicsDoublePrecision`, `PhysicsDebugToolsEnabled`, `TotalBodies`, `ActiveBodies`) into `ProfilerPanel`:
    1. **Frame Timeline Bar Chart:** Rolling 240-frame histogram with horizontal reference lines at `16.67 ms` (60 FPS) and `8.33 ms` (120 FPS), click-to-select historical frame (`FrameIndex`-synchronized CPU + GPU view), Pause/Resume capture, and "Export Chrome Trace (.json)" action.
    2. **CPU Flamegraph / Hierarchical Scope Table:** Per-thread breakdown (Main Thread + `enkiTS` Workers) showing inclusive/self ms, call count, and `%` of frame budget.
    3. **GPU Pass Table:** Consumes `RenderService::GetLastFrameDiagnostics()` showing `Pass Name`, `CPU ms`, `GPU ms`, `Validity` badge (`Valid`/`Unavailable`), `DrawCalls`, `Dispatches`, `Tris Submitted/Rendered`, plus `EffectiveRouteReport`.
    4. **Memory, Physics & Subsystem Counters Tab:** `MemoryTelemetryRegistry` breakdown (VRAM Budget vs Usage, `RHITransientResources` aliasing ratio, `UnifiedGeometryArena`), M22 Significance Tier counts, and the **complete migrated M27 Physics Profiler & Pool Health section**.
- **Unified `ViewportDebugDrawSettings` (`Engine/Renderer`):**
  - Centralizes viewport debug toggles in Editor toolbar / overlay menu:
    - Migrates all **13 M27 Physics debug-draw flags** (`ShowPhysicsWireframe` / `ShowPhysicsDebug`, `DrawBoundingBoxes`, `DrawVelocity`, `DrawCenterOfMass`, `DrawWorldTransforms`, `DrawConstraints`, `DrawConstraintLimits`, `DrawSleepState`, `DrawMaterialColors`, `DrawContacts`, `DrawQueryDebug`, `DrawCollidersSelectedOnly`) into `ViewportDebugDrawSettings` + `PhysicsDrawSettings`.
    - Adds core scene overlay flags (`ShowEntityBounds`, `ShowLightVolumes`, `ShowReflectionProbes`) plus an **extensible named channel toggle map/bitmask** (`SetChannelEnabled(string_view channel, bool)` / `IsChannelEnabled(...)`) so future milestones (`M24` Decals, `M28` Nanite, `M29` VSM, `M30` Navigation, `M31` Wind) register overlay toggles without modifying M25 core structs.
    - All non-physics scene lines emit into [`RenderWorld::DebugLines`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L399) during `SceneExtraction` so D3D12, Vulkan, and OpenGL render them uniformly through `RenderService` with zero ImGui/backend leakage.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| `KITE_ENABLE_PROFILER=0` (Shipping) | All `KITE_PROFILE_*` macros compile out to `((void)0)` with zero CPU/memory overhead; verified by dedicated `KITE_ENABLE_PROFILER=0` compile/test TU + `verify_runtime_export.py`. |
| Thread-local profiler slab overflows in spike frame | Drop excess events, increment `DroppedEvents` counter in `ProfilerFrameSnapshot`, never allocate on hot path or block workers. |
| GPU readback completes 1–3 frames after submission | Join completed `GPUTimingFrame` by `FrameIndex` into `ProfilerFrameRingBuffer` so CPU & GPU pass tables remain frame-aligned; `RenderService::GetLastFrameDiagnostics()` reports the latest resolved frame honestly with its `FrameIndex`. |
| GPU backend lacks timestamp/VRAM query support (e.g., restricted GL/driver) | Mark `DiagnosticValidity::Unavailable` cleanly on frame & passes and `0` VRAM budget when unsupported; `ProfilerPanel` displays `"N/A"` without throwing errors or blocking frames. |
| GPU-driven indirect draw without `PIPELINE_STATISTICS` | Report `TrianglesSubmitted` accurately and leave `TrianglesRendered = 0` (`Unavailable`) instead of fabricating post-cull counts. |
| Legacy `DebugPanel` callers / M27 Physics UX | All 25+ M27 physics counters and 13 physics debug-draw flags remain reachable via `ProfilerPanel` and `ViewportDebugDrawSettings` with zero lost diagnostic data. |
