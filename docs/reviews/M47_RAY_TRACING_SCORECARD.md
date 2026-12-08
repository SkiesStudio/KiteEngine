# Milestone 47 — Hardware Ray Tracing 2.0 Scorecard (`C47-12`)

- **Milestone:** `MILESTONE_47_HARDWARE_RAY_TRACING` (`Phase 76.0`–`76.3`)
- **Commit Baseline:** `6e9fa4b7`..`e6d48109` (`M47` Waves 0–3 + `fix(m47)` TAA/`RTDebugView` RenderGraph fix) + `M47-D2.2` closure commit
- **Test Harness:** `KiteM47RayTracingScorecardTests` (`Tests/src/Test_M47RayTracingScorecard.cpp`) + `KiteM47RayTracingFoundationTests`, `KiteM47SceneTLASAndMaterialTests`, `KiteM47RayTracedEffectsTests`, `KiteCookerLintTests`
- **Hardware Under Test:** NVIDIA GeForce RTX 3070 (`8232 MB` dedicated VRAM) — `Direct3D 12` (`ID3D12Device14`, `Hardware Ray Tracing: Tier 3`) and `Vulkan 1.3` (`VK_KHR_ray_query`, `Tier 3`)
- **Status:** **PASS (Core, Dual-Backend GPU, `1,000`-Frame Soak & Automated `Vulkan` Editor Captures Verified; Export SwapChain `-dx12` Partial — see §4 Explicit `NOT RUN` / Blocked Scope)**

---

## 1. Release `1080p` / `1440p` Multi-Backend RT Scorecard & `1,000`-Frame Soak

Command (`Release`, `frames=1000`, `soak=true`, `res=both`, NRI Validation OFF for warm steady-state GPU pass timings; executed after final code commit `e6d48109`):
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build\Tests\Release\KiteM47RayTracingScorecardTests.exe --gpu --frames 1000 --soak --res both --no-validation
```
Result: **PASS** (`14.52 s` wall-clock with hot PSO cache; `deltaASBytes = 0 B`, `pendingCompactions = 0`):

| Backend | Mode & Resolution | CPU P50 (`ms`) | GPU P50 (`ms`) | GPU P95 (`ms`) | `ASBuild` (`ms`) | `RTShadows` (`ms`) | `RTRefl` (`ms`) | `DDGI` (`ms`) | `SVGF` (`ms`) | AS (`BLAS / TLAS / Inst`) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| **Direct3D 12** | `1080p_RTOff` (`1920x1080`) | `6.960` | `5.656` | `6.082` | `0.000` | `0.000` | `0.000` | `0.395` | `0.000` | `0 / 0 KB / 0` |
| **Direct3D 12** | `1080p_RTUltra` (`1920x1080`) | `6.166` | **`5.188`** | `5.391` | `0.044` | `0.719` | `0.175` | `0.050` | `1.979` | `256 KB / 64 KB / 9` |
| **Direct3D 12** | `1440p_RTOff` (`2560x1440`) | `9.340` | `8.203` | `8.459` | `0.000` | `0.000` | `0.000` | `0.423` | `0.000` | `0 / 0 KB / 0` |
| **Direct3D 12** | `1440p_RTUltra` (`2560x1440`) | `10.427` | **`8.822`** | `9.171` | `0.044` | `1.259` | `0.295` | `0.050` | `3.472` | `256 KB / 64 KB / 9` |
| **Vulkan 1.3** | `1080p_RTOff` (`1920x1080`) | `7.320` | `5.932` | `6.298` | `0.000` | `0.000` | `0.000` | `0.428` | `0.000` | `0 / 0 KB / 0` |
| **Vulkan 1.3** | `1080p_RTUltra` (`1920x1080`) | `6.684` | **`5.795`** | `6.003` | `0.044` | `0.713` | `0.172` | `0.045` | `2.019` | `32 KB / 20.5 KB / 9` |
| **Vulkan 1.3** | `1440p_RTOff` (`2560x1440`) | `9.441` | `8.089` | `8.430` | `0.000` | `0.000` | `0.000` | `0.408` | `0.000` | `0 / 0 KB / 0` |
| **Vulkan 1.3** | `1440p_RTUltra` (`2560x1440`) | `11.253` | **`9.790`** | `10.306` | `0.044` | `1.260` | `0.303` | `0.047` | `3.578` | `32 KB / 20.5 KB / 9` |

- **Cross-Backend Visual Parity (`D3D12` vs `Vulkan 1.3`):**
  - `1080p_RTUltra`: **`PSNR = 71.707 dB`** (gate `>= 45.0 dB`).
  - `1440p_RTUltra`: **`PSNR = 71.766 dB`** (gate `>= 45.0 dB`).
- **`1,000`-Frame Dynamic Soak (`1920x1080`, TLAS rebuilds, dynamic churn & LWC steps every `100` frames):**
  - **Direct3D 12:** `frames=1000`, `settleASBytes=458752`, `finalASBytes=458752`, **`deltaASBytes=0`**, `pendingCompactions=0`.
  - **Vulkan 1.3:** `frames=1000`, `settleASBytes=95744`, `finalASBytes=95744`, **`deltaASBytes=0`**, `pendingCompactions=0`.

---

## 2. Post-Final-Edit Debug & Release Test Suites (`e6d48109`)

| Gate | Command Scope | Observed Timing & Outcome | Result |
|---|---|---|---|
| **Debug CPU Suite (`-L cpu -j 8`)** | `ctest --test-dir build -C Debug -L cpu -j 8 -R "M47\|M46\|M30\|KiteCookerLintTests\|ArchitectureBoundaryChecks"` | `12/12` PASS in `6.08 s`: `KiteM47RayTracingFoundationTests` (`0.12 s`), `KiteM47SceneTLASAndMaterialTests` (`0.08 s`), `KiteM47RayTracedEffectsTests` (`0.06 s`), `KiteM47RayTracingScorecardTests` (`0.05 s`), `KiteCookerLintTests` (`6.03 s`), `ArchitectureBoundaryChecks` (`5.03 s`), `KiteM30*` (`2/2`), `KiteM46*` (`4/4`) | **PASS** |
| **Release CPU Suite (`-L cpu -j 8`)** | `ctest --test-dir build -C Release -L cpu -j 8 -R "M47\|M46\|M30\|KiteCookerLintTests\|ArchitectureBoundaryChecks"` | `12/12` PASS in `4.88 s`: `KiteM47*` (`0.04..0.15 s`), `KiteCookerLintTests` (`1.57 s`), `ArchitectureBoundaryChecks` (`4.87 s`), `KiteM30*` (`2/2`), `KiteM46*` (`4/4`) | **PASS** |
| **Debug GPU Suite (`-L gpu -j 1`, Val ON)** | `ctest --test-dir build -C Debug -L gpu -j 1 -R "M47\|PhysicalAtmosphereAndCloudsTests\|M46"` | `9/9` PASS in `105.09 s`: `KiteM47RayTracingFoundationTests_GPU` (`3.39 s`), `KiteM47SceneTLASAndMaterialTests_GPU` (`9.44 s`), `KiteM47RayTracedEffectsTests_GPU` (`12.83 s`), `KiteM47RayTracingScorecardTests_GPU` (`15.19 s`), plus `5/5` M46/Clouds GPU (`0` RHI validation errors) | **PASS** |
| **Release GPU Suite (`-L gpu -j 1`, Val ON)** | `ctest --test-dir build -C Release -L gpu -j 1 -R "M47\|PhysicalAtmosphereAndCloudsTests\|M46"` | `9/9` PASS in `50.73 s`: `KiteM47RayTracingFoundationTests_GPU` (`3.01 s`), `KiteM47SceneTLASAndMaterialTests_GPU` (`5.94 s`), `KiteM47RayTracedEffectsTests_GPU` (`6.61 s`), `KiteM47RayTracingScorecardTests_GPU` (`7.59 s`), plus `5/5` M46/Clouds GPU (`0` RHI validation errors) | **PASS** |
| **Architecture Boundary Check** | `python scripts/check_architecture.py` | `Files scanned: 1251; CMake files: 36; KITE_ARCH_CHECK PASS` (`0` violations) | **PASS** |
| **Shader Prewarmer SM `6_6` & Linter** | `ShaderPrewarmer::AuditM47RTShaders` + `KiteCookerLintTests` (`R001`–`R002`) | Dual-backend `DXIL` (`<= 64` DWORDs) + `SPIRV` (`SPV_KHR_ray_query`) SM `6_6`/`6_0` prewarm & audit + `R001` (`RTPR` stale/missing) + `R002` (RT config/budget) verified across Debug & Release | **PASS** |
| **TU Line Ceiling (`<= 1,000` L)** | Line count audit on all M47 TUs | All M47 Engine/Cooker/Editor TUs strictly `<= 1,000` lines (`129`–`916` L); M47 Wave 2/3 test TUs `<= 969` lines (`Test_M47SceneTLASAndMaterial.cpp` Wave 1 fixture is `1,072` L) | **PASS (Engine/Editor)** |

---

## 3. Automated `KiteEditor` Startup & Visual Capture Verification (`Vulkan 1.3`)

- `KiteEditor.exe --empty-project --verify-empty-startup --rhi=vulkan`: **PASS** (`4.14 s`, `0 entities, 0 assets, no start scene; 5 UI frames`).
- `KiteEditor.exe --project=Samples/Sandbox/Sandbox.kiteproj --rhi=vulkan --verify-profiler-panel`: **PASS** (`3.67 s`, `53 render passes across 4 tabs`).
- Automated `--capture-plan=` visual captures on `Samples/Sandbox/Content/scenes/M15_Showcase.kitescene` (`0 warnings, 0 errors`, `okViews=36` / `13`, `failedViews=0`):
  - **Wave 2 Side-by-Sides:** `wave2_shadows_sharp_vs_soft.png`, `wave2_reflections_ssr_vs_rt.png`, `wave2_rtddgi_noon_vs_golden.png`.
  - **Wave 3 `KiteEditor` Showcase & Debug Views:** `m47_showcase_rt_ultra.png` (`1103x579`), `m47_rt_debug_as_bounds.png`, `m47_rt_debug_reflections.png`, `m47_rt_debug_rayhit_dist.png`, `m47_rt_debug_shadows.png`, `m47_rt_debug_ddgi.png`, `m47_editor_profiler.png` (`1920x1032`).

---

## 4. Strict VFS Runtime Export (`verify_runtime_export.py`) & Explicit `NOT RUN` Scope

- **`verify_runtime_export.py --configuration Release` (`e6d48109`):**
  - `empty-export`: **PASS** (`0`, `875` entries / `25266 KB` in `Data.kitepak`, including prewarmed SM `6_6` RT shaders).
  - `empty-packaged-preflight`: **PASS** (`0`).
  - `empty-imports`: **PASS** (`0`, zero leaked Editor/Script/ImGui/Cooker dependencies).
  - Standalone `KiteRuntime.exe --rhi=vulkan --no-fallback --frames=5`: **PASS** (`0`, `3.33 s`, `Runtime frames presented: 5`, `hits=258 dxc=0 initialized=0`).
  - `empty-dx12`: **BLOCKED / FAILED (`exit 1`)** in the unattended host environment because `nri::HasOutput()` returns `false` when no active physical DXGI display output is attached (`Backend Direct3D 12: required SwapChainInterface unavailable`).
- **`NOT RUN` / Environment-Blocked Ledger:**
  - `verify_runtime_export.py` remaining fixtures (`vehicle`, `spline`, `terrain`, `project`), `empty-missing-package`, and windowed `--rhi=dx12 --no-fallback` swapchain checks are **BLOCKED / NOT RUN** under the current headless DXGI state (`0` defects in offscreen D3D12 GPU suites).
  - Non-M47/M46/M30 CTest suites outside the post-edit filter were **NOT RUN** after `e6d48109`.
  - Manual interactive desktop UI manipulation and non-NVIDIA GPU vendors (`AMD RDNA` / `Intel Arc`) are **NOT RUN**.
