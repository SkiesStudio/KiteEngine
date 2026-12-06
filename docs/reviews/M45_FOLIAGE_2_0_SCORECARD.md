# Milestone 45 — Foliage 2.0 Scorecard (`C45-13`)

- **Milestone:** `MILESTONE_45_FOLIAGE_2_0` (`Phase 74.0`–`74.3` + `M45-E` Nanite 2.0 Foliage Parity)
- **Commit Baseline:** `fcd6bf72` (`M45-E1.3`, atop `8b914757` `M45-D2.1`, `92e90a6f` `M45-D2.2`, `f6193010` `M45-E1.1`, `a4d5e06d` `M45-E1.2`)
- **Test Harness:** `KiteM45Foliage2ScorecardTests` (`Tests/src/Test_M45Foliage2Scorecard.cpp`)
- **Hardware Under Test:** NVIDIA GeForce RTX 3070 (`8232 MB` dedicated VRAM) — `Direct3D 12` (`ID3D12Device14`) and `Vulkan 1.3`
- **Status:** **PASS** (CPU + Release GPU `640x360` w/ NRI Validation + Release GPU `1280x720` 24-frame heavy run + Full Nanite Foliage Parity Checks + Full Release CPU/Foliage/M44 Suites + Architecture + Strict VFS Runtime Export; see explicit `NOT RUN` scope at bottom)

---

## 1. `1M+` Procedural Grass & `100K` Tree Open-World Scorecard

Target workload: `1,048,576` procedural grass blades (`32,768` clumps at `32` blades/clump) + `100,000` trees (`4,000` near instanced `.kitemesh`/`.kitemat` draws + `96,000` distant GPU octahedral impostors) with live GPU compute `GrassBendMapUpdateCS.hlsl` deflection trails, `FoliageFadeCommon.hlsli` dither/Scale-to-Zero, and `FoliageImpostorPass.hlsl` billboard blending fed from `FoliageImpostorBaker::BakeToMemoryGPU`.

### 1.1 Release Heavy Run (`--gpu --full --export-json build/m45_scorecard_release.json`, `1280x720`, 24 Frames)

Command:
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Tests/Release/KiteM45Foliage2ScorecardTests.exe --gpu --full --export-json build/m45_scorecard_release.json
```
Result: **PASS** (Direct3D 12 + Vulkan 1.3; both `Test_GPUImpostorBakeAndLivePass`, `Test_NaniteFoliageFullParityGPU`, and `Test_OpenWorld1MGrassAnd100KTreesScorecard` PASS)

| Metric | Direct3D 12 | Vulkan 1.3 |
|---|---:|---:|
| Resolution | `1280x720` | `1280x720` |
| Grass Blades / Clumps | `1,048,576` / `32,768` | `1,048,576` / `32,768` |
| Total Trees (`Near` + `Impostor`) | `100,000` (`4,000` + `96,000`) | `100,000` (`4,000` + `96,000`) |
| Frames Captured (`validFrameCount` JSON) | `24` (`23`) | `24` (`24`) |
| Console Frame Time (`Avg` / `P50` / `P95` ms) | `8.80` / `8.81` / `9.50` | `8.26` / `8.05` / `9.50` |
| Console GPU Time (`Avg` / `P50` / `P95` ms) | `2.46` / `2.46` / `2.48` | `3.33` / `3.33` / `3.35` |
| JSON `cpuMs` (`min` / `p50` / `p95` / `p99` / `max` / `avg`) | `8.9360` / `10.1391` / `12.1484` / `13.2429` / `13.5211` / `10.4105` | `8.9757` / `9.6825` / `11.0518` / `11.1582` / `11.1732` / `9.8819` |
| JSON `commandRecordMs` (`p50`) | `0.1706` ms | `0.1379` ms |
| JSON `gpuMs` (`min` / `p50` / `p95` / `p99` / `max` / `avg`) | `2.4484` / `2.4607` / `2.4807` / `2.4827` / `2.4832` / `2.4633` | `3.3216` / `3.3308` / `3.3520` / `3.3595` / `3.3614` / `3.3334` |
| JSON `OpaqueAndSky` (`p50Ms` / draws / tris) | `1.9792` ms / `46` / `4,369,172` | `2.7038` ms / `48` / `4,559,136` |
| JSON `VSMMarkPages` (`p50Ms` / dispatches) | `0.2782` ms / `46` | `0.3087` ms / `48` |
| Steady-State Memory Delta | `0` bytes | `0` bytes |
| Open-World Lit Pixels (`1280x720`) | `57,339` | `57,339` |
| `BakeToMemoryGPU + FoliageImpostorPass` Live Lit Pixels | `2,409` | `2,409` |
| `BendMapGPU` / `ImpostorGPUCapture` | `1` / `1` | `1` / `1` |
| Tracked Physical Memory / Logical (`JSON v2`) | `349,707,264` / `76,742,736` B | `283,706,144` / `76,742,736` B |
| VRAM Committed / Budget (`JSON v2`) | `666,406,912` / `7,602,176,000` B | `2,487,230,464` / `7,752,015,872` B |
| Dropped Telemetry Events (`JSON v2`) | `0` | `0` |

### 1.2 Release CTest GPU Suite (`640x360`, 4 Frames, NRI Validation ON, `-L gpu -j 1 -R "(Foliage|M45|M44)"`)

Command:
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L gpu -j 1 -R "(Foliage|M45|M44)" --output-on-failure
```
Result: **11/11 PASS** (`139.81s` total, `0` NRI validation errors asserted):

| CTest Target | Time | Result |
|---|---|---|
| `FoliageSDKTests_GPU` | `5.83` s | **PASS** |
| `FoliageRenderingTests_GPU` | `8.35` s | **PASS** |
| `M45Foliage2ScorecardTests_D3D12` (`640x360`, 4f, Val ON + Nanite Parity) | `6.95` s (`6.87` s isolated) | **PASS** |
| `M45Foliage2ScorecardTests_Vulkan` (`640x360`, 4f, Val ON + Nanite Parity) | `5.68` s (`5.55` s isolated) | **PASS** |
| `M45FoliageGPUInstancingTests` | `0.74` s | **PASS** |
| `M45FoliageGPUInstancingTests_D3D12` | `7.73` s | **PASS** |
| `M45FoliageGPUInstancingTests_Vulkan` | `11.77` s | **PASS** |
| `KiteM44LiveVPAGAndLWCTests_GPU` | `16.61` s | **PASS** |
| `KiteM44NaniteLandscapeTests_GPU` | `45.91` s | **PASS** |
| `KiteM44NaniteFoliageAndSplineTests_GPU` | `14.87` s | **PASS** |
| `KiteM44Nanite2ScorecardTests_GPU` | `15.34` s | **PASS** |

Additional observed Release `M45Foliage2ScorecardTests` (`640x360`, 4f, Val ON):
- **Direct3D 12:** `AvgFrameMs=8.69`, `P50FrameMs=8.60`, `P95FrameMs=9.03`, `AvgGpuMs=1.79`, `P50GpuMs=1.79`, `P95GpuMs=1.80`, `SteadyMemDeltaBytes=0`, `LitPixels=14371`, `BakeToMemoryGPU + FoliageImpostorPass lit=2409`, `Test_NaniteFoliageFullParityGPU` PASS.
- **Vulkan 1.3:** `AvgFrameMs=8.07`, `P50FrameMs=8.97`, `P95FrameMs=8.98`, `AvgGpuMs=2.12`, `P50GpuMs=2.13`, `P95GpuMs=2.14`, `SteadyMemDeltaBytes=0`, `LitPixels=14371`, `BakeToMemoryGPU + FoliageImpostorPass lit=2409`, `Test_NaniteFoliageFullParityGPU` PASS (`0` `g_OutBendMap` format warnings).

---

## 2. Sub-Feature CPU, Nanite Parity, Lint, Architecture & Strict VFS Gates Verified (Post-Fix `fcd6bf72`)

| Check | Direct Observation | Result |
|---|---|---|
| Full Release CPU Suite (`ctest -C Release -L cpu -j 8`) | `52/52` PASS in `12.16s` (includes `M45FoliagePersistenceAndBrushesTests`, `M45FoliageProceduralGrassAndStreamingTests`, `M45FoliageGPUInstancingTests`, `M45Foliage2ScorecardTests`, `KiteM44*`) | **PASS** |
| Nanite Foliage CPU & GPU Parity (`Test_NaniteFoliageSpeciesAndPreserveAreaCookCPU` & `Test_NaniteFoliageFullParityGPU`) | CPU: `EnableNanite`/`PreserveArea` species & `SPEC` v3 + `MakeFoliageClusterDAGProfile` + `VPAG` cook PASS; GPU D3D12 + Vulkan: Check A (`R32_UINT` VisBuffer ownership + `GroundColorTint` + `NearOnly` VSM), Check B (`GrassBendMap` WPO on Nanite `MaterialGraph` `t11` + `[[vk::image_format("rg16f")]]`), Check C (`NaniteMaxDistance` -> `FoliageImpostorPass` handoff & `CullDistance` discard), Check D (`EnableNanite=false` Forward+ `CameraIndirectFoliageOnly` fallback) ALL PASS | **PASS** |
| Zero-Disk Procedural Grass CPU (`M45Foliage2ScorecardTests`) | `streamedClumps=81920`, `equivalentBlades=2621440`, `diskInstances=0`; textured alpha-cutout `8x8` bake `87896B alb`; `AssetLinter F007`; DXIL + SPIR-V compile (`0.22s`–`0.34s`) | **PASS** |
| Cooker & Diagnostics Regressions (`ctest -C Release -R "DiagnosticsAndLint" -j 1`) | `KiteM26DiagnosticsAndLintTests` (`11.10s`) + `KiteM29DiagnosticsAndLintTests` (`83.11s` verbose dual-backend `ShaderPrewarmer` + D3D12/Vulkan diagnostics) -> `2/2` PASS | **PASS** |
| `Plugins/Foliage` TU Line Limit Audit | All `.cpp`/`.hpp` files `<= 924` lines (`FoliagePluginRuntime.cpp = 924`, `FoliagePluginEditor.cpp = 882`; ceiling `<= 1,000`) | **PASS** |
| Architecture Boundary Check (`python scripts/check_architecture.py --root .`) | `Files scanned: 1161; CMake files: 36; KITE_ARCH_CHECK PASS` (`0` violations) | **PASS** |
| Strict VFS Release Exports (`verify_runtime_export.py` across `empty`, `vehicle`, `spline`, `terrain`, `project`) | `5/5` PASS (`Selected static Runtime exports and detached native startup: PASS`; each fixture: `-export 0`, `-packaged-preflight 0`, `-imports 0`, `-dx12 0`, `-vulkan 0`, `-missing-package 1`) | **PASS** |

*Note:* The Debug build & Debug CTest run was not re-built or re-run after `fcd6bf72` / `74933d3d` (`NOT RUN` post-`fcd6bf72`).

---

## 3. Scope Not Covered (`NOT RUN`)

- **Interactive Editor GUI Visual Inspection:** Manual interactive verification of `kite.foliage/PaintMode`, `kite.foliage/SpeciesStudio`, `"foliage.editor.rebake_impostor"`, and viewport brush painting/gizmos inside a live desktop `KiteEditor.exe` window is `NOT RUN`.
- **Second-Vendor GPU Hardware:** Execution on AMD RDNA or Intel Arc discrete GPUs is `NOT RUN` (all GPU passes ran on NVIDIA GeForce RTX 3070 D3D12 + Vulkan 1.3).
- **Post-`fcd6bf72` Debug Re-Build & Debug CTest Sweep:** Only Release was rebuilt and re-verified across CPU, GPU, Diagnostics, Architecture, and Strict VFS Exports after `fcd6bf72`; re-running Debug after `fcd6bf72` is `NOT RUN`.
