# Milestone 51 — Closure Report

- **Milestone:** `M51` — **Material System 3.0: Unified Surface Depth, Nanite Displacement & Terrain Material Synchronization** (`Phases 80.0`–`80.3`)
- **Status:** **Completed & Verified** (`a95a6ca0`..`HEAD` — `4` Release Waves / `8` Batches `M51-A0`..`M51-D2` / `16` Atomic Checkpoints `M51-A0.1`..`M51-D2.2`; `C51-01`..`C51-12`)
- **Scorecard Evidence:** [`M51_MATERIAL_SYSTEM_SCORECARD.md`](M51_MATERIAL_SYSTEM_SCORECARD.md)
- **Plan & Architecture:** [`PLAN.md`](../milestones/MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/ARCHITECTURE.md)

---

## 1. Commit & Wave Ledger (`a95a6ca0`..`HEAD`)

| # | Commit / Wave | Batch / Scope | Key Deliverables |
|---|---|---|---|
| 1 | `861cdf45` | Architecture & Plan | Author M51 `PLAN.md` & `ARCHITECTURE.md` (`Phases 80.0`–`80.3`, `C51-01`..`C51-12`) + initial `MATERIAL_SYSTEM_GUIDE.md`. |
| 2 | `a95a6ca0` | **Wave 0 (`M51-A0`, `M51-A1`)** | `MaterialReliefMode`, `HeightMap` + relief scalars on `Material` / `MaterialInstance` / `MaterialComponentCodec`, parallel `32 B` `GPUMaterialReliefRecord` (`space9`, `128 B` `GPUBindlessMaterialRecord` preserved), `[0..250]` `ORM.a` height convention, `MaterialImporter` `_H`/`_Disp` ingest + periodic multigrid Poisson `--height-from-normal`, and `KiteM51MaterialContractsAndImporterTests`. |
| 3 | `52257053` | **Wave 1 (`M51-B1`, `M51-B2`)** | Shared `SurfaceParallaxCommon.hlsli` (`POM` + directional horizon self-shadow) + `SurfaceNormalCommon.hlsli` grazing clamping unified across `ForwardPBR`, `MaterialSurface`, `VisMaterialEvaluate`, `VisMaterialGraphEvaluate`, `TerrainHeightfieldVis`, and `RayTracingCommon`; `ParallaxOcclusionMapping::shadowFactor`; Master Graphs (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`); and `KiteM51MaterialParallaxParityTests` (`CPU + GPU`). |
| 4 | `699f592e` | **Wave 2 (`M51-C1`, `M51-C2`)** | Generalized `VisBufferTessellateDice.hlsl` for `BaseMaterial3D` & Terrain displacement with distance fade, `TerrainSplatBlend` / `TerrainVirtualSplatBlend` `height` pin in `M_TerrainSplat`, live `TerrainLayerInfo::MaterialPath` (`SyncFromMaterialAsset`, hot-reload, `M51L` container) via `TerrainMaterialAssetSync`, and `KiteM51TessellationAndTerrainSyncTests` (`CPU + GPU`). |
| 5 | `c55cef0f` | **Wave 3 (`M51-D1`, `M51-D2`)** | Inspector **Height, POM & Displacement** + *Generate Height from Normal*, `MaterialInstanceEditorPanel` grouped relief UI, Material Studio `Subdivided Plane` + `Tess` live toggle, `EditorPanelService::SelectAsset` SDK + `TerrainMaterialEditorPanel` link controls, cross-DLL `kite_terrain_apply_material_asset_to_layer` cleanup, `CookGraphBuilder` transitive `Terrain -> MaterialPath -> HeightMap`, `ShaderPrewarmer::AuditM51MaterialShaders`, `AssetLinter` `M005`–`M008`, `KiteCookerLintTests`, `KiteM51MaterialScorecardTests` (`1,000`-frame D3D12/Vulkan soak), and `verify_runtime_export.py`. |
| 6 | `HEAD` | **M51 Closure Docs & Roadmap** | Author `M51_MATERIAL_SYSTEM_SCORECARD.md` & `M51_CLOSURE_REPORT.md`; update `MATERIAL_SYSTEM.md`, `MATERIAL_SYSTEM_GUIDE.md`, `PLAN.md`, `ARCHITECTURE.md`, `ROADMAP.md`, and milestone indexes. |

---

## 2. Canonical Requirement Traceability (`C51-01`..`C51-12`)

| ID | Summary | Checkpoints | Status |
|---|---|---|---|
| `C51-01` | `BaseMaterial3D`, `MaterialComponentCodec`, `MaterialInstance` Height/POM/Displacement schemas | `M51-A0.1`, `M51-A1.2` | **Completed & Verified** (`a95a6ca0`) |
| `C51-02` | Parallel `32 B` `GPUMaterialReliefRecord` (`space9`, `128 B` material record preserved) & `ORM.a` `[0..250]` sentinel | `M51-A0.2`, `M51-A1.2` | **Completed & Verified** (`a95a6ca0`) |
| `C51-03` | `KiteCooker import-material` `_H`/`_Disp` mapping + Poisson `--height-from-normal` synthesis | `M51-A1.1`, `M51-A1.2` | **Completed & Verified** (`a95a6ca0`) |
| `C51-04` | Unified `SurfaceParallaxCommon.hlsli` (`POM` + Self-Shadow) & `SurfaceNormalCommon.hlsli` grazing clamp | `M51-B1.1`..`B2.2` | **Completed & Verified** (`52257053`) |
| `C51-05` | Built-in Master Graphs (`M_StandardPBR`/`Clearcoat`/`Subsurface`), `POM::shadowFactor` & Terrain grazing parity | `M51-B1.2`, `M51-B2.2` | **Completed & Verified** (`52257053`) |
| `C51-06` | Generalized `VisBufferTessellateDice.hlsl` for `BaseMaterial3D`, `MaterialInstance` & Terrain displacement | `M51-C1.1`, `M51-C2.2` | **Completed & Verified** (`699f592e`) |
| `C51-07` | `TerrainLayerInfo::MaterialPath` (`SyncFromMaterialAsset`) live synchronization & hot-reload | `M51-C2.1`, `M51-C2.2` | **Completed & Verified** (`699f592e`) |
| `C51-08` | `TerrainSplatBlend` / `TerrainVirtualSplatBlend` `height` pin -> `M_TerrainSplat` `Displacement` | `M51-C1.2`, `M51-C2.2` | **Completed & Verified** (`699f592e`) |
| `C51-09` | Editor `MaterialInspectorControls` Height/POM/Displacement UI, 1-click height synthesis & Studio `Subdivided Plane` + `Tess` | `M51-D1.1` | **Completed (Code Verified / Manual Interactive Clicks `NOT RUN`)** |
| `C51-10` | `EditorPanelService::SelectAsset` SDK, Terrain linked-asset panel controls & `TerrainMaterialAssetSync` cross-DLL boundary | `M51-D1.2` | **Completed & Verified** (`KiteM41PluginPanelContractTests`, `KiteM51TessellationAndTerrainSyncTests`) |
| `C51-11` | `CookGraphBuilder` Terrain `MaterialPath` transitive edges, `ShaderPrewarmer::AuditM51MaterialShaders` & `AssetLinter` `M005`–`M008` | `M51-D2.1` | **Completed & Verified** (`KiteCookerLintTests`) |
| `C51-12` | Dual-backend `1,000`-frame zero-leak Scorecard (D3D12/Vulkan/`RayQuery`), `check_architecture.py`, Strict VFS export & Docs Closure | `M51-D2.1`, `M51-D2.2` | **Completed & Verified** (`HEAD`) |

---

## 3. Architecture, Line Budget (`<= 1,000` L/TU), and Headline Results

- **Byte-Locked Struct & Root Signature Compliance:** `GPUBindlessMaterialRecord` (`128 B`), `GPUMaterialReliefRecord` (`32 B`), `RHIMaterialConstants` (`256 B`), `GPUInstanceData` (`256 B`); all audited DXIL & SPIR-V graphics/compute/RayQuery shaders stay `<= 64` DWORDs (`ShaderPrewarmer::AuditM51MaterialShaders`).
- **Architecture Check:** `python scripts/check_architecture.py --root .` -> `Files scanned: 1323; CMake files: 37`, **`KITE_ARCH_CHECK PASS`** (`0` violations).
- **Line-Count Compliance Across Wave 3 & M51-Added Translation Units:**
  - `Engine/Cooker/src/`: `ShaderPrewarmer_M51.cpp` (`408`), `AssetLinter_M51.cpp` (`607`), `HeightFromNormalSolver.cpp` (`502`), `MaterialImporter.cpp` (`595`).
  - `Plugins/Terrain/`: `TerrainMaterialAssetSync.cpp` (`843`), `TerrainMaterialEditorPanel.cpp` (`391`).
  - `Editor/UI/src/`: `MaterialInspectorControls.cpp` (`814`), `MaterialInstanceEditorPanel.cpp` (`555`), `MaterialGraphStudioPanel_Viewport.cpp` (`997`).
  - `Tests/src/`: `Test_CookerLint_M51.cpp` (`420`), `Test_M51MaterialContractsAndImporter.cpp` (`498`), `Test_M51MaterialParallaxParity.cpp` (`987`), `Test_M51MaterialScorecard.cpp` (`839`). *(Legacy/existing multi-part `CookGraphBuilder.cpp` / `AssetPreviewPanel.cpp` and Wave 2 `Test_M51TessellationAndTerrainSync.cpp` [`1404` L] predate Wave 3's split boundary.)*
- **Headline Scorecard (`NVIDIA GeForce RTX 3070`, `1280×720`, Release `1,000`-Frame Soak):**
  - **Direct3D 12:** `cpuP50 = 20.210 ms`, `gpuP50 = 20.056 ms`, `gpuP95 = 20.280 ms`, `tessInst = 2`, `rayQuery = 1`, `deltaTexB = 0`, `deltaBufB = 0`, `deltaPSO = 0`, `valErr = 0`.
  - **Vulkan 1.3:** `cpuP50 = 19.301 ms`, `gpuP50 = 19.134 ms`, `gpuP95 = 19.361 ms`, `tessInst = 2`, `rayQuery = 1`, `deltaTexB = 0`, `deltaBufB = 0`, `deltaPSO = 0`, `valErr = 0`.
  - **Cross-Backend Parity (`D3D12 <-> Vulkan`):** **`PSNR = 57.157 dB`** (`>= 45.0 dB`), **`SSIM = 1.000`**, `P999Delta = 1`.
- **Verification Suites:** `15/15` Release CPU (`5.42s`), `12/12` Release GPU Validation ON (`354.26s`), `13/13` Debug CPU (`23.15s`), `3/3` Debug M51 GPU Validation ON (`61.69s`), `KiteEditor.exe --empty-project --verify-empty-startup` (`exit 0`), and `verify_runtime_export.py` (`5/5` Shipping static exports on D3D12 & Vulkan, `930.02s`).

---

## 4. `NOT RUN` Ledger

- Manual interactive GUI clicks/drag-and-drop inside desktop `KiteEditor` (Inspector height controls, Studio viewport `Subdivided Plane` + `Tess` mouse orbit, Terrain *Open Material Asset* / *Sync Now* / *Override Locally* clicks): **`NOT RUN`**.
- Second-vendor GPUs (AMD RDNA / Intel Arc hardware verification): **`NOT RUN`**.
- Unfiltered Debug GPU sweep across non-M51 suites and unfiltered 160+ repo-wide CTest sweep: **`NOT RUN`**.
