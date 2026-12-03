# Milestone 24 Closure Report

**Milestone:** M24 — RHI-Only Core Architecture Overhaul, Visual Diagnostics, Profiling & Unified Debug Draw (`M24-A0.1`..`M24-F1.3`, Waves `0`–`5`, Phases `53.0`–`53.5`)  
**Status:** Completed & Self-Verified  
**Closure Date:** 2026-12-03  
**Git Range:** `2d825143`..`7a94bbeb` (plus closure docs commit)  
**Plan:** [PLAN.md](../milestones/MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/PLAN.md)  
**Architecture Spec:** [ARCHITECTURE.md](../milestones/MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md)

---

## 1. Executive Summary

Milestone 24 delivered a clean, zero-technical-debt overhaul of KiteEngine's core runtime topology, shader pipeline, profiler & memory telemetry infrastructure, GPU pass diagnostics, Editor `ProfilerPanel`, and unified depth-tested / X-Ray viewport debug draw:

1. **Wave 0 (`M24-A0` — `2d825143`):** Purged the legacy OpenGL Compatibility backend, `glad`, legacy texture decode (`KiteBCnDecode` in `Renderer`), and `.vert`/`.frag` shaders, cutting the engine over 100% to the NRI-backed RHI pipeline (`Direct3D 12` and `Vulkan`).
2. **Wave 1 (`M24-B1`..`M24-B2` — `9f6ef0af`, `793fc488`, `53554b69`):** Converted L0–L4 modules to `OBJECT` targets linking dynamically into `KiteEngine.dll` (`KITE_API` exports) for Editor builds alongside `KiteScripts.dll` and a monolithic statically linked Shipping `KiteRuntime.exe`; split `KiteUI2D`; moved `PluginServices` to Level 5; fixed header-inline singletons; and added `KiteEngineHostBoundaryTests`.
3. **Wave 2 (`M24-C1`..`M24-C3` — `0d13662e`, `bb2a587f`, `940091ff`):** Replaced CMake shader string-replacement templates with `RHIShaderLibrary` VFS (`IDxcIncludeHandler` via `VfsDxcIncludeHandler`) and unified `ShaderPrewarmer` Editor/Shipping parity; introduced `EngineSubsystemRegistry` DAG initialization/shutdown ordering; decoupled `RenderService.hpp`; isolated Main-view timestamp profiling (`ProfilerFrameIndex`); and added `RHICommandBuffer` draw/primitive counters plus `IRenderGraphPassObserver`.
4. **Wave 3 (`M24-D1`..`M24-D2` — `4e666413`, `fff82e08`):** Implemented a lock-free SPSC CPU profiler with thread-safe `InternName()` string pooling, `240`-frame ring history, enkiTS worker attribution, Chrome Trace & M30 Summary JSON exporters, `MemoryTelemetryRegistry` (`PhysicalBacking` vs `LogicalBreakdown`), `TrackedTempAllocator`, `KiteProfilerCoreTests`, cross-DLL host boundary proof (`FreeLibrary`), `-DKITE_ENABLE_PROFILER=0` TU gate, and `verify_runtime_export.py` symbol/DLL hygiene checks (`ProfilerSession` absent from `KiteRuntime.map`, no `glfw3.dll` import).
5. **Wave 4 (`M24-E1`..`M24-E2` — `18cb7bda`, `255f1b71`):** Wired pass-agnostic `IRenderGraphPassObserver` (`RendererGraphPassObserver`) GPU timings, extended `RenderDiagnostics` with `120`-frame `p50`–`max` percentiles (skipping `Unavailable` GPU samples) and `EffectiveRoute`, retired `DebugPanel.hpp`/`.cpp`, and shipped a 4-tab `ProfilerPanel` (CPU Flamegraph, Grouped/Flat GPU Pass Table, Memory & VRAM, Physics & Diagnostics) with Jolt/ImGui header isolation verified by `Test_ProfilerPanelHeaderGuard.cpp`.
6. **Wave 5 (`M24-F1` — `7a94bbeb`):** Added `ViewportDebugDrawSettings`, dual depth-tested (`DepthTest = true`) and X-Ray (`DepthTest = false`) RHI debug line buckets in `RHIPhysicsDebugRenderer`, non-physics `SceneExtraction` emitters (Entity Bounds, Point/Spot/Rect Lights, Reflection Probes), channel filtering for `ExtensionDebugLine`, strict PiP/secondary-view debug suppression, and replaced `"Wire"` with a `"Debug"` viewport overlay dropdown in `EditorLayer`.

---

## 2. Commit History (`M24`)

| Checkpoint Scope | Commit | Message |
| :--- | :--- | :--- |
| Wave 0 (`M24-A0`) | `2d825143` | `refactor(m24-a0): purge OpenGL compatibility backend and cut over to 100% RHI-native` |
| Wave 1 (`M24-B1`) | `9f6ef0af` | `refactor(m24-b1): add KITE_API, runtime DLL staging, non-template Log, shared GLFW, and KiteUI2D split` |
| Wave 1 (`M24-B1`–`B2`) | `793fc488` | `refactor(m24-b1-b2): convert L0-L4 to OBJECT EngineBundle DLL, cut over Level 5 and KiteScripts` |
| Wave 1 (`M24-B2`) | `53554b69` | `test(m24-b2): fix header-inline singletons, add KiteEngineHostBoundaryTests, and verify Wave 1 gate` |
| Wave 2 (`M24-C1`) | `0d13662e` | `refactor(m24-c1): add RHIShaderLibrary VFS, purge CMake shader pasting, and unify prewarmer` |
| Wave 2 (`M24-C2`) | `bb2a587f` | `feat(m24-c2): add EngineSubsystemRegistry DAG and verify shader VFS/shipping parity` |
| Wave 2 (`M24-C3`) | `940091ff` | `feat(m24-c3): decouple RenderService, isolate Main profiler frames, add command counters and graph observer` |
| Wave 3 (`M24-D1`) | `4e666413` | `feat(m24-d1): implement lock-free SPSC CPU profiler, InternName pool, enkiTS hooks, and JSON exporters` |
| Wave 3 (`M24-D2`) | `fff82e08` | `feat(m24-d2): add MemoryTelemetryRegistry, TrackedTempAllocator, KiteProfilerCoreTests, and shipping symbol gate` |
| Wave 4 (`M24-E1`) | `18cb7bda` | `feat(m24-e1): wire pass-agnostic RenderGraph observer GPU timings and extended RenderDiagnostics percentiles` |
| Wave 4 (`M24-E2`) | `255f1b71` | `feat(m24-e2): replace DebugPanel with 4-tab ProfilerPanel and verify Jolt-free header and D3D12/Vulkan smoke` |
| Wave 5 (`M24-F1`) | `7a94bbeb` | `feat(m24-f1): add ViewportDebugDrawSettings, dual depth/X-Ray RHI debug draw, SceneExtraction emitters, and Editor overlay toolbar` |

---

## 3. Closure Verification Matrix (2026-12-03, Post-`7a94bbeb`)

All automated checks below were executed cleanly at HEAD `7a94bbeb` under `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` on Windows (`NVIDIA GeForce RTX 3070`, `Dedicated VRAM: 8232 MB`).

### 3.1 Architecture & CTest Suites (Debug & Release)

| Check | Result | Timing / Details |
| :--- | :--- | :--- |
| `python scripts/check_architecture.py --root .` | **PASS** | `Files scanned: 849; CMake files: 34`; `KITE_ARCH_CHECK PASS` (`2.77s`) |
| `ctest --test-dir build -C Debug --output-on-failure` | **4/4 PASS** | `ArchitectureBoundaryChecks` (`2.76s`), `KiteEngineHostBoundaryTests` (`0.31s`), `KiteRenderDiagnosticsTests` (`0.03s`), `KiteProfilerCoreTests` (`0.07s`); `Total Test time (real) = 3.19 sec` |
| `ctest --test-dir build -C Release --output-on-failure` | **4/4 PASS** | `ArchitectureBoundaryChecks` (`2.80s`), `KiteEngineHostBoundaryTests` (`0.27s`), `KiteRenderDiagnosticsTests` (`0.02s`), `KiteProfilerCoreTests` (`0.04s`); `Total Test time (real) = 3.14 sec` |

### 3.2 `KiteEditor.exe` Release RHI & Feature Verification

All runs reported `RENDER_PRODUCT_POLICY mode=synchronous worker=off parallel_recording=off transient_aliasing=off fallback=none`.

| Command Flag | Backend | Result | Observed Output / Elapsed |
| :--- | :--- | :--- | :--- |
| `--verify-startup` | `--rhi=dx12` | **PASS** | `Editor startup verification: PASS (project 'D:/WorkSpace/SkiesStudio/KiteEngine/Samples/Sandbox', 4 entities; 5 UI frames)` (`46.94s`) |
| `--verify-startup` | `--rhi=vulkan` | **PASS** | `Editor startup verification: PASS (project 'D:/WorkSpace/SkiesStudio/KiteEngine/Samples/Sandbox', 4 entities; 5 UI frames)` (`75.98s`) |
| `--verify-profiler-panel` | `--rhi=dx12` | **PASS** | `ProfilerPanel verification: PASS (41 render passes across 4 tabs)` (`45.66s`) |
| `--verify-profiler-panel` | `--rhi=vulkan` | **PASS** | `ProfilerPanel verification: PASS (41 render passes across 4 tabs)` (`73.98s`) |
| `--verify-debug-draw` | `--rhi=dx12` | **PASS** | `DebugDraw verification: PASS (24 debug lines rendered across 5 frames)` (`42.73s`) |
| `--verify-debug-draw` | `--rhi=vulkan` | **PASS** | `DebugDraw verification: PASS (24 debug lines rendered across 5 frames)` (`73.83s`) |

### 3.3 Full 5-Case Shipping Runtime Export Closure Gate (`Release`)

Command:
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m24-export-verify --configuration Release
```
- **Overall Result:** `Selected static Runtime exports and detached native startup: PASS` (`1172.88s`).
- **Per-Case Subchecks:**
  - `empty`: `empty-export 0`, `empty-packaged-preflight 0`, `empty-imports 0`, `empty-dx12 0`, `empty-vulkan 0`, `empty-missing-package 1`
  - `vehicle`: `vehicle-export 0`, `vehicle-packaged-preflight 0`, `vehicle-imports 0`, `vehicle-dx12 0`, `vehicle-vulkan 0`, `vehicle-missing-package 1`
  - `spline`: `spline-export 0`, `spline-packaged-preflight 0`, `spline-imports 0`, `spline-dx12 0`, `spline-vulkan 0`, `spline-missing-package 1`
  - `terrain`: `terrain-export 0`, `terrain-packaged-preflight 0`, `terrain-imports 0`, `terrain-dx12 0`, `terrain-vulkan 0`, `terrain-missing-package 1`
  - `project`: `project-export 0`, `project-packaged-preflight 0`, `project-imports 0`, `project-dx12 0`, `project-vulkan 0`, `project-missing-package 1`

---

## 4. Explicitly `NOT RUN` Items

- **Interactive Manual UI Inspection:** Interactive mouse/keyboard exploration of a persistent live `KiteEditor` window for `ProfilerPanel` (hovering flamegraph/timeline tooltips interactively in a human session) and the `"Debug"` overlay dropdown was **NOT RUN** (automated 5-frame verification via `--verify-profiler-panel` and `--verify-debug-draw` passed on both D3D12 and Vulkan).
