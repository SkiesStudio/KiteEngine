# Milestone 45 — Foliage 2.0 Scorecard (`C45-13`)

- **Milestone:** `MILESTONE_45_FOLIAGE_2_0` (`Phase 74.0`–`74.3`)
- **Commit Baseline:** `8b914757` (`M45-D2.1`, followed by `M45-D2.2` docs/plugin closure)
- **Test Harness:** `KiteM45Foliage2ScorecardTests` (`Tests/src/Test_M45Foliage2Scorecard.cpp`)
- **Hardware Under Test:** NVIDIA GeForce RTX 3070 (`8232 MB` dedicated VRAM) — `Direct3D 12` (`ID3D12Device14`) and `Vulkan 1.3`
- **Status:** **PASS** (CPU + Release GPU `640x360` w/ NRI Validation + Release GPU `1280x720` 24-frame heavy run + Full Release CPU/Foliage Suites + Architecture + Strict VFS Runtime Export; see explicit `NOT RUN` scope at bottom)

---

## 1. `1M+` Procedural Grass & `100K` Tree Open-World Scorecard

Target workload: `1,048,576` procedural grass blades (`32,768` clumps at `32` blades/clump) + `100,000` trees (`4,000` near instanced `.kitemesh`/`.kitemat` draws + `96,000` distant GPU octahedral impostors) with live GPU compute `GrassBendMapUpdateCS.hlsl` deflection trails, `FoliageFadeCommon.hlsli` dither/Scale-to-Zero, and `FoliageImpostorPass.hlsl` billboard blending fed from `FoliageImpostorBaker::BakeToMemoryGPU`.

### 1.1 Release Heavy Run (`--gpu --full --export-json build/m45_scorecard_release.json`, `1280x720`, 24 Frames)

Command:
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Tests/Release/KiteM45Foliage2ScorecardTests.exe --gpu --full --export-json build/m45_scorecard_release.json
```
Result: **PASS** (`9.48s` elapsed across both backends)

| Metric | Direct3D 12 | Vulkan 1.3 |
|---|---:|---:|
| Resolution | `1280x720` | `1280x720` |
| Grass Blades / Clumps | `1,048,576` / `32,768` | `1,048,576` / `32,768` |
| Total Trees (`Near` + `Impostor`) | `100,000` (`4,000` + `96,000`) | `100,000` (`4,000` + `96,000`) |
| Frames Captured (`validFrameCount` JSON) | `24` (`23`) | `24` (`24`) |
| Frame Time (`Avg` / `P50` / `P95` ms) | `6.67` / `6.82` / `7.74` | `4.70` / `4.52` / `5.07` |
| GPU Time (`Avg` / `P50` / `P95` ms) | `1.44` / `1.46` / `1.47` | `0.51` / `0.43` / `1.28` |
| JSON `cpuMs` (`min` / `p50` / `p95` / `p99` / `max` / `avg`) | `7.3180` / `8.2453` / `9.3042` / `9.4611` / `9.5004` / `8.2725` | `5.3280` / `6.1625` / `6.7063` / `7.6478` / `7.9287` / `6.3080` |
| JSON `commandRecordMs` (`p50`) | `0.1606` ms | `0.1396` ms |
| JSON `gpuMs` (`min` / `p50` / `p95` / `p99` / `max` / `avg`) | `1.4019` / `1.4592` / `1.4673` / `1.4738` / `1.4756` / `1.4377` | `0.4202` / `0.4264` / `1.1753` / `1.2829` / `1.2832` / `0.5053` |
| JSON `OpaqueAndSky` (`p50Ms` / draws / tris) | `1.1956` ms / `46` / `4,369,172` | `0.3368` ms / `48` / `4,559,136` |
| JSON `VSMMarkPages` (`p50Ms` / dispatches) | `0.1424` ms / `46` | `0.0431` ms / `48` |
| Steady-State Memory Delta | `0` bytes | `0` bytes |
| Open-World Lit Pixels (`1280x720`) | `57,339` | `57,339` |
| `BakeToMemoryGPU + FoliageImpostorPass` Live Lit Pixels | `2,409` | `2,409` |
| `BendMapGPU` / `ImpostorGPUCapture` | `1` / `1` | `1` / `1` |
| Tracked Physical Memory / Logical (`JSON v2`) | `349,510,656` / `76,742,736` B | `283,706,048` / `76,742,736` B |
| VRAM Committed / Budget (`JSON v2`) | `663,113,728` / `7,602,176,000` B | `1,424,695,296` / `7,752,015,872` B |
| Dropped Telemetry Events (`JSON v2`) | `0` | `0` |

### 1.2 Release CTest GPU Suite (`640x360`, 4 Frames, NRI Validation ON, `-L gpu -j 1 -R "(Foliage|M45)"`)

Command:
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L gpu -j 1 -R "(Foliage|M45)" --output-on-failure
```
Result: **8/8 PASS** (`45.04s` total, `0` NRI validation errors asserted):

| CTest Target | Time | Result |
|---|---|---|
| `FoliageSDKTests_GPU` | `5.71` s | **PASS** |
| `FoliageRenderingTests_GPU` | `6.43` s | **PASS** |
| `M45Foliage2ScorecardTests_D3D12` (`640x360`, 4f, Val ON) | `4.94` s | **PASS** |
| `M45Foliage2ScorecardTests_Vulkan` (`640x360`, 4f, Val ON) | `5.06` s | **PASS** |
| `M45FoliageGPUInstancingTests` | `0.70` s | **PASS** |
| `M45FoliageGPUInstancingTests_D3D12` | `4.39` s | **PASS** |
| `M45FoliageGPUInstancingTests_Vulkan` | `4.61` s | **PASS** |
| `KiteM44NaniteFoliageAndSplineTests_GPU` | `13.18` s | **PASS** |

Additional observed Release `M45Foliage2ScorecardTests_Vulkan` (`640x360`, 4f, Val ON, `task-10598`): `AvgFrameMs=7.44`, `P50FrameMs=7.63`, `P95FrameMs=8.09`, `AvgGpuMs=1.43`, `P50GpuMs=1.67`, `P95GpuMs=1.67`, `SteadyMemDeltaBytes=0`, `LitPixels=14371`, `BakeToMemoryGPU + FoliageImpostorPass lit=2409`.

---

## 2. Sub-Feature CPU, Lint, Architecture & Strict VFS Gates Verified (Post-Fix `74933d3d..8b914757`)

| Check | Direct Observation | Result |
|---|---|---|
| Full Release CPU Suite (`ctest -C Release -L cpu -j 8`) | `52/52` PASS in `6.41s` (includes `M45FoliagePersistenceAndBrushesTests`, `M45FoliageProceduralGrassAndStreamingTests`, `M45FoliageGPUInstancingTests`, `M45Foliage2ScorecardTests`) | **PASS** |
| Zero-Disk Procedural Grass CPU (`M45Foliage2ScorecardTests`) | `streamedClumps=81920`, `equivalentBlades=2621440`, `diskInstances=0`; textured alpha-cutout `8x8` bake `87896B alb`; `AssetLinter F007`; DXIL + SPIR-V compile (`0.30s`–`0.32s`) | **PASS** |
| Cooker & Diagnostics Regressions (`ctest -C Release -R "DiagnosticsAndLint" -j 1`) | `KiteM26DiagnosticsAndLintTests` (`9.32s`) + `KiteM29DiagnosticsAndLintTests` (`11.30s`) -> `2/2` PASS (`20.63s`, verifies `ShaderPrewarmer` dual-backend artifacts) | **PASS** |
| M29 CPU Subsystem Tests (`ctest -C Release -L cpu -R "M29"`) | `7/7` PASS (`2.16s`) | **PASS** |
| Architecture Boundary Check (`python scripts/check_architecture.py --root .`) | `Files scanned: 1161; CMake files: 36; KITE_ARCH_CHECK PASS` (`0` violations) | **PASS** |
| Strict VFS Release Exports (`verify_runtime_export.py` across `empty`, `vehicle`, `spline`, `terrain`, `project`) | `5/5` PASS (`583.14s`; each fixture: `-export 0`, `-packaged-preflight 0`, `-imports 0`, `-dx12 0`, `-vulkan 0`, `-missing-package 1`) | **PASS** |

*Note:* The Debug build & Debug CTest run (`52/52` CPU + `8/8` Foliage/M45 GPU) was executed earlier against the Stage 2 scorecard prior to the `74933d3d` Release Strict VFS `ShaderPrewarmer` / `FoliageImpostorPass` DXC-guard fix and was not re-built/re-run in Debug afterward (`NOT RUN` post-`74933d3d`).

---

## 3. Scope Not Covered (`NOT RUN`)

- **Interactive Editor GUI Visual Inspection:** Manual interactive verification of `kite.foliage/PaintMode`, `kite.foliage/SpeciesStudio`, `"foliage.editor.rebake_impostor"`, and viewport brush painting/gizmos inside a live desktop `KiteEditor.exe` window is `NOT RUN`.
- **Second-Vendor GPU Hardware:** Execution on AMD RDNA or Intel Arc discrete GPUs is `NOT RUN` (all GPU passes ran on NVIDIA GeForce RTX 3070 D3D12 + Vulkan 1.3).
- **Post-`74933d3d` Debug Re-Build & Debug CTest Sweep:** Only Release was rebuilt and re-verified across CPU, GPU, Diagnostics, Architecture, and Strict VFS Exports after `74933d3d`; re-running Debug after `74933d3d` is `NOT RUN`.
