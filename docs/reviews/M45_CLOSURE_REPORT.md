# Milestone 45 — Foliage 2.0 Closure Report

- **Milestone:** `MILESTONE_45_FOLIAGE_2_0` (`Phase 74.0`–`74.3` + `M45-E` Nanite 2.0 Foliage Parity)
- **Status:** **Completed & Verified** (`4` Release Waves + `M45-E` Nanite Parity / `9` Batches `M45-A0`..`M45-E2` / `20` Atomic Checkpoints `M45-A0.1`..`M45-E2.1`)
- **Commit Span on `main`:** `e83669aa` (`M45-A0.1`) .. `fcd6bf72` (`M45-E1.3`) + `M45-E2.1` test/doc closure commit
- **Companion Docs:** [M45 PLAN](../milestones/MILESTONE_45_FOLIAGE_2_0/PLAN.md) · [M45 ARCHITECTURE](../milestones/MILESTONE_45_FOLIAGE_2_0/ARCHITECTURE.md) · [M45 Scorecard](M45_FOLIAGE_2_0_SCORECARD.md)

---

## 1. Executive Summary

Milestone 45 upgraded KiteEngine's foliage and vegetation stack (`Plugins/Foliage` `kite.foliage` bumped to **`2.0.0`** plus `Engine/SceneRendering`, `Engine/Renderer`, and `Engine/Cooker`) from Stage 1 authoring foundations to Stage 2 GPU-driven **Foliage 2.0** across four waves:

1. **Wave 0 (`M45-A0`–`M45-A1`, Stage 1) — Persistence v2, Layered Overrides, Multi-Surface Brushes & Species Studio UI:**
   Implemented `foliage-native-v2` scene codecs, `.kitefoliagespecies` descriptors, and backward-compatible `KTDC FOLI` v2 (`META` + `CELL` + `SPEC` + `OVRD`) separating manual brushstrokes/suppressions/felled state from procedural rebuilds; rewrote Paint, Erase, `DensityScale`, `ReSeed`, `SpeciesFilter`, `SinglePlace`, `Lasso`, `Select` (gizmo), and `Reapply` across terrain and static meshes with `O(1)` spatial hash checks and coalesced Undo/Redo; split `FoliageEditor` `<= 1,000` lines/TU with the Species Studio panel; and verified via `M45FoliagePersistenceAndBrushesTests`.
2. **Wave 1 (`M45-B1`–`M45-B2`, Stage 1) — Zero-Disk Procedural Grass Rings, Biome Scatter, Async LWC Streaming & `O(1)` Physics:**
   Implemented camera-centered zero-disk `FoliageProceduralGrassStreamer` rings on `enkiTS` workers (`0` bytes in `.kitefoliage`), 8-channel terrain splat + M42 3D bridge `VerticalClearanceMeters` + 2D FBM noise clumping + canopy shade scatter, `enkiTS` async VFS cell loads + RAM eviction + `glm::dvec3` LWC anchor precision (`±50 km`) + dirty-gated GPU uploads (`0` idle re-uploads), `O(1)` spatial hash oriented trunk physics + auto prefab felling spawn + auto bender entity collection, Strict VFS `INDX` range cooking, `AssetLinter` `F005`–`F006`, `<= 1,000`-line `FoliageRuntime` TUs, and Stage 1 gate verification via `M45FoliageProceduralGrassAndStreamingTests`.
3. **Wave 2 (`M45-C1`–`M45-C2`, Stage 2) — End-to-End GPU Instancing, `FoliageInstanceMeta` SSBO & Compute Grass Bend Map:**
   Resolved `MeshPaths[0..3]`, `MaterialPath`, and impostor atlases inside `SceneExtraction_Resources`; moved per-instance foliage parameters (`ScaleToZeroStart`, `CullDistance`, `DitherWidth`, `GroundColorTint`, `Seed`) into a dedicated `FoliageInstanceMeta` SSBO cleanly decoupled from Nanite `GPUInstanceData::ClusterAndReserved`; wired `world.InstancedBatches` through `GPUFrustumLODCull`, Forward+ indirect opaque/cutout draws, M29 VSM shadow policies, `FoliageFadeCommon.hlsli` Bayer dither / Scale-to-Zero / `GroundColorTint` / `PerInstanceRandom`; ported `PersistentGrassBendMap` scroll, decay, and stamp splatting onto GPU compute (`GrassBendMapUpdateCS.hlsl`) auto-sampled by `FoliageWindBend`; and verified via `M45FoliageGPUInstancingTests` (CPU + D3D12/Vulkan).
4. **Wave 3 (`M45-D1`–`M45-D2`, Stage 2) — GPU Octahedral Impostor Baker/Pass, `1M+` Grass / `100K` Tree Scorecard & Closure:**
   Upgraded `FoliageImpostorBaker::BakeToMemoryGPU` for offscreen RHI capture of textured/alpha-cutout meshes into octahedral `.kitetex` atlases, wired `"foliage.editor.rebake_impostor"`, cooker auto-bake, and `AssetLinter` `F007`, implemented `FoliageImpostorPass.hlsl` + `FoliageImpostorPass.cpp` inside `ForwardOpaquePass` + `ShaderPrewarmer`, aligned Strict VFS prewarm variants across `ForwardPBR` and M37/M44 passes (`5/5` exports PASS), and verified `1,048,576` grass blades + `100,000` trees across D3D12 & Vulkan 1.3 (`M45Foliage2ScorecardTests`).
5. **Wave 4 (`M45-E1`–`M45-E2`, Stage 2 Nanite Parity) — Full Nanite 2.0 Integration for Foliage 2.0:**
   Added `EnableNanite`, `NanitePreserveArea`, and `NanitePreserveAreaScale` species controls (`kInstancedBatchFlagDisableNanite`), automatic `PreserveArea` CDAG cooking in `ProjectCooker`, live `VPAG` streaming for `world.InstancedBatches`, `HandledInstancedBatches[bi]` single-draw ownership + `ForwardOpaquePass::CameraIndirectFoliageOnly` fallback for non-Nanite batches, `GPUFoliageInstanceMeta::NaniteMaxDistance` -> `FoliageImpostorPass` handoff & `CullDistance` culling in `BVHTraverseLevel.hlsl`, `FoliageInstanceMeta` (`t11, space8`) `GroundColorTint` & `PerInstanceRandom` across `VisMaterialEvaluate.hlsl` and `VisMaterialGraphEvaluate.hlsl` (`ValidateVisMaterialEvalLayout` `t11`), `SyncGrassBendBindlessTexture` global `WindCB` wiring (`GrassBendMapUpdateCS.hlsl` SPIR-V `[[vk::image_format("rg16f")]]`), and `VSMClusterCull.hlsl` `NearOnly` cascade skipping (`viewIdx >= 2u`) + local-light `CullDistance` culling, verified by `Test_NaniteFoliageSpeciesAndPreserveAreaCookCPU` & `Test_NaniteFoliageFullParityGPU` (D3D12 + Vulkan 1.3).

---

## 2. Canonical Requirement Traceability (`C45-01`..`C45-13`)

| Req ID | Requirement Summary | Owning Checkpoints | Verification Suite | Status |
|---|---|---|---|---|
| `C45-01` | Lossless `SpeciesPalette` persistence (`foliage-native-v2`, `.kitefoliagespecies`, `KTDC FOLI` v2 `SPEC`) & Save/Reload parity | `M45-A0.1`, `M45-A1.1`, `M45-A1.2` | `M45FoliagePersistenceAndBrushesTests` | **Verified** |
| `C45-02` | Multi-surface Paint/Erase/DensityScale/ReSeed/Reapply/Lasso brushes + Single-Instance Gizmo, `O(1)` spatial hash & Undo | `M45-A0.2`, `M45-A1.1`, `M45-A1.2` | `M45FoliagePersistenceAndBrushesTests` | **Verified** |
| `C45-03` | Non-destructive separation of Procedural vs Manual/Removed/Felled layers across Terrain/Spline rebuilds & full Species Studio UI | `M45-A0.1`, `M45-A1.1`, `M45-A1.2` | `M45FoliagePersistenceAndBrushesTests` | **Verified** |
| `C45-04` | Camera-centered zero-disk `ProceduralGrass` rings on `enkiTS` workers (`0 B` in `.kitefoliage`, M43 `TerrainWorldGrid` + M42 3D Spline clearance) | `M45-B1.1`, `M45-B2.2` | `M45FoliageProceduralGrassAndStreamingTests`, `M45Foliage2ScorecardTests` | **Verified** |
| `C45-05` | Exact surface/8-splat/hole/noise-clumping/canopy-competition scatter replacing coarse `17×17` (`4 m`) grid & 4-splat cap | `M45-B1.1`, `M45-B2.2` | `M45FoliageProceduralGrassAndStreamingTests` | **Verified** |
| `C45-06` | Async `enkiTS` cell load + real RAM eviction, `glm::dvec3` LWC support, dirty-gated GPU upload (`0` idle submits), Strict VFS `INDX` load & `F005`–`F006` | `M45-B1.2`, `M45-B2.2` | `M45FoliageProceduralGrassAndStreamingTests`, `KiteCookerLintTests` | **Verified** |
| `C45-07` | `O(1)` spatial-hash trunk physics pool w/ oriented capsules, optional auto prefab felling spawn & auto entity grass-bender collector | `M45-B1.2`, `M45-B2.2` | `M45FoliageProceduralGrassAndStreamingTests`, `FoliagePhysicsAndInteractionTests` | **Verified** |
| `C45-08` | End-to-end `SceneExtraction_Resources` resolution of `MeshPaths[0..3]` & `MaterialPath` + dirty-delta `GPUInstanceStream` (`Stage 2`) | `M45-C1.1`, `M45-C2.2` | `M45FoliageGPUInstancingTests` | **Verified** |
| `C45-09` | Dedicated `FoliageInstanceMeta` SSBO (decoupled from Nanite `ClusterAndReserved`) + Forward+ indirect & M29 VSM shadow rendering (`Stage 2`) | `M45-C1.1`, `M45-C1.2`, `M45-C2.2` | `M45FoliageGPUInstancingTests` | **Verified** |
| `C45-10` | Active `FoliageFadeCommon.hlsli` (Bayer dither + Scale-to-Zero) + `GroundColorTintRGBA8` & `PerInstanceRandom` shading (`Stage 2`) | `M45-C1.2`, `M45-C2.2` | `M45FoliageGPUInstancingTests` | **Verified** |
| `C45-11` | GPU Compute `GrassBendMapUpdateCS.hlsl` (`0` CPU allocs) + global descriptor binding + `FoliageWindBend` auto-sampling (`Stage 2`) | `M45-C2.1`, `M45-C2.2` | `M45FoliageGPUInstancingTests`, `FoliageRenderingTests_GPU` | **Verified** |
| `C45-12` | Offscreen RHI GPU Octahedral Impostor Baker (textured/alpha-cutout `.kitetex`), `"foliage.editor.rebake_impostor"`, `FoliageImpostorPass.hlsl` & `F007` (`Stage 2`) | `M45-D1.1`, `M45-D1.2`, `M45-D2.1` | `M45Foliage2ScorecardTests`, `KiteCookerLintTests` | **Verified** |
| `C45-13` | `1M+` grass / `100K` tree Open-World D3D12/Vulkan Scorecard, `0` arch violations, all TUs `<= 1,000` lines, `5/5` exports, `M45_CLOSURE_REPORT.md` | `M45-B2.1`, `M45-D2.1`, `M45-D2.2` | `ArchitectureBoundaryChecks`, `M45Foliage2ScorecardTests`, `verify_runtime_export.py` | **Verified** |

---

## 3. Atomic Checkpoint & Fix Commit Ledger

| Hash | Checkpoint / Fix | Commit Subject |
|---|---|---|
| `e83669aa` | `M45-A0.1` | `feat(M45-A0): add foliage-native-v2 persistence, KTDC FOLI v2 SPEC/OVRD, and non-destructive overrides` |
| `a3dc2a54` | `M45-A0.2` | `feat(M45-A0): implement surface-aware foliage brushes, O(1) spatial hash, lasso, select, reapply, and override sync` |
| `00ec4979` | `M45-A1.1` | `feat(M45-A1.1): split FoliageEditor, add Species Studio UI, surface query, lasso/select gizmo, and snapshot undo` |
| `badb9c8a` | `M45-A1.2` | `test(M45-A1.2): add M45 foliage persistence and brush tests, fix KTDC v2 header CRC and ReadVfsBinary species load` |
| `54345fdc` | `M45-B1.1` | `feat(M45-B1.1): add zero-disk ProceduralGrass rings, 8-splat/3D-bridge scatter, noise clumping, and canopy shade` |
| `47ec5bae` | `M45-B1.2` | `feat(M45-B1.2): add async LWC streaming with RAM eviction, dirty-gated GPU sync, O(1) oriented physics, and AssetLinter F005-F006` |
| `fd7bebc9` | `M45-B2.1` | `docs(M45-B2.1): split FoliagePersistence/Brushes <=1000L per TU and refresh Stage 1 README` |
| `4c671d77` | `M45-B2.2` | `test(M45-B2.2): add procedural grass, LWC streaming, physics pool, and linter tests (Stage 1 Gate)` |
| `9666a7c8` | `M45-C1.1` | `feat(M45-C1.1): resolve InstancedBatches assets and decouple FoliageInstanceMeta SSBO` |
| `bf4aea0d` | `M45-C1.2` | `feat(M45-C1.2): wire Forward+ indirect foliage draws, VSM shadow policy, and FoliageFadeCommon shading` |
| `a15be9b0` | `M45-C2.1` | `feat(foliage): M45-C2.1 GPU compute GrassBendMap and global FoliageWindBend auto-sampling` |
| `d25a7e9a` | `M45-C2.2` | `test(foliage): M45-C2.2 add GPU instancing and compute GrassBendMap tests` |
| `b0c5d9ad` | `M45-D1.1` | `feat(foliage): M45-D1.1 GPU/textured octahedral impostor baker, rebake bus hook, cooker auto-bake and lint F007` |
| `d3d169b7` | `M45-D1.2` | `feat(foliage): M45-D1.2 add GPU FoliageImpostorPass shader and ForwardOpaquePass integration` |
| `04824861` | `fix(foliage)` | `fix(foliage): prepare FoliageImpostorPass before RenderGraph pin and fix push constant packing` |
| `74933d3d` | `fix(cooker)` | `fix(cooker): align ForwardPBR, M37/M44 passes, and FoliageImpostorPass prewarm variants for Strict VFS` |
| `8b914757` | `M45-D2.1` | `test(foliage): M45-D2.1 add 1M+ grass and 100K tree Foliage 2.0 D3D12/Vulkan scorecard` |
| `92e90a6f` | `M45-D2.2` | `docs(foliage): M45-D2.2 add Foliage 2.0 scorecard, closure report, plugin v2.0.0, and mark M45 completed in ROADMAP` |
| `f6193010` | `M45-E1.1` | `feat(foliage): M45-E1.1 add species Nanite controls, PreserveArea cooking, VPAG streaming, and fix VisBuffer double-draw` |
| `a4d5e06d` | `M45-E1.2` | `feat(foliage): M45-E1.2 wire FoliageInstanceMeta, impostor handoff, GroundColorTint, NearOnly VSM, and GrassBendMap into Nanite VisBuffer` |
| `fcd6bf72` | `M45-E1.3` | `fix(foliage): M45-E1.3 allow VisMaterialEval t11 FoliageMeta, fix GrassBendMap SPIR-V format, and enable Forward+ fallback for non-Nanite foliage` |
| *closure commit* | `M45-E2.1` | `test(foliage): M45-E2.1 add Nanite foliage full-parity tests and update M45 closure docs` |

---

## 4. Verification Ledger (Directly Observed Post-Fix `fcd6bf72` Release Runs)

- **Release Build (`cmake --build build --config Release -j 8`):** Exit `0` (`41/41` incremental engine/shader/test targets in `66.66s` after `M45-E1.3`; `3/3` test targets in `10.14s` after final Check C light adjustment).
- **Release Full CPU Suite (`ctest --test-dir build -C Release -L cpu -j 8 --output-on-failure`):** **`52/52` PASS** (`12.16s`), covering all Foliage SDK/Scatter/Physics/Persistence/ProceduralGrass/GPUInstancing/Scorecard (`+ PreserveArea` & `SPEC` v3) CPU suites, `KiteM44*` CPU suites, `KiteCookerLintTests` (`F001`–`F007`), `ArchitectureBoundaryChecks`, and engine regressions.
- **Release Sequential Foliage, M45 & M44 GPU Suite (`ctest --test-dir build -C Release -L gpu -j 1 -R "(Foliage|M45|M44)" --output-on-failure`):** **`11/11` PASS** (`139.81s`): `FoliageSDKTests_GPU` (`5.83s`), `FoliageRenderingTests_GPU` (`8.35s`), `M45Foliage2ScorecardTests_D3D12` (`6.95s` / `6.87s` isolated), `M45Foliage2ScorecardTests_Vulkan` (`5.68s` / `5.55s` isolated), `M45FoliageGPUInstancingTests` (`0.74s`), `M45FoliageGPUInstancingTests_D3D12` (`7.73s`), `M45FoliageGPUInstancingTests_Vulkan` (`11.77s`), `KiteM44LiveVPAGAndLWCTests_GPU` (`16.61s`), `KiteM44NaniteLandscapeTests_GPU` (`45.91s`), `KiteM44NaniteFoliageAndSplineTests_GPU` (`14.87s`), `KiteM44Nanite2ScorecardTests_GPU` (`15.34s`). Includes `Test_NaniteFoliageFullParityGPU` passing all 4 checks (`VisBuffer + GroundColorTint + NearOnly VSM`, `GrassBendMap` WPO on Nanite `MaterialGraph`, `NaniteMaxDistance` -> `FoliageImpostorPass` & `CullDistance` discard, `EnableNanite=false` Forward+ fallback) on both D3D12 and Vulkan 1.3 with zero validation warnings.
- **Release Heavy 24-Frame `1280x720` Scorecard (`KiteM45Foliage2ScorecardTests.exe --gpu --full --export-json build/m45_scorecard_release.json`):** **PASS** (`1,048,576` grass blades + `100,000` trees, `SteadyMemDeltaBytes=0`, `LitPixels=57,339`, `BakeToMemoryGPU + FoliageImpostorPass lit=2,409`, `2.46 ms` D3D12 / `3.33 ms` Vulkan P50 GPU). See [M45 Scorecard](M45_FOLIAGE_2_0_SCORECARD.md).
- **Release Cooker Diagnostics & ShaderPrewarmer Regressions (`ctest --test-dir build -C Release -R "DiagnosticsAndLint" -j 1`):** **`2/2` PASS** (`KiteM26DiagnosticsAndLintTests` `11.10s`, `KiteM29DiagnosticsAndLintTests` `83.11s` verbose dual-backend `ShaderPrewarmer` + D3D12/Vulkan diagnostics).
- **Architecture Boundary & TU Line Check:** `python scripts/check_architecture.py --root .` -> `Files scanned: 1161; CMake files: 36; KITE_ARCH_CHECK PASS` (`0` violations); all `Plugins/Foliage/**/*.cpp` & `.hpp` `<= 924` lines (`ceiling <= 1,000`).
- **Strict VFS Shipping Exports (`python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m45_export_verify --configuration Release`):** **`5/5` PASS** (`Selected static Runtime exports and detached native startup: PASS`: `empty`, `vehicle`, `spline`, `terrain`, `project`; D3D12 & Vulkan `0`, missing-package `1`).

---

## 5. Explicit `NOT RUN` Ledger

1. **Interactive Editor GUI Visual Verification:** Interactive desktop inspection inside `KiteEditor.exe` (`kite.foliage/PaintMode`, `kite.foliage/SpeciesStudio`, `"foliage.editor.rebake_impostor"`, live brush strokes & gizmo interaction) is `NOT RUN`.
2. **Second-Vendor GPU Hardware:** Execution on AMD RDNA or Intel Arc discrete GPUs is `NOT RUN` (all GPU passes ran on NVIDIA GeForce RTX 3070 D3D12 + Vulkan 1.3).
3. **Post-`fcd6bf72` Debug Re-Build & Debug CTest Re-Run:** Debug build & Debug CTest checks were not rebuilt/re-run after `fcd6bf72` (`NOT RUN` post-`fcd6bf72`).
