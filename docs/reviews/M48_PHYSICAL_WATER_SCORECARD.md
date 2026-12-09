# Milestone 48 — Physical Water System & `Plugins/Water` Scorecard (`C48-12`)

- **Milestone:** `MILESTONE_48_PHYSICAL_WATER_SYSTEM` (`Phase 77.0`–`77.3`)
- **Commit Baseline:** `6757d95b`..`6903b13c` (`M48` Waves 0–3B) + `M48-D2` scorecard & closure commit
- **Test Harness:** `KiteM48WaterScorecardTests` ([`Test_M48WaterScorecard.cpp`](../../Tests/src/Test_M48WaterScorecard.cpp)) + `KiteM48WaterFoundationAndBuoyancyTests`, `KiteM48WaterOpticalAndReflectionTests`, `KiteM48WaterDynamicsAndUnderwaterTests`, `SplineNetworkAndWaterTests`, `KiteCookerLintTests`
- **Hardware Under Test:** NVIDIA GeForce RTX 3070 (`8232 MB` dedicated VRAM) — `Direct3D 12` (`ID3D12Device14`) and `Vulkan 1.3` (`16` scheduler threads)
- **Status:** **PASS (Debug & Release CPU/GPU CTest Matrices, `1,000`-Frame Dual-Backend D3D12/Vulkan Soak, `verify_runtime_export.py` Full 5-Fixture Release Export, Automated `KiteEditor`, Visual Captures & `check_architecture.py` Verified)**

---

## 1. Release `1080p` / `1440p` Multi-Backend Water Scorecard & `1,000`-Frame Soak

Command (`Release`, `frames=1000`, `soak=true`, `res=both`, NRI Validation OFF for warm steady-state timings, `--capture-dir build/m48_captures`):
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tests\Release\KiteM48WaterScorecardTests.exe --gpu --frames 1000 --soak --res both --no-validation --capture-dir build/m48_captures
```
Result: **PASS** (`23.19 s` watchdog wall-clock; exit `0`; `deltaSimBytes = 0`, `deltaTexBytes = 0`):

- **CPU Multi-Pontoon Physics & Buoyancy (`Release`):** **`64/64` floating bodies × `4` pontoons (`Jolt` + `WaterRuntime`) = `0.7037 ms/frame`** (`<= 1.0 ms` target).

| Backend | Mode & Resolution | CPU P50 (`ms`) | GPU P50 (`ms`) | GPU P95 (`ms`) | `WaterSimulation` (`ms` CPU / AsyncCompute GPU) | `WaterCausticsDepthCopy` (`ms`) | `WaterCaustics` (`ms`) | `WaterBackdropCopy` (`ms`) | `WaterReflection` (`ms`) | `WaterRender` (`ms`) | `SimVRAM` (`KB`) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **Direct3D 12** | `1080p_High` (`1920x1080`) | `0.113` | **`0.980`** | `1.059` | `0.020` / `0.000` | `0.028` | `0.055` | `0.025` | `0.089` | `0.123` | `5120` |
| **Direct3D 12** | `1440p_High` (`2560x1440`) | `0.120` | **`1.545`** | `1.656` | `0.022` / `0.000` | `0.048` | `0.092` | `0.042` | `0.160` | `0.190` | `5120` |
| **Vulkan 1.3** | `1080p_High` (`1920x1080`) | `0.267` | **`5.300`** | `6.202` | `0.043` / `0.000` | `0.603` | `0.101` | `0.212` | `0.833` | `0.878` | `5120` |
| **Vulkan 1.3** | `1440p_High` (`2560x1440`) | `0.122` | **`1.268`** | `1.305` | `0.017` / `0.000` | `0.044` | `0.026` | `0.029` | `0.162` | `0.173` | `5120` |

> [!NOTE]
> `WaterSimulationPass` dispatches cascaded FFT and `512x512` `RG16_FLOAT` shallow-water ripples on `AsyncComputeQueue`, so graphics-queue pass queries report `0.000 ms` GPU time while CPU dispatch overhead stays `0.017`–`0.043 ms`. `Water` graphics pass GPU subtotals are `0.320 ms` (`1080p` D3D12), `0.532 ms` (`1440p` D3D12), and `0.434 ms` (`1440p` Vulkan). Initial `1080p` Vulkan frames absorbed cold clock ramp prior to `1440p` steady state (`1.268 ms`). Also `WaterSimulation` (`5120 KB`) and `WaterClipmap` telemetry domains were both verified non-zero on every run.

- **Cross-Backend Visual Parity (`D3D12` vs `Vulkan 1.3`):**
  - `1080p_High` (`Release`, Validation OFF): **`PSNR = 70.230 dB`** (gate `>= 45.0 dB`).
  - `1440p_High` (`Release`, Validation OFF): **`PSNR = 73.817 dB`** (gate `>= 45.0 dB`).
  - `1080p_High` (`Debug`, Validation ON): **`PSNR = 78.473 dB`**, `0` RHI validation errors across both backends.
- **`1,000`-Frame Dynamic Soak (`1920x1080`, D3D12 & Vulkan 1.3):**
  - **Direct3D 12:** `frames=1000`, `deltaSimBytes=0`, `deltaTexBytes=0`.
  - **Vulkan 1.3:** `frames=1000`, `deltaSimBytes=0`, `deltaTexBytes=0`.

---

## 2. Debug & Release Test Suites, Shader Audit, Linter & Line Ceilings

| Gate | Command Scope | Observed Timing & Outcome | Result |
|---|---|---|---|
| **Debug Full Build** | `cmake --build build --config Debug -j 8` | `355/355` targets linked cleanly (`161.22 s`) | **PASS** |
| **Release Full Build** | `cmake --build build --config Release -j 8` | `706/706` targets linked cleanly (`611.42 s`) | **PASS** |
| **Debug CPU Suite (`-L cpu -j 8`)** | `ctest --test-dir build -C Debug -L cpu -R "M48\|Water\|M47\|M46\|CookerLint\|WindField\|MemoryTelemetry\|ArchitectureBoundary\|QualityPreset"` | `17/17` PASS in `33.82 s`: `KiteM48WaterScorecardTests` (`0.81 s`), `KiteM48WaterOpticalAndReflectionTests` (`0.18 s`), `KiteM48WaterDynamicsAndUnderwaterTests` (`2.60 s`), `KiteM48WaterFoundationAndBuoyancyTests` (`4.12 s`), `SplineNetworkAndWaterTests` (`33.73 s`), `KiteCookerLintTests` (`9.05 s`), `ArchitectureBoundaryChecks` (`6.92 s`), `WindFieldUnitTests` (`1.55 s`), `KiteM30QualityPresetTests` (`0.05 s`), `KiteM46*` (`4/4`), `KiteM47*` (`4/4`) | **PASS** |
| **Release CPU Suite (`-L cpu -j 8`)** | Same filter on `-C Release` | `17/17` PASS in `5.88 s`: `KiteM48*` (`0.12 s`, `0.12 s`, `1.21 s`, `0.52 s`), `SplineNetworkAndWaterTests` (`1.19 s`), `KiteCookerLintTests` (`2.14 s`), `ArchitectureBoundaryChecks` (`5.75 s`), `WindFieldUnitTests` (`0.76 s`), `KiteM30QualityPresetTests` (`0.04 s`), `KiteM46*` (`4/4`), `KiteM47*` (`4/4`) | **PASS** |
| **Debug GPU Suite (`-L gpu -j 1`, Val ON)** | `ctest --test-dir build -C Debug -L gpu -R "M48\|Water"` | `4/4` PASS in `48.67 s`: `SplineNetworkAndWaterTests_GPU` (`18.43 s`), `KiteM48WaterOpticalAndReflectionTests_GPU` (`11.35 s`), `KiteM48WaterDynamicsAndUnderwaterTests_GPU` (`9.21 s`), `KiteM48WaterScorecardTests_GPU` (`9.66 s`); `0` RHI validation errors | **PASS** |
| **Release GPU Suite (`-L gpu -j 1`, Val ON)** | Same filter on `-C Release` | `4/4` PASS in `21.49 s`: `SplineNetworkAndWaterTests_GPU` (`3.72 s`), `KiteM48WaterOpticalAndReflectionTests_GPU` (`6.84 s`), `KiteM48WaterDynamicsAndUnderwaterTests_GPU` (`5.44 s`), `KiteM48WaterScorecardTests_GPU` (`5.48 s`); `0` RHI validation errors | **PASS** |
| **Architecture Boundary Check** | `python scripts/check_architecture.py` | `Files scanned: 1285; CMake files: 37; KITE_ARCH_CHECK PASS` (`0` violations) | **PASS** |
| **Shader Prewarmer & Cooker Linter** | `ShaderPrewarmer::AuditM48WaterShaders` + `KiteCookerLintTests` (`W007`–`W010`) | Verified dual-backend `DXIL` (`<= 64` DWORDs) + `SPIRV` compilation across all `7` M48 HLSL shaders (`11` entry points including SM `6_6` `WaterReflectionRayQuery.hlsl:CSTraceWaterRT`), `WaterCooker` `WATR` payload cooking, and lint rules `W007`–`W010` | **PASS** |
| **TU Line Ceiling (`<= 1,000` L)** | Line count audit across `Plugins/Water`, Engine Water TUs & `Test_M48*.cpp` | All `30` audited M48 `.cpp`/`.hpp` files strictly `<= 1,000` lines (`38`–`919` L; largest runtime `.cpp` is `WaterRenderPass.cpp` at `845` L) | **PASS** |

---

## 3. Automated `KiteEditor`, Visual Captures & Runtime Export Verification

- **`KiteEditor.exe` Automated Verification (`Release`, `Direct3D 12`):**
  - `KiteEditor.exe --verify-profiler-panel --verify-empty-startup`: **PASS** (`4.95 s`, `ProfilerPanel verification: PASS (49 render passes across 4 tabs)`, `disk_hits=274, dxc_compiles=0`).
  - `KiteEditor.exe --empty-project --verify-empty-startup`: **PASS** (`3.55 s`, `Editor empty startup verification: PASS (0 entities, 0 assets, no start scene; 5 UI frames)`).
- **Visual Captures Inspected (`build/m48_captures/`, `Vulkan 1.3`):**
  - `m48_1080p_High.png` (`1920x1080`) & `m48_1440p_High.png` (`2560x1440`): ocean swell waves, Fresnel specular, shoreline foam rings around pier rocks, water surface reflections, and subtle caustic/wake highlights.
  - `m48_underwater_split.png` (`640x360`): half-submerged camera meniscus wave line separating dry upper blocks from refracted blue underwater volume below.
  - All `6` `WaterDebugViewMode` captures (`Water_Depth`, `Flow_Velocity`, `Wake_Grid`, `Water_Reflection`, `Wave_Normals`, `Underwater_Mask`): each renders distinct non-black diagnostic visualization channels.
- **Strict VFS Runtime Export (`verify_runtime_export.py --configuration Release`):**
  ```powershell
  python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m48_export_verify --configuration Release
  ```
  - **PASS (`855.26 s`, `Selected static Runtime exports and detached native startup: PASS`)** across all `5` fixtures (`empty`, `vehicle`, `spline`, `terrain`, `project`):
    - `*-export`: exit `0`
    - `*-packaged-preflight`: exit `0`
    - `*-imports`: exit `0`
    - `*-dx12`: exit `0`
    - `*-vulkan`: exit `0`
    - `*-missing-package`: exit `1` (expected negative guard)

---

## 4. Explicit `NOT RUN` Scope Ledger

- Non-M48/Water/M47/M46/M30/CookerLint CTest suites outside the post-edit regression filter were **NOT RUN** in this final pass.
- Manual interactive desktop GUI testing (mouse-driven `Water` Activity Rail drawer editing, live lake polygon boundary editing, wake brush painting, and interactive PIE boat/character gameplay) was **NOT RUN**.
- Non-NVIDIA GPU hardware (`AMD RDNA` / `Intel Arc`) and non-Windows platforms were **NOT RUN**.
