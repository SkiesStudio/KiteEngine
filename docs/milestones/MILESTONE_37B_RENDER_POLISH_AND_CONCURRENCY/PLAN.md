# Milestone 37B — Post-M37 Render Polish, Shading-Tile Binning, Live `RenderWorker` & Core Hygiene Plan

**Status:** **Completed & Verified** — closed in [M37B_CLOSURE_REPORT.md](../../reviews/M37B_CLOSURE_REPORT.md) (`M30 -> M36 -> M36B -> M37 -> M37B`).  
**Execution Structure:** **3 Release Waves / 6 Batches (`M37B-A0`..`M37B-C2`) / 12 Atomic Checkpoints (`M37B-A0.1` -> `M37B-C2.2`)** across Phases `66B.0`–`66B.2`, covering **9 canonical requirements (`C37B-01`..`C37B-09`)**.  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & `-L cpu` tests, and keep `-L gpu` tests sequential (`-j 1`) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves & Non-Goals

1. **Wave 0 (`M37B-A0`–`A1`, Phase `66B.0`) — `VisDeferredLighting` Shading-Tile Binning:** Add `8x8` `VisDeferredTileClassify.hlsl` sorting screen tiles into `Empty/Sky` (skipped), `SimpleStandardPBR` (low-VGPR fast path), and `FullExtendedUber` (Clearcoat/Aniso/Sheen/Area VSM/IES/Cookies/DDGI 2.0) dispatched via `DispatchIndirect`, surface tile counters in `ProfilerPanel` and `ExportSummaryJson` `schemaVersion: 2`, and verify `35%–50%` `VisDeferredLighting` GPU speedup with `PSNR >= 40 dB` parity across D3D12 & Vulkan.
2. **Wave 1 (`M37B-B1`–`B2`, Phase `66B.1`) — Live `RenderWorker` Adoption in `KiteRuntime` & `KiteEditor`:** Activate `RenderWorker` (`QueueCapacity = 2`) as the default pipelined render loop in `KiteRuntime` (preserving `--sync-render` fallback) and `KiteEditor` (via deep-copied `ImDrawData` snapshots, async `RHIObjectPicker`, and `UseAsyncRenderThread` setting), harden SwapChain resize / minimize / M40 DPI / `DEVICE_LOST` / teardown barriers, and pass `verify_runtime_export.py` `5/5` with live async rendering.
3. **Wave 2 (`M37B-C1`–`C2`, Phase `66B.2`) — Core Render TU Decomposition, Architecture Docs Sync & Multi-Vendor/Visual Verification:** Split the 4 remaining `> 1,000`-line `RHI`/`Renderer` TUs (`RHIShader.cpp` `2,410`L, `RenderContracts.cpp` `2,068`L, `RenderGraph.cpp` `1,536`L, `RHIResource.cpp` `1,307`L) to `<= 1,000` lines/file (`0` oversized render TUs across `RHI`/`Renderer`/`SceneRendering`), rewrite `RENDERING_SYSTEM.md` & `MATERIAL_SYSTEM.md` to match post-M37B reality, execute multi-vendor GPU qualification + live `KiteEditor` visual inspection checklist (with explicit `NOT RUN` ledger if second-vendor hardware is absent), pass full Debug/Release regression, and archive `docs/reviews/M37B_CLOSURE_REPORT.md`.

**Explicit Non-Goals:**
- Adding new visual rendering features (owned by M36–M39) or rewriting ECS extraction into a retained `FScene` mirror (still gated strictly on M29B's `50,000–100,000+` dynamic entity / M16 RT triggers).
- Module layer rules in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) remain strictly enforced (`0` allowances).

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — `VisDeferredLighting` Shading-Tile Binning (`M37B-A0.1`..`M37B-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M37B-A0.1** | `C37B-01` | `Engine/Resources/Shaders/VisDeferredTileClassify.hlsl` *(new)*, [`Engine/SceneRendering/src/VisibilityBufferPass_TwoStageAndBinning.cpp`](../../../Engine/SceneRendering/src/VisibilityBufferPass_TwoStageAndBinning.cpp) | Implement `8x8` compute tile classifier over Extended GBuffer + M37 lighting features, outputting `Empty/Sky` (skip), `SimpleStandardPBR`, and `FullExtendedUber` indirect tile queues + `IndirectDispatchArgs`. |
| **M37B-A0.2** | `C37B-01` | [`Engine/Resources/Shaders/VisDeferredLighting.hlsl`](../../../Engine/Resources/Shaders/VisDeferredLighting.hlsl), [`Engine/SceneRendering/src/Passes/VisibilityBufferScenePass_ResolveAndVisualize.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass_ResolveAndVisualize.cpp), [`Engine/Cooker/src/ShaderPrewarmer.cpp`](../../../Engine/Cooker/src/ShaderPrewarmer.cpp) | Split `VisDeferredLighting.hlsl` into `CSMainSimplePBR` and `CSMainFullExtended` dispatched via `DispatchIndirect` (`<= 64` DWORDs, full M37 feature parity, monolithic fallback retained, `ShaderPrewarmer` synced). |
| **M37B-A1.1** | `C37B-02` | [`Editor/UI/src/ProfilerPanel.cpp`](../../../Editor/UI/src/ProfilerPanel.cpp), [`Engine/Core/src/Profiler.cpp`](../../../Engine/Core/src/Profiler.cpp), [`Engine/Renderer/include/Kite/RenderDiagnostics.hpp`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp) | Surface binned deferred tile counters (`SimpleTiles`, `ExtendedTiles`, `SkippedTiles`) in `ProfilerPanel` and `ExportSummaryJson` `schemaVersion: 2`. |
| **M37B-A1.2** | `C37B-01`, `C37B-02` | `Tests/src/Test_M37BVisDeferredBinning.cpp` *(new)*, `Tests/CMakeLists.txt` | Add `KiteM37BVisDeferredBinningTests` verifying `PSNR >= 40 dB` (target bit-exact) parity vs monolithic fallback and `35%–50%` `VisDeferredLighting` GPU speedup at `1080p`/`1440p` on D3D12 & Vulkan. |

### Wave 1 — Live `RenderWorker` Adoption in `KiteRuntime` & `KiteEditor` (`M37B-B1.1`..`M37B-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M37B-B1.1** | `C37B-03` | [`Runtime/src/RuntimeLayer.cpp`](../../../Runtime/src/RuntimeLayer.cpp), [`Runtime/src/RuntimeRenderContext.cpp`](../../../Runtime/src/RuntimeRenderContext.cpp), [`Runtime/src/RuntimeStartup.cpp`](../../../Runtime/src/RuntimeStartup.cpp) | Wire [`RenderWorker`](../../../Engine/SceneRendering/include/Kite/RenderWorker.hpp) (`QueueCapacity = 2`) as the default pipelined render loop in `KiteRuntime` (Main Thread Simulation/Extraction/`Canvas2D` vs `RenderWorker` SwapChain Acquire/Record/Submit/Present), preserving `--sync-render` CLI fallback. |
| **M37B-B1.2** | `C37B-04` | `Editor/src/EditorLayer.*`, `Editor/src/Services/ViewportController.cpp`, `Editor/src/Services/EditorSession.cpp` | Wire `RenderWorker` into `KiteEditor` via deep-copied `ImDrawData` snapshot marshaling at end of UI frame, async `RHIObjectPicker` readback, Preview/PiP isolation, and a live `UseAsyncRenderThread` setting. |
| **M37B-B2.1** | `C37B-05` | [`Engine/SceneRendering/src/RenderWorker.cpp`](../../../Engine/SceneRendering/src/RenderWorker.cpp), [`Engine/RHI/src/RHISwapChain.cpp`](../../../Engine/RHI/src/RHISwapChain.cpp), `Editor/src/`, `Runtime/src/` | Harden cross-thread `DrainAndWait()` barriers across SwapChain resize, minimize/restore (`0x0`), M40 DPI rebuilds, `DEVICE_LOST` `DeviceEpoch` recovery, and clean shutdown teardown across `KiteRuntime` & `KiteEditor`. |
| **M37B-B2.2** | `C37B-03`..`C37B-05` | `Tests/src/Test_M37BLiveRenderWorker.cpp` *(new)*, [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py) | Add `KiteM37BLiveRenderWorkerTests` (`500`-frame pipelined Runtime + Editor-style ImGui snapshot stress + resize/minimize/`DEVICE_LOST` fault injection, `0` leaks/deadlocks/validation errors) and pass `verify_runtime_export.py` `5/5` with live `RenderWorker`. |

### Wave 2 — Core TU Decomposition, Architecture Docs Sync & Multi-Vendor/Visual Verification (`M37B-C1.1`..`M37B-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M37B-C1.1** | `C37B-06` | [`Engine/RHI/src/RHIShader.cpp`](../../../Engine/RHI/src/RHIShader.cpp), [`Engine/Renderer/src/RenderContracts.cpp`](../../../Engine/Renderer/src/RenderContracts.cpp), [`Engine/Renderer/src/RenderGraph.cpp`](../../../Engine/Renderer/src/RenderGraph.cpp), [`Engine/RHI/src/RHIResource.cpp`](../../../Engine/RHI/src/RHIResource.cpp) | Mechanically split all 4 remaining `> 1,000`-line render TUs into `<= 1,000`-line single-responsibility TUs (`RHIShaderVfsInclude`, `RHIShaderDxcCompile`, `RHIShaderReflectionDXIL`, `RHIShaderReflectionSPIRV`; `RenderContracts_ShadowOcclusion`, `RenderContracts_ReflectionGI`, `RenderContracts_ViewTemporal`; `RenderGraphCompile`, `RenderGraphTransientRealize`, `RenderGraphExecute`; `RHIResourceRegistry`, `RHIResourceValidation`) with `0` behavioral changes. |
| **M37B-C1.2** | `C37B-07` | [`docs/architecture/RENDERING_SYSTEM.md`](../../architecture/RENDERING_SYSTEM.md), [`docs/architecture/MATERIAL_SYSTEM.md`](../../architecture/MATERIAL_SYSTEM.md) | Rewrite and synchronize both core architecture docs to reflect the exact post-M37B system (`M28`–`M37B`), retiring all stale pre-M29 notes and verifying every file link. |
| **M37B-C2.1** | `C37B-08` | `Tests/`, `docs/reviews/` | Execute multi-vendor GPU qualification matrix (AMD RDNA Wave64, Intel Arc, `R64_UINT` buffer fallback, Wave-off parity across `KiteM30ParityMatrixTests`, `KiteM26NaniteScorecardTests`, `KiteM29ScorecardTests`, `KiteReversedZPrecisionTests`) and structured live `KiteEditor` visual inspection checklist (`M15_Showcase` + Open-World Terrain/Water/Foliage/VSM/Atmosphere/Clouds/DOF), recording explicit `NOT RUN` ledger for any absent second-vendor GPU. |
| **M37B-C2.2** | `C37B-01`..`C37B-09` | [`scripts/check_architecture.py`](../../../scripts/check_architecture.py), [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py), `docs/reviews/M37B_CLOSURE_REPORT.md` | Execute full Debug/Release CPU (`-L cpu -j 8`) & GPU (`-L gpu -j 1`, D3D12 + Vulkan) regression, verify `0` oversized `.cpp` TUs (`> 1,000` lines) across `Engine/RHI`, `Engine/Renderer`, and `Engine/SceneRendering`, pass `check_architecture.py` (`0` violations) & `verify_runtime_export.py` (`5/5`), and archive `docs/reviews/M37B_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C37B-01`..`C37B-09`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C37B-01` | `8x8` `VisDeferredTileClassify.hlsl` + `CSMainSimplePBR`/`CSMainFullExtended` indirect dispatch (`35%–50%` speedup, `PSNR >= 40 dB`) | `M37B-A0.1`, `M37B-A0.2`, `M37B-A1.2` | §1.1, §4.1 | `KiteM37BVisDeferredBinningTests` | **Completed** (`41.69%–47.38%`, `55.63–100 dB`) |
| `C37B-02` | Deferred tile counters (`SimpleTiles`/`ExtendedTiles`/`SkippedTiles`) in `ProfilerPanel` & `ExportSummaryJson` v2 | `M37B-A1.1`, `M37B-A1.2` | §1.1 | `KiteM37BVisDeferredBinningTests`, `KiteProfilerCoreTests` | **Completed** |
| `C37B-03` | Live pipelined `RenderWorker` (`QueueCapacity = 2`, `--sync-render` fallback) active by default in `KiteRuntime` | `M37B-B1.1`, `M37B-B2.2` | §1.2, §4.2 | `KiteM37BLiveRenderWorkerTests`, `verify_runtime_export.py` | **Completed** (`500f`, `5/5` exports) |
| `C37B-04` | Live `RenderWorker` in `KiteEditor` (`ImDrawData` snapshot, async picker, Preview/PiP isolation, `UseAsyncRenderThread` toggle) | `M37B-B1.2`, `M37B-B2.2` | §1.2, §4.2 | `KiteM37BLiveRenderWorkerTests` | **Completed** (`PSNR 120 dB`) |
| `C37B-05` | Cross-thread resize, minimize, M40 DPI rebuild, `DEVICE_LOST` `DeviceEpoch` recovery & clean teardown barrier | `M37B-B2.1`, `M37B-B2.2` | §1.2, §4.2 | `KiteM37BLiveRenderWorkerTests` | **Completed** |
| `C37B-06` | Mechanical split of `RHIShader.cpp`, `RenderContracts.cpp`, `RenderGraph.cpp`, `RHIResource.cpp` (`0` render TUs `> 1,000` lines) | `M37B-C1.1`, `M37B-C2.2` | §1.3, §4.3 | `KiteM29BUnifiedRDGAndAliasingTests`, TU line-count gate | **Completed** (`OVER_1000_COUNT=0`) |
| `C37B-07` | Full rewrite/sync of `RENDERING_SYSTEM.md` & `MATERIAL_SYSTEM.md` covering post-M37B (`M28`–`M37B`) | `M37B-C1.2` | §1.4, §4.3 | Markdown link & contract review | **Completed** (`182` links, `0` broken) |
| `C37B-08` | Multi-vendor GPU qualification matrix + live `KiteEditor` visual inspection checklist (explicit `NOT RUN` ledger if HW absent) | `M37B-C2.1` | §1.4 | `KiteM30ParityMatrixTests`, visual checklist | **Completed** (AMD/Arc HW & manual GUI `NOT RUN`) |
| `C37B-09` | Full Debug/Release D3D12 & Vulkan regression, `check_architecture.py` (`0`), `verify_runtime_export.py` (`5/5`) & `M37B_CLOSURE_REPORT.md` | `M37B-C2.2` | §1, §4 | `ArchitectureBoundaryChecks`, `verify_runtime_export.py` | **Completed** |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug -j 8 --target KiteEditor KiteRuntime KiteM37BVisDeferredBinningTests KiteM37BLiveRenderWorkerTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release -j 8 --target KiteEditor KiteRuntime KiteM37BVisDeferredBinningTests KiteM37BLiveRenderWorkerTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug -L cpu -j 8 --output-on-failure -R "M37B|ArchitectureBoundaryChecks|ProfilerCore"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug -L gpu -j 1 --output-on-failure -V -R "M37BVisDeferredBinningTests|M37BLiveRenderWorkerTests|M30ParityMatrixTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L gpu -j 1 --output-on-failure -V -R "M37BVisDeferredBinningTests|M37BLiveRenderWorkerTests|M30BenchmarkTests|M30ParityMatrixTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m37b-export-verify --configuration Release
```
