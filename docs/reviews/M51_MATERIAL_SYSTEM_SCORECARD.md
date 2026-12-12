# Milestone 51 — Material System 3.0 Scorecard

- **Date:** 2026-12-12
- **Milestone:** `M51` — **Material System 3.0: Unified Surface Depth, Nanite Displacement, Complete UE5 Material System & Terrain Material Synchronization** (`Phases 80.0`–`80.9`, Part I + Part II)
- **Hardware / Driver Under Test:** `NVIDIA GeForce RTX 3070` (`8232 MB` dedicated VRAM; Direct3D 12 `ID3D12Device14` + Vulkan `1.3`; SM `6.6+`, Tier-3 Hardware Ray Tracing `RayQuery=YES`, Tier-2 Bindless, Hardware Mesh Shaders; `16` CPU threads via `JobSystemEnkiTS`)
- **Scorecard Binary:** [`Tests/src/Test_M51MaterialScorecard.cpp`](../../Tests/src/Test_M51MaterialScorecard.cpp) (`839` lines)
- **Workload Profile:** Mixed 3D render world exercising **Parallax Occlusion Mapping + Directional Self-Shadowing** (`ParallaxOcclusion`), **Nanite Adaptive GPU Tessellation + Displacement** (`NaniteTessellation`), **Live Synced `TerrainVirtualSplatBlend` Material Surface** (periodic revision/albedo toggling inside soak, settled before final parity capture), and **Inline `RayQuery` Shadows** (`EnableRayTracing=true`, `EnableRTShadows=true`) at `1280×720` (`VisibilityIndexed` + Bindless `space9`), plus dedicated Part II verification suites covering UE5 PBR fidelity (`FlipNormalY`, `Specular`, `MicroShadowStrength`, `SpecularAA`, `TwoSidedFoliage`, POM `PixelDepthOffset`), built-in Nanite primitives + displaced silhouette/VSM shadows, Dark Studio Softbox IBL + `MaterialInstanceEditorPanel` live 3D preview, Master Materials (`M_StandardPBR`, `M_Foliage`, `M_Decal`) + `MaterialAttributes` layer bus + Fab `Grass_Patchy` calibration, and `MaterialParameterCollection` (`MPC`) + runtime `DynamicMaterialInstance` (`MID`).

---

## 1. Release 1,000-Frame GPU Performance, Cross-Backend Parity & Leak Soak

Command executed (`--no-validation`, RTX 3070):
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Tests/Release/KiteM51MaterialScorecardTests.exe --gpu --frames 1000 --soak --no-validation
```

| Backend | Resolution | Soak Frames | CPU p50 / p95 | GPU p50 / p95 | Tessellated Instances | `RayQuery` Active | `deltaTexB` / `deltaBufB` / `deltaPSO` | Validation Errors | `D3D12 <-> Vulkan` PSNR / SSIM |
|---|---|---|---|---|---|---|---|---|---|
| **Direct3D 12** | `1280×720` | `1000` | `20.210 ms` / `22.439 ms` | `20.056 ms` / `20.280 ms` | `2` | Yes (`1`) | `0` / `0` / `0` | `0` | **`57.157 dB`** / **`1.000`** (`P999Delta = 1`) |
| **Vulkan 1.3** | `1280×720` | `1000` | `19.301 ms` / `21.141 ms` | `19.134 ms` / `19.361 ms` | `2` | Yes (`1`) | `0` / `0` / `0` | `0` | **`57.157 dB`** / **`1.000`** (`P999Delta = 1`) |

### Validated Debug & Release CTest Scorecard (`KiteM51MaterialScorecardTests_GPU`, Validation ON, `24` Frames)

| Configuration | Direct3D 12 GPU p50 / p95 | Vulkan 1.3 GPU p50 / p95 | `D3D12 <-> Vulkan` PSNR / SSIM | `deltaTexB` / `deltaBufB` / `deltaPSO` | Validation Errors | Result |
|---|---|---|---|---|---|---|
| **Release** (`Validation ON`) | `20.205 ms` / `20.423 ms` | `19.939 ms` / `21.918 ms` | `57.157 dB` / `1.000` | `0` / `0` / `0` | `0` | **PASS** (`8.12s`) |
| **Debug** (`Validation ON`) | `20.600 ms` / `22.715 ms` | `19.828 ms` / `22.034 ms` | `57.157 dB` / `1.000` | `0` / `0` / `0` | `0` | **PASS** (`14.11s`) |

### Part II Release `1,000`-Frame Soak & `8/8` M51 GPU Suite (`2026-12-12`, RTX 3070)

Command executed (`--no-validation`, `80.02s` total):
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Tests/Release/KiteM51MaterialScorecardTests.exe --gpu --frames 1000 --soak --no-validation
```

| Backend | Resolution | Soak Frames | CPU p50 / p95 | GPU p50 / p95 | Tessellated Instances | `RayQuery` Active | `deltaTexB` / `deltaBufB` / `deltaPSO` | Validation Errors | `D3D12 <-> Vulkan` PSNR / SSIM |
|---|---|---|---|---|---|---|---|---|---|
| **Direct3D 12** | `1280×720` | `1000` | `20.472 ms` / `21.377 ms` | `20.373 ms` / `20.901 ms` | `2` | Yes (`1`) | `0` / `0` / `0` | `0` | **`57.151 dB`** / **`1.000`** (`P999Delta = 1`) |
| **Vulkan 1.3** | `1280×720` | `1000` | `19.635 ms` / `20.585 ms` | `19.595 ms` / `20.128 ms` | `2` | Yes (`1`) | `0` / `0` / `0` | `0` | **`57.151 dB`** / **`1.000`** (`P999Delta = 1`) |

| Part II Suite (`Release`, `Validation ON`, `D3D12 + Vulkan`) | Observed Metrics | Duration | Result |
|---|---|---|---|
| `KiteM51MaterialParallaxParityTests_GPU` | `ObliqueFwd=75.9748 dB`, `ObliqueVis=88.2793 dB`, `Grazing8Vis=50.3818 dB`, `GraphPOMVis=120 dB` | `14.53s` | **PASS** |
| `KiteM51UEFidelityTests_GPU` | `FlipNormalY`, `Specular`, `MicroShadowStrength`, `SpecularAA`, `TwoSidedFoliage`, POM `PDO` (`0` NRI errors) | `13.15s` | **PASS** |
| `KiteM51TessellationAndTerrainSyncTests_GPU` | `BaseTess=91.5244 dB`, `TerrainV1=120 dB`, `TerrainV2=98.0565 dB`, `TerrainGraphTess=120 dB` | `139.24s` | **PASS** |
| `KiteM51MaterialScorecardTests_GPU` (`24`f, Val ON) | `D3D12 gpuP50=21.413ms`, `VK gpuP50=20.521ms`, `PSNR=57.151 dB`, `SSIM=1.000`, `valErr=0` | `55.22s` | **PASS** |
| `KiteM51NaniteDisplacementSilhouetteTests_GPU` | Built-in `ClusterDAG`/Meshlets, depth barycentrics, RNM normals, closed-sphere tess & VSM SW displacement | `83.35s` | **PASS** |
| `KiteM51StudioPreviewTests_GPU` | `DarkStudio` `BgLuma=0.0355929`, `chromeCenterLuma=0.224622`, `Lit/Shadow=8.70332x`, `Fg(19492->23013)`, live Instance red->blue delta | `113.87s` | **PASS** |
| `KiteMasterMaterialsAndFabImportTests_GPU` | `Layered=120 dB`, `M_StandardPBR_Inst=120 dB`, Fab `Grass_Patchy` calibrated displacement parity | `154.31s` | **PASS** |
| `KiteMaterialCollectionsAndDynamicInstancesTests_GPU` | `MPC` `Red=120 dB` / `Cyan=95.0462 dB`, `MID` 100f `PeakParamBlocks=18`, `Reclaimed=172`, `Exhaustions=0`, `PSNR=44.93 dB` | `11.82s` | **PASS** |

---

## 2. ABI Invariants, Root Signatures & Prewarm Audit

| Check | Measured / Enforced Result | Source / Test |
|---|---|---|
| `GPUBindlessMaterialRecord` (`t0, space9`) | Byte-locked **`128 B`** (`static_assert`) | [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L54-L64) |
| `GPUMaterialReliefRecord` (`t2, space9`) | Parallel **`32 B`** (`static_assert`, packing `FlipNormalY`, `Specular`, `MicroShadow`, `SpecularAA`, `TwoSidedFoliage`, `PDO`) | [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L67-L71) |
| `RHIMaterialConstants` (`b3, space0`) & `GPUInstanceData` | Byte-locked **`256 B`** (`static_assert`) | [`RHIMaterialConstants.hpp`](../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp#L170-L185), [`GPUInstanceData.hpp`](../../Engine/Renderer/include/Kite/GPUInstanceData.hpp#L41-L63) |
| `ShaderPrewarmer::AuditM51MaterialShaders` | DXIL + SPIR-V + `RayQuery` SM `6_6` + `ForwardPBR` PDO (`4` entry points) + `VSMClusterRasterSW` + `M_StandardPBR`/`M_Foliage`/`M_Decal` + `MaterialAttributes`/`CollectionParameter` (`<= 64` DWORDs, `0` audit issues) | [`ShaderPrewarmer_Material.cpp`](../../Engine/Cooker/src/ShaderPrewarmer_Material.cpp), `KiteCookerLintTests` |
| `AssetLinter` `M005`–`M012` + `CookGraphBuilder` | Transitive `Terrain -> MaterialPath -> HeightMap` (`M51L`), Normal-Y convention (`M009`), Instance parent/override validation (`M010`), `> 0.5m` displacement scale warning (`M011`), `MPC` slot/param bounds (`M012`) | [`AssetLinter_Material.cpp`](../../Engine/Cooker/src/AssetLinter_Material.cpp), [`Test_CookerLint_M51.cpp`](../../Tests/src/Test_CookerLint_M51.cpp) |

---

## 3. Automated Verification Matrix & Visual Capture Summary

| Suite / Command | Config | Scope | Result |
|---|---|---|---|
| `python scripts/check_architecture.py --root .` | Static | `1,333` source files, `37` CMake files | **PASS** (`KITE_ARCH_CHECK PASS`, `0` violations) |
| `ctest -C Release -R "^KiteCookerLintTests$" -j 1` | Release | Full M26–M51 Cooker/Lint (`M005`–`M012` + Part II `ShaderPrewarmer` audit + Modular Importers) | **PASS** (`9.40s`) |
| `ctest -C Debug -R "^KiteCookerLintTests$" -j 1` | Debug | Same full lint/prewarm matrix | **PASS** (`41.91s`) |
| `ctest -C Release -L cpu -j 8` *(filtered 11 M51/Material/Arch suites)* | Release | `ArchitectureBoundaryChecks`, `KiteMaterialGraphNodesTests`, 9 M51/Master/Collection CPU suites | **PASS** (`11/11`, `116.08s`) |
| `ctest -C Debug -L cpu -j 8` *(filtered 10 suites + Scorecard rebuild)* | Debug | `ArchitectureBoundaryChecks` + all 9 M51/Master/Collection CPU suites (plus solo `KiteMaterialGraphNodesTests` `118.62s`) | **PASS** (`10/10`) |
| `ctest -C Release -L gpu -j 1` *(filtered 8 M51/Master/Collection GPU suites, Val ON)* | Release | Full Part I + Part II D3D12 & Vulkan GPU matrix | **PASS** (`8/8`, `585.54s`) |
| `build/Editor/Release/KiteEditor.exe --verify-empty-startup` | Release | Editor init, D3D12 startup, plugin load, 5 UI frames & clean exit | **PASS** (`7.30s`, `exit 0`) |
| `build/Editor/Release/KiteEditor.exe --verify-material-preview ...Grass_Patchy.kiteasset --no-tess` | Release | Headless Studio Preview POM (`512×512`, `1,049,236 B`, `route=Forward+`, `IBL: Studio HDRI`, `meanLuma=0.320006`) | **PASS** |
| `build/Editor/Release/KiteEditor.exe --verify-material-preview ...Grass_Patchy.kiteasset --tess` | Release | Headless Studio Preview Nanite Tessellation (`512×512`, `1,049,236 B`, `route=VisBuffer+Tess`, `meanLuma=0.313299`) | **PASS** |
| `python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m51_export_verify --configuration Release` | Release | All 5 Shipping static runtime exports (`empty`, `vehicle`, `spline`, `terrain`, `project`), preflight, D3D12 & Vulkan boot, missing-package check | **PASS** (`5/5`, `1032.73s`) |

---

## 4. Explicitly `NOT RUN` Ledger

- **Manual interactive desktop UI interactions in `KiteEditor`** (interactive mouse drag-and-drop into Inspector slots, manual clicking of *Generate Height from Normal*, interactive Material Studio Solo Preview / Shader Stats / Comment Box / Named Reroute dragging, `MaterialInstanceEditorPanel` mouse orbit/Reset-to-Parent clicks, and Terrain *Open Material Asset* / *Sync Now* / *Override Locally* clicks): **`NOT RUN`** (exercised programmatically via headless `KiteM51StudioPreviewTests`, `KiteMaterialInstanceTests`, `KiteM41PluginPanelContractTests`, `--verify-empty-startup`, and `--verify-material-preview`).
- **Non-NVIDIA GPU vendors (AMD RDNA / Intel Arc):** **`NOT RUN`** (all hardware tests ran on NVIDIA GeForce RTX 3070).
- **Unfiltered Debug GPU sweep across non-M51 legacy suites and unfiltered repo-wide CTest sweep:** **`NOT RUN`** (scoped M51 + Part II + Cooker + Architecture verification suites listed above passed 100%).
