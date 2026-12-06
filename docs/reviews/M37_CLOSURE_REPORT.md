# Milestone 37 Closure Report — Open-World Lighting, Atmosphere & Color Pipeline 2.0

**Branch:** `feat/m36-material-2.0`  
**Phase:** `66.0`–`66.3` (`4` Release Waves / `8` Batches / `16` Planned Checkpoints `M37-A0.1`..`M37-D2.2` + `fix(ddgi)` `7e1fea1e`, landed across commits `f110a989`..`HEAD`)  
**Status:** **Completed & Verified** (`C37-01`..`C37-12`; interactive `KiteEditor` GUI viewport interaction explicitly marked `NOT RUN`)  
**Specification:** [`PLAN.md`](../milestones/MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md)

---

## 1. Commit Summary (`M37-A0.1`..`M37-D2.2`)

| Commit SHA | Scope / Checkpoints | Summary |
|---|---|---|
| `f110a989` | `M37-A0.1` (Wave 0) | Added Hillaire 2020 4-LUT `SkyboxType::PhysicalAtmosphere` (`Transmittance`, `Multi-Scattering`, `Sky-View`, `Aerial Perspective 3D`) and `FroxelFogPass` fusion under `<= 64` D3D12 Root Signature DWORDs. |
| `3f827439` | `M37-A0.2` (Wave 0) | Added amortized compute Dynamic Sky IBL capture & convolution synchronized with solar altitude and M32 `Plugins/Weather`. |
| `f2ed80e5` | `M37-A1.1` (Wave 0) | Added `VolumetricCloudComponent`, temporal half-res `VolumetricCloudPass` with M32 `EngineWind` `b12`, and `512x512` `CloudShadowMap` (`0` new Root DWORDs). |
| `e13c3806` | `M37-A1.2` (Wave 0) | Added `KitePhysicalAtmosphereAndCloudsTests` verifying D3D12/Vulkan parity, noon/sunset atmosphere, Aerial Perspective, Dynamic Sky IBL amortization, and cloud shadows. |
| `5e1ff0ad` | `M37-B1.1` (Wave 1) | Upgraded `DDGIProbeGridComponent` & `DDGIPass` to 3-cascade toroidal clipmap GI (`2m`/`6m`/`18m`) with perimeter-only invalidation and smooth cascade blending. |
| `81893906` | `M37-B1.2` (Wave 1) | Implemented DDGI Probe Relocation, Active/Inactive probe classification, coarse LOD / `CDAG` capture, `"DDGICascadeAtlas"` telemetry, `DDGICascades`/`DDGIProbeStates` channels, and `RT-DDGI` seam. |
| `0af4efad` | `M37-B2.1` (Wave 1) | Added DDGI 2.0 Inspector presets, `ProfilerPanel` cascade telemetry, and per-quality-tier cascade & probe budgets. |
| `5f89f2b7` | `M37-B2.2` (Wave 1) | Added `KiteMultiCascadeDDGITests` verifying 3-cascade wraparound, `> 500m` streaming + `1000m` teleport, Probe Relocation anti-leak invariants, and 64 MiB VRAM bounds. |
| `326fad49` | `M37-C1.1` (Wave 2) | Added `RectLightComponent` VSM soft shadows (`AreaLightShadowPolicy::VSMSoftArea`) with emitter-size-scaled penumbras and `AreaLightRTShadow` upgrade seam. |
| `50c37b4d` | `M37-C1.2` (Wave 2) | Upgraded `ScreenSpaceReflectionPass` to Roughness-Aware Stochastic Hi-Z SSR + Temporal-Spatial Variance Denoiser (`Roughness <= 0.45`). |
| `69569a74` | `M37-C2.1` (Wave 2) | Added `.ies` photometric profiles, Spot/Directional Light Cookies (Gobo) via `space9`, and 32-bit `LightChannelMask` filtering + Inspector controls. |
| `32947840` | `M37-C2.2` (Wave 2) | Added `KiteAreaShadowSSRAndLightingControlsTests` (D3D12 & Vulkan) closing Wave 2. |
| `ad2b9c06` | `M37-D1.1` (Wave 3) | Implemented **AgX** & **ACES 2.0** tonemapping, exact IEC 61966-2-1 sRGB OETF, `32x32x32` 3D LUT Color Grading, Bradford White Balance, Lift/Gamma/Gain, and Physical Camera EV100 atop `ExposureHistogram`. |
| `19f299df` | `M37-D1.2` (Wave 3) | Implemented Bokeh Depth of Field and Per-Object Motion Blur (`Velocity` buffer reuse) integrated with `RenderQualityPreset` tiers. |
| `6f98ce12` | `M37-D2.1` (Wave 3) | Implemented `.ies` (`128x32x1` RGBA16F) & `.cube` (`32x32x32` RGBA16F) `TextureCooker` pipelines, M37 `ShaderPrewarmer` inventory + D3D12 `<= 64` DWORD audit, `AssetLinter` `L001`–`L004`, and Strict VFS runtime fast-paths. |
| `7e1fea1e` | Post-D2.1 Fix | Fixed `DDGIPass::RecordSeedIfNeeded`, `DDGIPass::RecordCapture`, and `DDGIPass::RecordUpdate` to use active `recorder.Commands()` across AsyncCompute queue splits (`AtmoSkyView`/`AtmoDynamicSkyIBL` fence waits). |
| `HEAD` | `M37-D2.2` (Wave 3) | Added `KiteCinemaColorAndPostProcessTests`, verified Debug & Release M37 suites, `1,000`-frame D3D12/Vulkan open-world soak, `check_architecture.py`, and `verify_runtime_export.py` (`5/5`), and closed M37. |

---

## 2. Canonical Requirement Traceability (`C37-01`..`C37-12`)

| Req ID | Verification Evidence | Result |
|---|---|---|
| `C37-01` | `KitePhysicalAtmosphereAndCloudsTests` (`Direct3D12` & `Vulkan`: noon zenith/sunset horizon LUT energy, Aerial Perspective `20m` vs `8km` attenuation, `<= 64` Root DWORDs) | **PASS** |
| `C37-02` | `KitePhysicalAtmosphereAndCloudsTests` (`Direct3D12` & `Vulkan`: amortized Dynamic Sky IBL refresh, zero single-frame hitch) | **PASS** |
| `C37-03` | `KitePhysicalAtmosphereAndCloudsTests` (`Direct3D12` & `Vulkan`: Volumetric Clouds + wind advection + `512x512` `CloudShadowMap` attenuation) | **PASS** |
| `C37-04` | `KiteMultiCascadeDDGITests` (`Direct3D12` & `Vulkan`: 3-cascade toroidal clipmap wraparound, `> 500m` streaming + `1000m` teleport) | **PASS** |
| `C37-05` | `KiteMultiCascadeDDGITests` (`Direct3D12` & `Vulkan`: two-room anti-leak Probe Relocation, coarse LOD capture, `RTDDGI` fallback, `"DDGICascadeAtlas"` `<= 64` MiB cap) | **PASS** |
| `C37-06` | `KiteAreaShadowSSRAndLightingControlsTests` (`Direct3D12` & `Vulkan`: Rect/Disk Area Light `VSMSoftArea` penumbras & `AreaLightRTShadow` upgrade seam) | **PASS** |
| `C37-07` | `KiteAreaShadowSSRAndLightingControlsTests` (`Direct3D12` & `Vulkan`: Stochastic Hi-Z SSR + Temporal-Spatial Variance Denoiser across roughness tiers) | **PASS** |
| `C37-08` | `KiteAreaShadowSSRAndLightingControlsTests` + `KiteIESCookiesAndLightChannelsTests` (`Direct3D12` & `Vulkan`: `.ies` photometric profiles & Spot/Directional Light Cookies via `space9`) | **PASS** |
| `C37-09` | `KiteAreaShadowSSRAndLightingControlsTests` + `KiteIESCookiesAndLightChannelsTests` (`Direct3D12` & `Vulkan`: 32-bit `LightChannelMask` filtering, `0` extra Root DWORDs) | **PASS** |
| `C37-10` | `KiteCinemaColorAndPostProcessTests` (`CPU` + `Direct3D12` & `Vulkan`: AgX Standard/Punchy, ACES 2.0, IEC 61966-2-1 sRGB OETF, White Balance, Lift/Gamma/Gain, raw `.cube` + Strict VFS `.kitetex` 3D LUT, EV100/AutoExposure) | **PASS** |
| `C37-11` | `KiteCinemaColorAndPostProcessTests` (`CPU` + `Direct3D12` & `Vulkan`: `RenderQualityPreset` DOF/MB budgets, Bokeh DOF focus/defocus gradient, Per-Object Motion Blur with TAA ON & OFF) | **PASS** |
| `C37-12` | `KiteCinemaColorAndPostProcessTests` (`.ies`/`.cube` `TextureCooker` + `KTPK` v2 Strict VFS, `ShaderPrewarmer::AuditM37Shaders`, `AssetLinter` `L001`–`L004`, `1,000`-frame D3D12 & Vulkan open-world soak) + `ArchitectureBoundaryChecks` + `verify_runtime_export.py` (`5/5`) | **PASS** |

---

## 3. Directly Observed Verification Results (NVIDIA GeForce RTX 3070, D3D12 & Vulkan 1.3)

### Architecture Boundary Check & CPU CTest
- **`python scripts/check_architecture.py --root .`:** `Files scanned: 1092; CMake files: 36` -> `KITE_ARCH_CHECK PASS` (`5.11s`, `0` violations).
- **Debug CPU CTest (`ctest --test-dir build -C Debug -L cpu -j 8 -R "ArchitectureBoundaryChecks"`):** `1/1` PASS (`5.16 sec`).
- **Release CPU CTest (`ctest --test-dir build -C Release -L cpu -j 8 -R "ArchitectureBoundaryChecks"`):** `1/1` PASS (`4.74 sec`).

### Debug GPU M37 CTest (`-L gpu -j 1 -V`, Full Validation Enabled, `0` Validation Errors)
- **`5/5` PASS** in `78.82 sec` total:
  1. `KitePhysicalAtmosphereAndCloudsTests`: `Passed` (`16.11 sec`, D3D12 & Vulkan, `0` validation errors)
  2. `KiteMultiCascadeDDGITests`: `Passed` (`17.62 sec`, D3D12 & Vulkan, `0` validation errors)
  3. `KiteIESCookiesAndLightChannelsTests`: `Passed` (`12.42 sec`, D3D12 & Vulkan, `0` validation errors)
  4. `KiteAreaShadowSSRAndLightingControlsTests`: `Passed` (`13.98 sec`, D3D12 & Vulkan, `0` validation errors)
  5. `KiteCinemaColorAndPostProcessTests`: `Passed` (`18.67 sec`, CPU + D3D12 G1–G6 + Vulkan G1–G6, `0` validation errors)

### Release GPU M37 CTest (`-L gpu -j 1`)
- **`5/5` PASS** in `46.10 sec` total:
  1. `KitePhysicalAtmosphereAndCloudsTests`: `Passed` (`9.11 sec`)
  2. `KiteMultiCascadeDDGITests`: `Passed` (`10.58 sec`)
  3. `KiteIESCookiesAndLightChannelsTests`: `Passed` (`8.02 sec`)
  4. `KiteAreaShadowSSRAndLightingControlsTests`: `Passed` (`8.48 sec`)
  5. `KiteCinemaColorAndPostProcessTests`: `Passed` (`9.89 sec`)

### Release `1,000`-Frame Open-World Soak (`KiteCinemaColorAndPostProcessTests.exe --frames 1000 --no-validation`)
- **Result:** `PASS` (`43.88s` total wall time covering CPU contracts + `1,000` soaked frames on Direct3D 12 + `1,000` soaked frames on Vulkan 1.3 with `PhysicalAtmosphere` + `DynamicSkyIBL` + `VolumetricClouds` + `FroxelFog` + 3-Cascade `DDGI` + `RectLight` `VSMSoftArea` + `SpotLight` + `StochasticHiZ` SSR + `Bloom` + `AutoExposure` + `TAA` + `DOF` + `MotionBlur` + `AgX` + `3D LUT`):
  - **Direct3D 12:** `1000/1000` frames completed in `4.50249s` (`draws=114..162`, `draws=126` at frame `1000`, `0` validation errors).
  - **Vulkan 1.3:** `1000/1000` frames completed in `14.0684s` (including initial PSO warmups across frames `1..200`, `draws=114..150`, `draws=132` at frame `1000`, `0` validation errors).

### Release Runtime Export Qualification (`verify_runtime_export.py --configuration Release`)
- **`5/5` PASS** (`839.94s` including cold M37 shader prewarm on first export):
  - `empty`, `vehicle`, `spline`, `terrain`, `project`: `export=0`, `packaged-preflight=0`, `imports=0`, `dx12=0`, `vulkan=0`, `missing-package=1` -> `Selected static Runtime exports and detached native startup: PASS`.

### Pre-existing & Deferred Scope Notes
- **Pre-existing Unrelated Lint Assertion (Outside M37 Scope):** As noted in M36B/M37-D2.1, `KiteCookerLintTests` has a pre-existing M26 failure on `Cutout MaterialGraph must emit G004 (MG_VIS_SURFACE_TYPE)` originating from M36 commit `8afb1558`; all M37 `L001`–`L004` positive/negative lint rules pass in `KiteCinemaColorAndPostProcessTests` and produce `0` false positives in `verify_runtime_export.py` packaged preflight checks.
- **Interactive Editor UI Verification:** Interactive `KiteEditor` GUI launch and viewport visual inspection: **`NOT RUN`**.
