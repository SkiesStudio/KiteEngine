# Milestone 49 — GPU Heightfield Terrain, Staging Ring & Real-Time Deformation Scorecard

- **Date:** 2026-12-09
- **Milestone:** `M49` (`Phase 78.0`–`78.3` — `4` Waves / `8` Batches `M49-A0`..`M49-D2` / `16` Checkpoints `M49-A0.1`..`M49-D2.2`)
- **Hardware / Driver Under Test:** `NVIDIA GeForce RTX 3070` (`8232 MB` dedicated VRAM; D3D12 `ID3D12Device14` + Vulkan `1.3`; `16` CPU hardware threads via `JobSystemEnkiTS`)
- **Harness Binary:** [`Tests/src/Test_M49TerrainScorecard.cpp`](../../Tests/src/Test_M49TerrainScorecard.cpp) (`792` lines) + [`Tests/src/Test_M49TerrainScorecard_CPU.cpp`](../../Tests/src/Test_M49TerrainScorecard_CPU.cpp) (`361` lines)
- **Workload Profile:** `32 km × 32 km` (`2048×2048` `R16_UNORM` GPU heightfield atlas, `8` concentric LWC clipmap rings at `ViewOriginD = (8192, 0, -4096)`), `8` PBR layers, `1024×1024` `RG16_FLOAT` `AsyncCompute` rolling toroidal deform grid with `64` persistent explosion craters + `16` active swept wheel tracks, ACES Tone Mapping + `TerrainQualityTier::High`.

---

## 1. Release GPU Performance, Cross-Backend Parity & 1,000-Frame Soak

Command executed (`--no-validation`, RTX 3070):
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tests\Release\KiteM49TerrainScorecardTests.exe --gpu --frames 1000 --soak --res both --no-validation --capture-dir build/m49_captures
```

| Resolution / Backend | Total GPU p50 | Total GPU p95 | CPU p50 | `TerrainHeightfieldVis` GPU / CPU | `TerrainMaterialEvaluate` GPU / CPU | `TerrainDeformation` CPU Submit | Active `TerrainDeformGrid` VRAM | `D3D12 <-> Vulkan` PSNR |
|---|---|---|---|---|---|---|---|---|
| `1080p_High` (`1920×1080`) **Direct3D 12** | `4.997 ms` | `5.827 ms` | `0.346 ms` | `0.065 ms` / `0.045 ms` | `1.823 ms` / `0.017 ms` | `0.047 ms` *(GPU timer `0.000 ms` on AsyncCompute queue)* | `8192 KB` | **`87.643 dB`** |
| `1080p_High` (`1920×1080`) **Vulkan 1.3** | `1.298 ms` | `2.028 ms` | `0.265 ms` | `0.036 ms` / `0.021 ms` | `0.307 ms` / `0.009 ms` | `0.035 ms` *(GPU timer `0.000 ms` on AsyncCompute queue)* | `8192 KB` | **`87.643 dB`** |
| `1440p_High` (`2560×1440`) **Direct3D 12** | `7.891 ms` | `9.426 ms` | `0.338 ms` | `0.075 ms` / `0.039 ms` | `3.174 ms` / `0.013 ms` | `0.050 ms` *(GPU timer `0.000 ms` on AsyncCompute queue)* | `8192 KB` | **`86.013 dB`** |
| `1440p_High` (`2560×1440`) **Vulkan 1.3** | `1.913 ms` | `2.148 ms` | `0.298 ms` | `0.050 ms` / `0.019 ms` | `0.549 ms` / `0.008 ms` | `0.041 ms` *(GPU timer `0.000 ms` on AsyncCompute queue)* | `8192 KB` | **`86.013 dB`** |

### 1,000-Frame Soak Stability (`--frames 1000 --soak`)

| Backend | Frames | `deltaDeformBytes` (`TerrainDeformGrid`) | `deltaTexBytes` (`RHI_Textures`) | Result |
|---|---|---|---|---|
| **Direct3D 12** | `1000` | `0 B` | `0 B` | **PASS** |
| **Vulkan 1.3** | `1000` | `0 B` | `0 B` | **PASS** |

- Both `1080p_High` (`4.997 ms` D3D12 / `1.298 ms` Vulkan) and `1440p_High` (`7.891 ms` D3D12 / `1.913 ms` Vulkan) meet the **120 FPS** (`<= 8.33 ms`) GPU p50 budget with `64` craters and `16` moving vehicle tracks over a `32 km × 32 km` landscape.
- Cross-backend parity exceeds the `>= 45 dB` threshold on both resolutions (`87.643 dB` at `1080p`, `86.013 dB` at `1440p`).

---

## 2. Memory Footprint Reduction (`32 km × 32 km`) & CPU Physics Deform Stress

| Metric | Observed Measurement (Release) |
|---|---|
| `32 km × 32 km` `2048×2048` `R16_UNORM` Heightfield Atlas (`2 B/sample`) | **`8.00 MiB`** (`40.00 MiB` total including splat + hole masks) |
| Equivalent M43 CPU Terrain Mesh + LOD Estimate | **`29,515.28 MiB`** (~`28.82 GiB`) |
| Footprint Reduction Factor | **`737.88x`** (`>= 4.0x` required) |
| `64` Craters (`16` physics patches) + `16` Vehicles (`64` shallow ruts skipped by `CollisionDeformThreshold`) | **`0.1033 ms/frame`** average CPU step (`queuedPatches=16`, `applied=16`, `skippedRuts=64`) |
| `TERR` v3 Disk Container (`HPGS` `R16_UNORM` compact pages + `CLIP` metadata) | Round-trip save (`kite_terrain_save_ktdc`) & `TerrainCooker::ParseKtdcTerrain` verified **PASS** |
| `ProjectSerializer` & `RenderQualityPreset` `TerrainQuality` (`Low`..`Ultra`) | Round-trip verified **PASS** |

---

## 3. Visual Capture Inspection (`build/m49_captures/`)

All captured PNG images from `KiteM49TerrainScorecardTests.exe --capture-dir build/m49_captures` (Vulkan backend) were directly opened and visually inspected:
- **`m49_1440p_High.png` (`2560×1440`):** Renders the undulating `32 km × 32 km` terrain with foreground green-tinted grass splats blending into lighter slopes, smooth outer ridges, zero foreground clipmap ring cracks (verified after fixing `ClipmapRingMesh.cpp` `holePad = 1` inner ring overlap and scorecard `SetWorldTransformD` + `EnableToneMapping = true`), and clearly sculpted concave explosion craters (`8×8` grid) plus parallel tire tracks in the near foreground. Sparse 1-pixel sub-texel horizon pinholes remain faintly visible on extreme distant ridges against the unlit black background without fog/skybox.
- **`m49_debug_Deform_Delta.png` (`640×360`):** Displays a uniform cyan undeformed baseline with vivid magenta/pink depressed crater interiors ringed by cyan raised ejecta halos across all 64 craters and crisp parallel vehicle track grooves in the lower left.
- **`m49_debug_Mud___Scorch_Mask.png` (`640×360`):** Displays crisp golden-amber/orange mud and scorch disturbance masks aligned 1:1 over all 64 craters and swept foreground wheel tracks against a slate-grey baseline.
- **`m49_debug_Clipmap_LOD.png` (`640×360`):** Shows concentric discrete clipmap LOD rings stepping outward from near foreground green/yellow through amber, coral-pink, lavender, and icy blue outer rings without ring-seam tears in the foreground rings.
- **`m49_debug_Heightmap_Atlas.png` & `m49_debug_Staging_Ring_Utilization.png` (`640×360`):** Render continuous elevation and staging utilization shading across hills without corruption (sky region is solid black because no skybox entity is attached in the minimal unit scene).

---

## 4. Full Automated Verification Suite Summary

| Suite / Command | Config | Scope | Result |
|---|---|---|---|
| `python scripts/check_architecture.py` (via `ArchitectureBoundaryChecks`) | Debug & Release | Full repo (`1300+` files) | **PASS** (`0` violations) |
| `KiteCookerLintTests` | Debug & Release | M26–M49 Cooker & `T005`–`T008` + `AuditM49TerrainShaders` | **PASS** |
| `M43TerrainStreamingAndLayerTests`, `M43TerrainAuthoringAndSplineCarveTests` | Debug & Release | M43 legacy terrain & WorldGrid regression | **PASS** (`2/2`) |
| `KiteM30QualityPresetTests`, `KiteM48WaterScorecardTests` | Release CPU | Quality preset sync & Water scorecard CPU regression | **PASS** (`2/2`) |
| `KiteM49TerrainContractsAndStagingTests` | Debug & Release CPU | StagingRing + `SubmitParallelFor` + `TERR` v3 + Telemetry | **PASS** |
| `KiteM49TerrainClipmapRenderingTests` (CPU & `_GPU`) | Debug (Val ON) & Release | DXIL/SPIR-V compile, D3D12/Vulkan clipmap parity, VSM, splats | **PASS** |
| `KiteM49TerrainRealtimeDeformTests` (CPU & `_GPU`) | Debug (Val ON) & Release | Toroidal `DeformGrid`, craters/tracks, F2 vs F6, M45/M48/M39 coupling, Jolt async patch | **PASS** |
| `KiteM49TerrainScorecardTests` (`--cpu-only` & `_GPU` Val ON) | Debug & Release | `32 km` memory reduction, `D3D12`/`Vulkan` parity, all 5 debug views, `Low`..`Ultra` | **PASS** |
| `KiteM44NaniteLandscapeTests_GPU`, `KiteM48WaterScorecardTests_GPU` | Debug & Release GPU | M44 Nanite Terrain & M48 Water GPU non-regression | **PASS** (`2/2`) |
| `KiteEditor.exe --verify-profiler-panel` & `--empty-project --verify-empty-startup` | Release | Editor startup & ProfilerPanel `"Terrain Clipmap & Deform (M49)"` telemetry | **PASS** (`0` exit) |
| `python scripts/verify_runtime_export.py ... --cases terrain empty --configuration Release` | Release | Shipping `.kitepak` cook, preflight, static `kite.terrain` DX12 & Vulkan boot | **PASS** (`terrain` + `empty`, D3D12 & Vulkan exit `0`) |

---

## 5. Explicitly `NOT RUN` Ledger

- **Manual interactive desktop UI testing in `KiteEditor`** (interactive mouse sculpting of `DeformCrater` / `DeformTrack` brushes, live `Render FX` dropdown toggling, and interactive Play-Mode vehicle driving over terrain): **`NOT RUN`** (automated startup checks `--verify-profiler-panel` and `--empty-project --verify-empty-startup` were run instead).
- **Second-vendor discrete GPU hardware testing (AMD RDNA / Intel Arc):** **`NOT RUN`** (single GPU workstation equipped with NVIDIA GeForce RTX 3070).
- **Non-terrain `verify_runtime_export.py` cases (`vehicle`, `spline`, `project`):** **`NOT RUN`** in the final M49 export verification run (`--cases terrain empty` was explicitly scoped).
- **Full repository unfiltered `ctest` across all 150+ unrelated legacy tests:** **`NOT RUN`** after final `ClipmapRingMesh.cpp` edit (filtered CPU and GPU suites covering Architecture, CookerLint, QualityPreset, M43, M44 NaniteLandscape, M48 Water, and all M49 suites passed 100%).
