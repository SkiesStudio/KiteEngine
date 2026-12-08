# Milestone 46 — Sunlight & SkyAtmosphere 2.0 Closure Report

- **Milestone:** `MILESTONE_46_SUNLIGHT_AND_SKY_ATMOSPHERE_2_0` (`Phase 75.0`–`75.3`)
- **Status:** **Completed & Verified** (`4` Release Waves / `8` Batches `M46-A0`..`M46-D2` / `16` Atomic Checkpoints `M46-A0.1`..`M46-D2.2`; windowed D3D12 export check & manual interactive desktop GUI `NOT RUN / BLOCKED` under headless DXGI output state — see §5)
- **Commit Span on `main`:** `829cfef2` (`M46` docs) .. `4f292f28` (`M46-D1`) + `M46-D2` scorecard, `ShaderPrewarmer` fix, and closure commit
- **Companion Docs:** [M46 PLAN](../milestones/MILESTONE_46_SUNLIGHT_AND_SKY_ATMOSPHERE_2_0/PLAN.md) · [M46 ARCHITECTURE](../milestones/MILESTONE_46_SUNLIGHT_AND_SKY_ATMOSPHERE_2_0/ARCHITECTURE.md) · [M46 Scorecard](M46_SUNLIGHT_AND_SKY_SCORECARD.md)

---

## 1. Executive Summary Across Waves 0–3

Milestone 46 upgraded KiteEngine's directional sunlight, Hillaire 2020 `PhysicalAtmosphere`, open-world `AerialPerspectiveLUT` + `FroxelFog`, night sky, `DynamicSkyIBL`, and authoring tooling across four waves under strict `<= 64`-DWORD D3D12 Root Signatures and `0` architecture boundary violations:

1. **Wave 0 (`M46-A0`–`M46-A1`, Phase `75.0`) — Critical Render Bug Fixes, D3D12 Sampler Hardening & Banding Elimination:**
   Deduplicated sky LUT UV math into [`Engine/Resources/Shaders/AtmosphereCommon.hlsli`](../../Engine/Resources/Shaders/AtmosphereCommon.hlsli) and fixed the inverted `cosHorizon` (`sqrt(r² - groundR²)/r` -> `groundR/r`) bug across `PhysicalAtmosphere.hlsl`, `AtmosphericSkybox.hlsl`, and `DynamicSkyIBL.hlsl` so the upper hemisphere spans rows `54..107` continuously; removed `(s0, space0)` pixel static-sampler aliasing in `SkyboxAndResolvePass` against `ImGui_ImplDX12_CreateDeviceObjects()` (`pRootSignatureLinear` + `pRootSignatureNearest`) onto descriptor-set sampler bindings (eliminating D3D12 `POINT`-sampled banding); decoupled physical (`0.00462512 rad`) vs procedural (`0.045 rad`) sun disk defaults, made `SkyboxType::PhysicalAtmosphere` the default scene skybox mode, added skybox/tonemapping dithering, synced legacy `LightingComponentPersistence.hpp`, and verified via `KiteM46AtmosphereBugfixParityTests`.
2. **Wave 1 (`M46-B1`–`M46-B2`, Phase `75.1`) — Physically-Based Sunlight (`DirectionalLight 2.0`), Transmittance Coupling & Sun Rig UX:**
   Added `AtmosphereSunLight`, `AtmosphereSunIndex` (`0` = primary sun, `1` = secondary/moon horizon crossfade), Kelvin `Temperature` (`UseTemperature`, `[1500..15000 K]` Planckian locus), `SourceAngleDeg` (`SolarAngularRadius` driving sky disk, GGX specular, and M29 VSM PCSS penumbras), Lux/EV presets, and `SunDirectionMode` (`AzimuthElevation` vs `TransformRotation`); coupled direct sun radiance and `FroxelFog` in-scattering to `TransmittanceLUT`; added interactive Viewport **`Ctrl + L`** drag sun orbit with coalesced Undo/Redo and HUD readout + updated `DirectionalLight` Inspector; and verified via `KiteM46SunlightCouplingTests` and Wave 1 visual captures.
3. **Wave 2 (`M46-C1`–`M46-C2`, Phase `75.2`) — AAA SkyAtmosphere, RGB Spectral Aerial Perspective, Horizon Blending & Night Sky:**
   Upgraded Hillaire media to chromatic `vec3` `MieScattering` & `MieAbsorption` and dual-linear Bruneton Ozone density; added `SkyAtmosphereQuality::Ultra` (`256×144` SkyView LUT + per-pixel Mie solar corona) and `LowerHemisphereColor` horizon blending; upgraded `AerialPerspectiveLUT` and `FroxelFog` / `ForwardPBR` / `MaterialSurface` / `TransparentAndRefractionPass` (fixing `TransparentFogCBV` population in `RHISceneRendererPasses_SlotsAndSkinning.cpp`) to full RGB spectral transmittance + `AerialPerspectiveStartDistanceKm` + Crepuscular Ray light shafts; replaced polar-stretched stars with undistorted 3D cubemap-cell stars + synchronized Moon disk and cloud-aware `DynamicSkyIBL`; and verified via `KiteM46SkyAtmosphereQualityTests` (`D3D12`/`Vulkan` `PSNR = 81.4618 dB`) and Wave 2 visual captures.
4. **Wave 3 (`M46-D1`–`M46-D2`, Phase `75.3`) — Editor Sky Rig Tooling, LUT Debug Views, Cooker/Linter & Regression Closure:**
   Extracted `CustomComponentInspectors_Atmosphere.cpp` (`385` lines) exposing full Hillaire media, planet, horizon, and Time-of-Day/Planet presets (`Dawn`, `Noon`, `Golden Hour`, `Dusk`, `Midnight`, `Overcast`, `Mars`), and added **Create → Environment → Physical Sky & Sun Rig** in `SceneHierarchyPanel.cpp`; wired `AtmoDebugViewMode` (`None`, `TransmittanceLUT`, `SkyViewLUT`, `AerialPerspectiveSlice`, `DynamicSkyIBL`) through `ToneMapping.hlsl`, `PostProcessPass`, `RenderFeature_AtmosphereAndPost`, and `ViewportController`; extended `ShaderPrewarmer::AuditM37Shaders` to `AtmosphericSkybox.hlsl` & `VolumetricFog.hlsl` and removed a redundant `9×` duplicate `ForwardPBR.hlsl` prewarm loop from `ShaderPrewarmer.cpp`; implemented `AssetLinter` rules **`L005`**–**`L006`** in `AssetLinter_Atmosphere.cpp` (`311` lines) + tests in `Test_CookerLint.cpp`; and closed via `KiteM46AtmosphereScorecardTests` and automated `KiteEditor` Wave 3 captures.

---

## 2. Canonical Requirement Traceability (`C46-01`..`C46-12`)

| Req ID | Requirement Summary | Owning Checkpoints | Verification Suite | Status |
|---|---|---|---|---|
| `C46-01` | Fix inverted `cosHorizon` (`sqrt(r² - groundR²)/r` -> `groundR/r`) in `PhysicalAtmosphere.hlsl`, `AtmosphericSkybox.hlsl`, & `DynamicSkyIBL.hlsl` | `M46-A0.1`, `M46-A1.2` | `KiteM46AtmosphereBugfixParityTests` | **Verified** |
| `C46-02` | Resolve D3D12 static root-sampler `(s0, space0)` collision w/ `ImGui_ImplDX12` (`POINT` banding elimination across D3D12/Vulkan) | `M46-A0.2`, `M46-A1.2` | `KiteM46AtmosphereBugfixParityTests` | **Verified** |
| `C46-03` | Separate `0.00462512 rad` Physical sun size vs Procedural default, default `PhysicalAtmosphere`, add dithering & sync `LightingComponentPersistence.hpp` | `M46-A1.1`, `M46-A1.2` | `KiteM46AtmosphereBugfixParityTests` | **Verified** |
| `C46-04` | Atmospheric `TransmittanceLUT` coupling on `DirectionalLight` & `FroxelFog` (`AtmosphereSunLight`, Sun 0 / Moon 1 horizon crossfade) | `M46-B1.1`, `M46-B2.2` | `KiteM46SunlightCouplingTests` | **Verified** |
| `C46-05` | Kelvin `Temperature` (`1500–15000 K`), Lux/EV presets, unified `SourceAngleDeg` (sky/specular/VSM PCSS), & `SunDirectionMode` | `M46-B1.2`, `M46-B2.2` | `KiteM46SunlightCouplingTests` | **Verified** |
| `C46-06` | Interactive Viewport `Ctrl + L` Sun Orbit w/ Undo coalescing, HUD compass & updated `DirectionalLight` Inspector | `M46-B2.1`, `M46-B2.2` | `KiteM46SunlightCouplingTests` | **Verified** |
| `C46-07` | Chromatic `vec3` `MieScattering`/`MieAbsorption`, Bruneton Ozone, `Ultra` SkyView LUT + per-pixel Mie corona, & `LowerHemisphereColor` horizon blend | `M46-C1.1`, `M46-C2.2` | `KiteM46SkyAtmosphereQualityTests` | **Verified** |
| `C46-08` | RGB spectral `AerialPerspectiveLUT`, `StartDistanceKm`, `TransparentAndRefractionPass` parity, & optional Crepuscular Rays | `M46-C1.2`, `M46-C2.2` | `KiteM46SkyAtmosphereQualityTests` | **Verified** |
| `C46-09` | 3D cubemap-cell starfield (zero zenith stretch), Moon disk, & cloud-aware `DynamicSkyIBL` | `M46-C2.1`, `M46-C2.2` | `KiteM46SkyAtmosphereQualityTests` | **Verified** |
| `C46-10` | Full Hillaire Inspector controls (`<= 1,000`L/TU), Physical Time-of-Day presets, & **Create → Environment → Physical Sky & Sun Rig** | `M46-D1.1`, `M46-D2.1` | `KiteM46AtmosphereScorecardTests` | **Verified** |
| `C46-11` | Viewport LUT debug views, `ShaderPrewarmer` variant coverage (`<= 64` DWORDs), & `AssetLinter` `L005`–`L006` | `M46-D1.2`, `M46-D2.1` | `KiteM46AtmosphereScorecardTests`, `KiteCookerLintTests` | **Verified** |
| `C46-12` | Automated multi-angle D3D12/Vulkan & `KiteEditor` visual scorecard, `check_architecture.py` (`0` violations), export check & closure docs | `M46-D2.1`, `M46-D2.2` | `ArchitectureBoundaryChecks`, `KiteM46AtmosphereScorecardTests`, `verify_runtime_export.py` *(partial)* | **Verified (see §5)** |

---

## 3. Atomic Checkpoint & Fix Commit Ledger

| Hash | Checkpoint / Fix | Commit Subject |
|---|---|---|
| `829cfef2` | `M46` Docs | `docs(m46): add Milestone 46 Sunlight and SkyAtmosphere 2.0 plan and architecture` |
| `b76f638b` | `M46-A0.1`..`A1.1` | `fix(m46): resolve atmosphere cosHorizon, D3D12 static sampler collision, sun radius and banding` |
| `f9367557` | `M46-A1.2` | `test(m46): add KiteM46AtmosphereBugfixParityTests and mark Wave 0 verified` |
| `07d6d038` | `fix(m29)` | `fix(m29): remove VSM 64-chunk discrete mesh truncation and smooth contact shadows` |
| `151e4e71` | Default Skybox | `feat(m46): set PhysicalAtmosphere as default skybox mode` |
| `f79ea31d` | `M46-B1.1`..`B1.2` | `feat(m46): couple sunlight and froxel fog to TransmittanceLUT with Kelvin, SourceAngle, and Moon takeover` |
| `c1ea551d` | `M46-B2.1` | `feat(m46): add Ctrl+L viewport sun orbit and DirectionalLight 2.0 Inspector` |
| `ecce93ae` | `M46-B2.2` | `test(m46): add KiteM46SunlightCouplingTests and verify Wave 1` |
| `337ca4ac` | `M46-C1.1`..`C1.2` | `feat(m46): add spectral vec3 Mie/Ozone/LowerHemisphere sky, transparent aerial parity, and crepuscular rays` |
| `898c2d64` | `M46-C2.1`..`C2.2` | `feat(m46): add 3D starfield, Moon disk, cloud-aware IBL, and Wave 2 quality tests` |
| `4f292f28` | `M46-D1.1`..`D1.2` | `feat(m46): add Sky Inspector ToD presets, Sky/Sun Rig, LUT debug views, Prewarmer audit, and L005-L006 linter` |
| *closure commit* | `M46-D2.1`..`D2.2` | `feat(m46): add Atmosphere Scorecard tests, fix duplicate ForwardPBR prewarm, and close Milestone 46` |

---

## 4. Verification Ledger (Post-Final-Edit Runs)

- **Architecture Boundary Check:** `python scripts/check_architecture.py --root .` -> `Files scanned: 1232; CMake files: 36; KITE_ARCH_CHECK PASS` (`0` violations).
- **Release & Debug CPU Tests (`-L cpu -j 8 -R "M46|KiteCookerLintTests|ArchitectureBoundaryChecks"`):** Release **`6/6` PASS** (`5.29 s`); Debug **`6/6` PASS** (`6.10 s`).
- **Release & Debug M46/M37 GPU Suites (`-L gpu -j 1 -R "M46|PhysicalAtmosphereAndCloudsTests"`, NRI Validation ON):** Release **`5/5` PASS** (`28.05 s`); Debug **`5/5` PASS** (`47.33 s`). Zero validation errors across both D3D12 (`ID3D12Device14`) and Vulkan `1.3`.
- **Release 16-Frame Warm Scorecard (`KiteM46AtmosphereScorecardTests.exe --gpu --no-validation --frames 16`):** **PASS** (`4.97 s`; `Noon_65deg`: `60.9061 dB`, `DX12 4.7371 ms` / `VK 2.83929 ms`; `GoldenHour_6deg`: `58.8954 dB`, `DX12 1.94988 ms` / `VK 1.87008 ms`; `Dusk_-2deg`: `61.3814 dB`, `DX12 1.43165 ms` / `VK 1.36996 ms`; `Night_-20deg`: `67.8529 dB`, `DX12 1.57913 ms` / `VK 1.44517 ms`).
- **Cooker & Pipeline Diagnostics:** `KiteM26DiagnosticsAndLintTests` (`7.09 s`) + `KiteM29DiagnosticsAndLintTests` (`9.57 s`, `ShaderPrewarmer M29 dual-backend (727 artifacts): PASS`, D3D12 & Vulkan PASS).
- **Automated `KiteEditor` Verification & Visual Captures (`Vulkan 1.3`):** `--verify-empty-startup` (`4.17 s`), `--verify-profiler-panel` (`3.78 s`, `53` passes), plus visually inspected Wave 1–3 `--capture-plan=` screenshots (`0` console errors, `20` okViews, `0` failedViews). See [M46 Scorecard](M46_SUNLIGHT_AND_SKY_SCORECARD.md).

---

## 5. Explicit `NOT RUN` & Environment-Blocked Ledger

1. **Strict VFS Export `-dx12` & Multi-Plugin Fixtures (`verify_runtime_export.py`):** Post-`ShaderPrewarmer` fix, `--cases empty --configuration Release` passed `empty-export` (`0`, `833` entries in `~6m 30s`), `empty-packaged-preflight` (`0`), `empty-imports` (`0`), and detached `KiteRuntime.exe --rhi=vulkan --no-fallback --frames=5` (`0`, `3.56 s`, `5` frames presented, `hits=244 dxc=0`), then failed on `empty-dx12` (`exit 1`) because `nri::HasOutput()` returns `false` when no physical DXGI display output is active in the unattended host session (`Interface 'SwapChainInterface' is not supported by the device`). Consequently, `empty-missing-package`, `vehicle`, `spline`, `terrain`, and `project` fixtures are **NOT RUN / BLOCKED** under the current headless DXGI state (`0` defects in offscreen D3D12 tests).
2. **Interactive Editor GUI Visual Verification:** Live interactive desktop gestures (`Ctrl + L` drag orbit, interactive preset/inspector edits, and live display window interactions) are **NOT RUN** manually (covered via automated `--capture-plan=` runs and unit suites).
3. **Full Unfiltered Non-M46 CTest Matrix:** Targets outside the M46/Cooker/Architecture/PhysicalAtmosphereAndClouds/Diagnostics scope were **NOT RUN** post-final-edit.
