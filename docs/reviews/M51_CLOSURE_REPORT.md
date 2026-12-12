# Milestone 51 — Closure Report

- **Milestone:** `M51` — **Material System 3.0: Unified Surface Depth, Nanite Displacement, Complete UE5 Material System & Terrain Material Synchronization** (`Phases 80.0`–`80.9`, Part I + Part II)
- **Status:** **Completed & Verified** (`a95a6ca0`..`HEAD` — `10` Waves `0–9` / `20` Batches `M51-A0`..`M51-J1` / `40` Atomic Checkpoints; `C51-01`..`C51-30`)
- **Scorecard Evidence:** [`M51_MATERIAL_SYSTEM_SCORECARD.md`](M51_MATERIAL_SYSTEM_SCORECARD.md)
- **Plan & Architecture:** [`PLAN.md`](../milestones/MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/ARCHITECTURE.md)

---

## 1. Commit & Wave Ledger (`a95a6ca0`..`HEAD`)

| # | Commit / Wave | Batch / Scope | Key Deliverables |
|---|---|---|---|
| 1 | `861cdf45` | Part I Plan & Arch | Author M51 `PLAN.md` & `ARCHITECTURE.md` (`Phases 80.0`–`80.3`, `C51-01`..`C51-12`) + initial `MATERIAL_SYSTEM_GUIDE.md`. |
| 2 | `a95a6ca0` | **Wave 0 (`M51-A0`, `M51-A1`)** | `MaterialReliefMode`, `HeightMap` + relief scalars on `Material` / `MaterialInstance` / `MaterialComponentCodec`, parallel `32 B` `GPUMaterialReliefRecord` (`space9`, `128 B` `GPUBindlessMaterialRecord` preserved), `[0..250]` `ORM.a` height convention, `MaterialImporter` `_H`/`_Disp` ingest + periodic multigrid Poisson `--height-from-normal`, and `KiteM51MaterialContractsAndImporterTests`. |
| 3 | `52257053` | **Wave 1 (`M51-B1`, `M51-B2`)** | Shared `SurfaceParallaxCommon.hlsli` (`POM` + directional horizon self-shadow) + `SurfaceNormalCommon.hlsli` grazing clamping unified across `ForwardPBR`, `MaterialSurface`, `VisMaterialEvaluate`, `VisMaterialGraphEvaluate`, `TerrainHeightfieldVis`, and `RayTracingCommon`; `ParallaxOcclusionMapping::shadowFactor`; Master Graphs (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`); and `KiteM51MaterialParallaxParityTests` (`CPU + GPU`). |
| 4 | `699f592e` | **Wave 2 (`M51-C1`, `M51-C2`)** | Generalized `VisBufferTessellateDice.hlsl` for `BaseMaterial3D` & Terrain displacement with distance fade, `TerrainSplatBlend` / `TerrainVirtualSplatBlend` `height` pin in `M_TerrainSplat`, live `TerrainLayerInfo::MaterialPath` (`SyncFromMaterialAsset`, hot-reload, `M51L` container) via `TerrainMaterialAssetSync`, and `KiteM51TessellationAndTerrainSyncTests` (`CPU + GPU`). |
| 5 | `c55cef0f` | **Wave 3 (`M51-D1`, `M51-D2`)** | Inspector **Height, POM & Displacement** + *Generate Height from Normal*, `MaterialInstanceEditorPanel` grouped relief UI, Material Studio `Subdivided Plane` + `Tess` live toggle, `EditorPanelService::SelectAsset` SDK + `TerrainMaterialEditorPanel` link controls, `CookGraphBuilder` transitive edges, `ShaderPrewarmer::AuditM51MaterialShaders`, `AssetLinter` `M005`–`M008`, `KiteCookerLintTests`, `KiteM51MaterialScorecardTests`, and `verify_runtime_export.py`. |
| 6 | `02a7dba2` | Part I Closure Docs | Initial `M51_MATERIAL_SYSTEM_SCORECARD.md` & `M51_CLOSURE_REPORT.md` + Part I doc closure. |
| 7 | `6a0f5beb`..`7ed0d1d9` | Part II Planning | Expand M51 Part II (`Waves 4–9`, `C51-13`..`C51-30`), resolve bit/GBuffer layouts, split `Test_M51TessellationAndTerrainSync`. |
| 8 | `132745d7`, `b44f497e` | **Wave 4 (`M51-E0`, `M51-E1`)** | Fix `ForwardPBR.hlsl:605-614` height-normal registers, pack `FlipNormalY`, `Specular` (`0.08 * Specular` F0), `MicroShadowStrength`, `SpecularAAStrength`, `TwoSidedFoliage`, and Reversed-Z POM `PixelDepthOffset` (`SV_DepthLessEqual` & `PBRMasterOutput::PixelDepthOffset`) with `+0` Root DWORDs; `KiteM51UEFidelityTests`. |
| 9 | `58f99013`, `29918cc7` | **Wave 5 (`M51-F0`, `M51-F1`)** | Build `RHIMeshNanitePayload` (`ClusterDAG`/Meshlets) for built-in primitives (`sphere`, `subdivided_plane`, `cube`, `cylinder`), fix displaced silhouette depth-driven barycentric shading + RNM normals in `VisMaterialEvaluate`/`VisMaterialGraphEvaluate`, add close-range VSM shadow displacement (`VSMClusterRasterSW`) + bounds inflation; `KiteM51NaniteDisplacementSilhouetteTests`. |
| 10 | `47debd28`, `ed1774e8` | **Wave 6 (`M51-G0`, `M51-G1`)** | Shared `MaterialPreviewEnvironment` w/ Procedural Studio Softbox HDRI IBL (`useIBL = true`), calibrated 3-point rig (`Ambient = 0.08`), `#14161A` Dark Studio backdrop, live `VisibilityBuffer` + `NaniteTessellation` + `Shadows` + `GTAO` + `ContactShadows` (`MSAASamples = 1` auto-switch), preview telemetry pill, `--verify-material-preview` CLI hook; `KiteM51StudioPreviewTests`. |
| 11 | `2bfc633f`, `c034ef74` | **Wave 7 (`M51-H0`, `M51-H1`)** | Upgrade `builtin://materials/M_StandardPBR` (`StaticSwitch` maps + POM UV routing + Displacement), add `M_Foliage`/`M_Decal` & built-in functions, zero-overhead `MaterialAttributes` bus (`Make`/`Break`/`Blend`/`Set`), clean Cooker naming (`ShaderPrewarmer_Material.cpp`, `AssetLinter_Material.cpp`), fix Megascans `cm -> m` `displacementScale` + `physicalSize` calibration & glTF `HeightTexture` discovery + auto Normal-Y detection, re-import Fab `Grass_Patchy`; `KiteMasterMaterialsAndFabImportTests`. |
| 12 | `5ad19e1b`, `21355301` | **Wave 8 (`M51-I0`, `M51-I1`)** | Add `AssetKind::MaterialParameterCollection` (`32` Scalar + `32` Vector4, `4` slots) + `CollectionParameter` node + zero-Root-DWORD GPU transport (`g_MaterialGraphParamHeap` header / `EngineWind`), plus runtime `DynamicMaterialInstance` (`MID`) & `MPC` `ScriptableEntity` APIs (`0` recompiles, bounded slot reclamation); `KiteMaterialCollectionsAndDynamicInstancesTests`. |
| 13 | `ab8438b6` | **Wave 9 (`M51-J0`)** | Material Studio power tools (Start/Stop Previewing Node solo preview without mutating saved connections, Live Shader Stats `N/64` DWORDs, `CommentBox` + `NamedRerouteDeclaration`/`Usage`), `FlipNormalY`/`Specular`/`MicroShadow`/`SpecularAA`/`PDO`/`ShadingModel` Inspector controls, and `MaterialInstanceEditorPanel` embedded 3D Look-Dev Preview, override groups, Reset-to-Parent & clickable Parent Chain breadcrumb. |
| 14 | `HEAD` | **Wave 9 (`M51-J1`) & Closure** | `ShaderPrewarmer` Part II audit + `ForwardOpaquePass` PDO prewarm permutations, `AssetLinter` `M009`–`M012` + `KiteCookerLintTests`, `1,000`-frame Release soak, `8/8` Release GPU suite, Fab `Grass_Patchy` POM vs Tess captures, `5/5` Shipping Strict VFS `verify_runtime_export.py`, and Part I + II closure docs. |

---

## 2. Canonical Requirement Traceability (`C51-01`..`C51-30`)

| ID | Summary | Checkpoints | Status |
|---|---|---|---|
| `C51-01`..`C51-12` | Part I (`Waves 0–3`): Relief structs (`32 B`), `--height-from-normal`, unified POM & Normal parity, generalized Nanite tessellation & Terrain sync (`M51L`), Inspector/Terrain UX, `M005`–`M008` & `1,000`-frame Scorecard | `M51-A0.1`..`M51-D2.2` | **Completed & Verified** (`a95a6ca0`..`02a7dba2`) |
| `C51-13`..`C51-15` | `ForwardPBR` fix, `FlipNormalY`, `Specular`, `MicroShadowStrength`, `SpecularAA`, `TwoSidedFoliage`, Reversed-Z POM `PixelDepthOffset` | `M51-E0.1`..`E1.2` | **Completed & Verified** (`132745d7`, `b44f497e`) |
| `C51-16`..`C51-18` | Built-in Nanite primitives (`ClusterDAG`), displaced silhouette depth barycentrics + RNM normals, VSM shadow displacement | `M51-F0.1`..`F1.2` | **Completed & Verified** (`58f99013`, `29918cc7`) |
| `C51-19`..`C51-21` | `MaterialPreviewEnvironment`, Softbox HDRI IBL, Dark Studio `VisibilityBuffer` + `Tess` preview, telemetry & `--verify-material-preview` | `M51-G0.1`..`G1.2` | **Completed & Verified** (`47debd28`, `ed1774e8`) |
| `C51-22`..`C51-24` | `M_StandardPBR`/`M_Foliage`/`M_Decal` + `MaterialFunctions`, `MaterialAttributes` bus, Megascans `cm -> m` calibration & Fab `Grass_Patchy` | `M51-H0.1`..`H1.2` | **Completed & Verified** (`2bfc633f`, `c034ef74`) |
| `C51-25`..`C51-27` | `MaterialParameterCollection` + `CollectionParameter` (zero-Root-DWORDs) & runtime `DynamicMaterialInstance` / `ScriptableEntity` APIs | `M51-I0.1`..`I1.2` | **Completed & Verified** (`5ad19e1b`, `21355301`) |
| `C51-28`..`C51-29` | Studio Solo Node Preview, Live Shader Stats, `CommentBox` + `NamedReroute`, Inspector parity & `MaterialInstanceEditorPanel` 3D Preview | `M51-J0.1`..`J0.2` | **Completed & Verified** (`ab8438b6`) |
| `C51-30` | `ShaderPrewarmer` Part II audit + PDO prewarms, `AssetLinter` `M009`–`M012`, `5/5` Shipping Strict VFS export, `Grass_Patchy` visuals & Closure Scorecard | `M51-J1.1`..`J1.2` | **Completed & Verified** (`HEAD`) |

---

## 3. Architecture, Clean Module Metrics, and Headline Results

- **Byte-Locked Struct & Root Signature Compliance:** `GPUBindlessMaterialRecord` (`128 B`), `GPUMaterialReliefRecord` (`32 B`), `RHIMaterialConstants` (`256 B`), `GPUInstanceData` (`256 B`), `MaterialCollectionGPUSlot` (`640 B`); all audited DXIL & SPIR-V shaders stay `<= 64` DWORDs (`ShaderPrewarmer::AuditM51MaterialShaders`).
- **Architecture Check:** `python scripts/check_architecture.py --root .` -> `Files scanned: 1333; CMake files: 37`, **`KITE_ARCH_CHECK PASS`** (`0` violations).
- **Observed Part II / Wave 7–9 Module Line Counts:** `ShaderPrewarmer_Material.cpp` (`543`), `AssetLinter_Material.cpp` (`880`), `MaterialParameterCollection.cpp` (`426`), `DynamicMaterialInstance.cpp` (`284`), `BuiltinMasterMaterials.cpp` (`734`), `MaterialPreviewEnvironment.cpp` (`409`), `MaterialGraphStudioPanel_GraphInspector.cpp` (`854`), `Test_CookerLint_M51.cpp` (`515`); natural cohesive UI modules `MaterialInstanceEditorPanel.cpp` (`1031`) and `MaterialGraphStudioPanel.cpp` (`1203`) retained intact without artificial splits per user direction (`0` arch check violations).
- **Headline Scorecard (`NVIDIA GeForce RTX 3070`, `1280×720`, Release `1,000`-Frame Soak):**
  - **Direct3D 12:** `cpuP50 = 20.472 ms`, `gpuP50 = 20.373 ms`, `gpuP95 = 20.901 ms`, `tessInst = 2`, `rayQuery = 1`, `deltaTexB = 0`, `deltaBufB = 0`, `deltaPSO = 0`, `valErr = 0`.
  - **Vulkan 1.3:** `cpuP50 = 19.635 ms`, `gpuP50 = 19.595 ms`, `gpuP95 = 20.128 ms`, `tessInst = 2`, `rayQuery = 1`, `deltaTexB = 0`, `deltaBufB = 0`, `deltaPSO = 0`, `valErr = 0`.
  - **Cross-Backend Parity (`D3D12 <-> Vulkan`):** **`PSNR = 57.151 dB`** (`>= 45.0 dB`), **`SSIM = 1.000`**, `P999Delta = 1`.
- **Verification Suites:** `KiteCookerLintTests` Release (`9.40s`) & Debug (`41.91s`), Release `11/11` CPU (`116.08s`), Debug `10/10` CPU, Release `8/8` M51 GPU (`585.54s`, Validation ON), `KiteEditor.exe --verify-empty-startup` (`7.30s`), `Grass_Patchy` POM vs Tess preview captures (`1,049,236 B` each), and `verify_runtime_export.py` (`5/5` Shipping Strict VFS on D3D12 & Vulkan, `1032.73s`).

---

## 4. `NOT RUN` Ledger

- Manual interactive GUI clicks/drag-and-drop inside desktop `KiteEditor` (Inspector controls, Studio Solo Preview / Comment / Reroute dragging, `MaterialInstanceEditorPanel` interactive clicks/orbit, Terrain linked-asset panel clicks): **`NOT RUN`**.
- Second-vendor GPUs (AMD RDNA / Intel Arc hardware verification): **`NOT RUN`**.
- Unfiltered Debug GPU sweep across non-M51 legacy suites and unfiltered repo-wide CTest sweep: **`NOT RUN`**.
