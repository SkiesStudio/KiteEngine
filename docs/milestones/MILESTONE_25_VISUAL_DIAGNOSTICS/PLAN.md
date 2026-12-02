# Milestone 25 — Visual Diagnostics, Profiling & Unified Debug Draw Plan

**Status:** Proposed — execution starts only at the explicitly released wave, batch, or checkpoint range.  
**Execution Structure:** **2 Release Waves / 5 Batches (`M25-A0`..`M25-B2`) / 10 Atomic Checkpoints (`M25-A0.1` → `M25-B2.4`)** across Phases `54.0`–`54.2`, covering all **7 canonical requirements (`C25-01`..`C25-07`)** and mapping historical roadmap items `M25-01`..`M25-03`.  
**Baseline:** Post-M22/M23/M27 codebase — `Engine/SceneRendering` extracted (`M23-A0`), `RHISceneRenderer` (`MaxGPUTimestampQueries = 128`, `IRenderPassTimestampSink`), [`RenderDiagnostics`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp), [`RenderService::GetLastFrameDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L115), [`RHIMemoryManager::QueryVRAMInfo()`](../../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L227), [`RHITransientResources`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp), `SimulationPhaseTimings` ([`ScenePhase.hpp`](../../../Engine/Scene/include/Kite/ScenePhase.hpp)), [`RenderWorld::DebugLines`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L399), and M27 [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp) (`PhysicsStepTelemetry` + 13 physics debug flags).  
**Scheduling & Scope Split:** Executes **before M28 Nanite, M24 Advanced Scene Rendering, M29 Virtual Shadow Maps, and M26 Performance Rollout** so those milestones can use M25's CPU/GPU/VRAM profiler and unified debug draw immediately. Former Stage 2 **Navigation** (`M25-05`..`M25-08`) and **Wind** (`M25-04`) now live in [**Milestone 30 (Navigation)**](../MILESTONE_30_NAVIGATION/PLAN.md) and [**Milestone 31 (Wind & Environment)**](../MILESTONE_31_WIND_ENVIRONMENT/PLAN.md), scheduled **after M28 and M26 Performance Rollout** alongside `Plugins/AI` and `Plugins/Weather`.  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary, Historical Mapping & Cross-Milestone Handoffs

1. **Wave 0 (`M25-A0`–`A1`, Phase `54.0`) — Lock-Free CPU Scoped Profiler & Memory Telemetry (`M25-01`):** Implement thread-local `KITE_PROFILE_*` scopes across Main + `enkiTS` workers, `240`-frame `ProfilerFrameRingBuffer` keyed by `FrameIndex`, `SimulationPhaseTimings` & M27 `PhysicsStepTelemetry` ingestion, Chrome Trace JSON export, `MemoryTelemetryRegistry` built atop `RHIMemoryManager::QueryVRAMInfo()` + atomic subsystem counters + `RHITransientResources` aliasing metrics, and explicit `-DKITE_ENABLE_PROFILER=0` compile-out verification.
2. **Wave 1 (`M25-B1`–`B2`, Phases `54.1`–`54.2`) — Pass-Agnostic GPU Telemetry, `ProfilerPanel` & Unified Debug Draw (`M25-02`, `M25-03`):** Fix `ConsumeReadyGPUTimestamps()` per-pass writeback and `FrameIndex` join (eliminating frame-skew), measure per-pass CPU time in `PassRecorder`, instrument compute/overlay passes outside `PassRecorder`, add async OpenGL `GL_TIMESTAMP` parity, expose `TrianglesSubmitted` / optional `TrianglesRendered` / VRAM / aliasing / `p50`–`max` stats on `RenderService::GetLastFrameDiagnostics()` for M26 `C26-03`, migrate all 25+ M27 physics counters & 13 physics debug-draw flags out of legacy `DebugPanel` into `ProfilerPanel` + `ViewportDebugDrawSettings`, and close with Debug/Release gates & `M25_CLOSURE_REPORT.md`.

### Historical Package Mapping

| Historical ID | M25 Checkpoints | Canonical Req IDs | Notes |
|---|---|---|---|
| `M25-01` (CPU Scoped Profiler & Memory) | `M25-A0.1`..`M25-A1.2` | `C25-01`..`C25-03` | Retained in M25 Wave 0 |
| `M25-02` (GPU Pass Timings & RHI Counters) | `M25-B1.1`..`M25-B1.2` | `C25-04`, `C25-05` | Retained in M25 Wave 1 (pass-agnostic + frame-skew fix) |
| `M25-03` (Editor Profiler & Debug Draw) | `M25-B2.1`..`M25-B2.4` | `C25-06`, `C25-07` | Retained in M25 Wave 1 (includes full M27 migration) |
| `M25-04` (`WindField` & `WindZoneComponent`) | Moved to `M31-A0.1`..`M31-B2.2` | `C31-01`..`C31-06` | Split to post-M26/M28 [M31 Wind](../MILESTONE_31_WIND_ENVIRONMENT/PLAN.md) |
| `M25-05`..`M25-08` (Navigation System) | Moved to `M30-A0.1`..`M30-C2.2` | `C30-01`..`C30-10` | Split to post-M26 [M30 Navigation](../MILESTONE_30_NAVIGATION/PLAN.md) |

---

## 2. Release Waves & Atomic Checkpoint Schedule

### Wave 0 — Lock-Free CPU Scoped Profiler & Memory Telemetry (`M25-A0.1`..`M25-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-A0.1** | `C25-01` | `Engine/Core` (`Profiler.hpp/.cpp`, `JobSystem.cpp`), `CMakeLists.txt` | Implement lock-free thread-local CPU scopes (`KITE_PROFILE_*`) across Main + `enkiTS` workers, `< 50 ns` disabled fast path, and `KITE_ENABLE_PROFILER` compile-out option. |
| **M25-A0.2** | `C25-02` | `Engine/Core` (`Profiler.hpp/.cpp`), `Engine/Scene` (`Scene.cpp`) | Add `240`-frame `ProfilerFrameRingBuffer` keyed by `FrameIndex`, ingest `SimulationPhaseTimings` + M27 `PhysicsStepTelemetry`, and implement `ExportChromeTraceJson`. |
| **M25-A1.1** | `C25-03` | `Engine/Core` (`MemoryTelemetry.hpp/.cpp`), `Engine/RHI` (`RHIBuffer.cpp`, `RHITexture.cpp`), `Engine/SceneRendering` | Implement `MemoryTelemetryRegistry` collecting CPU domain allocators (`Core`, `Scene/ECS`, `PhysicsTempAllocator`, `AnimationScratch`, `VFXPools`) + `RHIMemoryManager::QueryVRAMInfo()` + `RHIBuffer`/`RHITexture`/`UnifiedGeometryArena`/`RHITransientResources` aliasing metrics. |
| **M25-A1.2** | `C25-01`..`C25-03` | `Tests/CMakeLists.txt`, `Tests/src/Test_ProfilerCore.cpp`, `Tests/src/Test_ProfilerDisabledTU.cpp` | Add `KiteProfilerCoreTests` (`ProfilerCoreUnitTests`) verifying multi-thread worker scopes, slab overflow drop accounting, `FrameIndex` ring wraparound, Chrome Trace JSON schema, AND a dedicated TU compiled with `-DKITE_ENABLE_PROFILER=0` proving clean compile-out. |

### Wave 1 — Pass-Agnostic GPU Telemetry, `ProfilerPanel` & Unified Debug Draw (`M25-B1.1`..`M25-B2.4`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-B1.1** | `C25-04` | `Engine/SceneRendering` (`RHISceneRenderer.*`, `RHISceneRendererPasses.cpp`, `Passes/PassShaderUtils.hpp`, standalone compute/overlay passes) | Fix `ConsumeReadyGPUTimestamps()` per-pass writeback & `FrameIndex` join (eliminating frame-skew), measure real per-pass `CPUTimeMilliseconds` in `PassRecorder`, and instrument passes outside `PassRecorder` (`VFXSimulationPass`, `VFXViewPreparePass`, `ClusterLightCullPass`, `VisibilityBufferScenePass` sub-stages, `PhysicsDebugOverlay`) through the pass-agnostic `TimestampSink` seam. |
| **M25-B1.2** | `C25-04`, `C25-05` | `Engine/Renderer` (`RenderDiagnostics.*`), `Engine/SceneRendering` (`SceneRenderer.cpp`, `RenderService.cpp`) | Add async triple-buffered OpenGL `GL_TIMESTAMP` ring (`DiagnosticValidity::Unavailable` fallback) + `TrianglesSubmitted` / optional `TrianglesRendered` / `PrimitivesSubmitted`, VRAM & `TransientAliasingRatio`, and rolling 120-frame `p50`/`p95`/`p99`/`max` stats on `RenderService::GetLastFrameDiagnostics()` (`C26-03` handoff). |
| **M25-B2.1** | `C25-06` | `Engine/UI` (`DebugPanel.*` -> `ProfilerPanel.*`), `Editor/` | Retire legacy M01 `DebugPanel` fields; build `ProfilerPanel` 240-frame timeline (`16.67 ms` / `8.33 ms` guides), `FrameIndex`-synchronized historical frame selection, Pause/Resume, and Chrome Trace export action. |
| **M25-B2.2** | `C25-06` | `Engine/UI` (`ProfilerPanel.*`), `EditorLayer.cpp` | Add hierarchical CPU scope flamegraph/table, GPU pass breakdown table (CPU ms, GPU ms, Draws, Dispatches, Tris, Validity, `EffectiveRouteReport`), and Memory/VRAM + M22 + **all 25+ migrated M27 Physics Profiler counters** consuming solely via `RenderService` & `Core`. |
| **M25-B2.3** | `C25-07` | `Engine/Renderer` (`ViewportDebugDrawSettings.hpp`), `Engine/Scene`, `Engine/SceneRendering`, `Editor/` | Unify `ViewportDebugDrawSettings` migrating **all 13 M27 Physics debug-draw flags**, adding `ShowEntityBounds`, `ShowLightVolumes`, `ShowReflectionProbes`, plus extensible named overlay channels routed cleanly through `RenderWorld::DebugLines`. |
| **M25-B2.4** | `C25-01`..`C25-07` | `Tests/`, `docs/reviews/` | Verify `KiteProfilerCoreTests`, `KiteRenderUnitTests`, `KitePhysicsParityAndLifecycleTests`, `ArchitectureBoundaryChecks`, and `verify_runtime_export.py` across Debug & Release; archive `docs/reviews/M25_CLOSURE_REPORT.md`. |

---

## 3. Granular Phase Checklists (`Phase 54.0`–`54.2`)

### Phase 54.0 — CPU Scoped Profiler & Memory Telemetry (`Wave 0`)
- [ ] **M25-A0.1 (`C25-01`) — Thread-Local CPU Scoped Profiler & Shipping Toggle:**
  - Create `Engine/Core/include/Kite/Profiler.hpp` and `Engine/Core/src/Profiler.cpp` implementing `KITE_PROFILE_FRAME`, `KITE_PROFILE_SCOPE`, `KITE_PROFILE_SCOPE_CAT`, `KITE_PROFILE_THREAD`, `KITE_PROFILE_COUNTER`, and CMake `KITE_ENABLE_PROFILER`.
  - Auto-register worker thread names inside [`JobSystem.cpp`](../../../Engine/Core/src/JobSystem.cpp).
  - **Acceptance:** Zero heap allocations during steady-state `Begin/EndScope`; `< 50 ns` overhead when runtime-disabled.
- [ ] **M25-A0.2 (`C25-02`) — `FrameIndex` Ring Buffer, Phase Aggregation & Chrome Trace Export:**
  - Aggregate thread-local slabs at frame end into a `240`-frame `ProfilerFrameRingBuffer` keyed by `FrameIndex`, ingesting [`ScenePhase.hpp`](../../../Engine/Scene/include/Kite/ScenePhase.hpp) `SimulationPhaseTimings` and M27 `PhysicsStepTelemetry`.
  - Implement `ProfilerSession::ExportChromeTraceJson(path)`.
  - **Acceptance:** Exported JSON parses cleanly with valid `"X"`/`"M"` records across main and worker threads.
- [ ] **M25-A1.1 (`C25-03`) — `MemoryTelemetryRegistry`:**
  - Add `Engine/Core/include/Kite/MemoryTelemetry.hpp` tracking CPU subsystem allocations, Physics `TempAllocator`, `RHIMemoryManager::QueryVRAMInfo()` (`BudgetBytes`/`UsageBytes`), `RHIBuffer`/`RHITexture`, `UnifiedGeometryArena`, and [`RHITransientResources`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp) aliasing bytes.
  - **Acceptance:** Allocations and frees across Engine subsystems update atomic counters accurately with zero data races.
- [ ] **M25-A1.2 (`C25-01`..`C25-03`) — `KiteProfilerCoreTests` & `KITE_ENABLE_PROFILER=0` TU:**
  - Add `Tests/src/Test_ProfilerCore.cpp` (`ProfilerCoreUnitTests`) + isolated `KITE_ENABLE_PROFILER=0` compiled TU verifying multi-thread worker scopes, slab overflow accounting, ring wraparound, JSON export, and compile-out.
  - **Acceptance:** Passes headlessly in both `Debug` and `Release`.

### Phase 54.1 — Pass-Agnostic GPU Pass Timings & OpenGL Parity (`Wave 1`)
- [ ] **M25-B1.1 (`C25-04`) — Pass-Agnostic NRI Timestamp Writeback, `FrameIndex` Join & Pass CPU Timing:**
  - Fix [`RHISceneRenderer::ConsumeReadyGPUTimestamps()`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L958-L1010) to tag `GPUTimingFrame` with `FrameIndex`, populate per-pass `GPUTimeMilliseconds`/`GPUValidity` into `RenderFrameDiagnostics::Passes`, and join `ProfilerSession` by `FrameIndex` (zero frame-skew).
  - Record per-pass `CPUTimeMilliseconds` in [`PassRecorder::BeginPass`/`EndPass`](../../../Engine/SceneRendering/src/Passes/PassShaderUtils.hpp#L190-L200) and connect standalone passes (`VFXSimulationPass`, `VFXViewPreparePass`, `ClusterLightCullPass`, `VisibilityBufferScenePass` sub-stages, `PhysicsDebugOverlay`) to `IRenderPassTimestampSink`.
  - **Acceptance:** `RenderService::GetLastFrameDiagnostics().Passes` reports accurate per-pass CPU + GPU durations on D3D12/Vulkan without stalling submissions or skewing historical frames.
- [ ] **M25-B1.2 (`C25-04`, `C25-05`) — OpenGL `GL_TIMESTAMP` Parity & M26 Telemetry Counters:**
  - Add non-blocking triple-buffered `GL_TIMESTAMP` queries to [`SceneRenderer.cpp`](../../../Engine/SceneRendering/src/SceneRenderer.cpp) with `DiagnosticValidity::Unavailable` fallback when `GL_ARB_timer_query` is absent.
  - Extend [`RenderDiagnostics.hpp`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp) with `TrianglesSubmitted`, `TrianglesRendered`, `PrimitivesSubmitted`, `VRAMCommittedBytes`, `VRAMBudgetBytes`, `TransientUnaliasedBytes`/`TransientAliasedBytes`/`TransientAliasingRatio`, and rolling 120-frame `p50`/`p95`/`p99`/`max` stats exposed on [`RenderService`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp).
  - **Acceptance:** `RenderUnitTests` validates counter population, `TrianglesSubmitted` vs `TrianglesRendered` distinction, and `Unavailable` fallback cleanly.

### Phase 54.2 — `ProfilerPanel`, M27 Migration, Unified Debug Draw & Closure (`Wave 1`)
- [ ] **M25-B2.1 (`C25-06`) — `ProfilerPanel` Timeline & Capture Controls (`Engine/UI`):**
  - Remove legacy M01 fields from [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp) and build `ProfilerPanel` with `240`-frame bar timeline (`16.67 ms` / `8.33 ms` guides), Pause/Resume, frame selection, and Chrome Trace export action.
  - **Acceptance:** `Editor` builds and runs cleanly with zero direct `RHISceneRenderer.hpp` / `SceneRenderer.hpp` includes (`check_architecture.py` passes).
- [ ] **M25-B2.2 (`C25-06`) — Flamegraph, GPU Pass Table & M27 Physics Migration (`Engine/UI`):**
  - Add hierarchical CPU scope flamegraph/table, GPU pass breakdown table, Memory/VRAM + M22 counters, and **all 25+ migrated M27 Physics profiler/pool health counters** inside `ProfilerPanel`.
  - **Acceptance:** Selecting any historical `FrameIndex` displays synchronized CPU scopes, GPU pass timings, VRAM counters, and M27 physics telemetry.
- [ ] **M25-B2.3 (`C25-07`) — Unified `ViewportDebugDrawSettings` & Extensible Overlay Registry:**
  - Add `ViewportDebugDrawSettings` in `Engine/Renderer` migrating **all 13 M27 Physics debug-draw flags**, adding `ShowEntityBounds`, `ShowLightVolumes`, `ShowReflectionProbes`, and an extensible named overlay channel interface routed uniformly through [`RenderWorld::DebugLines`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L399).
  - **Acceptance:** Viewport Debug toggles operate identically across D3D12, Vulkan, and OpenGL compatibility paths with zero M27 physics debug regression.
- [ ] **M25-B2.4 (`C25-01`..`C25-07`) — Regression Gates, Shipping Export & Closure:**
  - Run `KiteProfilerCoreTests`, `KiteRenderUnitTests`, `KitePhysicsParityAndLifecycleTests`, `check_architecture.py`, and `verify_runtime_export.py` under watchdog in `Debug` & `Release`, and archive `docs/reviews/M25_CLOSURE_REPORT.md`.
  - **Acceptance:** 100% pass across all Debug/Release CPU/architecture/export gates.

---

## 4. Canonical Requirement Traceability Matrix (`C25-01`..`C25-07`)

| Req ID | Legacy ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|---|
| `C25-01` | `M25-01` | Lock-free thread-local CPU scopes (`KITE_PROFILE_*`), enkiTS workers, `< 50 ns` disabled, `KITE_ENABLE_PROFILER=0` TU | `M25-A0.1`, `M25-A1.2` | §4.1 | `ProfilerCoreUnitTests` | Pending |
| `C25-02` | `M25-01` | `240`-frame `FrameIndex`-keyed ring buffer, `SimulationPhaseTimings` + M27 `PhysicsStepTelemetry`, Chrome Trace JSON export | `M25-A0.2`, `M25-A1.2` | §4.1 | `ProfilerCoreUnitTests` | Pending |
| `C25-03` | `M25-01` | `MemoryTelemetryRegistry` (CPU allocators, Physics `TempAllocator`, `QueryVRAMInfo()`, `RHIBuffer`/`Texture`, Arena, Transient aliasing) | `M25-A1.1`, `M25-A1.2` | §4.1 | `ProfilerCoreUnitTests` | Pending |
| `C25-04` | `M25-02` | Pass-agnostic NRI timestamp writeback + `FrameIndex` join + `PassRecorder` CPU timing + async `GL_TIMESTAMP` parity | `M25-B1.1`, `M25-B1.2` | §4.2 | `RenderUnitTests` | Pending |
| `C25-05` | `M25-02` | `RenderDiagnostics` `TrianglesSubmitted`/`Rendered`, VRAM, `TransientAliasingRatio`, `p50`/`p95`/`p99`/`max` via `RenderService` (`C26-03`) | `M25-B1.2` | §4.2 | `RenderUnitTests` | Pending |
| `C25-06` | `M25-03` | `ProfilerPanel` (timeline, `FrameIndex` inspect, Chrome Trace export, flamegraph, pass table, memory + migrated M27 physics counters) | `M25-B2.1`, `M25-B2.2` | §4.3 | `ArchitectureBoundaryChecks` | Pending |
| `C25-07` | `M25-03` | Unified `ViewportDebugDrawSettings` (13 M27 physics flags + Scene bounds/lights/probes + extensible channels) via `RenderWorld::DebugLines` | `M25-B2.3`, `M25-B2.4` | §4.3 | `RenderUnitTests`, `PhysicsParityAndLifecycleTests` | Pending |

---

## 5. Dedicated Test Suites & Watchdog Commands

```powershell
# 1. Build M25 Test Targets & Regression Gates (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteProfilerCoreTests KiteRenderUnitTests KitePhysicsParityAndLifecycleTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteProfilerCoreTests KiteRenderUnitTests KitePhysicsParityAndLifecycleTests

# 2. Architecture Boundary Check (must pass with 0 violations)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py

# 3. CTest Execution (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "ProfilerCoreUnitTests|RenderUnitTests|PhysicsParityAndLifecycleTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "ProfilerCoreUnitTests|RenderUnitTests|PhysicsParityAndLifecycleTests|ArchitectureBoundaryChecks"

# 4. Shipping Runtime Export Gate (verifies KITE_ENABLE_PROFILER=0 Shipping build)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py
```
