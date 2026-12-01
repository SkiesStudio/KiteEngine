# Milestone 23 — Dense-Scene Geometry & Visibility Scale Scorecard (`C23-12.1`, `C23-17.3`)

- **Harness:** [`Test_M23AcceptanceAndScorecard.cpp`](../../Tests/src/Test_M23AcceptanceAndScorecard.cpp) (`KiteM23AcceptanceAndScorecardTests`), [`Test_M23HybridVisibilityIntegration.cpp`](../../Tests/src/Test_M23HybridVisibilityIntegration.cpp) (`SubtestE`), and `KiteVisBufferBinningTests`
- **Hardware & Environment:** `13th Gen Intel(R) Core(TM) i5-13400` (`JobSystem` `4` threads, `16` HW threads), `NVIDIA GeForce RTX 3070` (`8232 MB` dedicated VRAM; D3D12 Tier 2 Bindless, Mesh Shaders `128/128` threads / `256` verts & prims / `16384 B` payload, `DrawIndirectCount = YES`), Windows
- **Render Policy & Frame Settings:** `1920x1080`, `MSAA = 1`, `EnableShadows = true`, `EnableGTAO = false`, `EnableSSR = false`, `EnableBloom = true`, `EnableToneMapping = true`, `EnableFXAA = true`, `EnableSkybox = false`, `EnableParticles = false`, `EnableRayTracing = false` (`RT Off + raster fallback`)
- **M22 Simulation Coupling:** `500` `SimulationPolicyComponent` actors (`OptIn = true`, `AllowThrottle = true`, `AllowDormancy = true` + `SceneScheduler` tasks) active per frame (`M22_p50 = 0.017–0.021 ms` Release across both workloads)
- **Measurement Protocol (Executed After Final Code Edit):**
  - **Release Scorecard:** `120` warm-up frames + `1,000` measured frames per `(Workload, Route)` pair with GPU timestamps & RHI validation active (`0` validation errors observed).
  - **Debug Sanity Scorecard:** `4` warm-up frames + `10` measured frames (`--frames 10`) on D3D12 and Vulkan (`0` validation errors observed).
- **JSON Evidence:** `build/agent-runs/m23_scorecard_dx12.json`, `build/agent-runs/m23_scorecard_vulkan.json`, `build/agent-runs/m23_scorecard_dx12_debug.json`, `build/agent-runs/m23_scorecard_vulkan_debug.json`

---

## 1. Dense-Asset Derived Cook, Package Growth & Cold Load (`KTDC` v3 + `KTPK` v2)

Measured on `ScorecardDense64` (`64x64` displaced grid = `8,192` triangles; `ClusterDAGProfile { MaxVertices = 64, MaxTriangles = 126, TargetClustersPerGroup = 4, SimplifyTargetRatio = 0.5 }`):

| Build / Run | `CookMs` (`ms`) | `LoadMs` (`ms`) | `BaseOnly` (`B`) | `FullDerived` `LODS+MSHL+CDAG` (`B`) | `KTPK v2` Packaged (`B`) | Growth Ratio |
| :--- | ---: | ---: | ---: | ---: | ---: | :--- |
| **Release CPU** | `67.099` | `10.759` | `233,728` | `946,840` | `465,458` | Derived `4.05x` base; `KTPK v2` `1.99x` base |
| **Release DX12** | `70.145` | `11.732` | `233,728` | `946,840` | `465,458` | `465,458 / 946,840 = 0.492x` packaged compression |
| **Release Vulkan** | `66.768` | `11.855` | `233,728` | `946,840` | `465,458` | Bit-identical binary sizes across all runs |
| **Debug DX12** | `408.065` | `68.450` | `233,728` | `946,840` | `465,458` | Deterministic optional-fallback recovery verified |
| **Debug Vulkan** | `431.714` | `76.399` | `233,728` | `946,840` | `465,458` | `0` corrupt fallback failures |

---

## 2. Workloads Evaluated (`1920x1080`)

| Workload | Entities | Source Mesh & Triangle Count | Lighting & Shadow Setup | Purpose |
| :--- | :---: | :--- | :--- | :--- |
| **`LayeredOverdraw48Lights`** | `320` | `ScoreLayer16` (`16x16` = `512` tris/inst, `163,840` source tris across `8` depth layers x `40`), mixed `PatternMode` (`0`/`3`) & PBR albedo/metallic | `1` shadow-casting DirectionalLight (`96` casters) + `48` PointLights (`49` lights total) | Draw submission, instancing compat-bucketing, overdraw, and clustered 49-light resolve |
| **`CloseToFarSubpixel`** | `128` | `ScoreGeo40` (`40x40` = `3,200` tris/inst, `409,600` source tris across `16` depth rings `3 m .. 135 m` x `8`) | `1` shadow-casting DirectionalLight (`32` casters) + `48` PointLights (`49` lights total) | Subpixel triangle rasterization, LOD / Cluster DAG cut selection, and shadow-LOD scaling |

---

## 3. Release 1,000-Frame Scorecard Results (`NVIDIA GeForce RTX 3070`)

### 3.1 Direct3D 12 (`SM 6.0` / `SM 6.5`, `120` Warmup + `1,000` Measured, `0` Validation Errors)

| Workload | Authored Route (`EffectiveRoute`) | Draws (`camInd`) | Cold Frame 0 CPU / GPU (`ms`) | CPU `p50 / p95 / max` (`ms`) | GPU `p50 / p95 / p99 / max` (`ms`) | `M22_p50` (`ms`) | VRAM Peak (`B`) | `memDelta` (`B`) |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | ---: |
| `LayeredOverdraw48Lights` | `M23_Off` (`CPUForward`) | `338` (`0/0`) | `160.560 / 24.103` | `44.865 / 47.520 / 62.018` | **`10.426`** `/ 12.775 / 13.908 / 18.922` | `0.020` | `631,205,888` | `-8,421,376` |
| `LayeredOverdraw48Lights` | `GPUIndirectLOD` (`GPUCulledIndexedIndirectLOD`) | **`7`** (`1/320`) | `70.090 / 18.321` | **`32.459`** `/ 35.091 / 48.130` | `11.496 / 13.267 / 13.606 / 14.310` | `0.019` | `631,889,920` | `-8,921,088` |
| `LayeredOverdraw48Lights` | `VisibilityIndexed` (`VisibilityIndexedIndirect`) | **`8`** (`0/0`) | `327.281 / 43.690` | `65.077 / 71.932 / 84.064` | `20.999 / 27.192 / 28.592 / 28.989` | `0.019` | `773,906,432` | `0` |
| `LayeredOverdraw48Lights` | `VisibilityMeshShader` (`VisibilityTaskMesh`) | **`8`** (`0/0`) | `73.984 / 16.206` | `64.606 / 72.218 / 93.424` | `20.621 / 27.052 / 28.558 / 29.265` | `0.019` | `774,234,112` | `-557,056` |
| `CloseToFarSubpixel` | `M23_Off` (`CPUForward`) | `146` (`0/0`) | `29.243 / 1.659` | `23.217 / 25.630 / 36.948` | `5.876 / 7.199 / 7.950 / 12.021` | `0.019` | `800,776,192` | `-11,665,408` |
| `CloseToFarSubpixel` | `GPUIndirectLOD` (`GPUCulledIndexedIndirectLOD`) | **`7`** (`1/128`) | `28.620 / 10.076` | **`19.531`** `/ 21.548 / 30.835` | **`5.727`** `/ 7.003 / 7.520 / 8.515` | `0.019` | `800,776,192` | `-8,339,456` |
| `CloseToFarSubpixel` | `VisibilityIndexed` (`VisibilityIndexedIndirect`) | **`8`** (`0/0`) | `47.165 / 34.848` | `33.018 / 35.723 / 56.983` | `12.888 / 17.796 / 18.237 / 18.470` | `0.018` | `774,234,112` | `-32,768` |
| `CloseToFarSubpixel` | `VisibilityMeshShader` (`VisibilityTaskMesh`) | **`8`** (`0/0`) | `36.767 / 16.855` | `33.018 / 35.236 / 55.145` | `14.356 / 17.770 / 18.215 / 18.899` | `0.018` | `774,234,112` | `-8,339,456` |

### 3.2 Vulkan 1.3 (`SPIR-V`, `120` Warmup + `1,000` Measured, `0` Validation Errors)

| Workload | Authored Route (`EffectiveRoute`) | Draws (`camInd`) | Cold Frame 0 CPU / GPU (`ms`) | CPU `p50 / p95 / max` (`ms`) | GPU `p50 / p95 / p99 / max` (`ms`) | `M22_p50` (`ms`) | VRAM Peak (`B`) | `memDelta` (`B`) |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | ---: |
| `LayeredOverdraw48Lights` | `M23_Off` (`CPUForward`) | `338` (`0/0`) | `99.333 / 46.412` | `41.636 / 44.809 / 59.432` | `24.145 / 25.388 / 26.024 / 28.269` | `0.021` | `3,465,265,152` | `-1,590,321,152` |
| `LayeredOverdraw48Lights` | `GPUIndirectLOD` (`GPUCulledIndexedIndirectLOD`) | **`7`** (`1/320`) | `63.977 / 16.684` | **`28.726`** `/ 31.137 / 44.687` | **`14.842`** `/ 16.682 / 17.318 / 18.143` | `0.018` | `1,878,966,272` | `-8,306,688` |
| `LayeredOverdraw48Lights` | `VisibilityIndexed` (`VisibilityIndexedIndirect`) | **`8`** (`0/0`) | `464.627 / 16.078` | `49.807 / 52.449 / 74.298` | `15.735 / 27.150 / 28.652 / 33.856` | `0.018` | `2,017,968,128` | `0` |
| `LayeredOverdraw48Lights` | `VisibilityMeshShader` (`VisibilityTaskMesh`) | **`8`** (`0/0`) | `62.319 / 15.996` | `49.942 / 52.744 / 66.353` | `15.885 / 24.865 / 28.593 / 30.340` | `0.018` | `2,017,968,128` | `-9,318,400` |
| `CloseToFarSubpixel` | `M23_Off` (`CPUForward`) | `146` (`0/0`) | `35.764 / 21.495` | `20.750 / 22.168 / 33.184` | `12.035 / 12.437 / 12.590 / 19.028` | `0.019` | `2,044,510,208` | `-8,634,368` |
| `CloseToFarSubpixel` | `GPUIndirectLOD` (`GPUCulledIndexedIndirectLOD`) | **`7`** (`1/128`) | `23.197 / 9.807` | **`17.570`** `/ 18.750 / 29.549` | `9.626 / 10.871 / 13.560 / 14.139` | `0.018` | `2,044,510,208` | `-8,306,688` |
| `CloseToFarSubpixel` | `VisibilityIndexed` (`VisibilityIndexedIndirect`) | **`8`** (`0/0`) | `45.720 / 10.517` | `26.887 / 28.645 / 43.031` | **`9.046`** `/ 15.086 / 17.293 / 20.352` | `0.018` | `2,017,968,128` | `-8,339,456` |
| `CloseToFarSubpixel` | `VisibilityMeshShader` (`VisibilityTaskMesh`) | **`8`** (`0/0`) | `34.673 / 9.558` | `27.036 / 28.385 / 43.765` | `9.479 / 13.904 / 17.314 / 18.318` | `0.017` | `2,017,968,128` | `-8,306,688` |

---

## 4. Per-Pass GPU Breakdown (Release 1,000-Frame Mean `ms`)

### 4.1 Direct3D 12 Per-Pass Timings (`ms`)

| Workload / Route | `CameraIndirectCull` | `ClusterLightCull` | `CascadedShadows` (`Cull`) | `VisBufferDAGSelect` | `VisBufferRaster` | `VisBufferPhase2Raster` | `VisBinClassify` | `VisBufferResolve` | `OpaqueAndSky` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `LayeredOverdraw48Lights` / `M23_Off` | — | — | `0.292` (`0.048`) | — | — | — | — | — | `7.816` |
| `LayeredOverdraw48Lights` / `GPUIndirectLOD` | `0.031` | `0.133` | `0.213` (`0.038`) | — | — | — | — | — | `8.702` |
| `LayeredOverdraw48Lights` / `VisibilityIndexed` | — | `0.073` | `0.097` (`0.018`) | `0.099` | `0.187` | `0.004` | `0.074` | `19.795` | `0.002` |
| `LayeredOverdraw48Lights` / `VisibilityMeshShader` | — | `0.073` | `0.097` (`0.018`) | `0.099` | `0.191` | `0.003` | `0.073` | `19.642` | `0.002` |
| `CloseToFarSubpixel` / `M23_Off` | — | — | `0.307` (`0.047`) | — | — | — | — | — | `4.132` |
| `CloseToFarSubpixel` / `GPUIndirectLOD` | `0.037` | `0.157` | `0.254` (`0.037`) | — | — | — | — | — | `4.124` |
| `CloseToFarSubpixel` / `VisibilityIndexed` | — | `0.096` | `0.117` (`0.020`) | `0.083` | `0.242` | `0.005` | `0.101` | `13.338` | `0.003` |
| `CloseToFarSubpixel` / `VisibilityMeshShader` | — | `0.096` | `0.118` (`0.020`) | `0.083` | `0.250` | `0.004` | `0.101` | `13.352` | `0.003` |

### 4.2 Vulkan 1.3 Per-Pass Timings (`ms`)

| Workload / Route | `CameraIndirectCull` | `ClusterLightCull` | `CascadedShadows` (`Cull`) | `VisBufferDAGSelect` | `VisBufferRaster` | `VisBufferPhase2Raster` | `VisBinClassify` | `VisBufferResolve` | `OpaqueAndSky` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `LayeredOverdraw48Lights` / `M23_Off` | — | — | `0.475` (`0.043`) | — | — | — | — | — | `21.001` |
| `LayeredOverdraw48Lights` / `GPUIndirectLOD` | `0.038` | `0.176` | `0.395` (`0.037`) | — | — | — | — | — | `11.517` |
| `LayeredOverdraw48Lights` / `VisibilityIndexed` | — | `0.208` | `0.567` (`0.047`) | `0.307` | `1.362` | `0.032` | `0.322` | `11.074` | `0.178` |
| `LayeredOverdraw48Lights` / `VisibilityMeshShader` | — | `0.205` | `0.565` (`0.047`) | `0.307` | `1.499` | `0.032` | `0.331` | `10.960` | `0.159` |
| `CloseToFarSubpixel` / `M23_Off` | — | — | `0.540` (`0.042`) | — | — | — | — | — | `9.436` |
| `CloseToFarSubpixel` / `GPUIndirectLOD` | `0.042` | `0.205` | `0.478` (`0.044`) | — | — | — | — | — | `7.043` |
| `CloseToFarSubpixel` / `VisibilityIndexed` | — | `0.204` | `0.488` (`0.044`) | `0.181` | `0.889` | `0.029` | `0.279` | `5.165` | `0.196` |
| `CloseToFarSubpixel` / `VisibilityMeshShader` | — | `0.207` | `0.509` (`0.045`) | `0.191` | `0.990` | `0.034` | `0.280` | `5.356` | `0.183` |

---

## 5. Debug 10-Frame Validation Sanity Matrix (`--frames 10`, `0` Validation Errors)

| Backend | Workload | Route | Draws (`camInd`) | CPU `p50` (`ms`) | GPU `p50` (`ms`) | `VisBufferResolve` / `OpaqueAndSky` (`ms`) |
| :--- | :--- | :--- | :---: | ---: | ---: | ---: |
| `dx12` | `LayeredOverdraw48Lights` | `M23_Off` / `GPUIndirectLOD` / `VisibilityIndexed` / `VisibilityMeshShader` | `338` / `7 (1/320)` / `8` / `8` | `379.509` / `310.639` / `454.337` / `469.329` | `2.994` / `4.868` / `23.561` / `62.972` | `6.467` (Fwd) / `10.351` (Fwd) / `33.507` (Res) / `52.684` (Res) |
| `dx12` | `CloseToFarSubpixel` | `M23_Off` / `GPUIndirectLOD` / `VisibilityIndexed` / `VisibilityMeshShader` | `146` / `7 (1/128)` / `8` / `8` | `189.483` / `170.819` / `276.815` / `275.747` | `6.205` / `17.508` / `47.111` / `38.744` | `4.210` (Fwd) / `11.820` (Fwd) / `43.501` (Res) / `39.184` (Res) |
| `vulkan` | `LayeredOverdraw48Lights` | `M23_Off` / `GPUIndirectLOD` / `VisibilityIndexed` / `VisibilityMeshShader` | `338` / `7 (1/320)` / `8` / `8` | `401.147` / `343.798` / `428.104` / `421.460` | `28.583` / `28.368` / `33.932` / `22.957` | `27.911` (Fwd) / `21.698` (Fwd) / `19.942` (Res) / `16.826` (Res) |
| `vulkan` | `CloseToFarSubpixel` | `M23_Off` / `GPUIndirectLOD` / `VisibilityIndexed` / `VisibilityMeshShader` | `146` / `7 (1/128)` / `8` / `8` | `199.025` / `163.016` / `217.535` / `218.932` | `24.014` / `16.778` / `18.535` / `18.087` | `17.474` (Fwd) / `12.499` (Fwd) / `9.303` (Res) / `10.191` (Res) |

---

## 6. Isolated Microbenchmarks, Parity & OpenGL 4.5 Compatibility

- **Main-Path Parity (`KiteM23HybridVisibilityIntegrationTests` `SubtestE` — Post-Edit Release & Debug D3D12 / Vulkan):**
  - `camBatches = 2/12` (via per-instance `g_ForwardIndirectMaterials` compat-bucketing), `diffInd = 0`, `dagCands = 12`, `binTiles = 264`, `wave = (292, 222)`, `diffVisIdx = 6.77105e-05`, `diffVisMesh = 6.77105e-05`.
- **Resolve Material Binning & Wave Fast Path (`KiteVisBufferBinningTests` — Release pre-M15-string restore, same `VisBufferResolve.hlsl`):**
  - **D3D12:** `Generic (Wave OFF) = 3.30198 ms`, `Generic + WaveFastPath = 3.12039 ms` (`-5.5%`), `TiledBinned + WaveFastPath = 3.75311 ms`.
  - **Vulkan:** `Generic (Wave OFF) = 2.62163 ms`, `Generic + WaveFastPath = 3.10356 ms`, `TiledBinned + WaveFastPath = 3.05156 ms`.
- **OpenGL `4.5` Forward Fallback (`KiteM23AcceptanceAndScorecardTests gl` — Post-Edit Release & Debug):**
  - Submitted with `VisibilityMeshShader`, `EnableClusteredLighting = true`, `EnableBindlessMaterials = true`, `24` point lights (`> 16` legacy limit): authored `SceneRenderSettings` preserved cleanly; rendered `6` draws (`nonBlack = 10046`, `GL_NO_ERROR`).

---

## 7. Scaling Analysis, Tradeoffs & Promoted Default Policy

1. **Draw-Submission & CPU Scaling Win (`GPUIndirectLOD`):**
   - Consolidating `320` layered instances (`9` procedural material variants) and `128` close-to-far instances into a single `UnifiedGeometryArena` indirect batch (`camInd = 1/320` and `1/128`) cuts total draws by **`48.3x`** (`338 -> 7`) and **`20.9x`** (`146 -> 7`), reduces Release CPU frame `p50` by **`27.7%`** on D3D12 / **`31.0%`** on Vulkan (`LayeredOverdraw48Lights`) and **`15.9%`** / **`15.3%`** (`CloseToFarSubpixel`), and reduces CSM shadow GPU cost (`0.292 -> 0.213 ms` D3D12). On Vulkan, `GPUIndirectLOD` also cuts GPU frame `p50` by **`38.5%`** (`24.145 -> 14.842 ms`) and **`20.0%`** (`12.035 -> 9.626 ms`). On D3D12, `CloseToFarSubpixel` GPU `p50` improves (`5.876 -> 5.727 ms`), while `LayeredOverdraw48Lights` (`10.426` vs `11.496 ms`) shows compute cull (`0.031 ms`) + clustered cull (`0.133 ms`) are small compared to pixel shader fill on `320` overlapping instances.
   - With `0` validation errors and non-positive steady-state process memory delta (`<= 0` across `1,000` measured frames), GPU indirect culling + LOD is validated for production use.
2. **Visibility Buffer Raster vs Compute Resolve Tradeoff:**
   - Visibility geometry stages (`VisBufferDAGSelect` `0.083–0.307 ms`, `VisBufferRaster` `0.187–0.250 ms` D3D12 / `0.889–1.499 ms` Vulkan, `VisBufferPhase2Raster` `0.003–0.034 ms`, `VisBinClassify` `0.073–0.331 ms`) keep submission flat (`draws = 8`) and reduce Vulkan GPU `p50` by **`34.8%` / `34.2%`** on `LayeredOverdraw48Lights` (`15.735 / 15.885 ms` vs `24.145 ms`) and **`24.8%` / `21.2%`** on `CloseToFarSubpixel` (`9.046 / 9.479 ms` vs `12.035 ms`).
   - However, on `128`–`320` instance scenes at `1080p`, fullscreen Compute `VisBufferResolve` (`19.64–19.80 ms` D3D12, `10.96–11.07 ms` Vulkan on 49-light mixed materials) and 9-stage RenderGraph CPU orchestration (`49.8–65.1 ms`) plus `+~142 MB` working set (`631.9 -> 774.2 MB` D3D12) make `Visibility*` heavier than `GPUIndirectLOD` at moderate instance counts. Optimizing `VisBufferResolve` ALU/bandwidth and multi-stage Graph submission belongs to **M26 Performance Rollout**.
3. **Promoted Defaults Preserved on `SceneRenderSettings`:**
   - `GeometryRouteMode = GeometryVisibilityMode::Auto` (`VisibilityTaskMesh` -> `VisibilityIndexedIndirect` when `HasAdmittedMeshletProducts && HasDepth && MSAA == 1 && !IsSubCapture` on `Main`/`SecondaryCamera`/`CameraPiP`/`AssetPreview`, `GPUCulledIndexedIndirectLOD` otherwise, `CPUForward` on OpenGL/`None`), `EnableClusteredLighting = false` (explicitly opt-in via `space3` when views exceed legacy fixed-light limits), `EnableBindlessMaterials = false` (auto-promoted to `space9` whenever Visibility Buffer is active), `EnableRayTracing = false`, `EnableMeshLOD = true`, `EnableLODTemporalDither = true`, `LODBias = 0.0f`, `LODHysteresisFraction = 0.10f`, `LODTransitionDuration = 0.15f`, `LODMaxProjectedPixelError = 2.5f`, `EnableShadowLOD = true`, `ShadowLODMaxTexelError = 1.5f`.
