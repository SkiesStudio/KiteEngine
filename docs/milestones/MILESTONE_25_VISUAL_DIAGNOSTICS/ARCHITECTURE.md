# Milestone 25 — Architecture Hardening, Visual Diagnostics, Profiling & Unified Debug Draw Architecture

**Status:** Proposed (`Phase 54.0`–`54.3` — `3` Release Waves / `7` Batches `M25-A0`..`M25-C3` / `20` Atomic Checkpoints `M25-A0.1`..`M25-C3.3`, covering `9` Canonical Requirements `C25-00A`, `C25-00B`, `C25-01`..`C25-07`, preserving traceability to historical identifiers `M25-01`..`M25-03`).

**Baseline:** Post-M22/M23/M27 codebase — `Engine/Core` (`KiteCore STATIC` in [`Engine/Core/CMakeLists.txt`](../../../Engine/Core/CMakeLists.txt)), [`Log.hpp`](../../../Engine/Core/include/Kite/Log.hpp), [`PhysicsDrawSettings.hpp`](../../../Engine/Core/include/Kite/PhysicsDrawSettings.hpp) (13 physics draw flags), [`JobSystem.cpp`](../../../Engine/Core/src/JobSystem.cpp) (`enkiTS` with [`TaskSchedulerConfig::profilerCallbacks`](../../../ThirdParty/enkiTS/src/TaskScheduler.h#L253-L291)), [`ThirdParty/glfw/CMakeLists.txt`](../../../ThirdParty/glfw/CMakeLists.txt) (`GLFW_LIBRARY_TYPE`), [`ThirdParty/glad/include/glad/glad.h`](../../../ThirdParty/glad/include/glad/glad.h#L58-L73) (`GLAD_GLAPI_EXPORT`), [`Application.cpp`](../../../Engine/Platform/src/Application.cpp#L74-L200), `KiteScripts SHARED` ([`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt#L78-L150)), [`RuntimeBuild.cpp`](../../../Editor/src/RuntimeBuild.cpp#L344-L347), [`RuntimeLayer.cpp`](../../../Runtime/src/RuntimeLayer.cpp), [`ScriptsModule.cpp`](../../../Editor/src/Scripts/ScriptsModule.cpp#L13-L52), [`ScriptHotReloadManager.cpp`](../../../Engine/Scene/src/ScriptHotReloadManager.cpp#L366-L385), [`ScriptModule.hpp`](../../../Engine/Scene/include/Kite/ScriptModule.hpp#L20-L37) (`KITE_SCRIPT_ABI_VERSION = 5`), [`ScriptCompiler.cpp`](../../../Engine/ScriptTooling/src/ScriptCompiler.cpp#L301-L321), [`RHIBuffer.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L210-L240) (`RHIMemoryManager::QueryVRAMInfo()`), [`RHICommandBuffer.hpp`](../../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp#L90-L125), [`RHITransientResources.hpp`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp#L62-L70), [`RenderDiagnostics.hpp`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp), [`RenderGraph.hpp`](../../../Engine/Renderer/include/Kite/RenderGraph.hpp#L51-L61), [`RenderTransientFrame.hpp`](../../../Engine/Renderer/include/Kite/RenderTransientFrame.hpp#L112-L122), [`ReflectionService.hpp`](../../../Engine/Renderer/include/Kite/ReflectionService.hpp#L103-L165), [`RenderWorld.hpp`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L335-L400), [`ViewContext.cpp`](../../../Engine/Renderer/src/ViewContext.cpp#L90-L630), [`ScenePhase.hpp`](../../../Engine/Scene/include/Kite/ScenePhase.hpp), [`Scene.hpp`](../../../Engine/Scene/include/Kite/Scene.hpp#L142-L145), [`PhysicsScene.hpp`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp#L52-L67), [`PhysicsScene.cpp`](../../../Engine/Physics/src/PhysicsScene.cpp#L88-L92), [`RenderService.hpp`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L6-L115), [`RHISceneRenderer.hpp`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L239-L596), [`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L181-L1527), [`RHISceneRendererPasses.cpp`](../../../Engine/SceneRendering/src/RHISceneRendererPasses.cpp#L1802-L2059), [`PassShaderUtils.hpp`](../../../Engine/SceneRendering/src/Passes/PassShaderUtils.hpp#L190-L207), [`SceneRenderer.cpp`](../../../Engine/SceneRendering/src/SceneRenderer.cpp#L74-L497), [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp#L1995-L1998), [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp#L7-L66), [`Test_PhysicsParityAndLifecycle.cpp`](../../../Tests/src/Test_PhysicsParityAndLifecycle.cpp#L10-L14), [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json), and [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py#L24-L185).

**Scheduling & Handoffs:** Executes **ahead of M28 Nanite, M24 Advanced Scene Rendering, M29 Virtual Shadow Maps, and M26 Performance Rollout** so clean shared-engine boundaries, zero-skew CPU/GPU/VRAM profiling, and unified debug overlays directly accelerate Nanite/VSM/Rollout development and feed [`C26-03`](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md). Navigation (`M30`) and Unified Wind (`M31`) execute **post-M26 Rollout** alongside `Plugins/AI` and `Plugins/Weather`, plugging into M25's `MemoryTelemetryRegistry` and `ViewportDebugDrawSettings` overlay registry.
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture Principles & Concrete Baseline Gaps Resolved

Audit of the post-M27 codebase identified **9 concrete architectural and diagnostics gaps** resolved directly in M25 (Wave 0 hardens the foundation before Waves 1–2 layer telemetry and UI on top):

1. **Eliminate Static Engine Duplication Across `KiteScripts.dll` Hot-Reload (`C25-00A`):**
   - *Baseline reality:* [`Engine/Core/CMakeLists.txt`](../../../Engine/Core/CMakeLists.txt#L1) builds `KiteCore STATIC`, and [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt#L78-L150) plus [`ScriptCompiler.cpp`](../../../Engine/ScriptTooling/src/ScriptCompiler.cpp#L318) statically link ~25 libraries (`KiteCore`..`KiteScene`, `Jolt`, `NRI`, `spdlog`, `enkiTS`, `glad`, `glfw`) into `KiteScripts.dll` and every per-project script DLL. This duplicates every engine singleton (`Log`, `Input`, `JobSystem`, `PhysicsEngine`, and any future `ProfilerSession` / `MemoryTelemetryRegistry`), forces manual bridges like `Kite_SetInputContext` ([`ScriptsModule.cpp`](../../../Editor/src/Scripts/ScriptsModule.cpp#L13)), risks Windows TLS teardown crashes on `FreeLibrary` hot-reload if `thread_local` slabs live inside script DLLs, and slows script hot-reload linking.
   - *M25 Wave 0 Resolution:* Introduce Dual-Mode **`KiteEngine.dll`** (`KITE_BUILD_SHARED_ENGINE=ON` for Editor & dynamic script DLLs; `OFF` for monolithic static Shipping `KiteRuntime.exe` and static white-box CTest executables) behind one single macro **`KITE_API`** (`Engine/Core/include/Kite/Export.hpp`). All Levels 0–4 modules stay isolated static targets for [`check_architecture.py`](../../../scripts/check_architecture.py) and unit tests, then link into one unified `KiteEngine.dll` (`KITE_BUILDING_ENGINE_DLL`) for Editor/UI/Cooker/`KiteScripts.dll` (`KITE_USE_ENGINE_DLL`). Shipping builds in [`RuntimeBuild.cpp`](../../../Editor/src/RuntimeBuild.cpp#L344-L347) explicitly pass `-DKITE_BUILD_SHARED_ENGINE=OFF -DKITE_ENABLE_PROFILER=OFF` to preserve the single static `KiteRuntime.exe` contract verified by [`verify_runtime_export.py`](../../../scripts/verify_runtime_export.py#L181-L185).

2. **Sever Transitive Concrete Renderer Header Coupling in `RenderService.hpp` (`C25-00B`):**
   - *Baseline reality:* Although [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json#L5-L19) (`m14_boundary_rules`) forbids `UI`, `Editor`, `Runtime`, and `Scripts` from naming `Kite/RHISceneRenderer.hpp` or `Kite/SceneRenderer.hpp`, [`RenderService.hpp`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L6-L7) directly `#include`s both concrete renderer headers, forcing transitive recompilation of `EditorLayer.cpp` (7,400+ lines) and all UI panels whenever renderer internals change in M25/M28/M29.
   - *M25 Wave 0 Resolution:* The reflection structs used on `RenderService`'s public API (`PlanarReflectionCaptureStatus`, `PlanarReflectionCacheStats`, `DynamicReflectionProbeStatus`, `DynamicReflectionCaptureCacheStats`) already live in [`ReflectionService.hpp`](../../../Engine/Renderer/include/Kite/ReflectionService.hpp#L103-L165). Include `<Kite/ReflectionService.hpp>`, forward-declare `RHISceneRenderer`, `SceneRenderer`, `VertexArray`, and `Material` in `RenderService.hpp`, and move the concrete `#include`s strictly into [`RenderService.cpp`](../../../Engine/SceneRendering/src/RenderService.cpp).

3. **Unify `ProfilerFrameIndex` & Isolate Multi-View Diagnostics and Timestamp Slots (`C25-00B`, `C25-04`):**
   - *Baseline reality:* [`ViewContext::m_FrameIndex`](../../../Engine/Renderer/src/ViewContext.cpp#L90-L630) is a view-local counter that resets to `0` on resize/retarget/reset (`lines 90, 121, 197, 526, 559`). Joining GPU readback to `ProfilerSession` using `ViewContext::m_FrameIndex` causes instant frame-skew or collisions after any viewport resize. Furthermore, secondary views such as `CameraPiP` ([`EditorLayer.cpp`](../../../Editor/src/EditorLayer.cpp#L6275)) overwrite [`RHISceneRenderer::m_ProductViewContext`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L1354-L1356) (making [`RHISceneRenderer::GetDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L239) return PiP metrics instead of the Main viewport) and allocate from the shared 3-slot [`m_GPUTimestampSlots`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L1522-L1527), exhausting timestamp slots when multiple views render in one frame.
   - *M25 Wave 0 Resolution:* Add monotonic `uint64_t ProfilerFrameIndex = 0;` to [`ViewRequest`](../../../Engine/Renderer/include/Kite/ViewRequest.hpp#L66) and `RenderViewOverrides` (driven by [`Application.cpp`](../../../Engine/Platform/src/Application.cpp#L163-L200) / `ProfilerSession`); store main-view diagnostics independently of secondary views; and gate `RHISceneRenderer` GPU timestamp pool acquisition to `viewKind == RenderViewKind::Main && !isSubCapture`.

4. **Expand Timestamp Query Budget & Eliminate Direct `RenderGraph::BeginPass` Bypasses (`C25-00B`, `C25-04`):**
   - *Baseline reality:* [`RHISceneRenderer.hpp`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L539) sets `MaxGPUTimestampQueries = 128`, but [`BeginGPUTimestampFrame()`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L1020-L1046) reserves queries `0` and `1` for frame start/end, leaving only **63 pass pairs**. The codebase already contains **71 `BeginPass(` sites** across `Engine/SceneRendering/src/Passes/*.cpp` before M28 Nanite and M29 VSM even land—causing silent query truncation. Additionally, [`HiZGenerationPass.cpp`](../../../Engine/SceneRendering/src/Passes/HiZGenerationPass.cpp#L372) and [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L814) (plus line `1055`) call `context.Graph->BeginPass(...)` directly instead of `PassRecorder::BeginPass(...)`, leaving the previous pass's GPU timestamp open and attributing downstream work to the wrong pass. *(Note: `VFXSimulationPass`, `VFXViewPreparePass`, `ClusterLightCullPass`, and `PhysicsDebugOverlay` already route through `PassRecorder`.)*
   - *M25 Wave 0 Resolution:* Raise `MaxGPUTimestampQueries` to **`512`** (`255` pass pairs/frame — 4 KB per readback slot), introduce `IRenderGraphPassObserver` directly inside [`RenderGraph::BeginPass`](../../../Engine/Renderer/include/Kite/RenderGraph.hpp#L51) and [`RenderGraph::EndRecording`](../../../Engine/Renderer/src/RenderGraph.cpp#L17), and fix the direct `graph.BeginPass` bypasses in `HiZGenerationPass` and `VisibilityBufferScenePass` so **100% of current and future M24/M28/M29 passes** are timed uniformly at one central choke point.

5. **Automate Per-Pass `DrawCalls`, `Dispatches`, and `TrianglesSubmitted` via Command Counters (`C25-00B`, `C25-05`):**
   - *Baseline reality:* All callers of [`RenderDiagnostics::EndPass()`](../../../Engine/Renderer/src/RenderDiagnostics.cpp#L31-L44) ([`PassShaderUtils.hpp`](../../../Engine/SceneRendering/src/Passes/PassShaderUtils.hpp#L194), [`SkyboxAndResolvePass.cpp`](../../../Engine/SceneRendering/src/Passes/SkyboxAndResolvePass.cpp#L672), [`RHISceneRendererPasses.cpp`](../../../Engine/SceneRendering/src/RHISceneRendererPasses.cpp#L1850)) pass default `0` for `cpuMilliseconds`, `drawCalls`, and `dispatches`; only frame totals are set via `SetCounters(...)`.
   - *M25 Wave 0 Resolution:* Maintain lightweight counters (`RHICommandCounters`) directly inside [`RHICommandBuffer`](../../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp#L90-L125) (covering `Draw*`, `DrawIndexed*`, `DrawMeshTasks*`, `Dispatch*`, and indirect calls) and [`RenderCommand`](../../../Engine/Renderer/include/Kite/RenderCommand.hpp#L11-L36) (OpenGL). The `RenderGraph` pass observer snapshots counter deltas + `std::chrono::steady_clock` timestamps at every `BeginPass`/`EndRecording` boundary automatically with zero per-pass boilerplate.

6. **Thread-Safe `RenderService::GetLastFrameDiagnostics()` & RHI `GetPhysicsDebugLineCount()` (`C25-00B`):**
   - *Baseline reality:* [`RenderService::GetLastFrameDiagnostics()`](../../../Engine/SceneRendering/src/RenderService.cpp#L719-L722) unsafely reads `m_RHIRenderer->GetDiagnostics().GetFrame()` without synchronization (incompatible with M26's Async Render Thread in M13 Phase 43.3), and [`RenderService::GetPhysicsDebugLineCount()`](../../../Engine/SceneRendering/src/RenderService.cpp#L728-L730) always returns `0` on D3D12/Vulkan.
   - *M25 Wave 0 Resolution:* Publish an immutable `RenderFrameDiagnostics` snapshot behind a short mutex inside `RenderService` at main-view frame completion, and wire `RHISceneRenderer::GetPhysicsDebugLineCount()` through `RenderService`.

7. **Grounded VRAM, Aliasing & Subsystem Memory Accounting Without Double-Counting (`C25-03`, `C25-05`):**
   - *Baseline reality:* [`RHITransientResources::ProbeAliasing()`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp#L62-L65) executes real GPU copy/clear/readback probes and is strictly prohibited per-frame; actual per-frame aliasing metrics already live on [`RHISceneRenderer::GetTransientDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L463) -> [`RenderTransientBorrowScope::Diagnostics`](../../../Engine/Renderer/include/Kite/RenderTransientFrame.hpp#L114-L121) (`NativeRequestedBytes` vs `AllocatedBackingBytes`). Meanwhile, [`RHIBuffer`](../../../Engine/RHI/src/RHIBuffer.cpp#L178-L226) and [`RHITexture`](../../../Engine/RHI/include/Kite/RHI/RHITexture.hpp#L313) distinguish owned vs placed memory via `m_OwnsMemory`, and [`PhysicsScene.cpp`](../../../Engine/Physics/src/PhysicsScene.cpp#L88-L92) uses raw `JPH::TempAllocatorImplWithMallocFallback` without byte telemetry.
   - *M25 Wave 1 Resolution:* `MemoryTelemetryRegistry` consumes `RHIMemoryManager::QueryVRAMInfo()`, separates `MemoryDomainKind::PhysicalBacking` (`RHIBuffer`/`RHITexture` gated on `m_OwnsMemory == true`, plus `RHIMemoryManager`/`RHITransientResources` placed blocks) from `MemoryDomainKind::LogicalBreakdown` (`UnifiedGeometryArena`, `RHITransientUnaliased`, `RHITransientAliased`) to prevent double-counting, reads aliasing solely from `GetTransientDiagnostics()`, and adds a `TrackedTempAllocator : public JPH::TempAllocator` wrapper in `Engine/Physics` plus `Animation` (`PoseEvalScratch`) and `VFX` (`ParticlePool` / `VFXInstancePool`) hooks.

8. **Distinguish `TrianglesSubmitted` vs `TrianglesRendered` & Add Headless M26 Scorecard Export (`C25-02`, `C25-05`):**
   - CPU draw/meshlet submission records `TrianglesSubmitted` / `PrimitivesSubmitted`; GPU-driven indirect/mesh-shader passes leave `TrianglesRendered = 0` (`DiagnosticValidity::Unavailable`) unless optional indirect readback or NRI `PIPELINE_STATISTICS` queries are enabled—never misreporting pre-cull counts.
   - Add both `ExportChromeTraceJson(path)` (Perfetto/chrome://tracing) and compact `ExportSummaryJson(path)` (`p50`/`p95`/`p99`/`max` CPU main, worker, simulation-LOD phases, GPU passes, VRAM/aliasing) directly serving M26 [`C26-03`](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md#L25).

9. **Complete M27 Physics Migration, Non-Physics `DebugLines` Decoupling & Shipping Export Gate (`C25-01`, `C25-06`, `C25-07`):**
   - Retire ONLY the 7 legacy M01 fields (`BoxPosition`, `SpherePosition`, `BoxVelocity`, `SphereVelocity`, `IsBoxActive`, `IsSphereActive`, `IsChaseCamera`) from [`DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp#L15-L58) while migrating **all 17 M27 physics telemetry fields**, `PhysicsTempAllocator` stats, and **all 13 `PhysicsDrawSettings` toggles** into `ProfilerPanel` and `ViewportDebugDrawSettings`, updating [`Test_PhysicsParityAndLifecycle.cpp`](../../../Tests/src/Test_PhysicsParityAndLifecycle.cpp#L10-L14) (`line 2967`) with the Jolt-free compile guard preserved on `ProfilerPanel.hpp`.
   - Upgrade [`RenderDebugLine`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L335-L339) with `bool DepthTest = true;` (dual depth-tested & X-Ray buckets in [`RHIPhysicsDebugRenderer`](../../../Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp) & [`PhysicsDebugRenderer`](../../../Engine/PhysicsDebug/include/Kite/PhysicsDebugRenderer.hpp)) and decouple `RenderWorld::DebugLines` rendering from requiring `PhysicsScene != nullptr` or `enablePhysicsDebug == true` ([`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L309-L314), [`SceneRenderer.cpp`](../../../Engine/SceneRendering/src/SceneRenderer.cpp#L74-L77)).
   - Extend [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py#L175-L185) to assert `KiteRuntime.exe` imports zero `KiteEngine.dll` / `glfw3.dll` AND `KiteRuntime.map` leaks zero `ProfilerSession` / `ExportChromeTraceJson` symbols (`KITE_ENABLE_PROFILER=0`).

---

## 2. Layered Module Ownership & Dual-Mode Linkage Topology

| Layer | Module(s) | Owns in M25 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` | `Export.hpp` (`KITE_API`), non-template `Log::EmitCore`/`EmitClient`, lock-free SPSC `Profiler.hpp/.cpp` (`240`-frame `ProfilerFrameRingBuffer`, `ExportChromeTraceJson`, `ExportSummaryJson`, `KITE_ENABLE_PROFILER`), `MemoryTelemetry.hpp/.cpp` (`PhysicalBacking` vs `LogicalBreakdown`), `enkiTS` `profilerCallbacks` in `JobSystem.cpp`. *(Compiled into `KiteEngine.dll` when `KITE_BUILD_SHARED_ENGINE=ON`.)* | `<imgui.h>`, `<Jolt/*>`, `RHI`, `Renderer`, `Scene`, `Editor` |
| **Level 1** | `Platform`, `RHI`, `Audio`, `Physics` | **`Platform`:** Monotonic `ProfilerFrameIndex` in `Application.cpp`, `GLFW_LIBRARY_TYPE=SHARED` when shared engine enabled. **`RHI`:** `RHICommandCounters` in `RHICommandBuffer`, `m_OwnsMemory` / `RHI_MemoryBlocks` hooks in `RHIBuffer`/`RHITexture`/`RHITransientResources`/`RHIMemoryManager`. **`Physics`:** `TrackedTempAllocator : public JPH::TempAllocator` reporting live/peak/malloc-fallback bytes into `MemoryTelemetryRegistry`. | `Renderer`, `Scene`, `UI`, `Editor` |
| **Level 2** | `Asset`, `Renderer`, `Animation`, `VFX`, `Project`, `UI2D`, `MaterialGraphCompiler`, `Plugin*` | **`Renderer`:** `IRenderGraphPassObserver` in `RenderGraph`, `RenderCommand` GL counters, `ViewRequest::ProfilerFrameIndex`, `ViewportDebugDrawSettings.hpp`, extended `RenderDiagnostics`, `RenderDebugLine::DepthTest`. **`Animation`/`VFX`:** `KITE_PROFILE_SCOPE` + `PoseEvalScratch`/`ParticlePool`/`VFXInstancePool` memory hooks. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor` |
| **Level 3** | `Scene`, `PhysicsDebug` | **`Scene`:** `Scene::GetPhaseTimings()` delta ingestion, `Scene/ECS` memory counters, `KITE_SCRIPT_BUILD_ID` profiler/precision flags, removal of obsolete `Kite_SetInputContext` hack. **`PhysicsDebug`:** Dual depth-tested & X-Ray line buckets supporting non-physics `RenderWorld::DebugLines` even when `PhysicsScene == nullptr`. | `<imgui.h>`, `Editor`, `SceneRendering`, `RHISceneRenderer.hpp` |
| **Level 4** | `SceneRendering`, `PluginServices` | **`SceneRendering`:** Decoupled `RenderService.hpp` (forward-declared `RHISceneRenderer`/`SceneRenderer`), thread-safe snapshot in `GetLastFrameDiagnostics()`, main-view-only `MaxGPUTimestampQueries = 512` pool + `FrameIndex` join, `RenderGraph` observer pass timing/counters (fixing `HiZGenerationPass` & `VisibilityBufferScenePass` bypasses), `SceneExtraction` debug line emitters (`Bounds`, `Lights`, `Probes`, disabled on secondary/PiP views), async `GL_TIMESTAMP` ring, RHI `GetPhysicsDebugLineCount()`. **Aggregator (`KiteEngine` SHARED):** Links Levels 0–4 via `/WHOLEARCHIVE` when `KITE_BUILD_SHARED_ENGINE=ON`. | `<imgui.h>`, `Editor` |
| **Level 5** | `UI`, `ScriptTooling`, `Cooker`, `Editor`, `Scripts`, `Runtime`, `Tests` | **Links `KiteEngine.lib` (`KITE_USE_ENGINE_DLL`) when `KITE_BUILD_SHARED_ENGINE=ON`:** `KiteScripts.dll` & per-project scripts link solely `KiteEngine.lib` (zero duplicate singletons, safe TLS inside `KiteEngine.dll`). **`UI` & `Editor`:** Retire `DebugPanel` -> `ProfilerPanel` (migrating all M27 physics telemetry & updating `Test_PhysicsParityAndLifecycle.cpp`), `ViewportDebugDrawSettings` toolbar/menu, clean UI GL calls routed via `Renderer`. **`Runtime`:** Built in isolated CMake tree (`-DKITE_BUILD_SHARED_ENGINE=OFF -DKITE_ENABLE_PROFILER=OFF`), verified via updated `verify_runtime_export.py`. | `RHISceneRenderer.hpp` / `SceneRenderer.hpp` (`m14_boundary_rules`), static `KiteCore` duplication inside `KiteScripts.dll` |

### Dual-Mode `KiteEngine.dll` Iron Laws (MSVC & `check_architecture.py` Compliance)

1. **Preserve Module-Level Static Targets for Governance & White-Box Tests:** All existing library targets (`KiteCore`, `KitePlatform`, `KiteRHI`, `KiteRenderer`, `KitePhysics`, `KiteScene`, `KiteSceneRendering`, etc.) remain `STATIC` targets in their module `CMakeLists.txt` files so [`check_architecture.py`](../../../scripts/check_architecture.py) enforces `allowed_target_links` identically and existing white-box `Tests/` targets continue linking internal symbols without breakage. When `KITE_BUILD_SHARED_ENGINE=ON`:
   - Levels 0–4 static targets compile with `PRIVATE KITE_BUILDING_ENGINE_DLL`.
   - A dedicated `KiteEngine SHARED` target links Levels 0–4 using MSVC `/WHOLEARCHIVE:<lib>` (ensuring all static translation units and `KITE_API` exports survive), links `glfw` (`SHARED`) and ThirdParty libs privately, exports `KITE_USE_ENGINE_DLL` via `INTERFACE` compile definitions, and copies `KiteEngine.dll` + `glfw3.dll` next to `KiteEditor.exe`, `KiteCooker.exe`, dev `KiteRuntime.exe`, and all Level-5 test/tool binaries (preventing `0xC0000135 STATUS_DLL_NOT_FOUND`).
   - Update [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) so **only Level-5 targets** (`UI`, `ScriptTooling`, `Cooker`, `KiteCooker`, `Editor`, `Scripts`, `Runtime`) may list `Kite::Engine` in `allowed_target_links` (zero relaxation across Levels 0–4).
   - Level-5 targets (`KiteUI`, `KiteScriptTooling`, `KiteCooker`, `KiteCookerLib`, `KiteEditor`, `KiteScripts`, `KiteRuntimeScripts`, and `KITE_SCRIPTS_SDK_LIBRARIES` in [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt#L143)) link **`Kite::Engine`** (`KiteEngine.lib`) instead of statically duplicating Levels 0–4 `.lib`s; delete `Kite_SetInputContext` from both [`ScriptsModule.cpp`](../../../Editor/src/Scripts/ScriptsModule.cpp#L13) and [`ScriptHotReloadManager.cpp`](../../../Engine/Scene/src/ScriptHotReloadManager.cpp#L380).
2. **Never Export Raw Static Data Members Across DLL Boundaries:** Every cross-DLL singleton or mutable global (`ProfilerSession::Get()`, `MemoryTelemetryRegistry::Get()`, `Log::EmitCore()`, `Log::EmitClient()`, `Input`, `JobSystem`, `PhysicsEngine`, `RenderService::Get()`) MUST be accessed strictly through `KITE_API` free functions or static member accessor functions—never `KITE_API static` member variables in headers—preventing MSVC `dllimport` data-symbol linkage errors and `C4251` issues.
3. **Non-Template `Log.hpp` Bridge:** [`Log.hpp`](../../../Engine/Core/include/Kite/Log.hpp#L24-L35) formats messages header-only via `spdlog::fmt_lib::format(...)` at the call site and calls `KITE_API void Log::EmitCore(LogLevel level, std::string_view message)` / `Log::EmitClient(...)`. Scripts inside `KiteScripts.dll` therefore write directly into the Editor's `ConsolePanel` logger instance without owning a separate `spdlog` registry.
4. **ThirdParty Isolation Across Level 5:**
   - `Jolt`: Zero includes in `UI`/`Editor`/`Scripts` (already verified); private inside `KiteEngine.dll`.
   - `GLFW`: Built with `GLFW_LIBRARY_TYPE=SHARED` when `KITE_BUILD_SHARED_ENGINE=ON` so `ImGuiLayer.cpp` and `SceneHierarchyPanel.cpp` share the single window/context table with `KiteEngine.dll`.
   - `glad`: Compile `glad` into `KiteEngine.dll` with `GLAD_GLAPI_EXPORT` + `GLAD_GLAPI_EXPORT_BUILD` (`GLAD_GLAPI_EXPORT` on `KITE_USE_ENGINE_DLL`), and wrap the raw GL calls in [`AssetThumbnailManager.cpp`](../../../Engine/UI/src/AssetThumbnailManager.cpp#L112) and [`VFXEditorPanel.cpp`](../../../Engine/UI/src/VFXEditorPanel.cpp#L154-L823) behind `Renderer` helpers so `UI` never invokes uninitialized GL pointers.
   - `NRI`: Exposed through `KiteEngine.dll` (`RHIDevice::Get().GetNRIHelper()`).
5. **Shipping Monolithic Static Contract Preserved:** [`RuntimeBuild.cpp`](../../../Editor/src/RuntimeBuild.cpp#L344-L347) configures isolated Shipping builds with `-DKITE_BUILD_SHARED_ENGINE=OFF -DKITE_ENABLE_PROFILER=OFF -DKITE_BUILD_EDITOR=OFF -DKITE_BUILD_TESTS=OFF -DKITE_BUILD_RUNTIME=ON`. `KITE_API` expands to empty, producing a single self-contained `KiteRuntime.exe` with zero `Kite*.dll` / `glfw3.dll` dependencies.

---

## 3. Architecture & Data-Flow Diagrams

### 3.1 Dual-Mode Linkage Topology (`Editor` Shared Engine vs `Shipping` Static Monolithic)

```mermaid
flowchart TB
    subgraph EditorMode ["Editor & Hot-Reload Build (KITE_BUILD_SHARED_ENGINE=ON)"]
        L04["Levels 0-4 Static Modules (KITE_BUILDING_ENGINE_DLL)"] -->|"/WHOLEARCHIVE"| DLL["KiteEngine.dll + glfw3.dll (Single Singletons, Safe TLS, Shared Profiler)"]
        DLL -->|"KiteEngine.lib (KITE_USE_ENGINE_DLL)"| L5["Level 5: KiteUI, KiteCooker, KiteEditor.exe"]
        DLL -->|"Links ONLY KiteEngine.lib"| ScriptsDLL["KiteScripts.dll & Project Scripts (Native KITE_PROFILE_SCOPE, Zero TLS Crash)"]
    end

    subgraph ShippingMode ["Shipping Export Build (KITE_BUILD_SHARED_ENGINE=OFF, KITE_ENABLE_PROFILER=OFF)"]
        ShipL04["Levels 0-5 + Static Project Scripts (KITE_API = empty)"] -->|"Static Link"| RuntimeEXE["KiteRuntime.exe (Single Monolithic EXE, Zero Kite/GLFW DLLs, Zero Profiler Symbols)"]
    end
```

### 3.2 Visual Diagnostics Telemetry & Unified Debug Draw Pipeline

```mermaid
flowchart TB
    subgraph Producers ["Engine, Worker & Script Telemetry Producers (Inside KiteEngine.dll)"]
        MainApp["Application Loop (Monotonic ProfilerFrameIndex)"] -->|"KITE_PROFILE_FRAME(idx)"| Session["ProfilerSession (240-Frame Ring Keyed by ProfilerFrameIndex)"]
        SPSCRings["Per-Thread Lock-Free SPSC Rings (Main + enkiTS + Scripts + Async Threads)"] -->|"Drain at EndFrame"| Session
        MemReg["MemoryTelemetryRegistry (PhysicalBacking vs LogicalBreakdown + TrackedTempAllocator)"] --> Session
        SimPhases["Scene::GetPhaseTimings Delta + M27 PhysicsStepTelemetry"] --> Session
        CmdGraph["RenderGraph::BeginPass Observer + RHICommandBuffer Counters (Main View Only)"] -->|"NRI Queries (512) / GL_TIMESTAMP"| RDiag["RenderFrameDiagnostics (Thread-Safe Snapshot)"]
        RDiag -->|"Join by Exact ProfilerFrameIndex (Zero Skew)"| Session
    end

    RDiag -->|"RenderService::GetLastFrameDiagnostics()"| ProfUI["UI::ProfilerPanel (Timeline, Flamegraph, Grouped Passes, Memory + M27 Physics)"]
    Session --> ProfUI
    Session --> Chrome["ExportChromeTraceJson (Perfetto)"]
    Session --> Scorecard["ExportSummaryJson (M26 C26-03 Headless Scorecard)"]
    RDiag --> Scorecard

    subgraph DebugOverlay ["Unified Viewport Debug Draw (Depth-Tested & X-Ray)"]
        DbgCfg["ViewportDebugDrawSettings (13 M27 Physics Flags + Bounds/Lights/Probes + Named Channels)"] -->|"Main View Only (OFF on PiP/Preview)"| Extract["SceneExtraction -> RenderWorld::DebugLines (DepthTest=true/false)"]
        Extract -->|"PhysicsScene Optional"| LineBuckets["RHIPhysicsDebugRenderer / GL PhysicsDebugRenderer (Dual Depth/X-Ray)"]
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.5`)

### 4.1 Dual-Mode `KiteEngine.dll` & Rendering/Diagnostics Seam Hardening (`C25-00A`, `C25-00B`)

- **Export Macro Header (`Engine/Core/include/Kite/Export.hpp`):**
  ```cpp
  #pragma once
  #if defined(_WIN32)
      #if defined(KITE_BUILDING_ENGINE_DLL)
          #define KITE_API __declspec(dllexport)
      #elif defined(KITE_USE_ENGINE_DLL)
          #define KITE_API __declspec(dllimport)
      #else
          #define KITE_API
      #endif
  #else
      #if defined(KITE_BUILDING_ENGINE_DLL)
          #define KITE_API __attribute__((visibility("default")))
      #else
          #define KITE_API
      #endif
  #endif
  ```
- **Non-Template Log Dispatch ([`Engine/Core/include/Kite/Log.hpp`](../../../Engine/Core/include/Kite/Log.hpp)):**
  - Introduce `enum class LogLevel : uint8_t { Trace, Info, Warn, Error, Critical };` and `KITE_API static void EmitCore(LogLevel, std::string_view)` / `KITE_API static void EmitClient(LogLevel, std::string_view)`.
  - `KITE_CORE_*` and `KITE_*` macros format header-only (`spdlog::fmt_lib::format(__VA_ARGS__)`) and call `EmitCore`/`EmitClient`, guaranteeing unified sink routing across `KiteEditor.exe` and `KiteScripts.dll`.
- **Decoupled [`RenderService.hpp`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp):**
  - Remove `#include <Kite/RHISceneRenderer.hpp>` and `#include <Kite/SceneRenderer.hpp>` from `RenderService.hpp`; `#include <Kite/ReflectionService.hpp>` directly and forward-declare `RHISceneRenderer`, `SceneRenderer`, `VertexArray`, and `Material`.
  - Publish an immutable `RenderFrameDiagnostics m_PublishedMainDiagnostics{};` guarded by `mutable std::mutex m_DiagnosticsMutex;` updated at the end of `RenderViewKind::Main` rendering so `GetLastFrameDiagnostics()` is race-free for M26 Async Render Thread.
  - Wire `RenderService::GetPhysicsDebugLineCount()` to `m_RHIRenderer->GetPhysicsDebugLineCount()` when active, instead of returning `0` on D3D12/Vulkan.
- **Centralized Command Counters ([`RHICommandBuffer.hpp`](../../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp)) & [`RenderCommand.hpp`](../../../Engine/Renderer/include/Kite/RenderCommand.hpp):**
  - Add `struct RHICommandCounters { uint32_t DrawCalls = 0; uint32_t IndirectDrawCalls = 0; uint32_t Dispatches = 0; uint64_t TrianglesSubmitted = 0; uint64_t PrimitivesSubmitted = 0; };`.
  - Increment counters inside `RHICommandBuffer::Draw`, `DrawIndexed`, `Dispatch`, `DrawIndirect`, `DrawIndexedIndirect`, `DispatchIndirect`, `DrawMeshTasks`, `RecordDrawIndirect`, `RecordDrawIndexedIndirect`, `DrawMeshTasksIndirect`, and `RecordDispatchIndirect` (reset in `Begin()`):
    - `Draw`: `DrawCalls += 1`, `PrimitivesSubmitted += (vertexNum / 3) * instanceNum`, `TrianglesSubmitted += (vertexNum / 3) * instanceNum`.
    - `DrawIndexed`: `DrawCalls += 1`, `PrimitivesSubmitted += (indexNum / 3) * instanceNum`, `TrianglesSubmitted += (indexNum / 3) * instanceNum`.
    - Indirect/MeshTask methods: `IndirectDrawCalls += 1` (or `Dispatches += 1` for `DispatchIndirect`); CPU `TrianglesSubmitted` is added explicitly by indirect passes when deterministic CPU submission metadata exists, never fabricated from `maxDrawNum`.
  - Add matching `RenderCommand::ResetCounters()` / `GetCounters()` for OpenGL.
- **Centralized Pass Observer ([`RenderGraph.hpp`](../../../Engine/Renderer/include/Kite/RenderGraph.hpp)) & Multi-View / Query Capacity:**
  - Define `class IRenderGraphPassObserver { virtual void OnGraphPassBegin(std::string_view passName, RHI::RHICommandBuffer& commands) = 0; virtual void OnGraphPassEnd(RHI::RHICommandBuffer& commands) = 0; };` invoked directly inside `RenderGraph::BeginPass()` and `RenderGraph::EndRecording()`.
  - Remove direct `graph.BeginPass` timestamp bypasses in [`HiZGenerationPass.cpp`](../../../Engine/SceneRendering/src/Passes/HiZGenerationPass.cpp#L372) and [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L814) (plus line `1055`).
  - Raise [`RHISceneRenderer::MaxGPUTimestampQueries`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L539) from `128` to **`512`** (`255` pass pairs/frame).
  - Add `uint64_t ProfilerFrameIndex = 0;` to [`ViewRequest`](../../../Engine/Renderer/include/Kite/ViewRequest.hpp#L66) and `RenderViewOverrides` (propagated from [`Application.cpp`](../../../Engine/Platform/src/Application.cpp#L198) through **both** [`EditorLayer.cpp`](../../../Editor/src/EditorLayer.cpp) and [`RuntimeLayer.cpp`](../../../Runtime/src/RuntimeLayer.cpp)); restrict `RHISceneRenderer` timestamp slot allocation and `m_PublishedMainDiagnostics` updates strictly to `viewKind == RenderViewKind::Main && !isSubCapture` so `CameraPiP` and asset previews never overwrite or starve main-view diagnostics.

### 4.2 Lock-Free SPSC CPU Scoped Profiler & `240`-Frame Ring Buffer (`C25-01`, `C25-02`)

- **Instrumentation Macros (`Engine/Core/include/Kite/Profiler.hpp`):**
  - `KITE_PROFILE_FRAME(frameIndex)` — marks main-thread frame boundary, links active `ProfilerFrameIndex`, drains all live and retired SPSC thread rings, and commits `ProfilerFrameSnapshot`.
  - `KITE_PROFILE_SCOPE(name)` / `KITE_PROFILE_SCOPE_CAT(name, category)` — RAII scope pushing `ProfileEvent` (`uint64_t StartNs, EndNs; const char* Name; const char* Category; uint32_t ThreadId; uint16_t Depth; uint16_t Flags;`) on exit using monotonic QPC / `std::chrono::steady_clock`.
  - `KITE_PROFILE_THREAD(name)` — binds thread label (auto-registered for `enkiTS` workers inside [`JobSystem.cpp`](../../../Engine/Core/src/JobSystem.cpp) via `TaskSchedulerConfig::profilerCallbacks.threadStart` / `threadStop`, and auto-registered lazily on first scope for any other engine/async thread).
  - `KITE_PROFILE_COUNTER(name, int64_t value)` — records numeric frame counter (`ProfileCounterSample`).
  - **Shipping Compile-Out (`KITE_ENABLE_PROFILER`):** Root CMake option defaulting to `ON` when `KITE_BUILD_EDITOR=ON` or `KITE_BUILD_TESTS=ON`, and `OFF` when both are `OFF` (Shipping Runtime). When `0`, all `KITE_PROFILE_*` macros expand to `((void)0)`. Verified by both an isolated `KITE_ENABLE_PROFILER=0` CTest TU and `KiteRuntime.map` symbol inspection in [`verify_runtime_export.py`](../../../scripts/verify_runtime_export.py).
- **Concurrency-Safe SPSC Thread Rings & Safe Retirement:**
  - Each registered thread owns a heap-allocated `ThreadProfileRing` (`8,192` `ProfileEvent` capacity, power-of-two mask):
    - Producer thread owns `alignas(64) std::atomic<uint32_t> WriteIndex{0}`; consumer (`EndFrame()` on main thread) owns `alignas(64) std::atomic<uint32_t> ReadIndex{0}` (`memory_order_acquire` / `release`).
    - When `WriteIndex - ReadIndex >= Capacity`, the producer drops the event and increments `std::atomic<uint64_t> DroppedEvents`—never blocking, never locking, and never allocating on the hot path.
    - When runtime capture is disabled (`!m_CaptureEnabled.load(std::memory_order_relaxed)`), scope entry/exit incurs only a single relaxed atomic load + branch (`< 50 ns`).
    - Because `thread_local` destructors execute inside `KiteEngine.dll` (never inside unloadable `KiteScripts.dll`), thread exit simply sets `Retired.store(true, std::memory_order_release)` so `EndFrame()` drains any remaining events before reclaiming the ring. In [`Application::~Application()`](../../../Engine/Platform/src/Application.cpp#L74-L108), `ProfilerSession::Get().Shutdown()` MUST execute **strictly after** `JobSystem::Shutdown()` so worker threads never write to a destroyed session.
- **`ProfilerSession` (`240`-Frame Ring, Phase Delta Ingestion & Dual JSON Export):**
  - `BeginFrame(uint64_t frameIndex)` / `EndFrame()` drains SPSC rings into `ProfilerFrameSnapshot` keyed by `ProfilerFrameIndex` in a `240`-entry ring buffer.
  - **Delta `SimulationPhaseTimings` Ingestion:** When capture is enabled, `Scene::EnablePhaseTimings(true)` is active. Rather than calling `Scene::ClearPhaseTimings()` (which would disrupt M22 metrics), `ProfilerSession` subtracts the previously observed cumulative [`SimulationPhaseTimings`](../../../Engine/Scene/include/Kite/ScenePhase.hpp#L26-L32) snapshot per active `Scene`, handling `0..N` fixed substeps per render frame cleanly, alongside M27 [`PhysicsStepTelemetry`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp#L52-L67).
  - `AttachGPUTimingFrame(const GPUTimingFrame& gpuFrame)`: matches `gpuFrame.FrameIndex` against the `240`-frame ring (`ProfilerFrameIndex`) and populates per-pass GPU durations onto the exact historical frame (zero CPU/GPU skew).
  - `ExportChromeTraceJson(const std::filesystem::path& outPath)`: emits standard Chrome Trace Event Format (`"traceEvents"` with `"ph":"X"`, `"ts"`, `"dur"`, `"pid":1`, `"tid"`, `"cat"`, `"M"` `thread_name`, `"C"` counters) loadable in `chrome://tracing` and Perfetto UI.
  - `ExportSummaryJson(const std::filesystem::path& outPath)`: emits a compact machine-readable JSON scorecard (`schemaVersion: 1`, `frameCount`, `cpuMainMs {p50,p95,p99,max}`, `cpuWorkerTotalMs`, `simulationPhaseMs`, `gpuFrameMs {p50,p95,p99,max}`, per-pass `gpuPasses[]`, `memoryPeakBytes`, `vramBudgetBytes`, `vramUsageBytes`, `transientAliasingRatio`) directly supporting headless M26 `C26-03` benchmarks.

### 4.3 `MemoryTelemetryRegistry` & Anti-Double-Count Accounting (`C25-03`)

- **Core Registry (`Engine/Core/include/Kite/MemoryTelemetry.hpp`):**
  - Distinguishes `enum class MemoryDomainKind : uint8_t { PhysicalBacking, LogicalBreakdown };` so UI/scorecard totals sum ONLY `PhysicalBacking` domains while displaying `LogicalBreakdown` sub-allocators underneath without double-counting:
    - **Built-in `PhysicalBacking` domains:** `Core`, `SceneECS`, `PhysicsTempAllocator`, `AnimationScratch`, `VFXPools`, `RHI_Buffers` (`RHIBuffer` with `m_OwnsMemory == true`), `RHI_Textures` (`RHITexture` with `m_OwnsMemory == true`), `RHI_MemoryBlocks` (`RHIMemoryManager::AllocateBufferGroup` chunks and `RHITransientResources::InitPlaced` backing blocks).
    - **Built-in `LogicalBreakdown` domains:** `UnifiedGeometryArena` (suballocated inside an owned `RHIBuffer`), `RHITransientUnaliased` (`NativeRequestedBytes`), `RHITransientAliased` (`AllocatedBackingBytes`).
    - **Extensible Custom Slots:** `uint32_t RegisterCustomDomain(std::string_view name, MemoryDomainKind kind)` for M28 `VPAGPool` and M30 `NavigationTiles`.
  - Exposes lock-free `RecordAlloc(domainId, uint64_t bytes)` / `RecordFree(domainId, uint64_t bytes)` / `SetGauge(domainId, uint64_t bytes)` updating `LiveBytes`, `PeakBytes`, and `AllocationCount` per domain, paired with `RHIMemoryManager::QueryVRAMInfo()` (`BudgetBytes`, `UsageBytes`).
- **Subsystem Hook Grounding:**
  - `Engine/RHI`: [`RHIBuffer.cpp`](../../../Engine/RHI/src/RHIBuffer.cpp#L178-L243) and [`RHITexture`](../../../Engine/RHI/include/Kite/RHI/RHITexture.hpp#L313) track allocation/free bytes ONLY when `m_OwnsMemory == true`; [`RHITransientResources::InitPlaced`](../../../Engine/RHI/src/RHITransientResources.cpp#L102-L163) and `RHIMemoryManager::AllocateBufferGroup` track placed backing blocks into `RHI_MemoryBlocks`. Transient aliasing metrics are read strictly from [`RHISceneRenderer::GetTransientDiagnostics()`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L463) (`NativeRequestedBytes`, `AllocatedBackingBytes`)—**never** calling `RHITransientResources::ProbeAliasing()` per frame.
  - `Engine/Physics`: Introduce `TrackedTempAllocator : public JPH::TempAllocator` in [`PhysicsScene.cpp`](../../../Engine/Physics/src/PhysicsScene.cpp#L91) wrapping `JPH::TempAllocatorImplWithMallocFallback`, tracking `CurrentBytes`, `PeakBytes`, and `MallocFallbackCount` atomically into `MemoryTelemetryRegistry` (`PhysicsTempAllocator`).
  - `Engine/Animation` & `Engine/VFX`: Publish live/peak capacities from `PoseEvalScratch` (`AnimationScratch`) and `ParticlePool` / `VFXInstancePool` (`VFXPools`).

### 4.4 Pass-Agnostic GPU Pass Timings, OpenGL Parity & `RenderDiagnostics` (`C25-04`, `C25-05`)

- **NRI Timestamp Writeback & `FrameIndex` Join ([`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L958-L1050)):**
  - Tag `GPUTimingSlot` and `GPUTimingFrame` with `uint64_t FrameIndex` (`ProfilerFrameIndex` from `ViewRequest`) and `RenderViewKind::Main`.
  - Pass timing starts/ends automatically inside `IRenderGraphPassObserver::OnGraphPassBegin` / `OnGraphPassEnd` (capturing `std::chrono::steady_clock` CPU time, `RHICommandBuffer` counter deltas, and NRI `CmdEndQuery` timestamps across all 512 query slots).
  - [`ConsumeReadyGPUTimestamps()`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L958-L1010) populates `GPUTimingFrame.Passes`, publishes `ResolvedGPUFrameIndex` + per-pass `GPUTimeMilliseconds`/`GPUValidity` onto the latest resolved diagnostics snapshot cleanly (distinguishing `FrameIndex` from `ResolvedGPUFrameIndex`), AND calls `ProfilerSession::Get().AttachGPUTimingFrame(...)` so the `240`-frame ring stores CPU and GPU metrics under the exact matching `FrameIndex`.
- **Non-Blocking OpenGL `GL_TIMESTAMP` Parity ([`SceneRenderer.cpp`](../../../Engine/SceneRendering/src/SceneRenderer.cpp#L183-L497)):**
  - Add a triple-buffered `GL_TIMESTAMP` ring (`3` frame slots, querying `GL_ARB_timer_query` support at init) instrumenting the **7 concrete OpenGL passes** (`ShadowMap`, `Opaque`, `Skinned`, `Skybox`, `Transparent`, `Particles`, `DebugLines`) plus `RenderCommand` counter deltas.
  - Never call blocking `glGetQueryObjectui64v(..., GL_QUERY_RESULT)` unless `GL_QUERY_RESULT_AVAILABLE` is true (`GL_TRUE`). Populate `RenderService`'s `m_GLDiagnostics` through the identical `RenderFrameDiagnostics` struct (`DiagnosticValidity::Unavailable` when unsupported).
- **Extended [`RenderDiagnostics.hpp`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp):**
  - `RenderPassDiagnostic`: add `std::string Group;`, `uint32_t IndirectDrawCalls = 0;`, `uint64_t TrianglesSubmitted = 0;`, `uint64_t TrianglesRendered = 0;`, `uint64_t PrimitivesSubmitted = 0;` (`TrianglesRendered` stays `0` / `DiagnosticValidity::Unavailable` unless GPU indirect counter readback or NRI `PIPELINE_STATISTICS` is enabled).
  - `RenderFrameDiagnostics`: add `uint64_t ResolvedGPUFrameIndex = 0;`, `uint64_t TotalTrianglesSubmitted = 0;`, `uint64_t TotalTrianglesRendered = 0;`, `uint64_t VRAMCommittedBytes = 0;`, `uint64_t VRAMBudgetBytes = 0;`, `uint64_t TransientUnaliasedBytes = 0;`, `uint64_t TransientAliasedBytes = 0;`, `float TransientAliasingRatio = 1.0f;`, plus rolling `120`-frame `FramePercentileStats` (`MinMs`, `P50Ms`, `P95Ms`, `P99Ms`, `MaxMs`) for CPU and GPU frame times.

### 4.5 `ProfilerPanel`, M27 Telemetry Migration & Unified Viewport Debug Draw (`C25-06`, `C25-07`)

- **Migrate [`DebugPanel`](../../../Engine/UI/include/Kite/DebugPanel.hpp) -> `ProfilerPanel` (`Engine/UI`):**
  - Retire ONLY the 7 legacy M01 fixture fields (`BoxPosition`, `SpherePosition`, `BoxVelocity`, `SphereVelocity`, `IsBoxActive`, `IsSphereActive`, `IsChaseCamera`).
  - Preserve **all 17 M27 Physics telemetry fields** (`PhysicsStepTimeMs`, `PhysicsTotalSteps`, `PhysicsManifoldCacheFullCount`, `PhysicsBodyPairCacheFullCount`, `PhysicsContactConstraintsFullCount`, `PhysicsCookedShapeRestores`, `PhysicsShapeCacheEntries`, `PhysicsShapeCacheHits`, `PhysicsShapeCacheMisses`, `PhysicsJobHighWaterMark`, `PhysicsActiveDebugDraws`, `PhysicsDeterministic`, `PhysicsDoublePrecision`, `PhysicsDebugToolsEnabled`, `TotalBodies`, `ActiveBodies`, plus new `PhysicsTempAllocatorCurrentBytes` / `PeakBytes` / `MallocFallbacks`) and migrate [`Test_PhysicsParityAndLifecycle.cpp`](../../../Tests/src/Test_PhysicsParityAndLifecycle.cpp#L10-L14) (`line 2967`) onto `ProfilerPanel.hpp` while keeping the `#if defined(JPH_NAMESPACE_BEGIN)` compile guard intact.
  - Render 4 cohesive views strictly via `ProfilerSession::Get()`, `MemoryTelemetryRegistry::Get()`, and `RenderService::Get().GetLastFrameDiagnostics()`:
    1. **Frame Timeline:** `240`-frame bar chart with `16.67 ms` (60 FPS) & `8.33 ms` (120 FPS) lines, click-to-inspect historical `ProfilerFrameIndex`, Pause/Resume capture, and "Export Chrome Trace (.json)" / "Export Scorecard (.json)".
    2. **CPU Flamegraph & Scope Tree:** Per-thread hierarchical timeline + table (Main, `enkiTS` workers, Scripts, async threads) showing inclusive/self ms, calls, `%` budget, and `DroppedEvents` warning badge.
    3. **GPU Pass Table:** Grouped pass breakdown (`Group`, `Pass Name`, `CPU ms`, `GPU ms`, `Validity`, `Draws`, `Indirect`, `Dispatches`, `Tris Submitted/Rendered`), `ResolvedGPUFrameIndex` indicator, and `EffectiveRouteReport`.
    4. **Memory, Physics & Subsystem Counters:** `PhysicalBacking` vs `LogicalBreakdown` tree, VRAM Budget/Usage bar, `TransientAliasingRatio`, `UnifiedGeometryArena`, M22 Significance Tiers, and the complete M27 Physics Profiler & Pool Health section.
- **Unified `ViewportDebugDrawSettings` & Depth-Tested/X-Ray `RenderWorld::DebugLines` (`C25-07`):**
  - Add `Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp` embedding Level-0 [`PhysicsDrawSettings`](../../../Engine/Core/include/Kite/PhysicsDrawSettings.hpp#L4-L18) (all 13 M27 physics flags, preserving the mutual exclusion between `DrawSleepState` and `DrawMaterialColors` from [`DebugPanel.cpp`](../../../Engine/UI/src/DebugPanel.cpp#L83-L88)), `bool ShowPhysicsDebug`, core scene flags (`ShowEntityBounds`, `ShowLightVolumes`, `ShowReflectionProbes`), and an extensible named channel registry (`SetChannelEnabled(std::string_view, bool)` / `IsChannelEnabled(...)`) for M24/M28/M29/M30/M31.
  - Attach `ViewportDebugDrawSettings` onto `SceneRenderSettings` / `SceneExtractionOptions` (defaulting all overlay flags OFF on `CameraPiP`, `AssetPreview`, `VFXPreview`, `AssemblyPreview`, and `Thumbnail`).
  - Add `bool DepthTest = true;` to [`RenderDebugLine`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L335-L339); split [`RHIPhysicsDebugRenderer`](../../../Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp) and [`PhysicsDebugRenderer`](../../../Engine/PhysicsDebug/include/Kite/PhysicsDebugRenderer.hpp) draws into depth-tested vs X-Ray (`DepthTest=false`) batches; and initialize/run the debug line renderer in [`RHISceneRenderer`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp#L309-L314) & [`SceneRenderer`](../../../Engine/SceneRendering/src/SceneRenderer.cpp#L74-L77) whenever `RenderWorld::DebugLines` or `ExtraDebugLines` is non-empty, even when `PhysicsScene == nullptr` or `enablePhysicsDebug == false`.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Shipping Export (`KITE_BUILD_SHARED_ENGINE=OFF`, `KITE_ENABLE_PROFILER=0`) | Single static `KiteRuntime.exe` with zero `Kite*.dll` / `glfw3.dll` imports; all `KITE_PROFILE_*` expand to `((void)0)`; `KiteRuntime.map` contains zero profiler/export symbols (verified by dedicated TU + `verify_runtime_export.py`). |
| `KiteScripts.dll` hot-reload (`FreeLibrary`) across 10+ cycles | Scripts link only `KiteEngine.lib`; all `thread_local` profiler rings live inside `KiteEngine.dll`; hot-reload completes with zero TLS crashes and shared `Log`/`Input`/`ProfilerSession` state. |
| `KITE_SCRIPT_BUILD_ID` mismatch (profiler/precision/debug flags differ) | Host rejects stale/mismatched script DLL cleanly with actionable diagnostic instead of corrupting memory. |
| Thread-local SPSC ring overflows or thread exits mid-frame | Producer drops excess events and increments `DroppedEvents` without blocking or allocating; exiting thread marks `Retired = true` so `EndFrame()` drains remaining events before freeing the ring. |
| `CameraPiP` or asset preview renders alongside `Main` viewport | Secondary views keep `ProfilerFrameIndex` / GPU timestamp slots strictly reserved for `RenderViewKind::Main`; secondary views never clobber `GetLastFrameDiagnostics()` or draw editor debug overlays unless explicitly enabled. |
| Frame exceeds 63 passes (up to 255) or overflows 512 queries | `MaxGPUTimestampQueries = 512` covers up to 255 pass pairs cleanly; excess passes beyond 255 still record valid CPU timings and counters while marking `GPUValidity = Unavailable` instead of failing rendering. |
| GPU readback completes 1–3 frames late or lacks `GL_ARB_timer_query` / VRAM query | `RenderFrameDiagnostics` tracks both `FrameIndex` and `ResolvedGPUFrameIndex`; `ProfilerSession::AttachGPUTimingFrame` joins exact historical frame; unsupported backends report `DiagnosticValidity::Unavailable` (`"N/A"` in UI) with zero blocking waits. |
| GPU-driven indirect / mesh-shader draw without `PIPELINE_STATISTICS` | Report `TrianglesSubmitted` from CPU metadata (or `0` when opaque indirect) and leave `TrianglesRendered = 0` (`Unavailable`) rather than fabricating post-cull counts. |
| Scene with zero `PhysicsScene` draws Entity Bounds, Light Volumes, or Probes | `RenderWorld::DebugLines` renders cleanly through both RHI (`D3D12`/`Vulkan`) and OpenGL line renderers independently of physics initialization, honoring per-line `DepthTest`. |
