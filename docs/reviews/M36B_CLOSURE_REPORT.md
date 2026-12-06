# Milestone 36B Closure Report — Pre-M37 Render Hardening, VSM/Vulkan Optimization, Reversed-Z & RDG Blackboard

**Branch:** `feat/m36-material-2.0`  
**Phase:** `65B.0`–`65B.2` (`3` Release Waves / `6` Batches / `12` Logical Checkpoints `M36B-A0.1`..`M36B-C2.2` landed across commits `84d6576d`..`HEAD`)  
**Status:** **Completed & Verified** (`C36B-01`..`C36B-10`; interactive `KiteEditor` GUI visual inspection explicitly marked `NOT RUN`)  
**Specification:** [`PLAN.md`](../milestones/MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md)

---

## 1. Commit Summary (`M36B-A0.1`..`M36B-C2.2`)

| Commit SHA | Scope / Checkpoints | Summary |
|---|---|---|
| `84d6576d` | `M36B-A0.1` (Wave 0) | Short-circuited `VSMDirtyPyramid`, `VSMClusterCull`, and `VSMShadowRaster` when `GetDirtyTileCount() == 0`, skipped redundant `space9` re-population, and replaced per-level `AddGlobal` barriers with buffer-scoped `RHIBarrierGroup`s. |
| `caa5d442` | `M36B-A0.2` (Wave 0) | Added SM 6.0 Wave Prefix Sum compaction in `VSMClusterCull.hlsl` and lowered the SW raster threshold to micro-clusters. |
| `c6854740` | `M36B-A1.1` (Wave 0) | Rewrote `VSMClusterRasterSW.hlsl` (`128` threads/group, incremental edge stepping, backface culling, early-Z) and added per-tile bounds culling + early-Z in `VSMClusterRasterHW.hlsl`. |
| `e39a413e` | `M36B-A1.2` (Wave 0) | Added opaque VSM raster path optimizations, cone culling, dynamic BVH depth clamping, and `KiteM36BVSMAndVulkanPerfTests` achieving D3D12/Vulkan VSM parity. |
| `aec7cc4e` | `M36B-B1.1` (Wave 1) | Introduced `Engine/Resources/Shaders/KiteDepthCommon.hlsli` (`KITE_REVERSED_Z`), flipped `PerspectiveCamera` main-view projection, depth clears (`0.0f`), and main-view PSO comparisons (`Greater`/`GreaterEqual`) while isolating ortho directional shadows. |
| `2e7c847c` | `M36B-B1.2` (Wave 1) | Converted 64-bit Visibility Buffer clears (`0ull`), atomic compares (`InterlockedMax`), `HiZ.hlsl` conservative `min`-pyramid reductions, and `GPUClusterCull.hlsl` occlusion tests to Reversed-Z. |
| `925c44b3` | `M36B-B2.1` (Wave 1) | Migrated depth-consuming shaders (atmosphere/skybox, TAA, SSR, GTAO, SSS, decals, fog, velocity, VSM page marking, VFX, ObjectID, DDGI, MaterialGraph `SceneDepth`/`PixelDepth`) and CSM/cluster camera projection math to Reversed-Z. |
| `4f8f57ad` | `M36B-B2.2` (Wave 1) | Added `KiteReversedZPrecisionTests` proving `2 cm` coplanar separation at `4 km` and `12 km` with `0` Z-fighting across Forward+ and Nanite SW/HW VisBuffer. |
| `6ec85c6b` | `M36B-C1.1` (Wave 2) | Added typed, arena-backed `RenderFrameBlackboard` and replaced `void* FrameState` in `RenderFeatureContext`. |
| `88cc6f31` | `M36B-C1.2` (Wave 2) | Refactored the built-in `IRenderFeature` modules (`RenderFeature.cpp`, `RenderFeature_VisibilityAndLighting.cpp`, `RenderFeature_AtmosphereAndPost.cpp`) to declare transient resources and pass bindings via `RenderFrameBlackboard`, retiring the large `FrameRecordState` unpack lists. |
| `ed379843` | `M36B-C2.1` (Wave 2) | Eliminated steady-state allocations in `RenderGraph::Compile()` (`PassNameHash` + reusable `m_CompileScratch`), `RenderGraph::BeginPass()`, and stack pass descriptor builders. |
| `HEAD` | `M36B-C2.2` (Wave 2) | Added `KiteM36BBlackboardAndZeroAllocTests`; eliminated remaining RHI/RDG recording allocations and per-pass overhead (cached `space9` & `UniqueDeps`, persistent upload mapping, batched `GPUClusterDAGSelector` barriers & dynamic BVH depth cap, cached `ClassifyRenderPassGroup`, lazy fence polling, string-recycled diagnostics & timestamp pass names, retained-descriptor barrier fast path); fixed VSM `SubmitSequence`/`AllocationSequence` monotonicity & camera-filtered bootstrap across `CameraCut` for multi-queue parity. |

---

## 2. Canonical Requirement Traceability (`C36B-01`..`C36B-10`)

| Req ID | Verification Evidence | Result |
|---|---|---|
| `C36B-01` | `KiteM36BVSMAndVulkanPerfTests` (`CleanDirty=0 CleanBins=0 HitRate=1.000` on D3D12 & Vulkan; buffer-scoped BVH barrier batching) | **PASS** |
| `C36B-02` | `KiteM36BVSMAndVulkanPerfTests` (SM 6.0 Wave Prefix Sum compaction & strict SW micro-cluster threshold) | **PASS** |
| `C36B-03` | `KiteM36BVSMAndVulkanPerfTests` + `KiteM29VSMTests` (`MeanMoveHit=1 MinMoveHit=1`, `MarkLoc=100 SpotLit=1` on D3D12 & Vulkan) | **PASS** |
| `C36B-04` | `KiteM36BVSMAndVulkanPerfTests` (30 active frames `--no-validation`: `D3D12 = 2.413–2.486 ms`, `Vulkan = 2.710–2.718 ms`, `Ratio = 1.09–1.12x <= 1.25x`, `PSNR = 61.72–69.07 dB`) + `KiteM29ScorecardTests` | **PASS** |
| `C36B-05` | `KiteReversedZPrecisionTests` (CPU Reversed-Z math & `12 km` `62 ULPs` separation; isolated ortho shadow depth) | **PASS** |
| `C36B-06` | `KiteReversedZPrecisionTests` (SW/HW Nanite VisBuffer `InterlockedMax`, `HiZ` min-pyramid, `GPUClusterCull`) | **PASS** |
| `C36B-07` | `KiteReversedZPrecisionTests` (`4 km` & `12 km` `2 cm` coplanar separation, `0` Z-fighting on D3D12 & Vulkan) + `KiteM30ParityMatrixTests` | **PASS** |
| `C36B-08` | `KiteM36BBlackboardAndZeroAllocTests` (`[M36B-UNIT] RenderFrameBlackboard checks PASSED`, `NaniteTelemetry.Active` via blackboard/features) + `KiteM29BFeatureModularityTests` | **PASS** |
| `C36B-09` | `KiteM36BBlackboardAndZeroAllocTests` (`CompileAllocs=0 SchedulerAllocs=0`, Debug `CRTAllocs(LiveCompile/Desc/BeginPass)=0/0/0`, 3x Release `Record p95 < 1.5 ms` on both backends) | **PASS** |
| `C36B-10` | `check_architecture.py` (`0` violations), Debug (`7/7`) & Release (`5/5`) GPU CTest, Debug `KiteM29ContractAndPolicyTests`, `verify_runtime_export.py` (`5/5`), interactive `KiteEditor` GUI `NOT RUN` | **PASS** (Interactive Editor GUI: `NOT RUN`) |

---

## 3. Directly Observed Benchmarks, Parity & Verification Results

### Release Scorecards (NVIDIA GeForce RTX 3070, Direct3D 12 & Vulkan 1.3)

1. **`KiteM36BBlackboardAndZeroAllocTests.exe --no-validation --frames 60` (`3/3` consecutive runs PASS, `cl/link` idle):**
   - **Run 1:**
     - Direct3D 12: `Compile(p50/p95) = 0.027 / 0.030 ms` | `Record(p50/p95) = 1.023 / 1.258 ms` | `TotalCPU(p50/p95) = 2.198 / 2.581 ms` | `ParityPSNR = 120.0 dB`
     - Vulkan 1.3: `Compile(p50/p95) = 0.028 / 0.031 ms` | `Record(p50/p95) = 0.858 / 1.089 ms` | `TotalCPU(p50/p95) = 1.713 / 2.047 ms` | `ParityPSNR = 120.0 dB`
   - **Run 2:**
     - Direct3D 12: `Compile(p50/p95) = 0.027 / 0.031 ms` | `Record(p50/p95) = 1.015 / 1.171 ms` | `TotalCPU(p50/p95) = 2.156 / 2.481 ms` | `ParityPSNR = 120.0 dB`
     - Vulkan 1.3: `Compile(p50/p95) = 0.026 / 0.041 ms` | `Record(p50/p95) = 0.800 / 1.123 ms` | `TotalCPU(p50/p95) = 1.600 / 1.948 ms` | `ParityPSNR = 120.0 dB`
   - **Run 3:**
     - Direct3D 12: `Compile(p50/p95) = 0.027 / 0.034 ms` | `Record(p50/p95) = 0.999 / 1.188 ms` | `TotalCPU(p50/p95) = 2.162 / 2.408 ms` | `ParityPSNR = 120.0 dB`
     - Vulkan 1.3: `Compile(p50/p95) = 0.031 / 0.044 ms` | `Record(p50/p95) = 0.981 / 1.450 ms` | `TotalCPU(p50/p95) = 1.953 / 2.570 ms` | `ParityPSNR = 120.0 dB`

2. **`KiteM36BVSMAndVulkanPerfTests.exe --no-validation --frames 30` (`2/2` runs PASS):**
   - **Run 1:** `Direct3D12 CleanDirty=0 CleanBins=0 HitRate=1.000 VSMTotal=2.486 ms` (`Mark=0.169, Dirty=0.016, Cull=0.891, Raster=1.410`) | `Vulkan CleanDirty=0 CleanBins=0 HitRate=1.000 VSMTotal=2.718 ms` (`Mark=0.175, Dirty=0.019, Cull=1.149, Raster=1.375`) | `Ratio=1.09x` | `D3D12 vs Vulkan PSNR = 61.72 dB`
   - **Run 2:** `Direct3D12 CleanDirty=0 CleanBins=0 HitRate=1.000 VSMTotal=2.413 ms` | `Vulkan CleanDirty=0 CleanBins=0 HitRate=1.000 VSMTotal=2.710 ms` | `Ratio=1.12x` | `D3D12 vs Vulkan PSNR = 69.07 dB`

3. **`KiteM30ParityMatrixTests.exe` (`5/5` Release PASS):**
   - `D3D12_SingleQueue_vs_MultiQueue_CoreStatic`: `120.000 dB`, `SSIM=1.000`, `Max=0`
   - `D3D12_SingleQueue_vs_MultiQueue_CoreTemporal`: `70.421 dB`, `SSIM=1.000`, `Max=3`
   - `D3D12_SingleQueue_vs_MultiQueue_OpenWorld`: `120.000 dB`, `SSIM=1.000`, `Max=0`
   - `Vulkan_SingleQueue_vs_MultiQueue_*` (`CoreStatic`, `CoreTemporal`, `OpenWorld`): `120.000 dB`, `SSIM=1.000`, `Max=0`
   - `D3D12_vs_Vulkan_*`: `CoreStatic 81.366 dB`, `CoreTemporal 67.174 dB`, `OpenWorld 68.980 dB` (`SSIM=1.000`)

4. **Release GPU CTest (`5/5` PASS, `-L gpu -j 1 -V`):**
   - `KiteM29ScorecardTests` (`1080p Full_M26_M29_VSM_Skeletal`: D3D12 `GPU p50=13.58 ms`, `VSM p50=5.15 ms`, `CacheHit=96.9%`, `MemDelta=0 B`; Vulkan `GPU p50=14.69 ms`, `VSM p50=5.73 ms`, `CacheHit=96.5%`, `MemDelta=0 B`)
   - `KiteM30ParityMatrixTests`
   - `KiteM36BVSMAndVulkanPerfTests` (`D3D12=2.431 ms`, `Vulkan=2.697 ms`, `Ratio=1.11x`, `PSNR=52.38 dB`)
   - `KiteReversedZPrecisionTests` (`4 km` & `12 km` `2 cm` separation, `0` Z-fighting on D3D12 & Vulkan)
   - `KiteM36BBlackboardAndZeroAllocTests` (`ParityPSNR=120.0 dB`, `CRTAllocs=0/0/0`)

5. **Runtime Export Qualification (`verify_runtime_export.py --configuration Release`):**
   - `5/5` PASS across `empty`, `vehicle`, `spline`, `terrain`, and `project` (`export=0`, `packaged-preflight=0`, `imports=0`, `dx12=0`, `vulkan=0`, `missing-package=1`).

### Debug Verification & Architecture Check

- **Architecture Boundary Check (`python scripts/check_architecture.py --root .`):** `Files scanned: 1081; CMake files: 36` -> `KITE_ARCH_CHECK PASS` (`0` violations).
- **Debug CPU CTest (`-L cpu -j 8`):** `ArchitectureBoundaryChecks` `1/1` PASS (`4.71 s`).
- **Debug GPU CTest (`-L gpu -j 1 -V`, `7/7` PASS, `0` `[NRI Error]`):**
  - `KiteM29BFeatureModularityTests`, `KiteM29BUnifiedRDGAndAliasingTests`, `KiteM29VSMTests` (`MeanMoveHit=1`, `MinMoveHit=1`, `MarkLoc=100`, `SpotLit=1`), `KiteM30ParityMatrixTests`, `KiteM36BVSMAndVulkanPerfTests`, `KiteReversedZPrecisionTests`, `KiteM36BBlackboardAndZeroAllocTests` (`CompileAllocs=0`, `SchedulerAllocs=0`, `CRTAllocs(LiveCompile/Desc/BeginPass)=0/0/0`, `ParityPSNR=120.0 dB`).
- **Post-edit Debug Re-check (after final 5-file `.cpp` edits):**
  - `build\Tests\Debug\KiteM36BBlackboardAndZeroAllocTests.exe`: `PASS` (`CompileAllocs=0`, `SchedulerAllocs=0`, `CRTAllocs(LiveCompile/Desc/BeginPass)=0/0/0`, `ParityPSNR=120.0 dB`, `0` `[NRI Error]`)
  - `build\Tests\Debug\KiteM36BVSMAndVulkanPerfTests.exe`: `PASS` (`CleanDirty=0`, `CleanBins=0`, `HitRate=1.000`, `D3D12=3.451 ms`, `Vulkan=5.115 ms`, `Ratio=1.48x`, `PSNR=51.47 dB`, `0` `[NRI Error]`)
- **Additional Debug Runs:** `KiteM29ContractAndPolicyTests.exe` `PASS`; `7/7` Debug `KiteM30ParityMatrixTests` (`93.127–120.000 dB`, `SSIM=1.000`, `0` `[NRI Error]`).
- **Pre-existing Unrelated Failures (Outside M36B Scope):** `KiteM28RouteUnificationTests` and `KiteCookerLintTests` (`Cutout MaterialGraph G004`) pre-dated M36B from M36 and were left out of M36B scope.
- **Interactive UI Verification:** Interactive `KiteEditor` GUI launch/interaction: **`NOT RUN`**.
