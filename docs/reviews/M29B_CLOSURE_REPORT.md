# Milestone 29B Closure Report — Render Architecture Hardening, Concurrency & Transient VRAM

- **Branch:** `main`
- **Structure:** `5` Release Waves (`Waves 0–4`) / `10` Batches (`M29B-A0`..`M29B-E2`) / `21` Atomic Checkpoints (`M29B-A0.1`..`M29B-E2.2`) across Phase `58B`
- **Status:** **Completed & Verified** (`C29B-01`..`C29B-14`; Debug `verify_runtime_export.py` and interactive live `KiteEditor` GUI viewport inspection explicitly marked `NOT RUN`)
- **Specifications:** [`PLAN.md`](../milestones/MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md)

---

## 1. Checkpoint Commit Summary

| Checkpoint | Commit SHA | Summary |
|---|---|---|
| `M29B-A0.1` | `e4aaa3ef` | Added `IRenderFeature` / `RenderFeatureRegistry` seam and fixed cubemap storage UAV view type (`TEXTURE_CUBE` vs `TEXTURE_2D`). |
| `M29B-A0.2` | `09459ff7` | Decomposed monolithic `RHISceneRenderer`, `SceneExtraction`, and `VirtualGeometryStreamer` TUs into `<= 1,000`-line files. |
| `M29B-A1.2a` | `aae40ab9` | Retired legacy single-stage `VisBufferResolve.hlsl`/`ResolveStagePass`, dropped `RenderMaterialData::AlbedoPath`, unified `QueryRendererCapabilities` atop `RHIDeviceCapabilities` + `RenderBackendPolicy`, and allowed `space8` `t9` in `ValidateVisMaterialEvalLayout`. |
| `M29B-A1.1a` | `278cd7d9` | Mechanically decomposed `5` remaining `> 2,000`-line `Engine/SceneRendering` pass TUs to `<= 1,000` lines. |
| `M29B-A1.1b` | `bb95b729` | Mechanically decomposed all remaining `10` `> 1,000`-line `Engine/SceneRendering` pass TUs (`112` `.cpp` files total, `0` exceeding `1,000` lines). |
| `M29B-A1.2` | `14ec5132` | Added `Tests/src/Test_M29BFeatureModularity.cpp` (`KiteM29BFeatureModularityTests`) validating `IRenderFeature` contracts, `RenderCapabilities`, and Indexed Indirect VisBuffer parity, completing Wave 0. |
| `M29B-B1.1` | `25f8738c` | Implemented Zero-String `RenderWorld` 2.0 (`RenderMaterialTable` / `RenderMeshTable` handle tables), VRAM-budgeted `ImageTextureCache` LRU, `MaterialTextureCache` fast paths, and integer `MaterialDedupeKey` handles. |
| `M29B-B1.2` | `4c283397` | Integrated M24 `TrackedTempAllocator` per-frame scratch arena (`4 MB` zero-overflow peak `98,304 B`) and zero-copy `RenderWorker` snapshot handoff. |
| `M29B-B2.1` | `a33fd373` | Implemented monotonic per-entity `TransformEpoch` tracking and incremental scatter-staged delta updates in `GPUInstanceStream`. |
| `M29B-B2.2` | `af89fe1c` | Added `Tests/src/Test_M29BExtractionAndDeltaUpload.cpp` (`KiteM29BExtractionAndDeltaUploadTests`), completing Wave 1. |
| `M29B-C1.1` | `c1f136e2` | Unified `RenderGraph` v2 with transient allocation planning and automated multi-view Dead-Pass Culling. |
| `M29B-C1.2` | `47dba41c` | Added per-subresource `(MipRange, ArraySliceRange)` RDG barrier tracking & batch coalescing and migrated prefilter/VSM passes. |
| `M29B-C2.1` | `e5ccce4d` | Implemented byte-offset interval-packed transient heap aliasing (`RHITransientAliasing`, honoring D3D12 Heap Tier 1/2 & Vulkan aliasing), `RHITransientResources::ProbeAliasing()`, and `SupportsTransientResourceAliasing` unlock. |
| `M29B-C2.2` | `06f8a653` | Added `Tests/src/Test_M29BUnifiedRDGAndAliasing.cpp` (`KiteM29BUnifiedRDGAndAliasingTests`), completing Wave 2. |
| `M29B-D1.1` | `c8181d3d` | Provisioned 3-queue NRI ownership (`Graphics`, `AsyncCompute`, `AsyncCopy` w/ fallback aliasing) and RDG cross-queue Timeline Semaphore synchronization. |
| `M29B-D1.2` | `80856f47` | Scheduled `VFXSim`/`ClusterLightCull`/`GTAO`/`FroxelFog` on `AsyncCompute` & `VPAG` uploads on `AsyncCopy`, optimized `ClusterLightCull.hlsl` active-cluster culling, wired `VolumetricFog.hlsl` to `space3` clustered lights (`<= 1,024`), and added rotated Poisson fallback CSM. |
| `M29B-D2.1` | `3ebe9673` | Enabled `SupportsRenderWorkerOwnership = true` dedicated render-thread ownership marshaling and `enkiTS` Async PSO background compilation atop `RHIDriverPipelineCache`. |
| `M29B-D2.2` | `7521b653` | Added `Tests/src/Test_M29BMultiQueueAndConcurrency.cpp` (`KiteM29BMultiQueueAndConcurrencyTests`), completing Wave 3. |
| `M29B-E1.1` | `1503ae4d` | Decoupled `ViewContext` `InternalRenderExtent` (`RenderScale` `0.50–1.00`) vs native `OutputDisplayExtent`, wired TAA/ToneMapping upscale, scaled `RHIObjectPicker` coordinates (`PickScaled`), and exposed the Editor DRS slider (`RenderFXPopup`). |
| `M29B-E1.2` | `a4d65c5e` | Implemented ring-buffered (`512` slots/queue) per-queue GPU Crash Breadcrumbs (`RHIGPUBreadcrumbTracker` via NRI `CmdCopyBuffer`), wired pass/AsyncCopy observers into `RHIDevice::ObserveResult`, and verified simulated TDR `DEVICE_LOST` + `DeviceEpoch` recovery. |
| `M29B-E2.1` | `13980254` | Surfaced M29B multi-queue timeline, Async PSO, DRS extent, GPU breadcrumbs & transient aliasing telemetry in `ProfilerPanel`; synced `ClusterClearActiveMaskCS`/`ClusterMarkActiveCS` into `ShaderPrewarmer`; ran full Debug/Release regression & `verify_runtime_export.py` `5/5`. |
| `M29B-E2.2` | Pending head | Archived `docs/reviews/M29B_CLOSURE_REPORT.md` and updated `PLAN.md` + `ROADMAP.md`. |

---

## 2. Canonical Requirement Traceability (`C29B-01`..`C29B-14`)

| Req ID | Verification Evidence | Result |
|---|---|---|
| `C29B-01` | `IRenderFeature` / `RenderFeatureRegistry` active; all `112` `.cpp` TUs under `Engine/SceneRendering/src/` are `<= 1,000` lines (`OversizeCppCount=0`; largest `RHIShadowDepthAtlas.cpp` at `928` lines); `KiteM29BFeatureModularityTests` PASS (D3D12 & Vulkan). | **PASS** |
| `C29B-02` | Legacy single-stage `VisBufferResolve.hlsl`, `ResolveStagePass`, and `RenderMaterialData::AlbedoPath` removed; `QueryRendererCapabilities` reads live `RHIDeviceCapabilities` + `RenderBackendPolicy`; `VisIndexed: visActive=1 eligible=1 fwdFallback=0` on D3D12 & Vulkan. | **PASS** |
| `C29B-03` | Zero-String `RenderWorld` 2.0 handle tables (`RenderMaterialTable` / `RenderMeshTable`), `MaterialDedupeKey` integer keys, `ImageTextureCache` LRU (`> 512` textures sustained w/ `0` eviction re-uploads; bounded LRU eviction test `entries=2 resident=524288 evictions=2`), and `TrackedTempArena` (`cap=4194304 peak=98304 overflows=0`) verified in `KiteM29BExtractionAndDeltaUploadTests`. | **PASS** |
| `C29B-04` | `GPUInstanceStream` monotonic `TransformEpoch` + incremental scatter-staged delta updates verified across multi-frame mutations (`upInst=10/2000`, `upBytes=2560/512000` for 10 dirty instances out of 2,000) in `KiteM29BExtractionAndDeltaUploadTests`. | **PASS** |
| `C29B-05` | `RenderGraph` v2 unifies transient planning & execution: CPU Dead-Pass Culling (`total=6 live=3 culledPasses=3 culledTransients=2`), subresource `(MipRange, ArraySliceRange)` barrier coalescing (`emittedTexBarriers=7, valErrors=0`), and live scene parity (`PSNR=120 dB`) verified in `KiteM29BUnifiedRDGAndAliasingTests`. | **PASS** |
| `C29B-06` | `RHITransientResources::ProbeAliasing()` validates D3D12 & Vulkan aliasing at init; `1440p UnifiedRDG` achieves `committedMB=166 -> aliasedMB=91` (**`45.1807%` reduction**, exceeding `30%` target), `aliasEvents=3`, `heaps=1`, live-scene `usesAliasing=1, aliasEvents=7, psnr=120 dB`. | **PASS** |
| `C29B-07` | Hardware `AsyncCompute` timeline overlap (`batches=3, crossWaits=4, PSNR=120 dB`), active-cluster `ClusterLightCull`, `space3` clustered `VolumetricFog`, and rotated Poisson fallback CSM verified at `256` lights (Debug) and `512` lights (Release: `frameWallMs=12.8865 ms` D3D12 / `9.8736 ms` Vulkan, `PSNR=120 dB`) in `KiteM29BMultiQueueAndConcurrencyTests`. | **PASS** |
| `C29B-08` | Hardware `AsyncCopy` DMA `VPAG` uploads verified (`pages=34, asyncCopySubs=10`) with `0` NRI validation errors across D3D12 & Vulkan in `KiteM29BMultiQueueAndConcurrencyTests` + `KiteM26StreamingTests`. | **PASS** |
| `C29B-09` | Dedicated `RenderWorker` thread ownership (`ownership=1`) verified across `60/60` frames (Debug) and `500/500` frames (Release) on both D3D12 & Vulkan (`Subtest 4`). | **PASS** |
| `C29B-10` | `enkiTS` Async PSO background compilation atop `RHIDriverPipelineCache` with deterministic fallback verified (`submitted=2, completed=2` D3D12; `submitted=4, completed=4` Vulkan) in `Subtest 5`. | **PASS** |
| `C29B-11` | `ViewContext` `InternalRenderExtent` (`0.50..1.00`) vs `OutputDisplayExtent`, clamping (`0.20 -> 0.50` w/ fallback diagnostic), TAA upscale (`0.75` `384x216 -> 512x288` `PSNR=35.276 dB` D3D12 / `35.2757 dB` Vulkan in Release; `34.8402 dB` / `34.8394 dB` Debug), `PickScaled`, and `RenderService::PickEntity` (`PickerEntity=1`) verified in `Subtest 6` + Editor DRS UI slider. | **PASS** |
| `C29B-12` | Ring-buffered `RHIGPUBreadcrumbTracker` (`512` slots/queue) verified across live Graphics/AsyncCompute, direct AsyncCopy probe (`frame=77`), and simulated TDR `DEVICE_LOST` attribution (`ActiveIncompletePass="M29B_SimulatedTDRPass"`, `Epoch 3->4` D3D12, `Epoch 7->8` Vulkan) w/ full post-recovery render in `Subtest 7`. | **PASS** |
| `C29B-13` | M24 `ProfilerPanel` Tab 1/2/3 M29B telemetry added (`ProfilerPanel.hpp` untouched; `KiteRenderDiagnosticsTests` PASS); `check_architecture.py` (`1058` files, `0` violations), Debug (`515/515`) & Release (`937/937`) builds, CPU suites (`30/30`), dual-backend GPU suites, and Release `verify_runtime_export.py` (**`5/5`** Strict VFS) all PASS. | **PASS** |
| `C29B-14` | Archived `docs/reviews/M29B_CLOSURE_REPORT.md` with full ledger, observed telemetry, and handoff into M30, M36, M37, and M39. | **PASS** |

---

## 3. Directly Observed Metrics & Verification Matrix

- **Architecture Boundary & File Size Gates:**
  - `python scripts/check_architecture.py --root .`: `Files scanned: 1058; CMake files: 36; KITE_ARCH_CHECK PASS` (`0` violations).
  - `Engine/SceneRendering/src/*.cpp`: `TotalSceneRenderingCppFiles=112`, `OversizeCppCount=0` (top 5: `RHIShadowDepthAtlas.cpp=928`, `RHISceneRendererPasses_SlotsAndSkinning.cpp=923`, `CaptureCoordinator_Stamps.cpp=922`, `SceneExtraction_Entities.cpp=922`, `CaptureCoordinator_DynamicProbes.cpp=913`).
- **Full Builds (`Ninja Multi-Config`, `-j 8` via watchdog):**
  - Debug: `515/515` steps PASS (plus targeted Release/Debug rebuilds after `ShaderPrewarmer.cpp` sync PASS).
  - Release: `937/937` steps PASS (plus targeted Release rebuild after `ShaderPrewarmer.cpp` sync PASS).
- **CPU CTest Suite (`-L cpu -j 8`):**
  - Debug: **30/30 PASS** (`100%`).
  - Release: **30/30 PASS** (`100%`, `5.81 sec` real; includes `ArchitectureBoundaryChecks`, `KiteProfilerCoreTests`, `KiteRenderDiagnosticsTests`, `KiteM28ContractAndPolicyTests`, `KiteM29ContractAndPolicyTests`, `KiteCookerLintTests`).
  - Targeted post-`ShaderPrewarmer.cpp` re-check: Release `KiteCookerLintTests` PASS; Debug `KiteM29DiagnosticsAndLintTests` (`15.31 sec`) PASS.
- **Sequential Debug GPU Suites (`-j 1`, Validation Layers ON — `NVIDIA GeForce RTX 3070`):**
  - **8/8 PASS** (`181.50 sec` total, `DebugNriErrorCount=0`):
    - `KiteM26StreamingTests` (`31.00 sec`)
    - `KiteM29BFeatureModularityTests`
    - `KiteM29BExtractionAndDeltaUploadTests`
    - `KiteM29BUnifiedRDGAndAliasingTests`
    - `KiteM29BMultiQueueAndConcurrencyTests` (`7/7` subtests D3D12 & Vulkan; DRS `0.75` PSNR `34.8402 dB` / `34.8394 dB`, `60/60` RenderWorker)
    - `KiteM29VSMTests`
    - `KiteM29SkeletalNaniteTests` (`14.36 sec`)
    - `KiteM29DiagnosticsAndLintTests` (`20.15 sec`, plus `15.31 sec` post-`ShaderPrewarmer.cpp` rebuild)
- **Sequential Release GPU Scorecard & Stress (`NVIDIA GeForce RTX 3070`, `ReleaseNriErrorCount=0`):**
  - `KiteM29BFeatureModularityTests`: `VisIndexed: visActive=1 eligible=1 fwdFallback=0` (D3D12 & Vulkan).
  - `KiteM29BExtractionAndDeltaUploadTests`: `ScratchStats cap=4194304 peak=98304 overflows=0`; `Delta upInst=10/2000 upBytes=2560/512000` (D3D12 & Vulkan).
  - `KiteM29BUnifiedRDGAndAliasingTests`:
    - CPU Dead-Pass Culling: `total=6 live=3 culledPasses=3 culledTransients=2`
    - CPU 2D Aliasing Plan: Tier 0 `188.312 MB -> 114.438 MB` (`3` heaps, `4` events); Tier 1 `188.312 MB -> 98.4375 MB` (`1` heap, `5` events)
    - Subresource Mip Chain (D3D12 & Vulkan): `emittedTexBarriers=7 valErrors=0`
    - `1440p UnifiedRDG` (D3D12 & Vulkan): `committedMB=166 -> aliasedMB=91` (`45.1807%` reduction, `1` heap, `3` alias events, `1` culled pass/transient)
    - `LiveSceneTransientParity` (D3D12 & Vulkan): `usesAliasing=1 aliasEvents=7 psnr=120 dB`
  - `KiteM29BMultiQueueAndConcurrencyTests --stress-frames 500` (D3D12 / Vulkan):
    - Subtest 1 (`AsyncCompute`): `batches=3, crossWaits=4, PSNR=120 dB` / `batches=3, crossWaits=4, PSNR=120 dB`
    - Subtest 2 (`512` lights): `frameWallMs=12.8865 ms, PSNR=120 dB` / `frameWallMs=9.8736 ms, PSNR=120 dB`
    - Subtest 3 (`AsyncCopy`): `pages=34, asyncCopySubs=10` / `pages=34, asyncCopySubs=10`
    - Subtest 4 (`RenderWorker` stress): `frames=500/500, ownership=1` / `frames=500/500, ownership=1`
    - Subtest 5 (`AsyncPSO`): `submitted=2, completed=2` / `submitted=4, completed=4`
    - Subtest 6 (`DRS 0.75` `384x216 -> 512x288`): `PSNR=35.276 dB, PickerEntity=1` / `PSNR=35.2757 dB, PickerEntity=1`
    - Subtest 7 (`Breadcrumbs + Simulated TDR DEVICE_LOST`): `Epoch 3->4` recovered / `Epoch 7->8` recovered
- **Shipping Strict VFS Export (`scripts/verify_runtime_export.py` `--configuration Release`):**
  - **5/5 PASS** (`empty`, `vehicle`, `spline`, `terrain`, `project` — export, preflight, imports, Direct3D 12 `exit 0`, Vulkan `exit 0`, and missing-package rejection `exit 1`). Note: fixed missing `ClusterClearActiveMaskCS` / `ClusterMarkActiveCS` entries in [`ShaderPrewarmer.cpp`](../../Engine/Cooker/src/ShaderPrewarmer.cpp) discovered during first export run.
- **Explicit `NOT RUN` Scope:**
  - `verify_runtime_export.py --configuration Debug`: **`NOT RUN`** (Shipping/Strict VFS verification was run on Release).
  - Live interactive `KiteEditor` GUI visual viewport inspection (RenderFX DRS slider dragging and live ProfilerPanel tab layout inspection by eye): **`NOT RUN`**.

---

## 4. Handoff to Downstream Milestones (`M30`, `M36`, `M37`, `M39`)

- **M30 Performance Profiling, Parity & Master Rollout:** Ready to qualify `AsyncCompute`, `AsyncCopy`, `SupportsRenderWorkerOwnership = true`, placed transient heap aliasing (`~45.2%` at 1440p), `RenderScale` DRS, and `ProfilerPanel` telemetry under M30's `1,000`-frame open-world benchmark matrix (`ARCHITECTURE.md §4.6` keeps `SupportsParallelCommandRecording` / `RHIPrimaryCommandBatch` view splitting and `VisDeferredLighting` shading-tile splitting telemetry-gated on M30 `C30-03` thresholds of `> 3.0 ms` command recording and `> 2.0 ms` deferred lighting).
- **M36 Material System 2.0:** `AsyncCopyQueue` DMA infrastructure cleanly hosts future `.kitetex` mip streaming; `RenderWorld` 2.0 material tables & integer `MaterialDedupeKey` isolate bindless descriptor churn cleanly.
- **M37 Lighting & Atmosphere 2.0:** Timeline-synchronized `AsyncComputeQueue` slots and `RenderGraph` v2 transient aliasing accommodate `VolumetricClouds`, multi-cascade DDGI, and half-res temporal passes with `0` hand-written barriers.
- **M39 Visual FX 2.0:** `InternalRenderExtent` / `OutputDisplayExtent` DRS seam and `Half`/`Quarter`-res transient RDG support drop cleanly onto M29B's unified graph and `AsyncComputeQueue`.
- **Intentional Architectural Boundary Retained (`ARCHITECTURE.md §4.6`):** Zero full `FScene` ECS mirror rewrite unless open-world scene extraction hits `50,000–100,000+` EnTT entities exceeding `2–3 ms` CPU or long-lived `M16` HW Ray Tracing BLAS/TLAS instance ownership requires persistent proxies.
