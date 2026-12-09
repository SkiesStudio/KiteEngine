# Milestone 49 — Closure Report

- **Milestone:** `M49` — **GPU Heightfield Terrain, Staging Ring & Real-Time Deformation** (`Phases 78.0`–`78.3`)
- **Status:** **Completed & Verified** (`59a65236`..`HEAD` — `4` Release Waves / `8` Batches `M49-A0`..`M49-D2` / `16` Checkpoints `M49-A0.1`..`M49-D2.2`; `C49-01`..`C49-12`)
- **Scorecard Evidence:** [`M49_GPU_TERRAIN_SCORECARD.md`](M49_GPU_TERRAIN_SCORECARD.md)
- **Plan & Architecture:** [`PLAN.md`](../milestones/MILESTONE_49_GPU_TERRAIN_CLIPMAP_AND_DEFORM/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_49_GPU_TERRAIN_CLIPMAP_AND_DEFORM/ARCHITECTURE.md)

---

## 1. Commit Ledger (`59a65236`..`HEAD`)

| # | Commit | Batch / Scope | Key Deliverables |
|---|---|---|---|
| 1 | `59a65236` | Architecture & Plan | Author M49 `PLAN.md` & `ARCHITECTURE.md` (`Phases 78.0`–`78.3`, `C49-01`..`C49-12`). |
| 2 | `e6fc779a` | `M49-A0.1` | Opt-in `TerrainRenderMode::GPUHeightfieldClipmap` + clipmap/deform/telemetry C-ABI & `RenderWorld` contracts (`MemoryDomain::TerrainClipmap` / `TerrainDeformGrid`). |
| 3 | `a7df8a0d` | `M49-A0.2` | Engine-owned `AcquireTextureStagingSlice` / `CommitTextureStagingSlice` ring (`CodeLease`-safe), `RHITexture::UploadRegion2D`, and `RuntimeServices::SubmitParallelFor` (`enkiTS`). |
| 4 | `5df46664` | `M49-A1` | `TerrainHeightfieldAtlas` (`R16_UNORM` / `R32_FLOAT`), `StagingRing + ParallelFor` sync, clean-frame zero-upload & debug gating, `KiteM49TerrainContractsAndStagingTests`. |
| 5 | `49c8d7cd` | `M49-B1` | `ClipmapRingMesh`, `TerrainClipmapFeature` (`IRenderFeature`), `TerrainHeightfieldPass` (`VisBuffer64`, Depth, `Velocity`, normals), `TerrainShadowPass` (`VSM` + near-field `RTPR` proxy). |
| 6 | `76519225` | `M49-B2` | 8-layer sparse PBR splats + height/RNM blending, shoreline/puddle wetness parity, O(1) VSM heightfield shadows, dual-shader DXIL/SPIR-V tests (`KiteM49TerrainClipmapRenderingTests`). |
| 7 | `f4383b34` | `M49-C1` | `AsyncCompute` `TerrainDeformationPass` (`TerrainDeformCS.hlsl` `1024×1024` `RG16_FLOAT` toroidal crater/rut grid) + `TerrainDeformCoupling` (`M45` Foliage / `M48` Water / `M39` VFX). |
| 8 | `bb9733a9` | `M49-C2` | Collision-thresholded, budgeted async `enkiTS` `JPH::HeightFieldShape::Clone()`/`SetHeights()` sub-rect patching & `KiteM49TerrainRealtimeDeformTests`. |
| 9 | `fd81319d` | `M49-D1` | `TerrainQualityTier`, `TerrainDebugViewMode`, `"TerrainStagingRing"` telemetry + `ProfilerPanel`, Editor `DeformCrater`/`DeformTrack` brushes, `TERR` v3 (`HPGS`+`CLIP`), `ShaderPrewarmer`, `AssetLinter` `T005`–`T008`. |
| 10 | `HEAD` | `M49-D2` | `ClipmapRingMesh` `holePad = 1` ring-seam fix, `KiteM49TerrainScorecardTests`, `1,000`-frame D3D12/Vulkan soak, PNG capture audit, `verify_runtime_export.py` (`terrain`, `empty`), and M49 closure docs. |

---

## 2. Batch & Canonical Requirement Completion Matrix

| Batch | Checkpoints | Requirements | Status |
|---|---|---|---|
| `M49-A0` | `M49-A0.1`, `M49-A0.2` | `C49-01`, `C49-02` | **Completed & Verified** (`e6fc779a`, `a7df8a0d`) |
| `M49-A1` | `M49-A1.1`, `M49-A1.2` | `C49-03` | **Completed & Verified** (`5df46664`) |
| `M49-B1` | `M49-B1.1`, `M49-B1.2` | `C49-04`, `C49-06` | **Completed & Verified** (`49c8d7cd`) |
| `M49-B2` | `M49-B2.1`, `M49-B2.2` | `C49-05`, `C49-06` | **Completed & Verified** (`76519225`) |
| `M49-C1` | `M49-C1.1`, `M49-C1.2` | `C49-07`, `C49-09` | **Completed & Verified** (`f4383b34`) |
| `M49-C2` | `M49-C2.1`, `M49-C2.2` | `C49-08`, `C49-09` | **Completed & Verified** (`bb9733a9`) |
| `M49-D1` | `M49-D1.1`, `M49-D1.2` | `C49-10`, `C49-11` | **Completed & Verified** (`fd81319d`) |
| `M49-D2` | `M49-D2.1`, `M49-D2.2` | `C49-12` | **Completed & Verified** (`HEAD`) |

---

## 3. Architecture, Line Budget (`<= 1,000` L/TU), and Headline Results

- **Zero Legacy Regression:** `MeshLODOrNanite` terrain remains untouched and `M43TerrainStreamingAndLayerTests` (`PASS`), `M43TerrainAuthoringAndSplineCarveTests` (`PASS`), and `KiteM44NaniteLandscapeTests_GPU` (`PASS`) stay green.
- **Line-Budget Audit on All New M49 Files:** All newly created M49 runtime, rendering, cooker, and test TUs are `<= 999` lines:
  - `Plugins/Terrain/Runtime/src/`: `TerrainRuntimeCore.cpp` (`999`), `TerrainPluginRuntime.cpp` (`937`), `TerrainHeightfieldAtlas.cpp` (`852`), `TerrainContainer.cpp` (`837`), `TerrainPhysics.cpp` (`805`), `TerrainRuntimeAuthoringApi.cpp` (`775`), `TerrainDeformCoupling.cpp` (`607`), `TerrainRuntimeQueries.cpp` (`374`).
  - `Plugins/Terrain/Editor/src/`: `TerrainPluginEditor.cpp` (`741`), `TerrainEditorViewport.cpp` (`447`).
  - `Engine/`: `TerrainHeightfieldPass.cpp` (`905`), `TerrainShadowPass.cpp` (`696`), `TerrainDeformationPass.cpp` (`545`), `RenderFeature_TerrainClipmap.cpp` (`250`), `ProceduralGeometryService_Staging.cpp` (`223`), `ClipmapRingMesh.cpp` (`212`), `AssetLinter_Terrain.cpp` (`314`), `ShaderPrewarmer_Terrain.cpp` (`209`).
  - `Tests/src/`: `Test_M49TerrainRealtimeDeform.cpp` (`994`), `Test_M49TerrainClipmapRendering.cpp` (`912`), `Test_M49TerrainScorecard.cpp` (`792`), `Test_M49TerrainContractsAndStaging.cpp` (`597`), `Test_M49TerrainScorecard_CPU.cpp` (`361`), `Test_CookerLint_Terrain.cpp` (`352`).
- **Headline Scorecard (`RTX 3070`, Release):**
  - `32 km × 32 km` (`2048×2048` `R16_UNORM`) GPU clipmap atlas: **`8.00 MiB`** (`40.00 MiB` total w/ splat+hole) vs **`29,515.28 MiB`** equivalent CPU mesh (`737.88x` reduction).
  - Real-time GPU performance (`64` craters + `16` moving tracks + `32 km` LWC landscape, ACES ToneMapping):
    - `1080p_High`: **`4.997 ms`** p50 (Direct3D 12) / **`1.298 ms`** p50 (Vulkan 1.3), `PSNR = 87.643 dB`.
    - `1440p_High`: **`7.891 ms`** p50 (Direct3D 12) / **`1.913 ms`** p50 (Vulkan 1.3), `PSNR = 86.013 dB`.
  - `1,000`-Frame Soak: `deltaDeformBytes = 0 B`, `deltaTexBytes = 0 B` on both D3D12 and Vulkan.
  - CPU Physics Step (`64` craters + `16` vehicles / `64` shallow tracks): **`0.1033 ms/frame`**, `skippedRuts = 64`, `applied = 16/16`.
  - Debug & Release CTest (`8/8` Debug CPU, `5/5` Debug GPU Val ON, `10/10` Release CPU, `5/5` Release GPU Val ON), `KiteEditor --verify-profiler-panel` / `--verify-empty-startup`, `verify_runtime_export.py --cases terrain empty`, and `check_architecture.py` (`0` violations) all **PASS**.

---

## 4. `NOT RUN` Ledger

- Manual interactive desktop UI sculpting/driving inside `KiteEditor`: `NOT RUN`.
- Second-vendor discrete GPUs (AMD RDNA / Intel Arc discrete): `NOT RUN` (verified on NVIDIA GeForce RTX 3070).
- Non-terrain Shipping export cases (`vehicle`, `spline`, `project`) and unfiltered full-repo CTest across unrelated subsystems: `NOT RUN` in final M49 run (scoped to `terrain`, `empty`, Architecture, CookerLint, QualityPreset, M43, M44 NaniteLandscape, M48 Water, and M49 suites).
