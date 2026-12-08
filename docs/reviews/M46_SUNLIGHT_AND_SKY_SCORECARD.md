# Milestone 46 — Sunlight & SkyAtmosphere 2.0 Scorecard (`C46-12`)

- **Milestone:** `MILESTONE_46_SUNLIGHT_AND_SKY_ATMOSPHERE_2_0` (`Phase 75.0`–`75.3`)
- **Commit Baseline:** `829cfef2`..`4f292f28` + `M46-D2` closure commit (with duplicate `ForwardPBR` prewarm fix in `Engine/Cooker/src/ShaderPrewarmer.cpp`)
- **Test Harness:** `KiteM46AtmosphereScorecardTests` (`Tests/src/Test_M46AtmosphereScorecard.cpp`) + `KiteM46AtmosphereBugfixParityTests`, `KiteM46SunlightCouplingTests`, `KiteM46SkyAtmosphereQualityTests`, `KitePhysicalAtmosphereAndCloudsTests`
- **Hardware Under Test:** NVIDIA GeForce RTX 3070 (`8232 MB` dedicated VRAM) — `Direct3D 12` (`ID3D12Device14`) and `Vulkan 1.3`
- **Status:** **PASS (Core & Offscreen Dual-Backend Gates Verified; Export/SwapChain Partial — see Explicit `NOT RUN` / Blocked Scope)**

---

## 1. Warm Multi-Angle D3D12 / Vulkan Parity & Frame-Time Scorecard

Command (`Release`, `frames=16`, NRI Validation OFF for warm steady-state frame timing; runs after final code edit):
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Tests/Release/KiteM46AtmosphereScorecardTests.exe --gpu --no-validation --frames 16
```
Result: **PASS** (`4.97 s` total elapsed across CPU setup + D3D12 + Vulkan 1.3, `validationErrors=0`):

| Atmosphere Scenario | Cross-Backend Parity (`PSNR`) | Direct3D 12 Avg Frame (`ms`) | Direct3D 12 `skyLuma` / Horizon RGB | Vulkan 1.3 Avg Frame (`ms`) | Vulkan 1.3 `skyLuma` / Horizon RGB |
|---|---:|---:|---|---:|---|
| `Noon_65deg` | `60.9061 dB` | `4.7371 ms` | `0.589101` / `(0.574569, 0.629568, 0.688661)` | `2.83929 ms` | `0.589114` / `(0.574609, 0.629587, 0.688675)` |
| `GoldenHour_6deg` | `58.8954 dB` | `1.94988 ms` | `0.564849` / `(0.804559, 0.676152, 0.556717)` | `1.87008 ms` | `0.564838` / `(0.80459, 0.676116, 0.55672)` |
| `Dusk_-2deg` | `61.3814 dB` | `1.43165 ms` | `0.346264` / `(0.384645, 0.281802, 0.331145)` | `1.36996 ms` | `0.34625` / `(0.384576, 0.28178, 0.33115)` |
| `Night_-20deg` | `67.8529 dB` | `1.57913 ms` | `0.101862` / `(0.076182, 0.0742021, 0.121656)` | `1.44517 ms` | `0.101852` / `(0.0761654, 0.0742021, 0.121653)` |

*(CTest GPU Gate `KiteM46AtmosphereScorecardTests_GPU` runs `--gpu` with NRI validation ON and `frames=2`, asserting `0` validation errors on both D3D12 & Vulkan 1.3 and non-black readback across all 4 `AtmoDebugViewMode` LUT channels (`TransmittanceLUT`, `SkyViewLUT`, `AerialPerspectiveSlice`, `DynamicSkyIBL`).)*

---

## 2. Post-Final-Edit Release & Debug Test Suites

| Gate | Command Scope | Observed Timing & Outcome | Result |
|---|---|---|---|
| **Release GPU Suite (`-L gpu -j 1`, Val ON)** | `ctest --test-dir build -C Release -L gpu -j 1 -R "M46\|PhysicalAtmosphereAndCloudsTests"` | `5/5` in `28.05 s`: `KitePhysicalAtmosphereAndCloudsTests` (`5.94 s`), `KiteM46AtmosphereBugfixParityTests_GPU` (`5.18 s`), `KiteM46SunlightCouplingTests_GPU` (`5.71 s`), `KiteM46SkyAtmosphereQualityTests_GPU` (`5.77 s`), `KiteM46AtmosphereScorecardTests_GPU` (`5.44 s`) | **PASS** |
| **Debug GPU Suite (`-L gpu -j 1`, Val ON)** | `ctest --test-dir build -C Debug -L gpu -j 1 -R "M46\|PhysicalAtmosphereAndCloudsTests"` | `5/5` in `47.33 s`: `KitePhysicalAtmosphereAndCloudsTests` (`11.43 s`), `KiteM46AtmosphereBugfixParityTests_GPU` (`8.36 s`), `KiteM46SunlightCouplingTests_GPU` (`9.24 s`), `KiteM46SkyAtmosphereQualityTests_GPU` (`8.87 s`), `KiteM46AtmosphereScorecardTests_GPU` (`9.42 s`) | **PASS** |
| **Release CPU & Lint (`-L cpu -j 8`)** | `ctest --test-dir build -C Release -L cpu -j 8 -R "M46\|KiteCookerLintTests\|ArchitectureBoundaryChecks"` | `6/6` in `5.29 s`: `KiteM46AtmosphereBugfixParityTests` (`0.06 s`), `KiteM46SkyAtmosphereQualityTests` (`0.08 s`), `KiteM46SunlightCouplingTests` (`0.11 s`), `KiteM46AtmosphereScorecardTests` (`0.15 s`), `KiteCookerLintTests` (`1.38 s`), `ArchitectureBoundaryChecks` (`5.27 s`) | **PASS** |
| **Debug CPU & Lint (`-L cpu -j 8`)** | `ctest --test-dir build -C Debug -L cpu -j 8 -R "M46\|KiteCookerLintTests\|ArchitectureBoundaryChecks"` | `6/6` in `6.10 s`: `KiteM46AtmosphereBugfixParityTests` (`0.09 s`), `KiteM46SkyAtmosphereQualityTests` (`0.10 s`), `KiteM46SunlightCouplingTests` (`0.13 s`), `KiteM46AtmosphereScorecardTests` (`0.58 s`), `ArchitectureBoundaryChecks` (`5.74 s`), `KiteCookerLintTests` (`6.07 s`) | **PASS** |
| **Cooker & Pipeline Diagnostics** | `KiteM26DiagnosticsAndLintTests` & `KiteM29DiagnosticsAndLintTests` (`Release`) | `2/2` PASS (`7.09 s` & `9.57 s`; includes `ShaderPrewarmer M29 dual-backend (727 artifacts): PASS` + D3D12/Vulkan pass verification) | **PASS** |
| **Architecture Boundary Check** | `python scripts/check_architecture.py --root .` | `Files scanned: 1232; CMake files: 36; KITE_ARCH_CHECK PASS` (`0` violations) | **PASS** |
| **M46 TU Line Ceiling (`<= 1,000` L)** | Line count audit on all M46 new & edited `SceneRendering`/`Editor`/`Cooker`/`Tests` TUs | New TUs `299`–`697` lines (`CustomComponentInspectors_Atmosphere.cpp=385`, `AssetLinter_Atmosphere.cpp=311`, `ViewportSunOrbitHelper.cpp=299`, `Test_M46*.cpp=554..697`); modified `SceneRendering`/`Editor` TUs `407`–`920` lines; pre-existing `ShaderPrewarmer.cpp` reduced by `-46` lines (`-` duplicate `ForwardPBR` loop) | **PASS** |

---

## 3. Automated `KiteEditor` Startup & Multi-Wave Visual Captures (`Vulkan 1.3`)

- `--empty-project --verify-empty-startup --rhi=vulkan`: **PASS** (`4.17 s`, `0 entities, 0 assets, no start scene; 5 UI frames`)
- `--verify-profiler-panel --rhi=vulkan`: **PASS** (`3.78 s`, `53 render passes across 4 tabs`)
- Automated `--capture-plan=` visual inspection captures verified across Waves 1–3 (`--rhi=vulkan`, NVIDIA GeForce RTX 3070, `0` console/view errors):
  - **Wave 1:** `wave1_noon_50deg.png` (`50°`, `6500 K`), `wave1_golden_hour_4deg.png` (`4°` sunset `TransmittanceLUT` ground + FroxelFog), `wave1_editor_inspector.png` (`DirectionalLight 2.0` Inspector + `3.5°` soft VSM PCSS penumbra + `4800 K`).
  - **Wave 2:** `wave2_ultra_sunset_aerial.png` (`M15_Showcase` `Ultra` SkyView + RGB spectral `AerialPerspectiveLUT`), `wave2_crepuscular_transparent.png` (crepuscular rays + transparent sphere aerial parity), `wave2_night_moon_stars.png` (undistorted 3D starfield + Moon disk + `LowerHemisphereColor` horizon blend).
  - **Wave 3:** `wave3_sky_inspector_tod.png` (`WorkloadSkybox` Inspector w/ Hillaire & ToD Presets, `1920x1032`), `wave3_lut_debug_skyview.png` (`AtmoDebugViewMode::SkyViewLUT`, `1103x579`), `wave3_physical_rig_showcase.png` (Mars atmospheric showcase on `M15_Showcase`, `1103x579`, `nonFinite=0`, `meanLuma=0.617912`, `errors=0`, `okViews=20`, `failedViews=0`).

---

## 4. Strict VFS Runtime Export (`verify_runtime_export.py`) & `NOT RUN` Scope

- **`verify_runtime_export.py --cases empty --configuration Release` (post-`ShaderPrewarmer.cpp` duplicate-removal fix):**
  - `empty-export`: **PASS** (`0`, `833` entries / `24581 KB` in `Data.kitepak`; export time reduced from `>1200 s` timeout to `~6m 30s`).
  - `empty-packaged-preflight`: **PASS** (`0`).
  - `empty-imports`: **PASS** (`0`, zero leaked Editor/Script/ImGui DLL dependencies).
  - Detached `KiteRuntime.exe --rhi=vulkan --no-fallback --frames=5`: **PASS** (`0`, `3.56 s`, `Runtime frames presented: 5`, `hits=244 dxc=0`).
  - `empty-dx12`: **BLOCKED / FAILED (`exit 1`)** in the unattended environment because `nri::HasOutput()` returns `false` when no active physical DXGI display output is awake (`Backend Direct3D 12: required SwapChainInterface unavailable`).
- **`NOT RUN` / Environment-Blocked Ledger:**
  - `verify_runtime_export.py` remaining fixtures (`vehicle`, `spline`, `terrain`, `project`), `empty-missing-package`, and windowed `--rhi=dx12 --no-fallback` swapchain checks (`KiteRuntime.exe` / `KiteEditor.exe`) are **BLOCKED / NOT RUN** under the current headless DXGI display state (offscreen D3D12 renders with `0` validation errors in all `5/5` M46/M37 GPU tests).
  - Non-M46 CTest targets outside `-R "M46|KiteCookerLintTests|ArchitectureBoundaryChecks|PhysicalAtmosphereAndCloudsTests|DiagnosticsAndLint"` were **NOT RUN** after the final edit.
  - Live interactive desktop UI input (`Ctrl + L` drag orbit, interactive Inspector/Preset mouse clicks, and `Create -> Physical Sky & Sun Rig` menu clicking on a live display) is **NOT RUN** manually (covered via automated `--capture-plan=` runs and unit tests).
