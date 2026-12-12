# M50 implementation log

## 2026-12-12 · Debug CPU · A0.1

The isolated `codex/m50-open-world` worktree starts at `58f99013`, including M51 through F0. The plan is `af957f1a`. The local build uses Windows x64, MSVC 19.44.35228.0, CMake 3.31.5, Ninja Multi-Config, `KITE_BUILD_SHARED_ENGINE=ON`, the Debug configuration and eight build jobs. Hardware includes an i5-13400, 16 GiB RAM and RTX 3070 with Windows driver 32.0.16.1088. These tests exercise CPU paths without a GPU backend. No image comparison, Release performance, device validation or live Editor walkthrough was performed.

### Baseline and corrective change

Follow [Existing baseline commands](PLAN.md#existing-baseline-commands). Raw logs below are relative to the worktree’s ignored `build/` directory. Git blob IDs identify the exact fixture sources.

| Revision | Command or fixture | Observation | Local artifacts |
|---|---|---|---|
| `af957f1a` on `58f99013` | Baseline configure, build and five CPU checks | Clean build passed. Architecture, M43 grid, Cooker lint, M44 and M49 passed. | `m50_baseline_build.log`, `m50_baseline_tests.log` |
| `af957f1a` | `M43InfiniteOpenWorldCPUTests`, fixture `038be72984ada885b455f5bb127ca7ea02243b0d` | Timed out at 120.06 s after M43-D1.3 loaded the lint project. D1.4 did not run. | `m50_baseline_open.log` |
| `855c3178` on `af957f1a` | Same M43 test, timed fixture `ca45fc58391c2855ffc87f534f94e94f1b638cef`, plus Cooker lint and M49 | D1.3 took 342 ms. D1.4 executed the ±50 km integration case. M43 passed in 1.41 s under the original timeout. Both companion tests passed. | `m50_lint_0.log`, `m50_lint_1.log`, `m50_lint_2.log` |

Six Cooker checks used a scene reader that could instantiate runtime extensions while inspecting passive plugin payloads. They now call `SetPassiveOnlyDocument(true)` before deserializing. This keeps the 2049 × 2049 terrain fixture passive and leaves all original assertions enabled. The fix is a prerequisite outside the 32 planned commits. During integration preserve the passive read in `AssetLinter_M51.cpp` alongside subsequent M51 changes.

### Suite A

Use the [per-commit commands](PLAN.md#per-commit-verification) with [the test generator](../../../Tests/src/Test_M50CullingContractsAndBroadphase.cpp). The suite exercises the same `Scene::Copy` entry point as [Editor Play](../../../Editor/src/Services/PlayModeController.cpp). For tracked CRLF files, run Git whitespace checks with `core.whitespace=cr-at-eol` scoped to the command session.

| Change | Dependency | Fixture blob | Command | Result and local artifacts |
|---|---|---|---|---|
| M50-COMMIT-01 · `a9d3ff91` | `855c3178` | `bf049392b059d3b20ed65d8311f2f8e71c2ce84e` | `Invoke-KiteM50Step 1` | Architecture and build passed. CPU test passed in 0.16 s. See `m50_step1.log` and `m50_step1_test.log`. |
| M50-COMMIT-02 · `e3cdfc19` | `a9d3ff91` | `847704ce7a6a5139459bdcb3ff46d040e2043416` | `Invoke-KiteM50Step 2` | Architecture and build passed. Cumulative CPU test passed in 0.33 s. See `m50_step2.log` and `m50_step2_test.log`. |

- **01** exercised the optional world header, a 64-bit UUID, full precision distances, reserved and project layers, disabled defaults, two cells and a parent spanning the boundary. Unknown component data survived the passive round trip. Duplicate or out-of-range layer IDs, invalid radii, malformed fields and unsafe paths failed before the existing destination was cleared.
- **02** exercised the legacy mesh alias, group policy, source settings, negative screen override, generated proxy key and bounds, passive and runtime serialization, Play copy and extraction into `RenderWorld`. Invalid values failed on read or save. Project switches survived save, reload and preset changes. Repeated streamer lifetimes exposed one logical cell gauge and one static proxy cache domain.

### Regression run on e3cdfc19

The following commands use the [baseline helper](PLAN.md#existing-baseline-commands). The test process used a worktree-local temporary directory. All eight CPU cases passed in 45.88 s. M43-D1.3 took 1,103 ms under parallel load, and D1.4 ran again. The build and test logs are `m50_reg_0.log` and `m50_reg_1.log`.

```powershell
Invoke-KiteM50Checked cmake --build build --config Debug -j 8 --target KiteEngine KiteReflectionAndSerializationTests KiteM30QualityPresetTests KiteM51MaterialContractsAndImporterTests KiteM43WorldPartitionAndGridTests KiteM43InfiniteOpenWorldCPUTests KiteCookerLintTests KiteM44LiveVPAGAndLWCTests KiteM49TerrainContractsAndStagingTests
Invoke-KiteM50Checked ctest --test-dir build -C Debug -L cpu -j 8 --no-tests=error --output-on-failure -V -R '^(M43WorldPartitionAndGridTests|M43InfiniteOpenWorldCPUTests|KiteCookerLintTests|KiteM44LiveVPAGAndLWCTests|KiteM49TerrainContractsAndStagingTests|ReflectionAndSerializationTests|KiteM30QualityPresetTests|KiteM51MaterialContractsAndImporterTests)$'
```

**Decision at A0.1.** Accept A0.1. C50-01 still requires A1.2. The next change is M50-COMMIT-03 for multi-view candidate queries and full-scan fallback. Neither the release gates nor integration with M51 revisions after `58f99013` have been evaluated.

## 2026-12-12 · Debug CPU · Wave 0

The configuration and device are the same as A0.1. The commands in [Per-commit verification](PLAN.md#per-commit-verification) ran against each implementation before its local commit. Each step included the architecture check, whitespace check, Debug build and suite A. The tables identify the tested commits, their parents and local artifacts under `build/`.

| Change | Revision | Parent | Command | Evidence |
|---|---|---|---|---|
| M50-COMMIT-03 | `ca969a80` | `463f91a3` | `Invoke-KiteM50Step 3` | 1.74 s. `m50_step3.log`, `m50_step3_test.log` |
| M50-COMMIT-04 | `313f3649` | `ca969a80` | `Invoke-KiteM50Step 4` | 1.91 s. `m50_step4.log`, `m50_step4_test.log` |
| M50-COMMIT-05 | `a895c636` | `313f3649` | `Invoke-KiteM50Step 5` | 3.33 s. `m50_step5b.log`, `m50_step5b_test.log` |
| M50-COMMIT-06 | `f02030de` | `a895c636` | `Invoke-KiteM50Step 6` | Base 4.06 s, dense 42.73 s, sparse 29.88 s, large 29.68 s. `m50_step6.log` contains all four runs. |

[Suite A](../../../Tests/src/Test_M50CullingContractsAndBroadphase.cpp) fixture blobs in order from 03 to 06 are `9f09ee82e7d7d0847318d8b54527b749ee6dfed1`, `1cf91ac0af2b63610e47458738b9ecbc2e90751f`, `ce30eefb8c886a3b48d74a79393bb34ebfebeaa0` and `d12c7590870ae053dec53780d88f6e569dbb0a10`. The [scale fixture](../../../Tests/src/Test_M50CullingScale.cpp) is `ebf1319186c3c388b343193f126b49cbc10624ce`.

- **03** matched all IDs, order and masks for six view demands plus selection. The unions contained 3,073, 3,074 and 3,075 meshes at 4,095, 4,096 and 4,097 active meshes respectively. Only the last case used the grid. A one-byte scratch budget forced the full scan. An unknown bound and shared camera demand survived.
- **04** preserved the off-axis 1.68355 px feature at 1.5 px. Perspective and orthographic cases, both signs, a near-plane crossing, distance and pixel ties, thin horizontal geometry, viewport scaling and capture exemption passed.
- **05** covered motion endpoints, nonuniform scale, WPO, spline sweep and secondary material displacement. Six inputs yielded one broadphase reject, one distance reject, one screen reject, one frustum reject and two survivors. The first run in `m50_step5.log` failed because the inline M51 fixture specified a displacement magnitude with relief disabled. The corrected fixture enables `NaniteTessellation` and asserts that the actual extracted mesh carries the 2 m limit.
- **06** compared final eligibility and view masks against independent axis-aligned overlap, nearest-point and pinhole calculations. Each layout moved a parent across camera cuts, used snapped origins and extracted 100,000 cube meshes at each camera position. All nine runs reported zero missing IDs, zero scratch spills and 3,550,000 bytes of grid scratch. The MSVC Debug CRT probe counted zero owner-thread heap allocations inside the warmed `GatherViewMasks` call. That measurement excludes snapshot construction, transform updates and fixture generation.

### CPU measurements for 06

Times are individual Debug samples in milliseconds. Extraction includes bounds and grid work. The warm query uses precomputed boxes in a separate call. The policy check also verifies IDs. The largest measured stage within extraction was bounds preparation, which still scans the active mesh set. These timings establish reproducible workloads for later profiling. They do not establish a Release speedup or a frame-rate result.

| Layout | Camera X (km) | Candidates | Eligible | Fixture + oracle | Transforms | Bounds | Grid | Warm query | Extraction | Policy check |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| dense | 0 | 59344 | 36218 | 271.56 | 7080.07 | 2922.97 | 141.65 | 197.94 | 4920.41 | 99.61 |
| dense | 50 | 59344 | 36218 | 226.56 | 5924.38 | 2568.04 | 124.94 | 117.19 | 5107.79 | 108.36 |
| dense | -50 | 59344 | 36218 | 288.13 | 5984.51 | 1882.08 | 77.14 | 96.35 | 3252.19 | 70.95 |
| sparse | 0 | 494 | 301 | 124.09 | 6501.62 | 1421.31 | 25.34 | 34.82 | 1670.11 | 0.70 |
| sparse | 50 | 494 | 301 | 137.38 | 5833.09 | 1843.73 | 26.40 | 24.92 | 2108.54 | 0.63 |
| sparse | -50 | 494 | 301 | 135.81 | 5875.01 | 1824.15 | 29.75 | 39.36 | 2064.35 | 0.73 |
| large | 0 | 1502 | 1234 | 136.98 | 6440.55 | 1327.34 | 28.61 | 26.22 | 1581.45 | 2.04 |
| large | 50 | 1502 | 1234 | 138.00 | 5765.02 | 1778.41 | 26.17 | 32.35 | 2028.05 | 1.83 |
| large | -50 | 1502 | 1234 | 134.85 | 5774.91 | 1784.42 | 25.95 | 25.88 | 2033.41 | 1.89 |

### Integration checks on f02030de

The two modified integration units, [RuntimeLayer.cpp](../../../Runtime/src/RuntimeLayer.cpp) and [ViewportController.cpp](../../../Editor/src/Services/ViewportController.cpp), compiled in Debug. The check built their object targets only. The full Editor and player were not launched. Local artifacts are `m50_reg_wave0_0.log`, `m50_reg_wave0_1.log` and `m50_reg_wave0_2.log`.

```powershell
Invoke-KiteM50Checked ninja -C build -f build-Debug.ninja -j 4 Editor/CMakeFiles/KiteEditor.dir/Debug/src/Services/ViewportController.cpp.obj Runtime/CMakeFiles/KiteRuntimePlayer.dir/Debug/src/RuntimeLayer.cpp.obj
Invoke-KiteM50Checked cmake --build build --config Debug -j 4 --target KiteEngine KiteReflectionAndSerializationTests KiteM30QualityPresetTests KiteM51MaterialContractsAndImporterTests KiteM43WorldPartitionAndGridTests KiteM43InfiniteOpenWorldCPUTests KiteCookerLintTests KiteM44LiveVPAGAndLWCTests KiteM49TerrainContractsAndStagingTests KiteM51TessellationAndTerrainSyncTests KiteM44NaniteFoliageAndSplineTests
Invoke-KiteM50Checked ctest --test-dir build -C Debug -L cpu -j 8 --no-tests=error --output-on-failure -V -R '^(M43WorldPartitionAndGridTests|M43InfiniteOpenWorldCPUTests|KiteCookerLintTests|KiteM44LiveVPAGAndLWCTests|KiteM49TerrainContractsAndStagingTests|ReflectionAndSerializationTests|KiteM30QualityPresetTests|KiteM51MaterialContractsAndImporterTests|KiteM51TessellationAndTerrainSyncTests|KiteM44NaniteFoliageAndSplineTests)$'
```

All ten CPU regression cases passed in 30.49 s. M43-D1.3 took 767 ms, the ±50 km integration test reached D1.4, and the M44 spline and both M51 checks passed at the recorded M51 baseline.

**Decision.** Accept A0.2, A1.1 and A1.2. Wave 0 is complete. The next change is M50-COMMIT-07. GPU visibility, Release performance and compatibility with later M51 revisions remain unverified.
