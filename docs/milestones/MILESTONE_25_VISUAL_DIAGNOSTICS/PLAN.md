# Milestone 25 — Architecture Hardening, Visual Diagnostics, Profiling & Unified Debug Draw Plan

**Status:** Proposed — execution starts only at the explicitly released wave, batch, or checkpoint range.  
**Execution Structure:** **3 Release Waves / 6 Batches (`M25-A0`..`M25-B3`) / 14 Atomic Checkpoints (`M25-A0.1` → `M25-B3.2`)** across Phases `54.0`–`54.3`, covering all **9 canonical requirements (`C25-00A`, `C25-00B`, `C25-01`..`C25-07`)** and mapping historical roadmap items `M25-01`..`M25-03`.

**Baseline:** Post-M22/M23/M27 codebase — `Engine/Core` (`KiteCore STATIC`), [`Log.hpp`](../../../Engine/Core/include/Kite/Log.hpp), [`PhysicsDrawSettings.hpp`](../../../Engine/Core/include/Kite/PhysicsDrawSettings.hpp), `KiteScripts SHARED` ([`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt)), [`RuntimeBuild.cpp`](../../../Editor/src/RuntimeBuild.cpp), [`RenderService.hpp`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp), [`RHISceneRenderer`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp) (`MaxGPUTimestampQueries = 128`), [`RenderDiagnostics`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp), [`RenderGraph`](../../../Engine/Renderer/include/Kite/RenderGraph.hpp), [`RHICommandBuffer`](../../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp), [`RenderTransientFrame.hpp`](../../../Engine/Renderer/include/Kite/RenderTransientFrame.hpp) (`RenderTransientBorrowScope::Diagnostics`), [`RHIMemoryManager::QueryVRAMInfo()`](../../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L227), `SimulationPhaseTimings` ([`ScenePhase.hpp`](../../../Engine/Scene/include/Kite/ScenePhase.hpp)), [`RenderWorld::DebugLines`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L399), and M27 [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp) (`PhysicsStepTelemetry` + 13 physics debug flags + [`Test_PhysicsParityAndLifecycle.cpp`](../../../Tests/src/Test_PhysicsParityAndLifecycle.cpp#L10-L14)).

**Scheduling & Scope Split:** Executes **before M28 Nanite, M24 Advanced Scene Rendering, M29 Virtual Shadow Maps, and M26 Performance Rollout** so those milestones benefit immediately from unified `KiteEngine.dll` hot-reload boundaries, decoupled `RenderService.hpp`, zero-skew CPU/GPU/VRAM profiling, and unified debug draw. Former Stage 2 **Navigation** (`M25-05`..`M25-08`) and **Wind** (`M25-04`) live in [**Milestone 30 (Navigation)**](../MILESTONE_30_NAVIGATION/PLAN.md) and [**Milestone 31 (Wind & Environment)**](../MILESTONE_31_WIND_ENVIRONMENT/PLAN.md), scheduled **post-M26 Rollout** alongside `Plugins/AI` and `Plugins/Weather`.
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary, Historical Mapping & Cross-Milestone Handoffs

1. **Wave 0 (`M25-A0`, Phase `54.0`) — Architecture Hardening, Dual-Mode `KiteEngine.dll` & Diagnostics Seams (`C25-00A`, `C25-00B`):** Establish the clean-slate `KITE_API` dual-mode build (`KiteEngine.dll` for Editor & `KiteScripts.dll` hot-reload; pure static monolithic `KiteRuntime.exe` for Shipping), eliminate duplicate singletons/TLS hazards via non-template `Log::Emit*` and shared `glfw`/`glad` boundaries, decouple `RenderService.hpp` from concrete renderer headers, unify monotonic `ProfilerFrameIndex` across `Application` -> `ViewRequest` -> renderers, isolate `RenderViewKind::Main` diagnostics & GPU timestamps (`MaxGPUTimestampQueries = 512`), move pass-lifecycle & draw/dispatch/triangle counters to `RenderGraph::BeginPass` + `RHICommandBuffer` / `RenderCommand` (eliminating `HiZGenerationPass` & `VisibilityBufferScenePass` bypasses), make `GetLastFrameDiagnostics()` thread-safe for M26 Async Render Thread, and fix RHI `GetPhysicsDebugLineCount()`.
2. **Wave 1 (`M25-A1`–`M25-A2`, Phase `54.1`) — Lock-Free SPSC CPU Scoped Profiler & `MemoryTelemetryRegistry` (`M25-01`):** Implement `KITE_PROFILE_*` scopes atop per-thread SPSC lock-free ring buffers with safe thread retirement (working seamlessly across Engine, `enkiTS` workers, and `KiteScripts.dll`), `240`-frame `ProfilerFrameRingBuffer` keyed by `ProfilerFrameIndex`, per-frame delta `SimulationPhaseTimings` & M27 `PhysicsStepTelemetry` ingestion, Chrome Trace JSON & M26 Summary Scorecard JSON exporters, `MemoryTelemetryRegistry` (`PhysicalBacking` vs `LogicalBreakdown`, `m_OwnsMemory` anti-double-count, `RenderTransientBorrowScope::Diagnostics` aliasing, Jolt `TrackedTempAllocator`, `AnimationScratch`, `VFXPools`), plus an isolated `-DKITE_ENABLE_PROFILER=0` TU and `verify_runtime_export.py` symbol-leak assertion.
3. **Wave 2 (`M25-B1`–`M25-B3`, Phases `54.2`–`54.3`) — Pass-Agnostic GPU Telemetry, `ProfilerPanel` & Unified Debug Draw (`M25-02`, `M25-03`):** Wire `FrameIndex`-tagged NRI timestamp writeback (distinguishing `FrameIndex` vs `ResolvedGPUFrameIndex`, zero frame-skew), add non-blocking triple-buffered OpenGL `GL_TIMESTAMP` parity, expose `TrianglesSubmitted` / optional `TrianglesRendered` / VRAM / aliasing / rolling 120-frame `p50`–`max` stats on `RenderService::GetLastFrameDiagnostics()` (`C26-03` handoff), migrate `DebugPanel` + all M27 physics telemetry (including `Test_PhysicsParityAndLifecycle.cpp`) into `ProfilerPanel`, deliver unified depth-tested/X-Ray `ViewportDebugDrawSettings` (`RenderWorld::DebugLines` decoupled from `PhysicsScene`), and close with full Debug/Release gates & `M25_CLOSURE_REPORT.md`.

### Historical Package Mapping

| Historical ID | M25 Checkpoints | Canonical Req IDs | Notes |
|---|---|---|---|
| *(New Wave 0)* | `M25-A0.1`..`M25-A0.4` | `C25-00A`, `C25-00B` | Dual-mode `KiteEngine.dll` + `RenderService`/Multi-View/`RenderGraph` seam hardening |
| `M25-01` (CPU Scoped Profiler & Memory) | `M25-A1.1`..`M25-A2.2` | `C25-01`..`C25-03` | Retained & hardened in M25 Wave 1 (SPSC rings + anti-double-count VRAM + Scorecard JSON) |
| `M25-02` (GPU Pass Timings & RHI Counters) | `M25-B1.1`..`M25-B1.2` | `C25-04`, `C25-05` | Retained in M25 Wave 2 (`512` queries, `FrameIndex` join, `GL_TIMESTAMP`, `C26-03` stats) |
| `M25-03` (Editor Profiler & Debug Draw) | `M25-B2.1`..`M25-B3.2` | `C25-06`, `C25-07` | Retained in M25 Wave 2 (full M27 migration + DepthTest/X-Ray `DebugLines`) |
| `M25-04` (`WindField` & `WindZoneComponent`) | Moved to `M31-A0.1`..`M31-B2.2` | `C31-01`..`C31-06` | Split to post-M26/M28 [M31 Wind](../MILESTONE_31_WIND_ENVIRONMENT/PLAN.md) |
| `M25-05`..`M25-08` (Navigation System) | Moved to `M30-A0.1`..`M30-C2.2` | `C30-01`..`C30-10` | Split to post-M26 [M30 Navigation](../MILESTONE_30_NAVIGATION/PLAN.md) |

---

## 2. Release Waves & Atomic Checkpoint Schedule

### Wave 0 — Architecture Hardening, Dual-Mode `KiteEngine.dll` & Diagnostics Seams (`M25-A0.1`..`M25-A0.4`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-A0.1** | `C25-00A` | `CMakeLists.txt`, `Engine/Core/include/Kite/Export.hpp`, `Engine/Core/include/Kite/Log.hpp`, `Engine/*/CMakeLists.txt`, `ThirdParty/glfw` & `glad` wiring, `Engine/UI/src/{AssetThumbnailManager,VFXEditorPanel}.cpp` | Add `KITE_BUILD_SHARED_ENGINE` option + `Export.hpp` (`KITE_API` accessor-only pattern), non-template `Log::EmitCore`/`EmitClient`, shared `glfw`/`glad` boundary + UI GL wrappers, and `KiteEngine SHARED` (`/WHOLEARCHIVE` Levels 0–4) while keeping per-module static targets intact for `check_architecture.py` and white-box tests. |
| **M25-A0.2** | `C25-00A` | `Editor/CMakeLists.txt`, `Editor/src/RuntimeBuild.cpp`, `Editor/src/Scripts/ScriptsModule.cpp`, `Engine/ScriptTooling/src/ScriptCompiler.cpp`, `Engine/Scene/include/Kite/ScriptModule.hpp`, `Engine/Scene/` (`Input`/`JobSystem`/`PhysicsEngine` `KITE_API`) | Link `KiteScripts` and project scripts solely against `Kite::Engine` (`KiteEngine.lib`), delete `Kite_SetInputContext` hack, encode profiler/precision bits into `KITE_SCRIPT_BUILD_ID`, and pass `-DKITE_BUILD_SHARED_ENGINE=OFF -DKITE_ENABLE_PROFILER=OFF` in `RuntimeBuild.cpp` so Shipping remains 100% static single-EXE. |
| **M25-A0.3** | `C25-00B` | `Engine/SceneRendering/include/Kite/RenderService.hpp`, `RenderService.cpp`, `Engine/RHI/` (`RHICommandBuffer.*`), `Engine/Renderer/` (`RenderGraph.*`, `RenderCommand.*`, `ViewRequest.hpp`), `Engine/Platform/src/Application.cpp`, `RHISceneRenderer*`, `HiZGenerationPass.cpp`, `VisibilityBufferScenePass.cpp` | Decouple `RenderService.hpp` from concrete renderer headers, add thread-safe published diagnostics snapshot + RHI `GetPhysicsDebugLineCount()`, wire monotonic `ProfilerFrameIndex` (`Application` -> `ViewRequest` -> renderers), isolate `RenderViewKind::Main` diagnostics/timestamps, raise `MaxGPUTimestampQueries = 512`, and add `IRenderGraphPassObserver` + `RHICommandCounters`/`RenderCommand` counters (removing direct `graph.BeginPass` bypasses). |
| **M25-A0.4** | `C25-00A`, `C25-00B` | `Tests/CMakeLists.txt`, `Tests/src/Test_EngineHostBoundary.cpp`, `scripts/check_architecture.py` | Add `KiteEngineHostBoundaryTests` proving single-instance `Log`/`Input`/`JobSystem`/`PhysicsEngine` across `Host <-> KiteScripts.dll`, 10-cycle script hot-reload soak, `RenderService.hpp` decoupling + `KITE_SCRIPT_BUILD_ID` mismatch check, plus `check_architecture.py` (0 violations). |

### Wave 1 — Lock-Free SPSC CPU Scoped Profiler & `MemoryTelemetryRegistry` (`M25-A1.1`..`M25-A2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-A1.1** | `C25-01` | `CMakeLists.txt`, `Engine/Core/` (`Profiler.hpp`, `Profiler.cpp`, `JobSystem.cpp`), `Engine/Platform/src/Application.cpp` | Implement `KITE_ENABLE_PROFILER` root option, lock-free SPSC `ThreadProfileRing` (`8,192` capacity, safe thread retirement inside `KiteEngine.dll`), `KITE_PROFILE_*` macros (`< 50 ns` disabled fast path), `enkiTS` `profilerCallbacks` worker labels, and main-loop `KITE_PROFILE_FRAME(m_CompletedFrames)`. |
| **M25-A1.2** | `C25-02` | `Engine/Core/` (`Profiler.hpp/.cpp`), `Engine/Scene/` (`Scene.cpp`, `SceneScriptBridge.cpp`) | Implement `240`-frame `ProfilerFrameRingBuffer` keyed by `ProfilerFrameIndex`, per-frame delta `SimulationPhaseTimings` ingestion (never resetting cumulative counters), M27 `PhysicsStepTelemetry` + `SceneScriptBridge` host-side scopes, `ExportChromeTraceJson`, and compact `ExportSummaryJson` (`p50`–`max` for M26 `C26-03`). |
| **M25-A2.1** | `C25-03` | `Engine/Core/` (`MemoryTelemetry.hpp/.cpp`), `Engine/RHI/` (`RHIBuffer.cpp`, `RHITexture.cpp`, `RHITransientResources.cpp`), `Engine/Physics/` (`PhysicsScene.cpp`), `Engine/Animation/`, `Engine/VFX/`, `Engine/SceneRendering/` | Implement `MemoryTelemetryRegistry` (`PhysicalBacking` vs `LogicalBreakdown` + extensible custom domain registration), `m_OwnsMemory` / `RHI_MemoryBlocks` hooks, `RHIMemoryManager::QueryVRAMInfo()`, `RHISceneRenderer::GetTransientDiagnostics()` aliasing integration (never `ProbeAliasing()` per-frame), `TrackedTempAllocator` wrapper for Jolt (`Current`/`Peak`/`MallocFallbacks`), and `PoseEvalScratch` / `ParticlePool` / `VFXInstancePool` hooks. |
| **M25-A2.2** | `C25-01`..`C25-03` | `Tests/CMakeLists.txt`, `Tests/src/Test_ProfilerCore.cpp`, `Tests/src/Test_ProfilerDisabledTU.cpp`, `scripts/verify_runtime_export.py` | Add `KiteProfilerCoreTests` (`ProfilerCoreUnitTests`) verifying concurrent SPSC worker/async rings, overflow `DroppedEvents`, safe thread retirement, ring wraparound, Chrome Trace + Scorecard JSON schemas, `MemoryTelemetryRegistry` anti-double-count invariants, isolated `-DKITE_ENABLE_PROFILER=0` TU, and `KiteRuntime.map` zero-profiler-symbol assertion in `verify_runtime_export.py`. |

### Wave 2 — Pass-Agnostic GPU Telemetry, `ProfilerPanel` & Unified Debug Draw (`M25-B1.1`..`M25-B3.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-B1.1** | `C25-04` | `Engine/SceneRendering/` (`RHISceneRenderer.*`, `RHISceneRendererPasses.cpp`, `Passes/PassShaderUtils.hpp`, `RenderService.cpp`) | Route all graph passes through `IRenderGraphPassObserver` into `RHISceneRenderer`'s `512`-query pool + `RenderDiagnostics` (`CPUTimeMilliseconds`, per-pass `DrawCalls`/`IndirectDrawCalls`/`Dispatches`/`TrianglesSubmitted`), tag `GPUTimingFrame` with `ProfilerFrameIndex`, populate `ResolvedGPUFrameIndex` + per-pass `GPUTimeMilliseconds`/`GPUValidity`, and join `ProfilerSession::AttachGPUTimingFrame()` by exact `FrameIndex` (zero skew). |
| **M25-B1.2** | `C25-04`, `C25-05` | `Engine/Renderer/` (`RenderDiagnostics.*`), `Engine/SceneRendering/` (`SceneRenderer.cpp`, `RenderService.cpp`) | Implement non-blocking triple-buffered OpenGL `GL_TIMESTAMP` ring (`GL_ARB_timer_query` + `GL_QUERY_RESULT_AVAILABLE` check, `DiagnosticValidity::Unavailable` fallback), extend `RenderPassDiagnostic` (`Group`, `IndirectDrawCalls`, `TrianglesSubmitted`, `TrianglesRendered`, `PrimitivesSubmitted`) & `RenderFrameDiagnostics` (`ResolvedGPUFrameIndex`, VRAM, transient aliasing, rolling `120`-frame `p50`–`max` stats) exposed thread-safely on `RenderService::GetLastFrameDiagnostics()`. |
| **M25-B2.1** | `C25-06` | `Engine/UI/` (`DebugPanel.*` -> `ProfilerPanel.*`, `CMakeLists.txt`), `Editor/src/EditorLayer.*`, `Tests/src/Test_PhysicsParityAndLifecycle.cpp` | Retire legacy M01 `DebugPanel` fields, migrate `Test_PhysicsParityAndLifecycle.cpp` to `ProfilerPanel.hpp` (preserving `#if defined(JPH_NAMESPACE_BEGIN)` guard), and build `ProfilerPanel` 240-frame timeline (`16.67 ms` / `8.33 ms` guides), historical `ProfilerFrameIndex` selection, Pause/Resume, and Chrome Trace / Scorecard JSON export actions. |
| **M25-B2.2** | `C25-06` | `Engine/UI/` (`ProfilerPanel.*`), `Editor/src/EditorLayer.cpp` | Build hierarchical CPU flamegraph/scope table (Main + `enkiTS` + Scripts + custom threads + `DroppedEvents`), grouped GPU pass table (`Group`, CPU ms, GPU ms, Validity, Draws, Indirect, Dispatches, Tris Submitted/Rendered, `EffectiveRouteReport`), and Memory/VRAM (`PhysicalBacking` vs `LogicalBreakdown`), M22 Significance, plus **all 17 M27 Physics telemetry fields + `TrackedTempAllocator` + Pool Health alerts**. |
| **M25-B3.1** | `C25-07` | `Engine/Renderer/` (`ViewportDebugDrawSettings.hpp`, `SceneRenderSettings.hpp`, `RenderWorld.hpp`), `Engine/PhysicsDebug/`, `Engine/SceneRendering/` (`SceneExtraction.cpp`, `RHISceneRenderer.cpp`, `SceneRenderer.cpp`), `Editor/` | Introduce `ViewportDebugDrawSettings` migrating **all 13 M27 `PhysicsDrawSettings` flags**, adding `ShowPhysicsDebug`, `ShowEntityBounds`, `ShowLightVolumes`, `ShowReflectionProbes`, and extensible named overlay channels; add `RenderDebugLine::DepthTest` (dual depth-tested & X-Ray buckets); decouple `DebugLines` rendering from `PhysicsScene != nullptr` / `enablePhysicsDebug`; suppress overlays by default on `CameraPiP`/Preview views. |
| **M25-B3.2** | `C25-00A`..`C25-07` | `Tests/`, `scripts/verify_runtime_export.py`, `docs/reviews/M25_CLOSURE_REPORT.md` | Execute full Debug & Release verification (`KiteEngineHostBoundaryTests`, `KiteProfilerCoreTests`, `KiteRenderUnitTests`, `KitePhysicsParityAndLifecycleTests`, `ArchitectureBoundaryChecks`, and `verify_runtime_export.py` with Shipping args), and archive `docs/reviews/M25_CLOSURE_REPORT.md`. |

---

## 3. Granular Phase Checklists (`Phase 54.0`–`54.3`)

### Phase 54.0 — Architecture Hardening, Dual-Mode `KiteEngine.dll` & Diagnostics Seams (`Wave 0`)

- [ ] **M25-A0.1 (`C25-00A`) — `KITE_API`, Dual-Mode `KiteEngine.dll` & ThirdParty Shared Boundary:**
  1. Add `option(KITE_BUILD_SHARED_ENGINE "Bundle Levels 0-4 into KiteEngine.dll for Editor & Script hot-reload" ${KITE_BUILD_EDITOR})` to root [`CMakeLists.txt`](../../../CMakeLists.txt).
  2. Create `Engine/Core/include/Kite/Export.hpp` defining `KITE_API` (`dllexport` / `dllimport` / empty) and accessor-only export hygiene (never export raw `static` data members across DLL boundaries).
  3. Update [`Engine/Core/include/Kite/Log.hpp`](../../../Engine/Core/include/Kite/Log.hpp) + `Log.cpp` to expose `KITE_API Log::EmitCore(LogLevel, std::string_view)` / `Log::EmitClient(...)` with header-only `spdlog::fmt_lib::format` at macro call sites.
  4. Enable `GLFW_LIBRARY_TYPE=SHARED` when `KITE_BUILD_SHARED_ENGINE=ON`, export `glad` (`GLAD_GLAPI_EXPORT` + `GLAD_GLAPI_EXPORT_BUILD`), and wrap UI GL calls in [`AssetThumbnailManager.cpp`](../../../Engine/UI/src/AssetThumbnailManager.cpp#L112) and [`VFXEditorPanel.cpp`](../../../Engine/UI/src/VFXEditorPanel.cpp#L154-L823) behind `Kite::Renderer` helpers.
  5. Keep Levels 0–4 static targets intact for `check_architecture.py` and white-box tests, compile them with `PRIVATE KITE_BUILDING_ENGINE_DLL` when `KITE_BUILD_SHARED_ENGINE=ON`, link them into `KiteEngine SHARED` via MSVC `/WHOLEARCHIVE`, expose `INTERFACE KITE_USE_ENGINE_DLL`, and annotate public cross-DLL APIs (`Core`, `Platform`, `RHI`, `Renderer`, `Physics`, `Animation`, `VFX`, `Asset`, `SceneData`, `Scene`, `SceneRendering`, `PluginServices`) with `KITE_API`.
  - **Acceptance:** `KiteEditor` and Level-5 UI/Cooker targets link `Kite::Engine` cleanly on MSVC with zero `LNK2001`/`LNK2019`/`LNK1189` errors and `check_architecture.py` passes with 0 violations.

- [ ] **M25-A0.2 (`C25-00A`) — `KiteScripts.dll` Cutover & Isolated Static Shipping Preservation:**
  1. Update [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt#L78-L150) and [`ScriptCompiler.cpp`](../../../Engine/ScriptTooling/src/ScriptCompiler.cpp#L318) so `KiteScripts` and per-project script DLLs link solely `Kite::Engine` (`KiteEngine.lib`) when `KITE_BUILD_SHARED_ENGINE=ON`.
  2. Remove the obsolete `Kite_SetInputContext` bridge from [`ScriptsModule.cpp`](../../../Editor/src/Scripts/ScriptsModule.cpp#L13) and host loaders; verify `Input`, `Log`, `JobSystem`, and `PhysicsEngine` operate on single shared instances inside `KiteEngine.dll`.
  3. Extend `KITE_SCRIPT_BUILD_ID` in [`ScriptModule.hpp`](../../../Engine/Scene/include/Kite/ScriptModule.hpp#L21-L37) with `KITE_ENABLE_PROFILER` and `KITE_PHYSICS_DOUBLE_PRECISION` bits.
  4. Update [`RuntimeBuild.cpp`](../../../Editor/src/RuntimeBuild.cpp#L344-L347) to explicitly pass `-DKITE_BUILD_SHARED_ENGINE=OFF -DKITE_ENABLE_PROFILER=OFF` for Shipping builds.
  - **Acceptance:** `KiteScripts.dll` links `KiteEngine.lib` directly, project scripts hot-reload without duplicate singletons, and Shipping export still builds a single static `KiteRuntime.exe`.

- [ ] **M25-A0.3 (`C25-00B`) — `RenderService.hpp` Decoupling, Multi-View Isolation & Central `RenderGraph`/`RHICommandBuffer` Seams:**
  1. In [`RenderService.hpp`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp), replace concrete `#include <Kite/RHISceneRenderer.hpp>` / `<Kite/SceneRenderer.hpp>` with `#include <Kite/ReflectionService.hpp>` + forward declarations (`RHISceneRenderer`, `SceneRenderer`, `VertexArray`, `Material`); move concrete includes to [`RenderService.cpp`](../../../Engine/SceneRendering/src/RenderService.cpp).
  2. Protect `RenderService::GetLastFrameDiagnostics()` with a mutex-guarded immutable `RenderFrameDiagnostics` snapshot, and wire `RenderService::GetPhysicsDebugLineCount()` to `m_RHIRenderer->GetPhysicsDebugLineCount()` on RHI backends.
  3. Add `uint64_t ProfilerFrameIndex = 0;` to [`ViewRequest`](../../../Engine/Renderer/include/Kite/ViewRequest.hpp#L66) and `RenderViewOverrides`, propagated from [`Application.cpp`](../../../Engine/Platform/src/Application.cpp#L198) (`m_CompletedFrames + 1`).
  4. Isolate main-view diagnostics and timestamp pool allocation in [`RHISceneRenderer`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L1354-L1527) strictly to `viewKind == RenderViewKind::Main && !isSubCapture`, and bump `MaxGPUTimestampQueries` from `128` to **`512`** (`255` pass pairs/frame).
  5. Add `RHICommandCounters` to [`RHICommandBuffer`](../../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp) (`Draw*`, `DrawIndexed*`, `Dispatch*`, `DrawMeshTasks*`, indirect variants), add matching counters to [`RenderCommand`](../../../Engine/Renderer/include/Kite/RenderCommand.hpp), add `IRenderGraphPassObserver` to [`RenderGraph`](../../../Engine/Renderer/include/Kite/RenderGraph.hpp#L51) (`BeginPass` / `EndRecording`), and replace direct `graph.BeginPass` calls in [`HiZGenerationPass.cpp`](../../../Engine/SceneRendering/src/Passes/HiZGenerationPass.cpp#L372) and [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L814) (plus `line 1055`) with `PassRecorder::BeginPass` / observer-driven timing.
  - **Acceptance:** `UI` and `Editor` compile with zero transitive `RHISceneRenderer.hpp` / `SceneRenderer.hpp` inclusions; secondary views (`CameraPiP`/Previews) no longer overwrite main diagnostics or consume main timestamp slots; all 71+ passes report through one central observer.

- [ ] **M25-A0.4 (`C25-00A`, `C25-00B`) — `KiteEngineHostBoundaryTests` & Architecture Gate:**
  1. Add `Tests/src/Test_EngineHostBoundary.cpp` (`KiteEngineHostBoundaryTests`) testing single-instance `Log`, `Input`, `JobSystem`, and `PhysicsEngine` across `Host <-> KiteScripts.dll`, 10 consecutive hot-reload (`LoadLibrary`/`FreeLibrary`) cycles, `KITE_SCRIPT_BUILD_ID` mismatch rejection, and `RenderService.hpp` header isolation.
  2. Run `scripts/check_architecture.py` and verify 0 violations across all layers.
  - **Acceptance:** Passes headlessly in both `Debug` and `Release`.

### Phase 54.1 — Lock-Free SPSC CPU Scoped Profiler & `MemoryTelemetryRegistry` (`Wave 1`)

- [ ] **M25-A1.1 (`C25-01`) — SPSC Thread-Local CPU Profiler & `enkiTS` Auto-Registration:**
  1. Add `option(KITE_ENABLE_PROFILER ...)` in root `CMakeLists.txt` (`ON` if `KITE_BUILD_EDITOR` or `KITE_BUILD_TESTS`, else `OFF`).
  2. Create `Engine/Core/include/Kite/Profiler.hpp` and `Engine/Core/src/Profiler.cpp` implementing `KITE_PROFILE_FRAME`, `KITE_PROFILE_SCOPE`, `KITE_PROFILE_SCOPE_CAT`, `KITE_PROFILE_THREAD`, `KITE_PROFILE_COUNTER`, and lock-free SPSC `ThreadProfileRing` (`8,192` POD capacity, cache-line-aligned `WriteIndex`/`ReadIndex`, `DroppedEvents`, safe `Retired` flag inside `KiteEngine.dll`).
  3. Hook `TaskSchedulerConfig::profilerCallbacks.threadStart` / `threadStop` in [`JobSystem.cpp`](../../../Engine/Core/src/JobSystem.cpp#L212-L215) and `KITE_PROFILE_FRAME` in [`Application.cpp`](../../../Engine/Platform/src/Application.cpp#L163-L200).
  - **Acceptance:** Zero heap allocations during steady-state `Begin/EndScope`, zero data races under concurrent background worker writes + main-thread `EndFrame()`, `< 50 ns` overhead when runtime-disabled, and safe script scopes from `KiteScripts.dll`.

- [ ] **M25-A1.2 (`C25-02`) — `240`-Frame `ProfilerFrameIndex` Ring, Phase Delta Ingestion & Dual JSON Export:**
  1. Implement `ProfilerSession` managing a `240`-frame ring keyed by `ProfilerFrameIndex` (`AttachGPUTimingFrame` joins exact `FrameIndex`).
  2. Enable `Scene::EnablePhaseTimings(true)` while capture is active and compute **per-frame deltas** against prior cumulative [`SimulationPhaseTimings`](../../../Engine/Scene/include/Kite/ScenePhase.hpp) without calling `ClearPhaseTimings()`; ingest M27 [`PhysicsStepTelemetry`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp#L52-L67) and instrument `SceneScriptBridge` host callbacks.
  3. Implement `ProfilerSession::ExportChromeTraceJson(path)` (valid `"ph":"X"`, `"M"`, `"C"` records) and `ProfilerSession::ExportSummaryJson(path)` (`p50`/`p95`/`p99`/`max` CPU/worker/simulation/GPU stats for M26 `C26-03`).
  - **Acceptance:** Exported Chrome Trace JSON loads cleanly in Perfetto schema validation; Summary JSON emits deterministic percentiles across multi-frame captures.

- [ ] **M25-A2.1 (`C25-03`) — `MemoryTelemetryRegistry` & `TrackedTempAllocator`:**
  1. Create `Engine/Core/include/Kite/MemoryTelemetry.hpp` + `.cpp` with `MemoryDomainKind::PhysicalBacking` vs `MemoryDomainKind::LogicalBreakdown`, built-in domains (`Core`, `SceneECS`, `PhysicsTempAllocator`, `AnimationScratch`, `VFXPools`, `RHI_Buffers`, `RHI_Textures`, `RHI_MemoryBlocks`, `UnifiedGeometryArena`, `RHITransientUnaliased`, `RHITransientAliased`), and `RegisterCustomDomain(...)` (for M28 `VPAGPool` & M30 `NavigationTiles`).
  2. Wire [`RHIBuffer.cpp`](../../../Engine/RHI/src/RHIBuffer.cpp#L178-L243) and [`RHITexture`](../../../Engine/RHI/include/Kite/RHI/RHITexture.hpp#L313) gated on `m_OwnsMemory == true`; wire [`RHITransientResources::InitPlaced`](../../../Engine/RHI/src/RHITransientResources.cpp#L102-L163) & `RHIMemoryManager::AllocateBufferGroup` into `RHI_MemoryBlocks`; feed transient aliasing solely from [`RHISceneRenderer::GetTransientDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L463) (`NativeRequestedBytes` vs `AllocatedBackingBytes`); pair with [`RHIMemoryManager::QueryVRAMInfo()`](../../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L227).
  3. Wrap [`JPH::TempAllocatorImplWithMallocFallback`](../../../Engine/Physics/src/PhysicsScene.cpp#L91) in `TrackedTempAllocator : public JPH::TempAllocator` publishing live/peak/malloc-fallback counts; hook `Animation` (`PoseEvalScratch`) and `VFX` (`ParticlePool` / `VFXInstancePool`).
  - **Acceptance:** Allocations/frees update atomic counters with zero data races and zero double-counting between physical VRAM blocks and logical sub-allocators.

- [ ] **M25-A2.2 (`C25-01`..`C25-03`) — `KiteProfilerCoreTests`, `KITE_ENABLE_PROFILER=0` TU & Export Symbol Gate:**
  1. Add `Tests/src/Test_ProfilerCore.cpp` (`KiteProfilerCoreTests` / `ProfilerCoreUnitTests`) verifying concurrent SPSC worker/async rings, overflow `DroppedEvents`, safe thread retirement, `240`-frame ring wraparound, `SimulationPhaseTimings` deltas, Chrome Trace & Summary JSON schemas, and `MemoryTelemetryRegistry` `PhysicalBacking` vs `LogicalBreakdown` totals.
  2. Compile `Tests/src/Test_ProfilerDisabledTU.cpp` explicitly with `-DKITE_ENABLE_PROFILER=0` verifying macros expand cleanly with zero references.
  3. Extend [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py#L175-L185) to assert `KiteRuntime.exe` imports zero `KiteEngine.dll`/`glfw3.dll` AND `KiteRuntime.map` contains zero `ProfilerSession` / `ExportChromeTraceJson` symbols.
  - **Acceptance:** Passes headlessly in both `Debug` and `Release`.

### Phase 54.2 — Pass-Agnostic GPU Pass Timings & OpenGL Parity (`Wave 2`)

- [ ] **M25-B1.1 (`C25-04`) — Pass-Agnostic NRI Timestamp Writeback & `FrameIndex` Join:**
  1. Drive NRI pass timestamps and CPU pass timing + `RHICommandCounters` delta capture automatically from `IRenderGraphPassObserver` across all active passes (covering up to 255 pass pairs in the `512`-query pool).
  2. Tag `GPUTimingSlot` / `GPUTimingFrame` with `ProfilerFrameIndex` (`RenderViewKind::Main`), update [`ConsumeReadyGPUTimestamps()`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L958-L1010) to write `ResolvedGPUFrameIndex` + per-pass `GPUTimeMilliseconds` / `GPUValidity` into the diagnostics snapshot, and call `ProfilerSession::Get().AttachGPUTimingFrame(...)` so historical frames match `ProfilerFrameIndex` with zero frame-skew.
  - **Acceptance:** `RenderService::GetLastFrameDiagnostics().Passes` reports accurate per-pass CPU ms, GPU ms, DrawCalls, Dispatches, and TrianglesSubmitted on D3D12/Vulkan without stalling submissions or overwriting from `CameraPiP`.

- [ ] **M25-B1.2 (`C25-04`, `C25-05`) — Non-Blocking OpenGL `GL_TIMESTAMP` Parity & Extended `RenderDiagnostics`:**
  1. Add a triple-buffered `GL_TIMESTAMP` ring to [`SceneRenderer.cpp`](../../../Engine/SceneRendering/src/SceneRenderer.cpp) guarded by `GL_ARB_timer_query` capability detection and `GL_QUERY_RESULT_AVAILABLE` polling (never blocking; `DiagnosticValidity::Unavailable` fallback when absent), populating `m_GLDiagnostics` through the shared `RenderFrameDiagnostics` contract.
  2. Extend [`RenderDiagnostics.hpp`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp) with `RenderPassDiagnostic::{Group, IndirectDrawCalls, TrianglesSubmitted, TrianglesRendered, PrimitivesSubmitted}` and `RenderFrameDiagnostics::{ResolvedGPUFrameIndex, TotalTrianglesSubmitted, TotalTrianglesRendered, VRAMCommittedBytes, VRAMBudgetBytes, TransientUnaliasedBytes, TransientAliasedBytes, TransientAliasingRatio, CPUPercentiles, GPUPercentiles}` (`120`-frame `p50`/`p95`/`p99`/`max`), published thread-safely through `RenderService::GetLastFrameDiagnostics()` for M26 `C26-03`.
  - **Acceptance:** `RenderUnitTests` validates counter population, `TrianglesSubmitted` vs `TrianglesRendered` (`0`/`Unavailable` without GPU readback), rolling percentiles, and OpenGL `Unavailable` fallback cleanly.

### Phase 54.3 — `ProfilerPanel`, M27 Migration, Unified Debug Draw & Closure (`Wave 2`)

- [ ] **M25-B2.1 (`C25-06`) — `ProfilerPanel` Timeline, Capture Controls & M27 Test Migration:**
  1. Remove the 7 legacy M01 fixture fields from [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp) and refactor into `ProfilerPanel.hpp/.cpp` (`Engine/UI/CMakeLists.txt`, `EditorLayer.hpp/.cpp`).
  2. Migrate [`Tests/src/Test_PhysicsParityAndLifecycle.cpp`](../../../Tests/src/Test_PhysicsParityAndLifecycle.cpp#L10-L14) (`line 2967`) onto `ProfilerPanel.hpp` while preserving the `#if defined(JPH_NAMESPACE_BEGIN)` Jolt-free compile guard.
  3. Implement the `240`-frame bar timeline (`16.67 ms` / `8.33 ms` guides), click-to-inspect historical `ProfilerFrameIndex`, Pause/Resume capture, and "Export Chrome Trace (.json)" / "Export Scorecard (.json)" buttons.
  - **Acceptance:** `Editor` and `KitePhysicsParityAndLifecycleTests` build and pass with zero direct `RHISceneRenderer.hpp` / `SceneRenderer.hpp` includes (`check_architecture.py` passes).

- [ ] **M25-B2.2 (`C25-06`) — Flamegraph, Grouped GPU Pass Table & Full M27 Physics Telemetry:**
  1. Implement per-thread CPU Flamegraph / Hierarchical Scope Table (Main, `enkiTS` workers, `KiteScripts.dll`, async threads, `DroppedEvents` alert).
  2. Implement Grouped GPU Pass Table consuming `RenderService::GetLastFrameDiagnostics()` (`Group`, `Pass Name`, `CPU ms`, `GPU ms`, `Validity`, `Draws`, `Indirect`, `Dispatches`, `Tris Submitted/Rendered`, `ResolvedGPUFrameIndex`, `EffectiveRouteReport`).
  3. Implement Memory, M22 Significance & Physics tab (`PhysicalBacking` vs `LogicalBreakdown`, VRAM Budget/Usage, `TransientAliasingRatio`, `UnifiedGeometryArena`, plus **all 17 M27 Physics telemetry fields + `TrackedTempAllocator` + Pool Health alerts**).
  - **Acceptance:** Selecting any historical `ProfilerFrameIndex` displays frame-synchronized CPU scopes, GPU passes, VRAM counters, and M27 physics telemetry.

- [ ] **M25-B3.1 (`C25-07`) — Unified `ViewportDebugDrawSettings` & Depth-Tested/X-Ray `RenderWorld::DebugLines`:**
  1. Create `Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp` embedding Level-0 [`PhysicsDrawSettings`](../../../Engine/Core/include/Kite/PhysicsDrawSettings.hpp) (all 13 M27 physics flags), `ShowPhysicsDebug`, `ShowEntityBounds`, `ShowLightVolumes`, `ShowReflectionProbes`, and extensible named channel toggles (`SetChannelEnabled` / `IsChannelEnabled`); wire into `SceneRenderSettings` / `SceneExtractionOptions` (defaulting OFF on `CameraPiP`, `AssetPreview`, `VFXPreview`, `AssemblyPreview`, `Thumbnail`).
  2. Add `bool DepthTest = true;` to [`RenderDebugLine`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L335-L339), implement dual depth-tested & X-Ray line buckets in [`RHIPhysicsDebugRenderer`](../../../Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp) and [`PhysicsDebugRenderer`](../../../Engine/PhysicsDebug/include/Kite/PhysicsDebugRenderer.hpp), decouple `RenderWorld::DebugLines` rendering in [`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L309-L314) & [`SceneRenderer.cpp`](../../../Engine/SceneRendering/src/SceneRenderer.cpp#L74-L77) from requiring `PhysicsScene != nullptr` / `enablePhysicsDebug`, emit Scene bounds/lights/probes during `SceneExtraction`, and expose unified viewport overlay controls in `Editor`.
  - **Acceptance:** Viewport Debug toggles work identically across D3D12, Vulkan, and OpenGL (including scenes without `PhysicsScene`), honor `DepthTest`, stay suppressed in PiP/Previews, and preserve 100% M27 physics debug draw behavior.

- [ ] **M25-B3.2 (`C25-00A`..`C25-07`) — Full Regression Gates, Shipping Export & Closure:**
  1. Build and run `KiteEngineHostBoundaryTests`, `KiteProfilerCoreTests`, `KiteRenderUnitTests`, `KitePhysicsParityAndLifecycleTests`, `check_architecture.py`, and `verify_runtime_export.py` (with explicit Editor & `--output` / `--configuration Release` CLI flags) under watchdog in `Debug` & `Release`.
  2. Archive `docs/reviews/M25_CLOSURE_REPORT.md` with requirement-to-evidence verification tables.
  - **Acceptance:** 100% pass across all Debug/Release CPU, GPU/render unit, architecture, host-boundary, and Shipping Runtime export gates.

---

## 4. Canonical Requirement Traceability Matrix (`C25-00A`..`C25-07`)

| Req ID | Legacy ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|---|
| `C25-00A` | *(Wave 0)* | Dual-mode `KITE_API` + `KiteEngine.dll` (Editor & `KiteScripts.dll` singletons/TLS/Log/GLFW/glad) + static monolithic Shipping `KiteRuntime.exe` | `M25-A0.1`, `M25-A0.2`, `M25-A0.4` | §2, §4.1 | `KiteEngineHostBoundaryTests`, `ArchitectureBoundaryChecks`, `verify_runtime_export.py` | Pending |
| `C25-00B` | *(Wave 0)* | Decoupled `RenderService.hpp`, thread-safe diagnostics snapshot, monotonic `ProfilerFrameIndex`, Main-view timestamp isolation (`512` queries), `RenderGraph` observer & `RHICommandBuffer` counters | `M25-A0.3`, `M25-A0.4` | §1, §4.1 | `KiteEngineHostBoundaryTests`, `RenderUnitTests`, `ArchitectureBoundaryChecks` | Pending |
| `C25-01` | `M25-01` | Lock-free SPSC thread-local CPU scopes (`KITE_PROFILE_*`), `enkiTS` + `KiteScripts.dll` coverage, `< 50 ns` disabled, `KITE_ENABLE_PROFILER=0` TU & `KiteRuntime.map` gate | `M25-A1.1`, `M25-A2.2` | §4.2 | `ProfilerCoreUnitTests`, `verify_runtime_export.py` | Pending |
| `C25-02` | `M25-01` | `240`-frame `ProfilerFrameIndex`-keyed ring, `SimulationPhaseTimings` deltas + M27 `PhysicsStepTelemetry`, `ExportChromeTraceJson` & M26 `ExportSummaryJson` | `M25-A1.2`, `M25-A2.2` | §4.2 | `ProfilerCoreUnitTests` | Pending |
| `C25-03` | `M25-01` | `MemoryTelemetryRegistry` (`PhysicalBacking` vs `LogicalBreakdown`, `m_OwnsMemory`, `QueryVRAMInfo()`, `GetTransientDiagnostics()` aliasing, `TrackedTempAllocator`, Animation/VFX) | `M25-A2.1`, `M25-A2.2` | §4.3 | `ProfilerCoreUnitTests` | Pending |
| `C25-04` | `M25-02` | Pass-agnostic `RenderGraph` NRI timestamp writeback (`512` queries) + `ProfilerFrameIndex` join + CPU pass timing + non-blocking async `GL_TIMESTAMP` parity | `M25-B1.1`, `M25-B1.2` | §4.4 | `RenderUnitTests` | Pending |
| `C25-05` | `M25-02` | `RenderDiagnostics` `Group`, `TrianglesSubmitted`/`Rendered`, `ResolvedGPUFrameIndex`, VRAM, `TransientAliasingRatio`, `120`-frame `p50`–`max` via `RenderService` (`C26-03`) | `M25-B1.2` | §4.4 | `RenderUnitTests` | Pending |
| `C25-06` | `M25-03` | `ProfilerPanel` (timeline, `ProfilerFrameIndex` inspect, Chrome/Summary JSON export, flamegraph, grouped pass table, memory + migrated M27 physics counters & tests) | `M25-B2.1`, `M25-B2.2` | §4.5 | `ArchitectureBoundaryChecks`, `PhysicsParityAndLifecycleTests` | Pending |
| `C25-07` | `M25-03` | Unified `ViewportDebugDrawSettings` (13 M27 physics flags + Scene bounds/lights/probes + extensible channels) + `DepthTest` `RenderWorld::DebugLines` independent of `PhysicsScene` | `M25-B3.1`, `M25-B3.2` | §4.5 | `RenderUnitTests`, `PhysicsParityAndLifecycleTests` | Pending |

---

## 5. Dedicated Test Suites & Watchdog Commands

```powershell
# 1. Build M25 Test Targets, Editor & Regression Gates (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteEditor KiteEngineHostBoundaryTests KiteProfilerCoreTests KiteRenderUnitTests KitePhysicsParityAndLifecycleTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteEditor KiteEngineHostBoundaryTests KiteProfilerCoreTests KiteRenderUnitTests KitePhysicsParityAndLifecycleTests

# 2. Architecture Boundary Check (must pass with 0 violations)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py

# 3. CTest Execution (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "EngineHostBoundaryTests|ProfilerCoreUnitTests|RenderUnitTests|PhysicsParityAndLifecycleTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "EngineHostBoundaryTests|ProfilerCoreUnitTests|RenderUnitTests|PhysicsParityAndLifecycleTests|ArchitectureBoundaryChecks"

# 4. Shipping Runtime Export Gate (verifies KITE_BUILD_SHARED_ENGINE=OFF & KITE_ENABLE_PROFILER=0 static KiteRuntime.exe)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m25-export-verify --configuration Release
```
