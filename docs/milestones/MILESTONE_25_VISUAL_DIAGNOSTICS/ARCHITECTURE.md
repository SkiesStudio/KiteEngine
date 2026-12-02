# Milestone 25 — RHI-Only Core Architecture Overhaul, Visual Diagnostics, Profiling & Unified Debug Draw Architecture

**Status:** Proposed (`Phase 54.0`–`54.3` — `3` Release Waves / `9` Batches `M25-A0`..`M25-C3` / `27` Atomic Checkpoints `M25-A0.1`..`M25-C3.3`, covering `12` Canonical Requirements `C25-00A`..`C25-00E`, `C25-01`..`C25-07`, preserving traceability to historical identifiers `M25-01`..`M25-03`).

**Baseline:** Post-M22/M23/M27 codebase with clean-slate `Tests/` reset (152 legacy mixed-link executables retired to Git history so M25 establishes a zero-compromise build boundary with zero mixed static+DLL linkage). Key baseline files: [`CMakeLists.txt`](../../../CMakeLists.txt), `Engine/Core` ([`Engine/Core/CMakeLists.txt`](../../../Engine/Core/CMakeLists.txt)), [`Log.hpp`](../../../Engine/Core/include/Kite/Log.hpp), [`PhysicsDrawSettings.hpp`](../../../Engine/Core/include/Kite/PhysicsDrawSettings.hpp) (13 physics draw flags), [`JobSystem.cpp`](../../../Engine/Core/src/JobSystem.cpp) (`enkiTS`), [`Application.cpp`](../../../Engine/Platform/src/Application.cpp#L74-L120), [`ThirdParty/glfw/CMakeLists.txt`](../../../ThirdParty/glfw/CMakeLists.txt) (`GLFW_LIBRARY_TYPE`), [`Engine/RHI/src/RHIShader.cpp`](../../../Engine/RHI/src/RHIShader.cpp), [`Engine/RHI/src/RHISwitcher.cpp`](../../../Engine/RHI/src/RHISwitcher.cpp), [`RHIBuffer.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L210-L240) (`RHIMemoryManager::QueryVRAMInfo()`), [`RHICommandBuffer.hpp`](../../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp#L90-L125), [`RHITransientResources.hpp`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp#L62-L70), [`Engine/Renderer/CMakeLists.txt`](../../../Engine/Renderer/CMakeLists.txt), [`RenderDiagnostics.hpp`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp), [`RenderGraph.hpp`](../../../Engine/Renderer/include/Kite/RenderGraph.hpp#L51-L61), [`RenderTransientFrame.hpp`](../../../Engine/Renderer/include/Kite/RenderTransientFrame.hpp#L112-L122), [`ReflectionService.hpp`](../../../Engine/Renderer/include/Kite/ReflectionService.hpp#L103-L165), [`RenderWorld.hpp`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L335-L400), [`ViewContext.cpp`](../../../Engine/Renderer/src/ViewContext.cpp#L90-L630), [`ScenePhase.hpp`](../../../Engine/Scene/include/Kite/ScenePhase.hpp), [`Scene.hpp`](../../../Engine/Scene/include/Kite/Scene.hpp), [`ScriptModule.hpp`](../../../Engine/Scene/include/Kite/ScriptModule.hpp#L20-L37) (`KITE_SCRIPT_ABI_VERSION = 5`), [`ScriptHotReloadManager.cpp`](../../../Engine/Scene/src/ScriptHotReloadManager.cpp#L366-L385), [`PhysicsScene.hpp`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp#L52-L67), [`PhysicsScene.cpp`](../../../Engine/Physics/src/PhysicsScene.cpp#L88-L92), [`Engine/SceneRendering/CMakeLists.txt`](../../../Engine/SceneRendering/CMakeLists.txt), [`RenderService.hpp`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L6-L115), [`RHISceneRenderer.hpp`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L16-L596), [`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp), [`RHISceneRendererPasses.cpp`](../../../Engine/SceneRendering/src/RHISceneRendererPasses.cpp), [`PassShaderUtils.hpp`](../../../Engine/SceneRendering/src/Passes/PassShaderUtils.hpp), [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp), [`Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp`](../../../Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp), [`Engine/UI/include/Kite/DebugPanel.hpp`](../../../Engine/UI/include/Kite/DebugPanel.hpp), [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt), [`Editor/src/EditorLayer.hpp`](../../../Editor/src/EditorLayer.hpp#L5-L26), [`RuntimeBuild.cpp`](../../../Editor/src/RuntimeBuild.cpp#L344-L347), [`Runtime/CMakeLists.txt`](../../../Runtime/CMakeLists.txt), [`ScriptCompiler.cpp`](../../../Engine/ScriptTooling/src/ScriptCompiler.cpp#L301-L321), [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json), [`scripts/check_architecture.py`](../../../scripts/check_architecture.py), and [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py).

**Scheduling & Handoffs:** Executes **first**, ahead of [**M26 (Reflection, Editor/UI Decomposition & Data-Oriented PluginServices)**](../MILESTONE_26_REFLECTION_EDITOR_PLUGIN_REFACTOR/PLAN.md), **M28 Nanite**, **M24 Advanced Scene Rendering**, **M29 Virtual Shadow Maps**, and [**M30 Performance Rollout**](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), so 100% RHI-native rendering (D3D12 + Vulkan), `OBJECT` -> `KiteEngine.dll` hot-reload boundaries, `IDxcIncludeHandler` shader hot-reload, deterministic `EngineSubsystems` lifecycle, zero-skew CPU/GPU/VRAM profiling, and unified debug draw directly accelerate all subsequent milestones and feed `C30-03`. Navigation ([`M31`](../MILESTONE_31_NAVIGATION/PLAN.md)) and Unified Wind ([`M32`](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md)) execute **post-M30 Rollout** alongside `Plugins/AI` and `Plugins/Weather`, plugging into M25's `MemoryTelemetryRegistry` and `ViewportDebugDrawSettings` overlay registry.
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture Principles, Engine Lineage & Baseline Gaps Resolved

### 1.1 Real-World Engine Architectural Alignment
M25 aligns KiteEngine with proven production engine architectures across all core axes:
- **100% RHI-Native Graphics Stack — Unreal Engine 5:** Completely purge legacy OpenGL 4.x compatibility (`glad`, `SceneRenderer`, `GLSkeletalMeshAdapter`, `GLVFXCompatibilityAdapter`, GL `PhysicsDebugRenderer`, `imgui_impl_opengl3`, legacy `.vert`/`.frag` GLSL), leaving D3D12 and Vulkan 1.3 through NVIDIA NRI as the sole, clean rendering foundation. `Engine/Renderer` becomes 100% API-agnostic.
- **Build & Binary Topology — Unreal Engine 5 Dual-Mode + Flax/Wicked Unified Core DLL + Godot GDExtension Host Isolation:**
  - *UE5 Dual-Mode:* Shared DLL (`KiteEngine.dll`) in Editor/Dev/Scripts for instant script hot-reload and unified singletons; Monolithic Static single `.exe` (`KiteRuntime.exe`) in Shipping for `/OPT:REF` dead-stripping and zero external Engine/GLFW DLLs.
  - *Flax / Wicked Unified Core DLL:* All 18 internal L0–L4 modules compile as strict CMake `OBJECT` libraries bundled `PRIVATE` into **one** `KiteEngine.dll` (`Engine/EngineBundle`) behind a single `KITE_API` macro — zero `/WHOLEARCHIVE` hack and zero 18-DLL fragmentation.
  - *Godot GDExtension-style Opaque C-ABI Plugin Host:* `KiteRuntimeHost.dll` / `KiteEditorHost.dll` stay outside `KiteEngine.dll` (`KitePluginServices` lives in Level 5), so `KiteEngine.dll` carries zero dependency on plugin host gateways.
- **Shader VFS & Subsystem Lifecycle — Unreal Shader VFS + `UEngineSubsystem` DAG:**
  - Replace ~79 CMake `string(REPLACE)`/`configure_file` shader-pasting lines with `RHIShaderIncludeHandler : public IDxcIncludeHandler` + `RHIShaderLibrary` enabling live Editor shader hot-reload and `.kiteshader` / `Data.kitepak` Shipping loading.
  - Promote `Application::RegisterService` into `EngineSubsystemRegistry` (`IEngineSubsystem`) with an explicit initialization DAG and reverse-order deterministic shutdown across all global singletons.
- **CPU/GPU/Memory/Debug Draw — Tracy / Unreal Insights + Frostbite FrameGraph + Unreal LLM + ShowFlags:** Lock-free SPSC rings + hot-reload-safe string interning + `IRenderGraphPassObserver` + `PhysicalBacking` vs `LogicalBreakdown` memory domains + dual DepthTest/X-Ray `ViewportDebugDrawSettings`.

### 1.2 Concrete Baseline Gaps Resolved
Audit of the post-M27 codebase identified **11 concrete architectural and diagnostics gaps** resolved directly in M25 (Wave 0 hardens graphics, build, shader VFS, subsystem lifecycle, and renderer seams before Waves 1–2 layer telemetry and UI on top):

1. **Purge Legacy OpenGL Compatibility for a 100% RHI-Native Engine (`C25-00A`):**
   - *Baseline reality:* [`CMakeLists.txt`](../../../CMakeLists.txt#L15) maintains `KITE_ENABLE_GL_COMPATIBILITY`, pulling `ThirdParty/glad`, `imgui_impl_opengl3.cpp`, raw `gl*` calls in [`AssetThumbnailManager.cpp`](../../../Engine/UI/src/AssetThumbnailManager.cpp#L112) and [`VFXEditorPanel.cpp`](../../../Engine/UI/src/VFXEditorPanel.cpp#L92-L825), legacy GL classes in `Engine/Renderer` (`VertexArray`, `Framebuffer`, `ShadowMap`, `Shader.cpp`, `RenderCommand.cpp`), [`SceneRenderer.cpp`](../../../Engine/SceneRendering/src/SceneRenderer.cpp) + GL adapters, GL [`PhysicsDebugRenderer`](../../../Engine/PhysicsDebug/include/Kite/PhysicsDebugRenderer.hpp), and 7 GL includes in [`EditorLayer.hpp`](../../../Editor/src/EditorLayer.hpp#L5-L26). Keeping OpenGL doubles maintenance across M25 (`GLAD_GLAPI_EXPORT`, `GL_TIMESTAMP`, dual debug-line renderers) and blocks M28/M29 agility.
   - *M25 Wave 0 (`M25-A0`) Resolution:* Remove `KITE_ENABLE_GL_COMPATIBILITY`, `ThirdParty/glad`, all OpenGL renderer/adapter/debug-draw/shader files, `imgui_impl_opengl3.cpp`, and `GraphicsAPI::OpenGL` paths completely. Migrate UI thumbnail/VFX preview grid paths cleanly to RHI / `RenderService` / ImGui draw lists.

2. **Eliminate Static Engine Duplication & Mixed-Linkage via `OBJECT` -> `Kite::Engine` (`C25-00B`):**
   - *Baseline reality:* `Engine/Core`..`Engine/SceneRendering` build as static `.lib`s and link into `KiteScripts.dll` / Level 5, duplicating singletons (`Log`, `Input`, `JobSystem`, `PhysicsEngine`, future `ProfilerSession`) and risking `FreeLibrary` TLS teardown crashes.
   - *M25 Wave 0 (`M25-A1`) Resolution:* Convert all 18 Levels 0–4 modules into CMake `OBJECT` libraries (`PRIVATE KITE_BUILDING_ENGINE_DLL` when shared) bundled `PRIVATE` into [`Engine/EngineBundle`](../../../Engine/EngineBundle/CMakeLists.txt) (`KiteEngine` / `Kite::Engine`): **`SHARED`** (`KiteEngine.dll`) for Editor/Scripts/Dev Runtime/Tests (`INTERFACE KITE_USE_ENGINE_DLL`), **`STATIC`** (`KiteEngine.lib`) for Shipping `KiteRuntime.exe` (`-DKITE_BUILD_SHARED_ENGINE=OFF -DKITE_ENABLE_PROFILER=OFF`). Move `KitePluginServices` to Level 5 so `KiteEngine.dll` never depends on `KiteRuntimeHost.dll`. Zero `/WHOLEARCHIVE`, zero mixed static+DLL linkage.

3. **Replace CMake Shader String-Pasting with `IDxcIncludeHandler` VFS & Hot-Reload (`C25-00C`):**
   - *Baseline reality:* [`Engine/SceneRendering/CMakeLists.txt`](../../../Engine/SceneRendering/CMakeLists.txt#L1-L163) (65 occurrences) and [`Engine/Renderer/CMakeLists.txt`](../../../Engine/Renderer/CMakeLists.txt#L1-L75) (14 occurrences) manually expand `#include "*.hlsli"` using `string(REPLACE)` + `configure_file` into 15 generated C++ headers, forcing CMake reconfigures and massive C++ rebuilds whenever an `.hlsli` changes, and preventing runtime shader hot-reload.
   - *M25 Wave 0 (`M25-A2.1`..`A2.2`) Resolution:* Implement `RHIShaderIncludeHandler : public IDxcIncludeHandler` + `RHIShaderLibrary` in [`Engine/RHI/src/RHIShader.cpp`](../../../Engine/RHI/src/RHIShader.cpp) reading directly from `Engine/Resources/Shaders/` in Editor/Dev (with include-graph hashing + live `RHIPipelineCache` invalidation) and from cooked `.kiteshader` / `Data.kitepak` in Shipping; delete all 79 `string(REPLACE)`/`configure_file` shader steps and 15 `*Source.hpp.in` templates.

4. **Replace Implicit Singleton Init/Teardown Ordering with `EngineSubsystemRegistry` (`C25-00D`):**
   - *Baseline reality:* The engine holds 14 global `::Get()` singletons across RHI/Platform/Animation/Physics/Scene/SceneRendering with implicit initialization and fragile manual teardown ordering in [`Application::~Application()`](../../../Engine/Platform/src/Application.cpp#L74-L108).
   - *M25 Wave 0 (`M25-A2.3`..`A2.4`) Resolution:* Promote [`Application::RegisterService`](../../../Engine/Platform/src/Application.cpp#L110) into `EngineSubsystemRegistry` (`IEngineSubsystem`), registering core/RHI/Rendering/Scene subsystems in an explicit dependency order with guaranteed reverse-order `OnShutdown()` (ensuring e.g. `ProfilerSession` always shuts down strictly after `JobSystem`).

5. **Sever Transitive Concrete Renderer Header Coupling in `RenderService.hpp` (`C25-00E`):**
   - *Baseline reality:* [`RenderService.hpp`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp#L6-L7) `#include`s concrete `RHISceneRenderer.hpp` (and former `SceneRenderer.hpp`), violating the spirit of `m14_boundary_rules` and forcing transitive rebuilds of `EditorLayer.cpp` and UI panels.
   - *M25 Wave 0 (`M25-A3.1`) Resolution:* Include `<Kite/ReflectionService.hpp>`, forward-declare `RHISceneRenderer` in `RenderService.hpp`, and move concrete includes strictly into `RenderService.cpp`.

6. **Unify `ProfilerFrameIndex` & Isolate Multi-View Diagnostics and Timestamp Slots (`C25-00E`, `C25-04`):**
   - *Baseline reality:* [`ViewContext::m_FrameIndex`](../../../Engine/Renderer/src/ViewContext.cpp#L90-L630) resets on viewport resize/retarget, and secondary views (`CameraPiP`, asset previews) clobber `RHISceneRenderer::GetDiagnostics()` and steal slots from `m_GPUTimestampSlots`.
   - *M25 Wave 0 (`M25-A3.2`) Resolution:* Add monotonic `uint64_t ProfilerFrameIndex = 0;` onto `ViewRequest` / `RenderViewOverrides` (`Application` -> `EditorLayer` & `RuntimeLayer`), isolate main-view diagnostics, and gate timestamp slot acquisition strictly to `viewKind == RenderViewKind::Main && !isSubCapture`.

7. **Expand Timestamp Query Budget & Eliminate Direct `RenderGraph::BeginPass` Bypasses (`C25-00E`, `C25-04`):**
   - *Baseline reality:* `MaxGPUTimestampQueries = 128` leaves only 63 pass pairs while 71 `BeginPass(` sites already exist; `HiZGenerationPass.cpp:372` and `VisibilityBufferScenePass.cpp:814,1055` bypass `PassRecorder::BeginPass`.
   - *M25 Wave 0 (`M25-A3.2`..`A3.3`) Resolution:* Raise `MaxGPUTimestampQueries` to **`512`** (`255` pass pairs/frame), add `IRenderGraphPassObserver` directly inside `RenderGraph::BeginPass`/`EndRecording`, and remove the two direct bypasses so 100% of current and future passes are timed centrally.

8. **Automate Per-Pass `DrawCalls`, `Dispatches`, and `TrianglesSubmitted` via `RHICommandBuffer` (`C25-00E`, `C25-05`):**
   - Maintain `RHICommandCounters` directly inside [`RHICommandBuffer`](../../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp#L90-L125) (covering `Draw*`, `DrawIndexed*`, `DrawMeshTasks*`, `Dispatch*`, and indirect calls) and snapshot deltas inside `IRenderGraphPassObserver` automatically with zero per-pass boilerplate.

9. **Thread-Safe `RenderService::GetLastFrameDiagnostics()` & RHI `GetPhysicsDebugLineCount()` (`C25-00E`):**
   - Publish immutable `RenderFrameDiagnostics` behind `mutable std::mutex m_DiagnosticsMutex;` at main-view completion (ready for M30 Async Render Thread) and wire `RHISceneRenderer::GetPhysicsDebugLineCount()` cleanly.

10. **Grounded VRAM, Aliasing, `TrianglesSubmitted` vs `TrianglesRendered` & M30 Scorecard (`C25-02`, `C25-03`, `C25-05`):**
    - `MemoryTelemetryRegistry` separates `PhysicalBacking` (`m_OwnsMemory == true`, `RHI_MemoryBlocks`, `TrackedTempAllocator`, `SceneECS`, `AnimationScratch`, `VFXPools`) from `LogicalBreakdown` (`UnifiedGeometryArena`, `RHITransientUnaliased`/`Aliased` from `RHISceneRenderer::GetTransientDiagnostics()` — never `ProbeAliasing()` per-frame).
    - Separate `TrianglesSubmitted` vs `TrianglesRendered` (`Unavailable` without GPU indirect readback or NRI `PIPELINE_STATISTICS`); add `ExportChromeTraceJson()` and `ExportSummaryJson()` for M30 `C30-03`.

11. **Complete M27 Physics Migration, Non-Physics `DebugLines` Decoupling & Shipping Export Gate (`C25-01`, `C25-06`, `C25-07`):**
    - Retire ONLY the 7 legacy M01 fields from `DebugPanel.hpp`; migrate all **17 M27 physics telemetry fields**, `TrackedTempAllocator` stats, and all **13 `PhysicsDrawSettings` toggles** into `ProfilerPanel` and `ViewportDebugDrawSettings` (Jolt-free compile guard validated in `KiteRenderDiagnosticsTests`).
    - Add `bool DepthTest = true;` to `RenderDebugLine` with dual depth-tested & X-Ray buckets in `RHIPhysicsDebugRenderer` (100% RHI D3D12/Vulkan), decoupled from `PhysicsScene != nullptr`.
    - Extend `verify_runtime_export.py` to assert zero `KiteEngine.dll`/`glfw3.dll` imports and zero `ProfilerSession` / `ExportChromeTraceJson` symbols in `KiteRuntime.map`.

---

## 2. Layered Module Ownership & Clean-Slate `OBJECT` -> `Kite::Engine` Linkage Topology

| Layer | Module(s) | Owns in M25 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | `Export.hpp` (`KITE_API`), `EngineSubsystemRegistry` (`IEngineSubsystem` base), non-template `Log::EmitCore`/`EmitClient`, lock-free SPSC `Profiler.hpp/.cpp` (`240`-frame ring, `InternName()` pool, `ExportChromeTraceJson`, `ExportSummaryJson`, `KITE_ENABLE_PROFILER`), `MemoryTelemetry.hpp/.cpp`, `enkiTS` `profilerCallbacks`. | `<imgui.h>`, `<Jolt/*>`, `glad`, `RHI`, `Renderer`, `Scene`, `Editor`, `Kite::Engine` |
| **Level 1** | `Platform`, `RHI`, `Audio`, `Physics` (`OBJECT`) | **`Platform`:** `EngineSubsystemRegistry` wiring in `Application`, monotonic `ProfilerFrameIndex`, `GLFW_LIBRARY_TYPE=SHARED`, removal of `GraphicsAPI::OpenGL`. **`RHI`:** `RHIShaderIncludeHandler` (`IDxcIncludeHandler`) + `RHIShaderLibrary`, `RHICommandCounters`, `m_OwnsMemory`/`RHI_MemoryBlocks` hooks, removal of `KITE_ENABLE_GL_COMPATIBILITY`. **`Physics`:** `TrackedTempAllocator : public JPH::TempAllocator`. | `Renderer`, `Scene`, `UI`, `Editor`, `glad`, `Kite::Engine` |
| **Level 2** | `Asset`, `Renderer`, `Animation`, `VFX`, `Project`, `UI2D`, `MaterialGraphCompiler`, `Plugin`, `PluginRuntime` (`OBJECT`) | **`Renderer`:** 100% API-agnostic (all GL classes deleted); `IRenderGraphPassObserver`, `ViewRequest::ProfilerFrameIndex`, `ViewportDebugDrawSettings.hpp`, extended `RenderDiagnostics`, `RenderDebugLine::DepthTest`. **`Animation`/`VFX`:** `KITE_PROFILE_SCOPE` + `PoseEvalScratch`/`ParticlePool`/`VFXInstancePool` memory hooks. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor`, `glad`, OpenGL headers, `Kite::Engine` |
| **Level 3** | `Scene`, `PhysicsDebug` (`OBJECT`) | **`Scene`:** `Scene::GetPhaseTimings()` delta ingestion, `Scene/ECS` memory counters, `KITE_SCRIPT_BUILD_ID` profiler/precision flags, removal of `Kite_SetInputContext`. **`PhysicsDebug`:** RHI-only `RHIPhysicsDebugRenderer` dual depth-tested & X-Ray line buckets supporting non-physics `RenderWorld::DebugLines` even when `PhysicsScene == nullptr` (GL `PhysicsDebugRenderer` removed). | `<imgui.h>`, `Editor`, `SceneRendering`, `RHISceneRenderer.hpp`, `glad`, OpenGL, `Kite::Engine` |
| **Level 4** | `SceneRendering` (`OBJECT`) | **`SceneRendering`:** Shader loading via `RHIShaderLibrary` (79 CMake `string(REPLACE)` & 15 `.hpp.in` deleted) + live shader hot-reload invalidation, decoupled `RenderService.hpp`, thread-safe diagnostics snapshot, main-view-only `MaxGPUTimestampQueries = 512` + `FrameIndex` join, `RenderGraph` observer timing/counters (fixing `HiZGenerationPass` & `VisibilityBufferScenePass` bypasses), `SceneExtraction` debug emitters, RHI `GetPhysicsDebugLineCount()`. (GL `SceneRenderer`/adapters deleted.) | `<imgui.h>`, `Editor`, `glad`, `SceneRenderer.hpp`, `Kite::Engine` |
| **Level 4 Bundle** | `EngineBundle` (`KiteEngine` / `Kite::Engine` `SHARED` or `STATIC`) | Links the 18 L0–L4 `OBJECT` modules `PRIVATE` literally (zero `$<...>` / `foreach`, zero `/WHOLEARCHIVE`) + private ThirdParty libs (`Jolt`, `NRI`, `spdlog::spdlog`, `enkiTS`, `KiteLZ4`, `KiteBCnDecode`, `KiteMeshOptimizer`). Exports `INTERFACE KITE_USE_ENGINE_DLL` when `KITE_BUILD_SHARED_ENGINE=ON`, and `PUBLIC` include dirs + `NRI_ENABLE_AGILITY_SDK_SUPPORT=1` + `KITE_ENABLE_PROFILER`. | `glad`, `PluginServices`, `KiteRuntimeHost`, `UI`, `Editor` |
| **Level 5** | `UI`, `ScriptTooling`, `Cooker`, `KiteCooker`, `PluginServices`, `Editor`, `Scripts`, `Runtime` (`KiteRuntimePlayer` + `KiteRuntimeScripts`), `Tests` | **Links SOLELY `Kite::Engine`** (+ `Kite::RuntimeHost` for `PluginServices`/`Editor`/`Runtime`): **`KiteScripts.dll` & project scripts** share singletons & TLS inside `KiteEngine.dll`. **`KiteRuntimePlayer`** uses `Kite::Engine` uniformly in Dev (`SHARED`) & Shipping (`STATIC`). **`UI` & `Editor`:** `DebugPanel` -> `ProfilerPanel`, `ViewportDebugDrawSettings` toolbar/menu, zero `imgui_impl_opengl3` / raw GL calls. **`Tests`:** Clean-slate suites (`EngineHostBoundaryTests`, `ProfilerCoreTests`, `RenderDiagnosticsTests`, `ArchitectureBoundaryChecks`) linking solely `Kite::Engine`. | Direct links to L0–L4 targets, `RHISceneRenderer.hpp`, `glad`, OpenGL, static `KiteCore` duplication inside `KiteScripts.dll` |

### Clean-Slate Dual-Mode `Kite::Engine` & RHI-Only Iron Laws

1. **18 `OBJECT` Modules -> 1 `EngineBundle` (`Kite::Engine`) — Zero Mixed Linkage & Zero `/WHOLEARCHIVE`:**
   - All 18 internal L0–L4 targets use `add_library(Kite<Module> OBJECT ...)` with `PRIVATE KITE_BUILDING_ENGINE_DLL` (when shared) while preserving PCH and strict inter-module edges for [`scripts/check_architecture.py`](../../../scripts/check_architecture.py).
   - [`Engine/EngineBundle/CMakeLists.txt`](../../../Engine/EngineBundle/CMakeLists.txt) defines `KiteEngine` (`Kite::Engine` alias): `SHARED` (`KiteEngine.dll` + `INTERFACE KITE_USE_ENGINE_DLL`) when `KITE_BUILD_SHARED_ENGINE=ON`, `STATIC` (`KiteEngine.lib`, `KITE_API` empty) when `OFF`.
   - **Critical CMake Rule:** The 18 L0–L4 `OBJECT` modules MUST be linked **`PRIVATE`** (never `PUBLIC`/`INTERFACE`) into `KiteEngine` with literal target names (zero `$<...>`, zero `foreach`, zero `/WHOLEARCHIVE`), so `check_architecture.py` passes with 0 `CoverageError`s and CMake never leaks `$<TARGET_OBJECTS:...>` into Level-5 consumers.
2. **100% RHI-Only & `KitePluginServices` Outside `KiteEngine.dll`:**
   - No `glad`, no `imgui_impl_opengl3.cpp`, and no OpenGL backend survive anywhere in the build tree; D3D12 + Vulkan (via NRI) + `glfw3.dll` (windowing only, `GLFW_LIBRARY_TYPE=SHARED` when shared) form the complete graphics/platform base.
   - `KitePluginServices` sits at Level 5 (`PUBLIC Kite::Engine Kite::RuntimeHost`), keeping `KiteEngine.dll` completely free of `KiteRuntimeHost.dll`.
3. **Pure Level-5 Consumers & `cmake/KiteRuntimeStaging.cmake`:**
   - All Level-5 targets (`KiteUI`, `KiteScriptTooling`, `KiteCookerLib`, `KiteCooker`, `KitePluginServices`, `KiteEditor`, `KiteRuntimePlayer` Dev & Shipping, `KiteScripts`, `KiteRuntimeScripts`, `KITE_SCRIPTS_SDK_LIBRARIES`, and all `Tests/`) link **`Kite::Engine`** using literal `target_link_libraries` (zero mixed static+DLL linkage).
   - [`cmake/KiteRuntimeStaging.cmake`](../../../cmake/KiteRuntimeStaging.cmake) provides `kite_stage_runtime_dlls(<target> [WITH_DXC] [WITH_PLUGIN_HOSTS])` to copy `KiteEngine.dll`, `glfw3.dll`, and optional DXC / PluginHost DLLs next to binaries.
4. **Demand-Driven `KITE_API`, Accessor-Only Singletons, CRT & EnTT Guardrails:**
   - Export ONLY cross-DLL APIs (`KiteEngine.dll` <-> Level-5 / `KiteScripts.dll`); prefer method/free-function `KITE_API` on STL-heavy or non-copyable classes (`std::mutex`, `std::unique_ptr`) to avoid MSVC `C4251`/`C4275`.
   - Singletons/globals accessed strictly via `KITE_API` functions (`Log::EmitCore`/`EmitClient`, `ProfilerSession::Get()`, `MemoryTelemetryRegistry::Get()`, `RenderService::Get()`, `EngineSubsystemRegistry`), never exported static fields.
   - Dynamic MSVC CRT (`/MD` / `/MDd`) consistent across all binaries; ban `entt::type_index` across DLL boundaries (`entt::registry` uses constexpr `__FUNCSIG__` `type_hash`).
5. **Shipping Monolithic Static Contract Preserved:** [`RuntimeBuild.cpp`](../../../Editor/src/RuntimeBuild.cpp#L344-L347) configures isolated Shipping builds with `-DKITE_BUILD_SHARED_ENGINE=OFF -DKITE_ENABLE_PROFILER=OFF -DKITE_BUILD_EDITOR=OFF -DKITE_BUILD_TESTS=OFF -DKITE_BUILD_RUNTIME=ON`, producing one static `KiteRuntime.exe` with zero `Kite*.dll` / `glfw3.dll` dependencies and zero profiler symbols.

---

## 3. Architecture & Data-Flow Diagrams

### 3.1 Clean-Slate Dual-Mode Linkage Topology (100% RHI, Zero OpenGL, Zero Mixed-Link)

```mermaid
flowchart TB
    subgraph L04 ["18 Internal Engine Modules (Levels 0-4 CMake OBJECT Libraries, Zero OpenGL/glad)"]
        OBJ["Core, SceneData, Platform, RHI (DXC VFS), Audio, Physics, Asset, Renderer (API-Agnostic), Animation, VFX, Project, UI2D, MaterialGraphCompiler, Plugin, PluginRuntime, Scene, PhysicsDebug (RHI), SceneRendering"]
    end

    subgraph DevShared ["Dev / Editor / Scripts / Tests (KITE_BUILD_SHARED_ENGINE=ON)"]
        OBJ -->|"PRIVATE (KITE_BUILDING_ENGINE_DLL)"| EngineDLL["KiteEngine.dll + glfw3.dll (Single Subsystems, Safe TLS, Shared Profiler)"]
        EngineDLL -->|"KiteEngine.lib (KITE_USE_ENGINE_DLL)"| L5["Level 5: KiteUI, KiteCooker, KiteScriptTooling, KitePluginServices (+RuntimeHost.dll), KiteEditor.exe, Dev KiteRuntime.exe"]
        EngineDLL -->|"Links ONLY KiteEngine.lib"| ScriptsDLL["KiteScripts.dll & Project Scripts (Native KITE_PROFILE_SCOPE, Zero TLS Crash)"]
        EngineDLL -->|"Links ONLY KiteEngine.lib"| CleanTests["Clean-Slate Tests/: EngineHostBoundaryTests, ProfilerCoreTests, RenderDiagnosticsTests"]
    end

    subgraph ShippingStatic ["Shipping Export Build (KITE_BUILD_SHARED_ENGINE=OFF, KITE_ENABLE_PROFILER=OFF)"]
        OBJ -->|"PRIVATE (KITE_API = empty)"| EngineLib["KiteEngine.lib (STATIC)"]
        EngineLib -->|"Static Link + /OPT:REF"| RuntimeEXE["KiteRuntime.exe (Single Monolithic EXE, Zero Kite/GLFW DLLs, Zero Profiler Symbols)"]
    end
```

### 3.2 Visual Diagnostics Telemetry, Shader VFS & Unified Debug Draw Pipeline

```mermaid
flowchart TB
    subgraph CoreInfra ["EngineSubsystems DAG + DXC Shader VFS"]
        DAG["EngineSubsystemRegistry (Ordered Init -> Reverse Teardown: JobSystem before ProfilerSession)"]
        VFS["RHIShaderIncludeHandler (Editor: Engine/Resources/Shaders/*.hlsl/*.hlsli | Shipping: .kiteshader/KTPK)"] -->|"Hot-Reload Invalidate"| Cache["RHIPipelineCache"]
    end

    subgraph Producers ["Engine, Worker & Script Telemetry Producers (Inside KiteEngine.dll)"]
        MainApp["Application Loop (Monotonic ProfilerFrameIndex)"] -->|"KITE_PROFILE_FRAME(idx)"| Session["ProfilerSession (240-Frame Ring + InternName String Pool)"]
        SPSCRings["Per-Thread Lock-Free SPSC Rings (Main + enkiTS + Scripts + Async Threads)"] -->|"Drain at EndFrame"| Session
        MemReg["MemoryTelemetryRegistry (PhysicalBacking vs LogicalBreakdown + TrackedTempAllocator)"] --> Session
        SimPhases["Scene::GetPhaseTimings Delta + M27 PhysicsStepTelemetry"] --> Session
        CmdGraph["RenderGraph::BeginPass Observer + RHICommandBuffer Counters (Main View Only)"] -->|"NRI Queries (512 on D3D12/Vulkan)"| RDiag["RenderFrameDiagnostics (Thread-Safe Snapshot)"]
        RDiag -->|"Join by Exact ProfilerFrameIndex (Zero Skew)"| Session
    end

    RDiag -->|"RenderService::GetLastFrameDiagnostics()"| ProfUI["UI::ProfilerPanel (Timeline, Flamegraph, Grouped Passes, Memory + M27 Physics)"]
    Session --> ProfUI
    Session --> Chrome["ExportChromeTraceJson (Perfetto)"]
    Session --> Scorecard["ExportSummaryJson (M30 C30-03 Headless Scorecard)"]
    RDiag --> Scorecard

    subgraph DebugOverlay ["Unified Viewport Debug Draw (RHI Depth-Tested & X-Ray)"]
        DbgCfg["ViewportDebugDrawSettings (13 M27 Physics Flags + Bounds/Lights/Probes + Named Channels)"] -->|"Main View Only (OFF on PiP/Preview)"| Extract["SceneExtraction -> RenderWorld::DebugLines (DepthTest=true/false)"]
        Extract -->|"PhysicsScene Optional"| LineBuckets["RHIPhysicsDebugRenderer (Dual Depth/X-Ray Batches)"]
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.6`)

### 4.1 100% RHI-Native Purge of OpenGL Compatibility (`C25-00A`)
- **Build & ThirdParty Removal:** Delete `KITE_ENABLE_GL_COMPATIBILITY` from root [`CMakeLists.txt`](../../../CMakeLists.txt), remove `add_subdirectory(ThirdParty/glad)` and all `glad` link edges from `Engine/Renderer`, `Engine/UI`, `Editor`, `scripts/architecture_rules.json`, and `Editor/src/ScriptCompiler.cpp`.
- **Platform & UI Cleanup:** Remove `GraphicsAPI::OpenGL` paths in `Application.cpp`, `Window.cpp`, `ImGuiLayer.cpp`, and `RHISwitcher.cpp` (defaulting cleanly to D3D12/Vulkan). Remove `imgui_impl_opengl3.cpp` from `Engine/UI/CMakeLists.txt`. Replace the raw GL texture delete in `AssetThumbnailManager.cpp` and raw GL grid draw in `VFXEditorPanel.cpp` with RHI texture lifetime and ImGui/RHI viewport helpers.
- **Renderer, SceneRendering & PhysicsDebug Cleanup:** Remove legacy OpenGL wrapper classes (`RenderCommand`, `Shader`, `BuiltinSceneShader`, `Buffer`, `VertexArray`, `Framebuffer`, `ShadowMap`, `CascadedShadowMap`, `LocalShadowMap`, `Texture2D`, `Skybox`, `Cubemap` GL paths, GL branches in `ImageTextureCache` & `CanvasRenderer`), delete `SceneRenderer.{hpp,cpp}`, `GLSkeletalMeshAdapter.{hpp,cpp}`, `GLVFXCompatibilityAdapter.{hpp,cpp}`, GL `PhysicsDebugRenderer.{hpp,cpp}`, the `#include <Kite/SceneRenderer.hpp>` in `RHISceneRenderer.hpp`, the 7 GL `#include`s in [`EditorLayer.hpp`](../../../Editor/src/EditorLayer.hpp#L5-L26), and all obsolete `.vert`/`.frag` shaders under `Engine/Resources/Shaders/`.

### 4.2 Clean-Slate `KiteEngine.dll`, `IDxcIncludeHandler` Shader VFS & `EngineSubsystems` (`C25-00B`–`C25-00E`)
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
- **Non-Template Log Dispatch ([`Engine/Core/include/Kite/Log.hpp`](../../../Engine/Core/include/Kite/Log.hpp)):** `enum class LogLevel : uint8_t { Trace, Info, Warn, Error, Critical };` + `KITE_API static void EmitCore(LogLevel, std::string_view)` / `EmitClient(...)`, formatting header-only at call sites via `spdlog::fmt_lib::format(__VA_ARGS__)`.
- **DXC Shader Include Handler & Library ([`Engine/RHI/src/RHIShader.cpp`](../../../Engine/RHI/src/RHIShader.cpp)):**
  - Implement `RHIShaderIncludeHandler : public IDxcIncludeHandler` resolving relative `#include "*.hlsli"` / `*.inc` files under `Engine/Resources/Shaders/` and tracking transitive include hashes so cache keys invalidate accurately whenever any `.hlsli` changes.
  - Introduce `RHIShaderLibrary` (loading from disk + DXC compile with `DerivedCacheStore` in Editor/Dev, and strictly from cooked `.kiteshader` / `Data.kitepak` in Shipping).
  - Delete all 79 `string(REPLACE)`/`configure_file` shader steps and 15 `*Source.hpp.in` files in `Engine/SceneRendering/CMakeLists.txt` and `Engine/Renderer/CMakeLists.txt`. Expose an Editor hot-reload trigger (`ReloadModifiedShaders()`) that detects modified `.hlsl`/`.hlsli` hashes and invalidates affected `RHIPipelineCache` entries without restarting the Editor or re-running CMake.
- **Deterministic `EngineSubsystemRegistry` (`Engine/Core/include/Kite/EngineSubsystem.hpp`):**
  - Define `class IEngineSubsystem { virtual std::string_view GetName() const = 0; virtual bool OnInit() = 0; virtual void OnShutdown() = 0; };` and `EngineSubsystemRegistry` (wired into `Application` constructor/destructor).
  - Register all engine singletons (`Log`, `JobSystem`, `ProfilerSession`, `MemoryTelemetryRegistry`, `RHIDevice`, `RHIBindlessRegistry`, `RHIPipelineCache`, `RHIShaderCompiler`, `RHISlangCompiler`, `RHIMeshRegistry`, `RenderService`, `ComponentCodecRegistry`, `AnimationResourceCache`, `SurfaceTagRegistry`, `ScriptHotReloadManager`) in explicit dependency order; `ShutdownAll()` tears down strictly in reverse order (`ProfilerSession` strictly after `JobSystem`, `RenderService` strictly before `RHIDevice`).
- **Decoupled [`RenderService.hpp`](../../../Engine/SceneRendering/include/Kite/RenderService.hpp) & Thread-Safe Snapshot:**
  - Remove `#include <Kite/RHISceneRenderer.hpp>`, `#include <Kite/ReflectionService.hpp>` directly, and forward-declare `RHISceneRenderer`, `Material`.
  - Publish `RenderFrameDiagnostics m_PublishedMainDiagnostics{};` guarded by `mutable std::mutex m_DiagnosticsMutex;` at `RenderViewKind::Main` completion; wire `RenderService::GetPhysicsDebugLineCount()` to `m_RHIRenderer->GetPhysicsDebugLineCount()`.
- **Centralized Command Counters & `RenderGraph` Pass Observer:**
  - `struct RHICommandCounters { uint32_t DrawCalls = 0; uint32_t IndirectDrawCalls = 0; uint32_t Dispatches = 0; uint64_t TrianglesSubmitted = 0; uint64_t PrimitivesSubmitted = 0; };` inside `RHICommandBuffer` (reset in `Begin()`, incremented across `Draw*`, `DrawIndexed*`, `Dispatch*`, `DrawMeshTasks*`, and indirect methods; CPU `TrianglesSubmitted` never fabricated from `maxDrawNum`).
  - `class IRenderGraphPassObserver` invoked strictly inside `RenderGraph::BeginPass()` and `RenderGraph::EndRecording()`; remove direct `graph.BeginPass` bypasses in `HiZGenerationPass.cpp:372` and `VisibilityBufferScenePass.cpp:814,1055`.
  - Raise `RHISceneRenderer::MaxGPUTimestampQueries` from `128` to **`512`** (`255` pass pairs/frame); propagate monotonic `uint64_t ProfilerFrameIndex = 0;` onto `ViewRequest` / `RenderViewOverrides`; restrict timestamp slot allocation and `m_PublishedMainDiagnostics` strictly to `viewKind == RenderViewKind::Main && !isSubCapture`.

### 4.3 Lock-Free SPSC CPU Scoped Profiler, Hot-Reload Safe Interning & `240`-Frame Ring (`C25-01`, `C25-02`)
- **`KITE_PROFILE_FRAME(idx)`, `KITE_PROFILE_SCOPE(name)`, `KITE_PROFILE_SCOPE_CAT(name, cat)`, `KITE_PROFILE_THREAD(name)`, `KITE_PROFILE_COUNTER(name, val)`** (`Engine/Core/include/Kite/Profiler.hpp`), compiling to `((void)0)` when `KITE_ENABLE_PROFILER == 0`.
- **Hot-Reload Safe String Interning (`ProfilerSession::InternName(std::string_view)`):** Backed by a monotonic `std::deque<std::string>` + lookup pool inside `KiteEngine.dll`, lazily cached once per call site on first active capture hit — eliminating Use-After-Free crashes when inspecting historical frames or exporting Chrome Trace JSON after `FreeLibrary(KiteScripts.dll)`.
- **Lock-Free SPSC `ThreadProfileRing` (`8,192` POD slots):** Cache-line-aligned `WriteIndex`/`ReadIndex`, `DroppedEvents` on overflow (zero blocking/allocations), `< 50 ns` disabled fast path, `enkiTS` `profilerCallbacks`, and `Retired` flag on thread exit inside `KiteEngine.dll`. `EngineSubsystemRegistry` guarantees `ProfilerSession` shuts down strictly after `JobSystem`.
- **`240`-Frame `ProfilerFrameRingBuffer`:** Keyed by `ProfilerFrameIndex`, `AttachGPUTimingFrame()`, per-frame delta `SimulationPhaseTimings` ingestion (never clearing cumulative counters) + M27 `PhysicsStepTelemetry`, `ExportChromeTraceJson(path)`, and `ExportSummaryJson(path)` (`schemaVersion: 1`, `p50`/`p95`/`p99`/`max` CPU/GPU/VRAM/aliasing for M30 `C30-03`).

### 4.4 `MemoryTelemetryRegistry` & Anti-Double-Count Accounting (`C25-03`)
- Separates `MemoryDomainKind::PhysicalBacking` (`Core`, `SceneECS`, `PhysicsTempAllocator`, `AnimationScratch`, `VFXPools`, `RHI_Buffers` with `m_OwnsMemory == true`, `RHI_Textures` with `m_OwnsMemory == true`, `RHI_MemoryBlocks`) from `MemoryDomainKind::LogicalBreakdown` (`UnifiedGeometryArena`, `RHITransientUnaliased`, `RHITransientAliased`) + `RegisterCustomDomain(...)` for M28 `VPAGPool` & M31 `NavigationTiles`.
- Transient aliasing sourced strictly from `RHISceneRenderer::GetTransientDiagnostics()` (`NativeRequestedBytes`, `AllocatedBackingBytes`) — never `ProbeAliasing()` per-frame — alongside `RHIMemoryManager::QueryVRAMInfo()`.
- `TrackedTempAllocator : public JPH::TempAllocator` in `Engine/Physics/src/PhysicsScene.cpp` tracking `CurrentBytes`, `PeakBytes`, and `MallocFallbackCount`, plus `SceneECS`, `PoseEvalScratch` (`Animation`), and `ParticlePool`/`VFXInstancePool` (`VFX`) hooks.

### 4.5 Pass-Agnostic GPU Timings & Extended `RenderDiagnostics` (`C25-04`, `C25-05`)
- **NRI Timestamp Writeback & `FrameIndex` Join (`RHISceneRenderer.cpp`):** `IRenderGraphPassObserver` automatically records CPU ms (`std::chrono::steady_clock`), `RHICommandCounters` deltas, and NRI timestamps across the `512`-query pool (D3D12 & Vulkan — no OpenGL `GL_TIMESTAMP`). `ConsumeReadyGPUTimestamps()` populates `ResolvedGPUFrameIndex` + per-pass `GPUTimeMilliseconds`/`GPUValidity` cleanly and calls `ProfilerSession::Get().AttachGPUTimingFrame(...)`.
- **Extended `RenderDiagnostics.hpp`:** `RenderPassDiagnostic::{Group, IndirectDrawCalls, TrianglesSubmitted, TrianglesRendered, PrimitivesSubmitted}` and `RenderFrameDiagnostics::{ResolvedGPUFrameIndex, TotalTrianglesSubmitted, TotalTrianglesRendered, VRAMCommittedBytes, VRAMBudgetBytes, TransientUnaliasedBytes, TransientAliasedBytes, TransientAliasingRatio, CPUPercentiles, GPUPercentiles}` (`120`-frame `p50`–`max`), published thread-safely via `RenderService::GetLastFrameDiagnostics()` (`C30-03`).

### 4.6 `ProfilerPanel`, M27 Telemetry Migration & Unified Viewport Debug Draw (`C25-06`, `C25-07`)
- **Migrate `DebugPanel` -> `ProfilerPanel` (`Engine/UI`):** Retire ONLY the 7 legacy M01 fixture fields, preserve **all 17 M27 Physics telemetry fields + `TrackedTempAllocator`**, validate `#if defined(JPH_NAMESPACE_BEGIN)` guard on `ProfilerPanel.hpp` inside `KiteRenderDiagnosticsTests`, and render 4 views (240-frame Timeline + JSON export, CPU Flamegraph, Grouped GPU Pass Table, Memory/M22/M27 Physics).
- **Unified `ViewportDebugDrawSettings` & `DepthTest` `RenderWorld::DebugLines` (`C25-07`):** Create `Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp` embedding all 13 `PhysicsDrawSettings` flags (preserving `DrawSleepState` vs `DrawMaterialColors` mutual exclusion), `ShowPhysicsDebug`, `ShowEntityBounds`, `ShowLightVolumes`, `ShowReflectionProbes`, and extensible named channels (OFF on PiP/Previews). Add `bool DepthTest = true;` to `RenderDebugLine`, split `RHIPhysicsDebugRenderer` into dual depth-tested & X-Ray pipelines (100% RHI D3D12/Vulkan), and decouple its lifecycle from `PhysicsScene != nullptr` / `enablePhysicsDebug`.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Shipping Export (`KITE_BUILD_SHARED_ENGINE=OFF`, `KITE_ENABLE_PROFILER=0`) | Single static `KiteRuntime.exe` with zero `Kite*.dll` / `glfw3.dll` imports; all `KITE_PROFILE_*` expand to `((void)0)`; `KiteRuntime.map` contains zero profiler/export symbols; cooked `.kiteshader` / `Data.kitepak` runs with zero DXC runtime files. |
| `KiteScripts.dll` hot-reload (`FreeLibrary`) across 10+ cycles | Scripts link only `KiteEngine.lib`; all `thread_local` profiler rings and `ProfilerSession::InternName()` strings live inside `KiteEngine.dll`; hot-reload and post-reload inspection/Chrome Trace export complete with zero TLS or UAF crashes. |
| `.hlsli` shader header edited in Editor | `RHIShaderIncludeHandler` detects modified include-graph hash; Editor shader hot-reload invalidates affected `RHIPipelineCache` entries without restarting Editor or reconfiguring CMake. |
| `KITE_SCRIPT_BUILD_ID` mismatch (profiler/precision/debug flags differ) | Host rejects stale/mismatched script DLL cleanly with actionable diagnostic instead of corrupting memory. |
| Thread-local SPSC ring overflows or thread exits mid-frame | Producer drops excess events and increments `DroppedEvents` without blocking or allocating; exiting thread marks `Retired = true` so `EndFrame()` drains remaining events before freeing the ring. |
| `CameraPiP` or asset preview renders alongside `Main` viewport | Secondary views keep `ProfilerFrameIndex` / GPU timestamp slots strictly reserved for `RenderViewKind::Main`; secondary views never clobber `GetLastFrameDiagnostics()` or draw editor debug overlays unless explicitly enabled. |
| Frame exceeds 63 passes (up to 255) or overflows 512 queries | `MaxGPUTimestampQueries = 512` covers up to 255 pass pairs cleanly; excess passes beyond 255 still record valid CPU timings and counters while marking `GPUValidity = Unavailable` instead of failing rendering. |
| GPU readback completes 1–3 frames late or lacks VRAM / pipeline stats query | `RenderFrameDiagnostics` tracks both `FrameIndex` and `ResolvedGPUFrameIndex`; `ProfilerSession::AttachGPUTimingFrame` joins exact historical frame; unsupported queries report `DiagnosticValidity::Unavailable` (`"N/A"` in UI) with zero blocking waits. |
| Scene with zero `PhysicsScene` draws Entity Bounds, Light Volumes, or Probes | `RenderWorld::DebugLines` renders cleanly through `RHIPhysicsDebugRenderer` (`D3D12`/`Vulkan`) independently of physics initialization, honoring per-line `DepthTest`. |
