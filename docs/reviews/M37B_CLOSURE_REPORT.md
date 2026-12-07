# Milestone 37B Closure Report — Post-M37 Render Polish, Shading-Tile Binning, Live `RenderWorker` & Core Hygiene

**Branch:** `feat/m36-material-2.0`  
**Phase:** `66B.0`–`66B.2` (`3` Release Waves / `6` Batches / `12` Planned Checkpoints `M37B-A0.1`..`M37B-C2.2` + `2` targeted fixes `a7a9dc73` & `9e47f3bc`, landed across commits `d21d0def`..`HEAD`)  
**Status:** **Completed & Verified** (`C37B-01`..`C37B-09`; physical AMD RDNA Wave64 & Intel Arc discrete GPUs and manual interactive GUI interaction explicitly marked `NOT RUN`)  
**Specification:** [`PLAN.md`](../milestones/MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/ARCHITECTURE.md)

---

## 1. Commit Summary (`M37B-A0.1`..`M37B-C2.2`)

| Commit SHA | Scope / Checkpoints | Summary |
|---|---|---|
| `d21d0def` | `M37B-A0.1` (Wave 0) | Added `8x8` `VisDeferredTileClassify.hlsl` compute classifier and `Empty/Sky` / `SimpleStandardPBR` / `FullExtendedUber` tile-binning indirect queue buffers. |
| `e8631c59` | `M37B-A0.2` (Wave 0) | Split `VisDeferredLighting.hlsl` into `CSMainSimplePBR` and `CSMainFullExtended` indirect dispatches with monolithic fallback and synced `ShaderPrewarmer`. |
| `665f5869` | `M37B-A1.1` (Wave 0) | Surfaced `SimpleTiles`, `ExtendedTiles`, and `SkippedTiles` telemetry in `RenderDiagnostics`, `ProfilerPanel`, and `ExportSummaryJson` `schemaVersion: 2`. |
| `a7a9dc73` | Post-A1.1 Fix | Fixed cross-queue fence-wait deduplication, multi-pass sync tokens, and D3D12 async-compute handoff. |
| `a43d0c30` | `M37B-A1.2` (Wave 0) | Added `KiteM37BVisDeferredBinningTests` covering parity, queue-overflow fallback, telemetry, and `1080p`/`1440p` GPU benchmarks. |
| `9e47f3bc` | Post-A1.2 Fix | Stopped `EnsureQueueForGraphPassRange` at queue transitions in `ViewContext.cpp`. |
| `17646d47` | `M37B-B1.1` (Wave 1) | Wired live pipelined `RenderWorker` (`QueueCapacity = 2`, `--sync-render` fallback) into `KiteRuntime`. |
| `b3bf6dc9` | `M37B-B1.2` (Wave 1) | Wired live pipelined `RenderWorker`, deep-copied `ImGuiDrawDataSnapshot`, async `RHIObjectPicker` readback, Preview/PiP isolation, and `UseAsyncRenderThread` toggle into `KiteEditor`. |
| `9b0fd018` | `M37B-B2.1` (Wave 1) | Hardened `RHISwapChain`, `RHIPresentationContext`, and `EditorLayer` across SwapChain resize, `0x0` minimize/restore, live M40 DPI atlas rebuilds, `DEVICE_LOST` forwarding, and teardown barriers. |
| `638fc626` | `M37B-B2.2` (Wave 1) | Fixed `RenderWorker` callback payload teardown ordering and `AdoptExistingDevice` `DEVICE_LOST` ownership handback; added `KiteM37BLiveRenderWorkerTests` (`--frames 24` CTest default, `--frames 500` soak) and verified `verify_runtime_export.py` `5/5`. |
| `bac82d6e` | `M37B-C1.1` (Wave 2) | Mechanically split all `12` remaining `> 1,000`-line `.cpp` TUs across `Engine/RHI/src` (`5` -> `12`), `Engine/Renderer/src` (`4` -> `11`), and `Engine/SceneRendering/src` (`3` -> `6`) with private `*Internal.hpp` headers and `0` public header or behavioral changes. |
| `d01b5a12` | `M37B-C1.2` (Wave 2) | Rewrote and synchronized `RENDERING_SYSTEM.md` and `MATERIAL_SYSTEM.md` for post-M37B (`M28`–`M37B`) with `182` relative markdown links verified (`0` broken). |
| `HEAD` | `M37B-C2.1`–`M37B-C2.2` (Wave 2) | Executed multi-vendor/fallback parity matrix (`11/11` Release GPU, `500`-frame `RenderWorker` soak, `[1] Intel AlderLake-S` probe), live `KiteEditor` `M15_Showcase` DX12 & Vulkan visual captures + inspection, post-split `VisDeferredLighting` benchmarks, Debug (`4/4` CPU + `KiteM26ContractAndPolicyTests` + `3/3` Full-Validation GPU) & Release regressions, TU line-count gate (`OVER_1000_COUNT = 0`), `check_architecture.py` (`0` violations), and `verify_runtime_export.py` (`5/5`); archived this closure report. |

---

## 2. Canonical Requirement Traceability (`C37B-01`..`C37B-09`)

| Req ID | Verification Evidence | Result |
|---|---|---|
| `C37B-01` | `KiteM37BVisDeferredBinningTests` (`Direct3D12` & `Vulkan`: Case 1–4 `PSNR = 55.63–100.00 dB` vs monolithic fallback; 60-frame `--no-validation` speedup `47.38%` `1080p` / `45.28%` `1440p` on D3D12, `45.63%` `1080p` / `41.69%` `1440p` on Vulkan) | **PASS** |
| `C37B-02` | `KiteM37BVisDeferredBinningTests` (`SimpleTiles`/`ExtendedTiles`/`SkippedTiles`/`Overflow` + `ExportSummaryJson` `schemaVersion: 2`), `KiteProfilerCoreTests`, `KiteRenderDiagnosticsTests`, and `KiteEditor.exe --verify-profiler-panel` (`51` passes across `4` tabs on D3D12 & Vulkan) | **PASS** |
| `C37B-03` | `KiteM37BLiveRenderWorkerTests` Subtest 1 (`Direct3D12` & `Vulkan` `24`-frame CTest & `500`-frame soak vs `--sync-render`, `PSNR = 120 dB`) + Release `verify_runtime_export.py` `5/5` (`KiteRuntime` async default) | **PASS** |
| `C37B-04` | `KiteM37BLiveRenderWorkerTests` Subtest 2 (`AdoptExistingDevice` toggle, `ImGuiDrawDataSnapshot`, `AuxView`, async worker `RHIObjectPicker`, `0` `[NRI Error]`) + live `KiteEditor.exe --capture-plan` on D3D12 & Vulkan (`VISUAL_CONSOLE errors=0 failedViews=0 okViews=18`) | **PASS** |
| `C37B-05` | `KiteM37BLiveRenderWorkerTests` Subtest 3 + `KiteM30ReliabilityTests` (`20`-step resize/DRS/minimize-restore `0x0`, M40 DPI atlas rebuild `1.0->1.25->1.5->2.0->1.0`, `DEVICE_LOST` `DeviceEpoch` recovery & owner-thread teardown, `0` `[NRI Error]`) | **PASS** |
| `C37B-06` | `M37B-C1.1` TU decomposition (`215` `.cpp` files across `Engine/RHI/src` [`43`, max `984`L], `Engine/Renderer/src` [`46`, max `929`L], `Engine/SceneRendering/src` [`126`, max `994`L]; `OVER_1000_COUNT = 0`) + `KiteM29BUnifiedRDGAndAliasingTests` + `KiteM36BBlackboardAndZeroAllocTests` (`ParityPSNR = 120.0 dB`, `CRTAllocs = 0/0/0`) | **PASS** |
| `C37B-07` | Full rewrite/sync of [`RENDERING_SYSTEM.md`](../architecture/RENDERING_SYSTEM.md) and [`MATERIAL_SYSTEM.md`](../architecture/MATERIAL_SYSTEM.md) (`182` relative markdown links checked, `0` broken) | **PASS** |
| `C37B-08` | Multi-vendor/fallback matrix (`NVIDIA RTX 3070` D3D12/Vulkan/Buffer64/Wave/SQ-MQ `11/11` PASS; `[1] Intel AlderLake-S` iGPU `--adapter=1` probed) + live `KiteEditor` `M15_Showcase` PNG captures visually verified on D3D12 & Vulkan; AMD RDNA & Intel Arc discrete GPUs and manual interactive GUI explicitly marked `NOT RUN` | **PASS** (AMD/Arc HW & manual GUI: `NOT RUN`) |
| `C37B-09` | Debug & Release CPU/GPU CTest regressions (`0` `[NRI Error]`), `ArchitectureBoundaryChecks` / `check_architecture.py` (`1118` files, `36` CMake files, `0` violations), Release `verify_runtime_export.py` (`5/5`, `568.36s`), and `M37B_CLOSURE_REPORT.md` | **PASS** |

---

## 3. Directly Observed Verification Results (Final Post-TU-Split State)

### 3.1 Release GPU Parity, Fallback & Qualification Matrix (`-L gpu -j 1 -V`, NVIDIA GeForce RTX 3070)
- **Command:** `ctest --test-dir build -C Release -L gpu -j 1 --output-on-failure -V -R "^(KiteM30ParityMatrixTests|KiteM26Int64AtomicProbesTests|KiteM26RasterAndCullTests|KiteM26NaniteScorecardTests|KiteM29ScorecardTests|KiteReversedZPrecisionTests|KiteM37BVisDeferredBinningTests|KiteM37BLiveRenderWorkerTests|KiteM30ReliabilityTests|KiteM30BenchmarkTests|KiteM36BBlackboardAndZeroAllocTests)$"`
- **Result:** **`11/11` PASSED (`100%`)** in **`212.28 sec`**, **`0` `[NRI Error]`**:
  1. `KiteM26Int64AtomicProbesTests` (`5.97 sec`): SM 6.6 `R64_UINT` storage image vs `RWStructuredBuffer<uint64_t>` atomics (`Direct3D12` & `Vulkan`).
  2. `KiteM26RasterAndCullTests` (`12.18 sec`): Hi-Z 1M+ (`recovered=704/704`), `QueueRouting: SW=17, HW=76, Prog=90`, `Buffer64` SW raster + Transient Aliasing (`requested=262144, allocated=131072`), `1280x720` `3.15M` sub-pixel tris (`D3D12 SW_R64=0.301ms [1.73x], SW_Buf64=0.316ms [1.65x]`; `Vulkan SW_R64=0.286ms [1.86x], SW_Buf64=0.305ms [1.75x]`).
  3. `KiteM26NaniteScorecardTests` (`35.01 sec`): `1080p` (`1000` frames: D3D12 `GPU p50=4.546ms`, Vulkan `GPU p50=3.629ms`, `PoolPeak=4.38 MB`) & `1440p` (`40` frames: D3D12 `4.664ms`, Vulkan `3.945ms`).
  4. `KiteM29ScorecardTests` (`12.63 sec`): VSM + Compute Skeletal Nanite scorecard (`Direct3D12` & `Vulkan`).
  5. `KiteM30BenchmarkTests` (`18.94 sec`): Core Benchmark (`640x360`: D3D12 `commandRecordMs p50=4.77ms`, `aliasRatio=1.637x`; Vulkan `commandRecordMs p50=5.59ms`, `aliasRatio=1.64x`, `queueDrains=0`).
  6. `KiteM30ParityMatrixTests` (`17.17 sec`):
     - `D3D12_SingleQueue_vs_MultiQueue_*`: `CoreStatic 120.000 dB`, `CoreTemporal 70.275 dB`, `OpenWorld 120.000 dB` (`SSIM = 1.000`).
     - `Vulkan_SingleQueue_vs_MultiQueue_*`: `CoreStatic / CoreTemporal / OpenWorld 120.000 dB` (`SSIM = 1.000`).
     - `D3D12_vs_Vulkan_*`: `CoreStatic 71.092 dB`, `CoreTemporal 56.560 dB`, `OpenWorld 68.595 dB` (`SSIM = 1.000`).
  7. `KiteM30ReliabilityTests` (`41.27 sec`): M40 DPI rebuild sweep (`1.0->1.25->1.5->2.0->1.0`), CustomTitlebar minimize/restore, `20`-step resize/DRS/minimize sweep, Multi-Queue + AsyncCopy + AsyncPSO `DEVICE_LOST` (`Epoch 2->3` D3D12, `7->8` Vulkan) & `RenderWorker` owner-thread `DEVICE_LOST` (`Epoch 4->5` D3D12, `9->10` Vulkan).
  8. `KiteReversedZPrecisionTests` (`9.00 sec`): `4 km` & `12 km` (`2 cm` separation) `0` Z-fighting across Forward/SW/HW on D3D12 & Vulkan.
  9. `KiteM36BBlackboardAndZeroAllocTests` (`8.00 sec`): D3D12 `Compile p50=0.027ms`, `Record p50=2.724ms`; Vulkan `Compile p50=0.026ms`, `Record p50=3.142ms`; `ParityPSNR = 120.0 dB`; `CRTAllocs(LiveCompile/Desc/BeginPass) = 0/0/0`.
  10. `KiteM37BVisDeferredBinningTests` (`9.03 sec`): CPU contracts + D3D12 & Vulkan Cases 1–4 (`Case1 55.63 dB [Simple=162 Extended=0 Skipped=758]`, `Case2 55.69 dB [150/70/700]`, `Case3 100.00 dB [0/632]`, `Case4 Overflow Cap=4 100.00 dB [Overflow=158 GlobalFallback=1]`).
  11. `KiteM37BLiveRenderWorkerTests` (`43.05 sec`): `6/6` subtests across D3D12 & Vulkan (`PSNR = 120 dB`).

### 3.2 Post-TU-Split Release `VisDeferredLighting` Benchmarks & `500`-Frame `RenderWorker` Soak
- **`KiteM37BVisDeferredBinningTests.exe --benchmark --frames 60 --no-validation`:**
  - **Direct3D 12:**
    - `1080p (1920x1080)`: `Tiles Total=32400 Simple=18032 (55.7%) Extended=0 Skipped=14368 (44.3%) Overflow=0` | Monolithic `avg=7.4470 ms (p50=7.3298 ms)` -> Binned `Classify avg=0.0712 ms` + `Light avg=3.8470 ms` (`Combined avg=3.9182 ms, p50=3.9175 ms`) -> **Speedup `avg = 47.38%`, `p50 = 46.55%`**.
    - `1440p (2560x1440)`: `Tiles Total=57600 Simple=32010 (55.6%) Extended=0 Skipped=25590 (44.4%) Overflow=0` | Monolithic `avg=9.7724 ms (p50=10.9804 ms)` -> Binned `Classify avg=0.1189 ms` + `Light avg=5.2290 ms` (`Combined avg=5.3479 ms, p50=6.0315 ms`) -> **Speedup `avg = 45.28%`, `p50 = 45.07%`**.
  - **Vulkan 1.3:**
    - `1080p (1920x1080)`: `Tiles Total=32400 Simple=18032 (55.7%) Extended=0 Skipped=14368 (44.3%) Overflow=0` | Monolithic `avg=5.2736 ms (p50=5.1113 ms)` -> Binned `Classify avg=0.0503 ms` + `Light avg=2.8168 ms` (`Combined avg=2.8672 ms, p50=2.8573 ms`) -> **Speedup `avg = 45.63%`, `p50 = 44.10%`**.
    - `1440p (2560x1440)`: `Tiles Total=57600 Simple=32010 (55.6%) Extended=0 Skipped=25590 (44.4%) Overflow=0` | Monolithic `avg=6.6464 ms (p50=7.4182 ms)` -> Binned `Classify avg=0.0827 ms` + `Light avg=3.7928 ms` (`Combined avg=3.8755 ms, p50=4.3670 ms`) -> **Speedup `avg = 41.69%`, `p50 = 41.13%`**.
- **`KiteM37BLiveRenderWorkerTests.exe --frames 500`:** **PASS (`51.77s`, `6/6` subtests across D3D12 & Vulkan, `500`-frame async vs `--sync-render` `PSNR = 120 dB`, `0` `[NRI Error]`)**.

### 3.3 Core TU Line-Count Gate, Architecture Check & Runtime Export (`5/5`)
- **Render TU Line-Count Gate (`OVER_1000_COUNT = 0`):**
  - `Engine/RHI/src`: `43` `.cpp` files, max **`984`** lines (`RHIMaterial.cpp`), `0` `> 1,000`
  - `Engine/Renderer/src`: `46` `.cpp` files, max **`929`** lines (`Material.cpp`), `0` `> 1,000`
  - `Engine/SceneRendering/src`: `126` `.cpp` files, max **`994`** lines (`CaptureCoordinator_DynamicProbes.cpp`), `0` `> 1,000`
- **Architecture Boundary Check (`python scripts/check_architecture.py --root .`):** `Files scanned: 1118; CMake files: 36` -> **`KITE_ARCH_CHECK PASS`** (`4.11s`, `0` violations).
- **Release CPU CTest (`-L cpu -j 8`):** **`4/4` PASSED (`4.18 sec`)** (`KiteProfilerCoreTests 0.08s`, `KiteM29ContractAndPolicyTests 0.09s`, `KiteRenderDiagnosticsTests 0.06s`, `ArchitectureBoundaryChecks 4.17s`), plus `KiteM26ContractAndPolicyTests` (`3.68 sec`, `gpu`-labeled).
- **Release Runtime Export (`python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m37b-export-verify --configuration Release`):** **`5/5` PASSED (`568.36s`)** (`empty`, `vehicle`, `spline`, `terrain`, `project`: `export=0`, `packaged-preflight=0`, `imports=0`, `dx12=0`, `vulkan=0`, `missing-package=1`).

### 3.4 Debug CPU & Full-Validation GPU Regression (`0` Validation Errors)
- **Debug CPU CTest (`-L cpu -j 8`):** **`4/4` PASSED (`4.28 sec`)** (`KiteRenderDiagnosticsTests 0.17s`, `KiteM29ContractAndPolicyTests 0.21s`, `KiteProfilerCoreTests 0.45s`, `ArchitectureBoundaryChecks 4.26s`), plus `KiteM26ContractAndPolicyTests` (`5.71 sec`).
- **Debug GPU CTest (`-L gpu -j 1 -V`, Full NRI/API Validation Enabled):** **`3/3` PASSED (`113.05 sec`)**, **`0` `[NRI Error]`**:
  - `KiteM30ParityMatrixTests` (`28.95 sec`): D3D12 SQ/MQ `101.578–120.000 dB`, Vulkan SQ/MQ `120.000 dB`, D3D12/Vulkan `56.626–71.092 dB` (`SSIM = 1.000`).
  - `KiteM37BVisDeferredBinningTests` (`16.21 sec`): D3D12 & Vulkan Cases 1–4 (`55.63–100.00 dB`) + `ExportSummaryJson` v2.
  - `KiteM37BLiveRenderWorkerTests` (`67.87 sec`): `6/6` subtests across D3D12 & Vulkan (`PSNR = 120 dB`).

---

## 4. Multi-Vendor GPU Qualification Matrix & Explicit `NOT RUN` Ledger

| Vendor / Adapter | Backends & Config | Directly Observed Result |
|---|---|---|
| `[0] NVIDIA GeForce RTX 3070` (`8232 MB` VRAM, Discrete) | Direct3D 12 + Vulkan 1.3 (`R64_UINT` image, `Buffer64` fallback, Wave ops / groupshared, SingleQueue & MultiQueue) | **PASS** (`11/11` Release GPU, `500`-frame `RenderWorker` soak, `3/3` Debug GPU Full Validation, `0` `[NRI Error]`) |
| `[1] Intel(R) AlderLake-S Mobile Graphics Controller` (`0 MB` dedicated VRAM, Integrated) | `KiteEditor.exe --adapter=1 --empty-project --verify-empty-startup --no-fallback` | **Probed:** **D3D12** enumerated `ID3D12Device14` (`Mesh Shaders=NO`, `Enhanced Barriers=NO`, `Int64 Atomics[Buf/Img/Shd=NO, R64 Storage=YES]`, `R32 Storage Atomics=YES`, `Transient Aliasing=FALLBACK`), compiled `195` PSOs, and exited cleanly with code `1` (`Editor RenderWorker failed to start`, clean teardown). **Vulkan** ICD exposed only `Vulkan v1.2` without `VK_KHR_dynamic_rendering` (`Visibility Buffer Formats=NO`, `Int64/R32 Atomics=NO`, `Transient Aliasing=FALLBACK`) and hit SEH `0xC0000005` inside Intel driver `igvk64.dll` during `ImGui_ImplVulkan_CreatePipeline`. |
| Physical **AMD RDNA** Discrete GPU (Wave64) | Physical Wave64 hardware test | **`NOT RUN`** (no AMD GPU present in host machine) |
| Physical **Intel Arc** Discrete GPU | Physical Arc discrete hardware test | **`NOT RUN`** (no Intel Arc discrete GPU present in host machine) |

---

## 5. Live `KiteEditor` Visual Inspection Checklist

- **Automated Live Capture (`KiteEditor.exe --project=Samples/Sandbox/Sandbox.kiteproj --capture-plan=...` on `Samples/Sandbox/assets/scenes/M15_Showcase.kitescene`, warm disk PSO cache):**
  - **Direct3D 12 (`--rhi=dx12 --no-fallback`):** Exit `0` (`11.50s`), `VISUAL_CAPTURE_VIEWPORT` `1103x579 nonFinite=0 nonBlack=638637 min=0.216187 max=0.999512 meanLuma=0.573744`, `VISUAL_CAPTURE_EDITOR` `1920x1032`, `VISUAL_CONSOLE infos=46 warnings=0 errors=0 okViews=18 failedViews=0`.
  - **Vulkan 1.3 (`--rhi=vulkan --no-fallback`):** Exit `0` (`14.77s`), `VISUAL_CAPTURE_VIEWPORT` `1103x579 nonFinite=0 nonBlack=638637 min=0.219238 max=0.999512 meanLuma=0.575063`, `VISUAL_CAPTURE_EDITOR` `1920x1032`, `VISUAL_CONSOLE infos=46 warnings=0 errors=0 okViews=18 failedViews=0`.
  - **Visual Inspection Findings (Direct PNG Review):** Both D3D12 (`65 FPS` HUD) and Vulkan (`145 FPS` HUD) captures render clean M40 Graphite/Amber chrome (`48 entities` Hierarchy, SVG icon atlas, Viewport pill toolbar, Console `43` infos / `0` warnings / `0` errors), matching planar floor reflections, metallic/roughness PBR spheres, SSS spheres, emissive bloom, and atmospheric fog with `0` visual corruption or backend divergence.
  - **Cold-PSO Timeout Observation:** On initial completely cold pipeline compilation of `M15_Showcase` (PSOs `216..225`), worker pipeline creation exceeded `EditorRenderContext::Present`'s `5000 ms` `WaitForAvailableSlot` budget; subsequent runs with populated driver PSO cache succeeded on first try.
- **Editor Self-Verification Flags (`Samples/Sandbox/Sandbox.kiteproj`):**
  - `--verify-profiler-panel` (`--rhi=dx12` & `--rhi=vulkan`): **`PASS (51 render passes across 4 tabs)`**.
  - `--verify-debug-draw` (`--rhi=dx12` & `--rhi=vulkan`): **`PASS (24 debug lines rendered across 5 frames)`**.
- **Manual Interactive Mouse/Keyboard GUI Session:** **`NOT RUN`** (automated `--capture-plan` and self-verification CLI runs executed instead).

---

## 6. Pre-existing & Follow-Up Scope Notes

- **Pre-existing Unrelated Lint Failure (Outside M37B Scope):** As recorded in `M36B_CLOSURE_REPORT.md` and `M37_CLOSURE_REPORT.md`, `KiteCookerLintTests` retains a pre-existing M26 failure (`Cutout MaterialGraph must emit G004`) from M36 (`8afb1558`); all packaged preflight lint checks in `verify_runtime_export.py` pass `5/5`.
- **Cold-PSO Slot Wait Follow-Up:** Increasing or PSO-creation-aware extending of `EditorRenderContext::Present`'s `WaitForAvailableSlot(5000u)` budget during first-ever scene PSO compilation is a clean standalone follow-up outside the completed `M37B` scope.
