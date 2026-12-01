# Milestone 16 Material Graph Studio (`M16-MAT`) — Consolidated Acceptance Review & RT Baseline Handoff

- **Scope:** `M16-MAT-01` .. `M16-MAT-05` (`M16-MAT-01.1` .. `M16-MAT-05.3`)
- **Commit Range:** `35251b7a` (`m16(mat-a1)`) -> `448ab107` (`m16(mat-e1)`) + `MAT-E2` documentation closeout
- **Verified Hardware / Platforms:** NVIDIA GeForce RTX 3070 (Windows); Direct3D 12 (`DXIL`), Vulkan 1.3 (`SPIR-V`), OpenGL compatibility
- **Verified Shader Compilers:** `DXC` (D3D12 DXIL & Vulkan SPIR-V) and native `Slang` (`C:/VulkanSDK/1.4.363.1/Bin/slang.dll`, `compiler-api 20251200` via `build/slang-eval` with `KITE_ENABLE_SLANG=ON`), plus fallback validation with `KITE_ENABLE_SLANG=OFF` (`build/`)
- **Status:** Accepted at code/fixture freeze `448ab107`; all CPU, GPU, Slang, Visual Capture, Runtime Packaging, and M15 U11 Lifecycle/Benchmark checks passed after the last C++/HLSL edit.

---

## 1. Consolidated `M16-MAT` Leaf Traceability & Commit Ledger

| Leaf ID | Requirement Summary | Batch / Commit | Primary Verified Artifacts / Entry Points | Verification Result |
| :--- | :--- | :--- | :--- | :--- |
| `M16-MAT-01.1` | Starting graph, raster matrix & baseline node registry | `MAT-A1` (`35251b7a`) | `Engine/Asset/src/BuiltinMaterialNodes.cpp` | Verified via `ctest -LE gpu` (`110/110` Debug & Release) & `KiteMaterialGraphStudioGPUTests` |
| `M16-MAT-01.2` | Transactional typed graph edits & history | `MAT-A2` (`fc7c9cc7`) | `Engine/Asset/src/MaterialGraphSession.cpp` (`MaterialGraphHistory`, `AddNode`, `RemoveNodes`, `SetNodePosition`, `SetPinDefault`, `SetNodeProperty`, `SetNodeAttribute`, `SetNodeSignature`, `TryAdaptNodeForPin`, `ConnectPins`, `DisconnectInput`) | Verified via `ctest -LE gpu` (`110/110` Debug & Release) |
| `M16-MAT-01.3` | Identity, layout & textual `.kiteasset` interchange | `MAT-A2` (`fc7c9cc7`) | `Engine/Asset/src/MaterialGraphSession.cpp` & `.kiteasset` serialization | Verified via round-trip save/reopen in `KiteMaterialGraphAcceptanceTests` |
| `M16-MAT-02.1` | Custom `ImDrawList` canvas, Bezier wires, inline pin defaults & create menu | `MAT-B1` (`e61b1f66`), `MAT-B2` (`8a500f22`) | `NodeCanvasWidget` | Verified via `ctest -LE gpu` & Editor Visual Capture (`02`–`06`) |
| `M16-MAT-02.2` | Blackboard parameters, Graph Inspector fields & resource references | `MAT-B3` (`c093b498`) | `MaterialGraphStudioPanel`, `EditorLayer.hpp` (`m_MaterialGraphStudioPanel`), `Editor/ContentBrowser` wiring | Verified via Editor Visual Capture & `KiteMaterialGraphAcceptanceTests` |
| `M16-MAT-02.3` | Graph assignment, scene serialization & independent overrides | `MAT-B4` (`ecab4f50`) | Scene `.kitescene` overrides & fixture material assignment (`MAT_Reference.kitescene`) | Verified in `KiteMaterialGraphAcceptanceTests` & `KiteMaterialGraphStudioGPUTests` |
| `M16-MAT-03.1` | Async compile/publish isolation (last-good retention on error) | `MAT-C1` (`adb7ce46`), `MAT-C2` (`b914c811`) | Snapshot compile queue & Preview/Scene publish isolation | Verified in `KiteMaterialGraphStudioGPUTests`, `KiteMaterialGraphSlangTests` (`last-good`), & Editor capture `04_studio_error_retained_preview.png` |
| `M16-MAT-03.2` | Stage & node diagnostics surfacing | `MAT-C1` (`adb7ce46`) | Node error border & diagnostic reporting (`MG_TEXTURE_MISSING`) | Verified in `KiteMaterialGraphAcceptanceTests` negative tests & Editor capture `04` -> `05_studio_recovered.png` |
| `M16-MAT-03.3` | Production material route in floating Preview & Scene | `MAT-C2` (`b914c811`) | Studio 3D Preview & Scene pipeline (`KitePreviewRenderTests`, `KiteRuntimeRenderTests`) | Verified Debug/Release D3D12 & Vulkan (`OPT05 preview PASS`, `OPT05 Runtime PASS`) |
| `M16-MAT-04.1` | Clearcoat & Anisotropy graph pins with D3D12/Vulkan parity | `MAT-D1` (`bb20a1a7`) | `Engine/Asset/src/MaterialGraphHLSL.cpp`, `Engine/Resources/Shaders/SurfaceLightingCommon.hlsli` | Verified in `KiteMaterialGraphStudioGPUTests` (`PASS MAT-C1..D3`) & `M_CoatedPaint` / `M_BrushedMetal` |
| `M16-MAT-04.2` | Preserve and expose Sheen & SSS across shaders/passes | `MAT-D2` (`4781865a`) | `PSSSSMain`, `PSReflectionSSSMain`, `Engine/Resources/Shaders/SurfaceLightingCommon.hlsli` | Verified in `KiteEnvironmentRenderingTests` (`[08.4] Built-in vs MaterialGraph Parity: sheenRelErr=(0.0000,0.0000,0.0000) sssMaxRelErr=0.0000`) & `KiteMaterialGraphStudioGPUTests` |
| `M16-MAT-04.3` | Generated transparent refractive glass (`SurfaceType` routing) | `MAT-D3` (`aea777d2`), refined in `MAT-E1` (`448ab107`) | `Engine/Scene/src/Passes/SceneDrawListBuilder.cpp` (`EngineRefraction` `b9`, `t5/t6`), `Engine/Resources/Shaders/MaterialSurface.hlsl` (`FeatureFlags` bit `64u`) | Verified in `KiteMaterialGraphStudioGPUTests` (`MAT-D3`), `M15-U6-05.1`, & Editor captures `06`/`07` |
| `M16-MAT-04.4` | Validate graph support matrix & real pass routing | `MAT-D3` (`aea777d2`), `MAT-E1` (`448ab107`) | `Engine/Scene/src/Passes/ForwardOpaquePass.cpp`, `RHISceneRendererPasses.cpp`, `Tests/rendering/Test_M15_OcclusionRendering.cpp` | Verified Debug/Release D3D12/Vulkan/GL (`KiteEnvironmentRenderingTests`, `KiteRenderServiceTests`) |
| `M16-MAT-05.1` | Authored Studio reference set (`5` fixtures + project + scene) | `MAT-E1` (`448ab107`) | `Tests/Fixtures/MaterialGraph/` (via `KiteMaterialGraphAcceptanceTests.exe --write-fixtures`) | Verified via `KiteMaterialGraphAcceptanceTests` & `Data.kitepak` cook/preflight |
| `M16-MAT-05.2` | Native output (DXC + Slang), Editor workflow, packaging & U11 regression | `MAT-E1` (`448ab107`) | `build/slang-eval`, `Editor/src/VisualCapture.cpp`, `Engine/VFX/src/RHIParticleRenderer.cpp`, `KiteRuntime.exe` | Verified across all Debug/Release CPU, GPU, Slang, Loose/Exported Runtime, & Scorecard runs |
| `M16-MAT-05.3` | Consolidated acceptance review & frozen RT baseline handoff | `MAT-E2` (this review) | `docs/reviews/M16_MAT_E_ACCEPTANCE_REVIEW.md`, `docs/milestones/MILESTONE_16_RAY_TRACING/PLAN.md` | Architecture check & clean documentation closeout |

---

## 2. Backend, Compiler & Runtime Compatibility Matrix

| Dimension | Support Status | Verified Configuration & Behavior |
| :--- | :--- | :--- |
| **Direct3D 12 (`DXIL`)** | Full Production Support | `DXC` and `Slang` verified in Debug & Release across Studio Preview, Scene, Visual Capture, Loose Runtime, Detached `Data.kitepak` Runtime, and `KiteM15U10BaselineScorecard` with RHI validation (`GetRHIValidationErrorCount() == validationBaseline`). |
| **Vulkan 1.3 (`SPIR-V`)** | Full Production Support | `DXC` and `Slang` verified in Debug & Release across Studio Preview, Scene, Visual Capture, Loose Runtime, Detached `Data.kitepak` Runtime, and `KiteM15U10BaselineScorecard` with RHI validation (`0` drift vs D3D12 parity tolerances). |
| **OpenGL Compatibility** | Policy-Gated / Legacy Scene PASS | Material Graph custom shader pipeline uses DXIL/SPIR-V RHI binding model; `MaterialGraphOpenGLPolicyTests` verifies declared policy & unsupported-route diagnostics. Baseline GL scene/service paths verified PASS on Release (`KiteEnvironmentRenderingTests.exe gl`, `KiteRenderServiceTests.exe gl`). |
| **DXC Compiler Path** | Primary Default | Active in `build/` and `build/slang-eval`; compiles all 6 Material Graph variants (`VSMain`, `PSMain`, `PSNormalMain`, `PSReflectionMain`, `PSSSSMain`, `PSReflectionSSSMain`) cleanly. |
| **Native Slang (`KITE_ENABLE_SLANG=ON`)** | Verified Byte-Exact Parity | Verified in `build/slang-eval` against `C:/VulkanSDK/1.4.363.1/Bin/slang.dll` (`compiler-api 20251200`) on Debug & Release (`KiteMaterialGraphSlangTests.exe`: `selection`, `policy`, `dx12`, `vulkan`). Both D3D12 and Vulkan recorded `max_error = 0` and `mean_error = 0`. |
| **Slang Disabled (`KITE_ENABLE_SLANG=OFF`)** | Verified Error/Fallback Branch | Verified in `build/` via `MaterialGraphCompilerSelectionTests` (`100% PASS` within `ctest -LE gpu`), confirming explicit failure/selection diagnostics when native Slang is disabled. |
| **Packaged Asset Include & Fallback Paths** | Verified PASS | `Engine/Core/src/FileSystem.cpp` (`MountPackage`, `ResolveAssetPath`), `Engine/RHI/src/RHIShader.cpp`, `Engine/VFX/src/RHIParticleRenderer.cpp` (`AppendExistingShaderIncludeDirs`), and negative asset tests (`MG_TEXTURE_MISSING` & missing `.kiteasset` fallback, plus retained last-good Preview revision) all verified PASS. |
| **Refraction vs Raw Custom Shader Routing** | Verified PASS | `Engine/Resources/Shaders/MaterialSurface.hlsl` sets bit `64u` in `surface.FeatureFlags` for MaterialGraph-initialized outputs (`Opacity`/`SurfaceType`), while `SceneDrawListBuilder.cpp` (`EngineRefraction` `b9` / `u_GraphRefractionFrame.w`, `t5`/`t6`) preserves `item.SurfaceType` & `alpha = 1.0` fallback for raw custom shaders (`M15-U6-05.1`). |

---

## 3. Native Slang Parity Results (`build/slang-eval`)

Rebuilt and executed in `build/slang-eval` (`KITE_ENABLE_SLANG=ON`, `C:/VulkanSDK/1.4.363.1/Bin/slang.dll`, `compiler-api 20251200`) in both Debug and Release after the final C++/HLSL commit (`448ab107`):

- **Sub-suites:** `selection`, `policy`, `dx12`, `vulkan` — all **PASS**.
- **Measured Pixel Parity (`native_measurements.csv` — DXC vs Native Slang):**

| Test Case | D3D12 `max_error` | D3D12 `mean_error` | Vulkan `max_error` | Vulkan `mean_error` | Measured Energy |
| :--- | :---: | :---: | :---: | :---: | :---: |
| `baseline` | `0` | `0` | `0` | `0` | `20038` |
| `overrides` | `0` | `0` | `0` | `0` | `27552` |
| `point-clamp` | `0` | `0` | `0` | `0` | `20038` |
| `resource-reload` | `0` | `0` | `0` | `0` | `25831` |
| `last-good` | `0` | `0` | `0` | `0` | `25831` |

`build/` (`KITE_ENABLE_SLANG=OFF`) independently passes `MaterialGraphCompilerSelectionTests` (`110/110` CPU suite PASS in Debug & Release), closing the `KITE_ENABLE_SLANG=OFF` selection gap from earlier status checks.

---

## 4. Authored Studio Reference Fixtures & Packaging Closure

Generated deterministically via `KiteMaterialGraphAcceptanceTests.exe --write-fixtures` under `Tests/Fixtures/MaterialGraph/`:

- **Project:** `Tests/Fixtures/MaterialGraph/MaterialGraphStudio.kiteproj` (`Name="MaterialGraphReference"`)
- **Scene:** `Tests/Fixtures/MaterialGraph/assets/scenes/MAT_Reference.kitescene`
- **Textures:** `9` `.tga` textures in `Tests/Fixtures/MaterialGraph/assets/textures/` (including `refraction_backdrop.tga` plus the referenced material textures listed below)
- **Compiled Shader Variants Verified Per Graph Set:** `["VSMain", "PSMain", "PSNormalMain", "PSReflectionMain", "PSSSSMain", "PSReflectionSSSMain"]`

| Asset | UUID (Decimal / Hex) | Surface Routing | Authored Parameters | Declared Texture Dependencies |
| :--- | :--- | :--- | :--- | :--- |
| `M_CoatedPaint.kiteasset` | `11632240389397676033` / `0xA16E050100000001` | `Opaque` | `BaseColorTint`, `RimFlakeColor`, `CoatStrength`, `CoatRoughness`, `DetailTiling` | `textures/coat_mask.tga`, `textures/base_normal.tga`, `textures/detail_normal.tga` |
| `M_BrushedMetal.kiteasset` | `11632240389397676034` / `0xA16E050100000002` | `Opaque` | `MetalTint`, `AnisoStrength`, `AnisoRotation`, `RoughnessScale` | `textures/orm_packed.tga`, `textures/flow_aniso.tga`, `textures/detail_normal.tga` |
| `M_SheenCloth.kiteasset` | `11632240389397676035` / `0xA16E050100000003` | `Opaque` | `ClothTint`, `SheenRoughness`, `WeaveTiling` | `textures/cloth_weave.tga`, `textures/detail_normal.tga` |
| `M_SubsurfaceWax.kiteasset` | `11632240389397676036` / `0xA16E050100000004` | `Opaque` | `WaxTint`, `SSSColor`, `SSSRadius` | `textures/sss_albedo.tga`, `textures/sss_thickness.tga` |
| `M_RefractiveGlass.kiteasset` | `11632240389397676037` / `0xA16E050100000005` | `Transparent` | `GlassTint`, `GlassOpacity`, `RefractionStrength`, `GlassThickness`, `AbsorptionColor`, `GlassIOR`, `Dispersion` | `[]` |

### Loose vs Packaged Runtime & Negative Coverage (`Release`)
- **Acceptance Test (`KiteMaterialGraphAcceptanceTests.exe` `dx12` & `vulkan`, Debug & Release):** `PASS MAT-E1 acceptance` — verifies 5-fixture save/compile/reopen/render, scene overrides, `AssetCooker` `Data.kitepak` parity (`maxDiff <= 2`), negative missing texture (`MG_TEXTURE_MISSING`), negative missing `.kiteasset` fallback, and `GetRHIValidationErrorCount() == validationBaseline`.
- **Editor Export:** `build/Editor/Release/KiteEditor.exe --export ... --project=D:/WorkSpace/KiteEngine/Tests/Fixtures/MaterialGraph/MaterialGraphStudio.kiteproj` produced standalone `Data.kitepak` (`62 assets, 1267 KB`).
- **Preflight & Detached Execution:**
  - Loose `build/Runtime/Release/KiteRuntime.exe --project=Tests/Fixtures/MaterialGraph/MaterialGraphStudio.kiteproj --rhi={dx12,vulkan} --no-fallback --rhi-validation --frames=5`: `Runtime frames presented: 5` (both PASS).
  - Detached `KiteRuntime.exe --check-content`: `Compiled Runtime content preflight passed`.
  - Detached `KiteRuntime.exe --rhi={dx12,vulkan} --no-fallback --rhi-validation --frames=5`: `Runtime frames presented: 5` (both PASS).

---

## 5. Editor Visual Capture Findings (`Release`, `--no-fallback --rhi-validation`)

Automated UI & viewport captures executed on `1920x1009` Editor and `1103x610` Viewport targets for both `captures_dx12` and `captures_vulkan` (`01_scene_reference.png`, `01_scene_viewport.png`, `02_studio_brushed_metal.png`, `03_studio_node_moved_preview.png`, `04_studio_error_retained_preview.png`, `05_studio_recovered.png`, `06_studio_glass_preview.png`, `07_scene_glass_viewport.png`):

- **Scene Viewport Parity (`01_scene_viewport.png`):** `nonFinite=0`, `nonBlack=584324`, `meanLuma=0.105743` (D3D12) vs `0.105767` (Vulkan).
- **Error Retention & Recovery (`04` -> `05`):** Injecting a missing texture marks the offending node with a red error border, surfaces `MG_TEXTURE_MISSING`, retains the prior valid crimson sphere in Preview revision `0`, and restores `Clean` + `Saved M_CoatedPaint.kiteasset` upon fix.
- **Refractive Glass (`06` -> `07`):** Studio floating Preview renders dispersive checkerboard refraction (`06_studio_glass_preview.png`), and the Scene viewport renders live glass refraction cleanly (`07_scene_glass_viewport.png`).
- **Minor Non-Blocking Observation:** Initial serialized node coordinates produce slight visual card overlap between `Split`/`Multiply` in `M_CoatedPaint.kiteasset` and `Fresnel`/`Multiply`/`Add` in `M_RefractiveGlass.kiteasset`. Node connections, inline controls, diagnostics, Preview rendering, and Scene parity are unaffected; reference fixtures remain frozen at `448ab107`.

---

## 6. Issues Found & Resolved During `MAT-D3` / `MAT-E1`

1. **Packaged Particle Shader `#include` Resolution (`Engine/VFX/src/RHIParticleRenderer.cpp`):**
   - *Symptom:* Running `Particle.hlsl` from mounted `Data.kitepak` failed to resolve `#include "FroxelFogCommon.hlsli"`.
   - *Resolution:* Added `AppendExistingShaderIncludeDirs` so existing repository shader directories (`Engine/Resources/Shaders`, `Resources/Shaders`, `shaders`, etc.) are appended to `vsDesc.IncludeDirs`.
2. **Raw Custom Shader Fallback vs MaterialGraph `M15-U6-05.1` (`Engine/Asset/src/MaterialGraphHLSL.cpp`, `Engine/Scene/src/Passes/SceneDrawListBuilder.cpp`, `Engine/Resources/Shaders/MaterialSurface.hlsl`):**
   - *Symptom:* Raw custom shaders zero-initializing `MaterialSurface s = (MaterialSurface)0;` left `Opacity=0` and `SurfaceType=0`, regressing `M15-U6-05.1` (`canonical graph transparency and additive use the true-depth fog blend`).
   - *Resolution:* Assigned `surface.FeatureFlags` bit `64u` for MaterialGraph-initialized outputs while falling back to `u_GraphRefractionFrame.w` (`item.SurfaceType`) and `alpha = 1.0` when bit `64u` is unset.
3. **Synthetic Occlusion Test Descriptor Layout (`Tests/rendering/Test_M15_OcclusionRendering.cpp`):**
   - *Resolution:* Updated synthetic test bindings for `b9` (`EngineRefraction`) and `t5`/`t6` (`u_OpaqueSceneColor`/`u_OpaqueSceneDepth`).

---

## 7. Post-Edit Verification & M15 U11 Performance Scorecard Comparison

### A. Complete Suite Verification (`448ab107`, zero failures)
- `python scripts/check_architecture.py` -> `KITE_ARCH_CHECK PASS` (`Files scanned: 665; CMake files: 25`)
- `ctest --test-dir build -C Debug -LE gpu --timeout 180 --output-on-failure` -> `100% tests passed, 0 tests failed out of 110` (`350.58 sec`)
- `ctest --test-dir build -C Release -LE gpu --timeout 180 --output-on-failure` -> `100% tests passed, 0 tests failed out of 110` (`297.89 sec`)
- `KiteEnvironmentRenderingTests.exe` (Release `dx12`/`vulkan`/`gl`, Debug `dx12`/`vulkan`) -> PASS (`M15-U3-23` `diff=(0,0,0)`, `[08.4] sheenRelErr=(0.0000,0.0000,0.0000) sssMaxRelErr=0.0000`, `U11-B1..B5`, `U11-C1/C2`, `U11-D2`, `M15-U6-05.1`, GL compatibility)
- `KiteMaterialGraphStudioGPUTests.exe` (`dx12 all`, `vulkan all`, Debug & Release) -> `PASS MAT-C1..D3`
- `KiteMaterialGraphAcceptanceTests.exe` (`dx12`, `vulkan`, Debug & Release) -> `PASS MAT-E1 acceptance`
- `KitePreviewRenderTests.exe` (`dx12`, `vulkan`, Debug & Release) -> `OPT05 preview PASS`
- `KiteRuntimeRenderTests.exe` (`dx12`, `vulkan`, Debug & Release) -> `OPT05 Runtime PASS`
- `KiteRHIPresentationTests.exe` (`dx12 stress`, `vulkan stress`, Debug & Release) -> `Shared presentation: PASS`
- `KiteRenderServiceTests.exe` (`dx12`, `vulkan`, `gl`, Debug & Release) -> `OPT05 RenderService PASS`
- `KiteM15U10BaselineScorecard.exe --mode=lifecycle --validate` (`dx12`, `vulkan`, Debug & Release) -> `M15-U10-12.1`, `M15-U11-03.3 (epoch1 & epoch2) steadyQueueDrains=0`, `M15-U10-12.2` PASS
- `KiteRenderLifetimeStressTests.exe` (`Release`, `dx12` & `vulkan`: `worker`, `exception`, `sync`, `native`, `submit`, `lost`, `plugin`) -> `Render lifetime stress: PASS` (`3072/3072` & `192/192` retirement markers)

### B. Steady-State Cost Scorecard (Studio Closed, Release `KiteM15U10BaselineScorecard.exe` vs `M15_U11_PERFORMANCE_SCORECARD.md`)

- **`idle-soak` (`1120` frames, `PlanarSteadyRecap=0 hits=1000/1000`, `DynProbeSteadyResched=0 genDelta=0`):**
  - D3D12 `1080p`: `Wall p50=21.015 ms` (`p95=26.130`, `p99=30.899`, `max=39.991`), `VRAM steady end=862.996 MiB`
  - D3D12 `1440p`: `Wall p50=21.393 ms` (`p95=25.946`, `p99=29.869`, `max=35.061`), `VRAM steady end=1105.180 MiB`
  - Vulkan `1080p`: `Wall p50=26.714 ms` (`p95=31.334`, `p99=34.483`, `max=40.467`), `VRAM steady end=1701.090 MiB`
  - Vulkan `1440p`: `Wall p50=27.289 ms` (`p95=37.100`, `p99=44.605`, `max=67.933`), `VRAM steady end=1550.715 MiB`

- **`benchmark --preset=High --res=all --warmup=120 --frames=1000` (vs M15 U11 Baseline):**

| Backend & Resolution | CPU `p50` | WholeGPU `p50` (`p95` / `p99` / `max`) | LightSubset `p50` / Geom / Post | VRAM End | M15 U11 Baseline Ref (`WholeGPU` / `Geom` / `Post` / `VRAM`) |
| :--- | :---: | :---: | :---: | :---: | :--- |
| D3D12 `1080p` | `19.037 ms` | `8.457 ms` (`10.570` / `20.173` / `26.081`) | `2.418` / `4.881` / `1.038 ms` | `739.293 MiB` | `22.467` / `16.909` / `4.859 ms` / `760.50 MiB` |
| D3D12 `1440p` | `19.061 ms` | `10.576 ms` (`11.479` / `12.255` / `15.461`) | `2.813` / `5.971` / `1.647 ms` | `973.945 MiB` | `20.063` / `9.056` / `2.272 ms` / `1008.55 MiB` |
| Vulkan `1080p` | `25.167 ms` | `8.490 ms` (`19.734` / `21.539` / `32.993`) | `2.097` / `5.322` / `0.914 ms` | `997.484 MiB` | `24.745` / `11.195` / `2.592 ms` / `1002.69 MiB` |
| Vulkan `1440p` | `24.719 ms` | `14.230 ms` (`15.186` / `15.705` / `17.707`) | `2.984` / `9.029` / `1.865 ms` | `1235.047 MiB` | `25.052` / `10.300` / `2.176 ms` / `1252.69 MiB` |

- **`soak --preset=High --res=1080p --warmup=120 --frames=1000` (Unvalidated):**
  - D3D12: `Wall p50=86.030 ms` (`p95=122.567`, `p99=136.337`, `max=181.771`), `VRAM steady end=774.996 MiB` (`warmup=772.746`) vs U11 `83.91 ms`
  - Vulkan: `Wall p50=108.042 ms` (`p95=135.820`, `p99=162.260`, `max=189.780`), `VRAM steady end=1098.340 MiB` (`warmup=1604.027`) vs U11 `100.57 ms`

*(Zero steady-state regressions with Material Graph Studio closed across GPU frame time and steady VRAM.)*

---

## 8. Frozen Baseline Handoff for `M16-RT` & Downstream Milestones (`M16-RT-01A`, `M20`, `M21`, `M23`, `M24`)

1. **Frozen MAT Baseline:** Use commit `448ab107` (plus `MAT-E2` docs) as the material authoring and custom shader baseline when beginning `M16-RT`. Do not alter the frozen reference graphs (`0xA16E050100000001`..`0005`), scene (`MAT_Reference.kitescene`), or `MaterialSurface.hlsl` `FeatureFlags` bit `64u` contract without updating `KiteMaterialGraphAcceptanceTests`.
2. **Shader & Binding Contract for Downstream Passes:**
   - Custom material graphs compile 6 canonical entry variants: `VSMain`, `PSMain`, `PSNormalMain`, `PSReflectionMain`, `PSSSSMain`, `PSReflectionSSSMain`.
   - `MaterialSurface.hlsl` marks MaterialGraph-populated outputs with `FeatureFlags` bit `64u`; `Engine/Scene/src/Passes/SceneDrawListBuilder.cpp` binds `EngineRefraction` CBV `b9` (`u_GraphRefractionFrame.w` for fallback `item.SurfaceType`) alongside `t5`/`t6` (`u_OpaqueSceneColor`/`Depth`).
3. **Reusable Tooling & Verification Entry Points for Downstream Track Bring-Up:**
   - Node Graph Canvas (`NodeCanvasWidget`) and transactional `MaterialGraphSession` history are decoupled from Studio-specific panel state for future Animation/VFX graph editors.
   - Regression gates to keep green across RT changes: `KiteMaterialGraphAcceptanceTests`, `KiteMaterialGraphStudioGPUTests`, `KiteMaterialGraphSlangTests` (`build/slang-eval`), `KiteEnvironmentRenderingTests`, and `KiteM15U10BaselineScorecard`.
