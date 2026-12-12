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

## 2026-12-12 · Wave 1 · GPU visibility

The parent is `8955156e` on the isolated M50 checkout. The toolchain and hardware match Wave 0. Each row ran `Invoke-KiteM50Step <number>` from [the plan](PLAN.md#implementation-commits), including the architecture check. Times are CTest seconds for suite B in Debug CPU and Release GPU. Both backends requested native hardware with validation and no backend substitution. The two GPU tests ran serially. Raw logs live under the ignored worktree `build/`. The fixture column records the Git blob for `Tests/src/Test_M50GPUInstancePreCull.cpp`.

| Step | Parent | Commit | Fixture | CPU | D3D12 | Vulkan | Log |
|---|---|---|---|---:|---:|---:|---|
| 07 | 8955156e | 840067c1 | e9f58c3d15ec | 0.15 | — | — | m50_step7.log |
| 08 | 840067c1 | f3c98cb9 | 6ceb1af4c654 | 0.15 | 3.56 | 3.33 | m50_step8a.log |
| 09 | f3c98cb9 | d76ee238 | 1b34759be56c | 0.15 | 5.16 | 7.77 | m50_step9a.log |
| 10 | d76ee238 | 7af8f168 | 88124185ef91 | 0.21 | 6.16 | 9.15 | m50_step10.log |
| 11 | 7af8f168 | e1d657a6 | 7ac46ced66ce | 0.16 | 5.80 | 8.91 | m50_step11.log |
| 12 | e1d657a6 | 7c4899c7 | 3e8215aa15c2 | 0.21 | 4.63 | 6.09 | m50_step12.log |
| 13 | 7c4899c7 | c44684a5 | 41ee1594e307 | 0.05 | 3.69 | 3.69 | m50_step13.log |
| 14 | c44684a5 | fe888e37 | ea02bb0fcdf3 | 0.20 | 8.74 | 8.03 | m50_step14c.log |

### Checks and interpretation

- Run `python scripts/check_m50_cull_layout.py` with DXC from the Vulkan SDK. DXIL and SPIR-V report offsets 0, 4, 8, 12 and stride 16 at space8 t3 for indirect culling and t25 for both DAG strategies. No graphics root signatures changed. A single threshold edit transferred 16 bytes. Full upload, delta, reordering, neutral descriptors, slot retirement, removal and foliage produced the expected IDs on both APIs.
- Reversed 130-input discrete fixture with slot filtering and different material IDs. Both strategies emitted 44 matching draws. With all inputs rejected, the compacted path dispatched zero seed groups and the fused path dispatched three groups. Both emitted zero draws. The discrete fixture alone does not measure CBVH traversal cost.
- A previous-frame wall deferred 44 candidates. The current wall rejected all 44. Clearing the wall restored all 44 in that frame. One retest slot retained 43 excess candidates. A stale resolution or a camera cut retained all 44. Asynchronous samples for view 42, frames 1–10 and generations 101–110 reconciled. The test waits for the fence outside submission. The renderer polls completed tokens.
- Shadow cache assertions check conservative off-camera bounds, combined WPO and displacement and proxy replacement. The synthetic switch chose detail, proxy, detail before draw packing. IDs 101, 202, 101 each covered 1,568 pixels. The two 128 × 128 packed depth/ID buffers shared SHA-256 `7f6e51553bacb9b2c2b5981bc5811f031d5262c0044c337c6f2af03dd17caaf6`. This tests identical silhouettes and the motion-history reset, with fades disabled.
- Capacity cases 131,071 and 131,072 required one pass. The 131,073 case recovered one item. Forced budgets of 7 and 3 recovered 252 and 256 of 259 IDs. The fixture checks a second bounded GPU batch against original IDs. In the scene pass an unreserved group remains unhandled for forward rendering. These are different recovery mechanisms.


### Integration results

[Step 14](PLAN.md#batch-b2) ran the architecture check and 16 CTest cases. The seven M50 cases and nine M51 cases passed on the isolated baseline, including the four M51 GPU targets for parallax, fidelity, tessellation/terrain synchronization and the material scorecard. The dense, sparse and large CPU layouts took 32.65 s, 31.62 s and 38.64 s. All reported zero missed candidates and zero warmed grid heap allocations. No test skipped a backend. The D3D12 driver reported an options22 query warning and cold pipeline cache misses. No NRI errors occurred in the final runs. Recheck M51 after integrating its independent worktree.

- Each CDAG and CBVH test used two material slots on the same instance, plus a second, rejected instance. For each strategy two successful root writes produced two distinct clusters and the expected pair of materials. Replaying just the rejected inputs produced zero roots and zero draws. The foliage test now also lends a cached batch's slot to a mesh, then returns it to the same batch.
- The programmable queue test first wrote 131,072 cutout records, then 65,535 and 65,537. Indirect dimensions were 64 × 2,048, 65,535 × 1 and 64 × 1,025. All 63 padding entries in the final row contained the invalid marker. The finalize, software, programmable and tessellation compute shaders compiled for DXIL and SPIR-V.
- The additional Release regressions ran under the watchdog on the build with the row split, before the neutral-binding optimization. `KiteM26RasterAndCullTests` passed on both backends with 100% coverage agreement and no holes for hardware, software or mixed raster. `KiteM29VSMTests` passed the 256-page pressure test and reported 1,538 surviving clusters in the sphere fixture on each API. `KiteM44LiveVPAGAndLWCTests_GPU` passed live page streaming, the >65K cluster test and the origin jump with 50.1755 dB at 100 km. Logs are `m50_m26gpu.log`, `m50_m29gpu.log` and `m50_m44gpu.log`.

### Real-frame checks

The [renderer fixture](../../../Tests/src/Test_M50GPUInstancePreCull.cpp) uses the same placement, a physical occluding wall, the indexed visibility route, bindless materials and clustered lighting at 1920 × 1080. It uses the deterministic minimal test preset with automatic exposure, tone mapping and temporal filtering off. Both APIs submitted 100,000 visible candidates. In the rejection layout CPU filtering left 30,001 DAG inputs including the wall. The delayed GPU sample reconciled 25,000 hidden, 5,001 drawn and zero capacity fallback. Removing the wall recovered all 25,000 objects. The very first image was byte-identical to the settled image on each backend. The detail → proxy → detail switch produced zero velocity, invalidated history and positive depth at the center sample on both handoffs.

Cross-API normalized RGB PSNR was 109.08 dB for the all-visible frame and 108.29 dB for the wall frame. Both exceed 45 dB. The GPU feed matched depth and original IDs at every pixel across strategies and backends. The archive includes four raw RGBA8 frames, depth planes as float32 and original IDs as uint32, all row-major with zero reserved for the background. The test logs contain five validation frames per layout. Their final reported GPU times were 51.02 / 38.26 ms for D3D12 and 36.62 / 33.67 ms for Vulkan (visible / wall). These short validation runs are unsuitable for a 60 Hz claim.


### Measurement setup

The [GPU fixture](../../../Tests/src/Test_M50GPUInstancePreCull.cpp) places 400 × 250 identical single-submesh instances. Every 20 consecutive inputs in the rejection layout contain one survivor, five beyond the configured distance, five below the minimum projected size, four outside the frustum and five behind the same left-side wall. The all-visible grid uses the full viewport. Both use a 60° vertical field of view, 0.1–300 m reversed-Z projection, a fixed camera and 1920 × 1080 output. No random input or presentation is involved.

The isolated GPU feed starts with the stream uploaded and both depth pyramids populated. The simulation, CPU scene extraction, initial stream upload, pyramid construction, material shading, final host readback and presentation are outside the timestamps. `phase1_ms` measures selector clear, input reads, seeding, optional compaction, indirect transitions, traversal and finalize. `visibility_ms` also includes both cluster phases, lookup-driven software raster, the retest of deferred instances and the associated barriers. Raster uses a fixed dispatch count derived from the independent oracle for each layout. The test verifies both hardware counts and all original IDs. Each fixed-wall trial must yield zero second-phase draws. The 100K feed requires no capacity fallback. Each slot holds 1,600,000 B of culling metadata. The trace reports reserved capacity. Only edits require delta copies after the initial upload.

- Mode 0 bypasses M50 instance policy and history. It still frustum-tests seeds and runs both downstream cluster passes. For the rejection layout it selects 80,000, defers 25,000 at cluster level and rasterizes 55,000.
- Mode 1 fuses rejection with seed generation. Mode 2 compacts a stable list and dispatches indirectly. Each selects and rasterizes 5,000 in the rejection layout. The 25,000 occluded instances are resolved before any draw enters the final selection. All modes select and rasterize 100,000 in the visible layout.
- CPU-synchronized readback is confined to the fixture. Validation checks 24 rotating samples per layout and mode after three warmups. The unvalidated run records all 120 warmups and three consecutive blocks of 1,000 samples per layout and mode. P95 and p99 are nearest ranks. Noise is the larger median absolute deviation of the two matched samples. Each block must pass separately. The comparison is specific to these stages. A High preset traversal and frame presentation remain release checks.

Hardware for the visibility run was an i5-13400 with 16 GiB RAM, RTX 3070 8 GiB and driver 32.0.16.1088, Windows 11 Pro build 26300, local NVMe storage (Samsung 970 EVO Plus and MSI M450). The [first complete downstream run](evidence/wave1/before-row-split.zip) used Release executable SHA-256 `fad7fe6e618681393566b3636763eeeca01f41df8393e2ec31f4eef9550f1f94`, engine DLL `a180979f0f68ac4469eb8cfd2fbe38dab089c8951ed2c1ad8bb29d07f362112d`. All three trials on each API passed the visibility-stage thresholds on this build. The separate scene-frame, large-queue and capacity-growth fixes followed this run. The GPU feed allocates the full budget before declaration and does not resize the cluster culler.

### Diagnostics retained

The [exploratory traces](evidence/wave1/exploratory/) used validation and direct raster without downstream cluster tests. Those 24 samples showed slower rejection despite 16× fewer selected clusters. Fused and compacted strategies agreed within each API, but the 1080p masks differed by 14 visible-layout pixels and three rejection-layout pixels across APIs. These timings do not measure the planned comparison. The revised setup keeps the same objects, budgets and thresholds, runs the downstream culler and uses precise raster coordinates before subpixel rounding. Packed draw indices vary with emission order, so the test compares original instance IDs at every pixel.

The first downstream run exposed an unordered-access layout on the last Hi-Z mip in the bypass case. The builder now declares a final read of all levels. A stale D3D12 phase-one readback then showed a previous count of 100,000 while phase two reported 25,000 occlusions. An explicit compute-write to copy barrier orders test readback across both phases. The standalone and live runs exercise different ownership paths. Growing a live culler after graph declaration replaced the Hi-Z constant buffers and caused an undeclared resource at `VisHiZMax0`. The culler now preserves the capacity-independent Hi-Z pass for the current device generation.


The [next run](evidence/wave1/row-split.zip) included the large-queue and Hi-Z fixes. Its executable SHA-256 was `d2d874416c262bbf21397857aec080bb725316fa183c6971307851d4462ba5b4` and its DLL was `3d6edb2291af5eb9da4dee65cfe00e804c28a00fc90bbd31398c3007c26e361a`. D3D12 visible trial 1 **failed** the 5% limit. P95 rose from 22.5863 to 23.7341 ms (+5.08%). The other five visible trials ranged from +0.23% to +1.33%. All rejection trials reduced selections 16× and beat the noise estimate. The image comparisons passed. The timing check still returns a failure for this archive.

The final build keeps the ring data and lease synchronized but binds a neutral record when the entire slice opts out. This avoids reading a per-instance policy buffer for the visible grid. Frustum, history, current-depth retest and cluster checks remain enabled. A zero size inherits the global setting and still needs the full binding. The comparison repeats both layouts with the original thresholds and all outliers. The timing spread between runs precludes attributing every difference to the binding change.

Final Release executable SHA-256 `8e8423d6b0abd9fd02248bb38cb74e063d07ad4a1f14c768e4d599891b1dd14b` and engine DLL SHA-256 `eb2c1b1ade48ac8d617c3ea02e777837939c96d21a93d9c612b0253d74871810`.

### GPU comparison

All values are in milliseconds except the percentage change. The first three numbers in each row are p95 for the bypass, fused and compacted paths. The last two columns show the median gain from using fused and the larger of the two median absolute deviations. The gain must exceed this noise estimate on the rejection layout.

| API | Layout | Trial | Bypass | Fused | Compact | Fused p95 change | Median gain | Noise |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| D3D12 | visible | 1 | 16.2253 | 16.0358 | 23.2243 | -1.17% | -0.0011 | 0.6185 |
| D3D12 | visible | 2 | 15.3324 | 15.5873 | 21.2265 | +1.66% | -0.0051 | 0.5478 |
| D3D12 | visible | 3 | 16.1229 | 16.0236 | 22.2781 | -0.62% | 0.0400 | 0.5919 |
| D3D12 | reject | 1 | 15.7297 | 10.1233 | 9.5918 | -35.64% | 5.0437 | 0.5534 |
| D3D12 | reject | 2 | 15.3743 | 10.1181 | 9.5437 | -34.19% | 5.0857 | 0.4951 |
| D3D12 | reject | 3 | 15.9396 | 10.1786 | 9.7290 | -36.14% | 5.1220 | 0.5689 |
| Vulkan | visible | 1 | 21.1313 | 21.4876 | 30.4691 | +1.69% | 0.0461 | 0.9411 |
| Vulkan | visible | 2 | 23.1168 | 23.8684 | 33.7050 | +3.25% | 0.1207 | 2.4832 |
| Vulkan | visible | 3 | 16.3594 | 16.1167 | 23.0676 | -1.48% | -0.0373 | 0.5689 |
| Vulkan | reject | 1 | 13.5363 | 8.6548 | 8.1777 | -36.06% | 4.7472 | 0.4157 |
| Vulkan | reject | 2 | 13.8834 | 8.8085 | 8.1705 | -36.55% | 4.7247 | 0.4557 |
| Vulkan | reject | 3 | 15.4542 | 9.7280 | 9.0870 | -37.05% | 4.8773 | 0.5227 |

### Reproducing the final checks

The [Wave 1 archive](evidence/wave1/visibility.zip) contains the CTest results for M50 and M51, validation and performance CSVs, the four renderer captures, depth and ID buffers for both strategies on both APIs, plus the frame and benchmark summaries. The ZIP SHA-256 is `40ce4d0d2d2b7a66f7dacb96031b57e6ea075847433584e82cc75a712c538f23`. Use the PowerShell helper in [PLAN.md](PLAN.md) from the repository root. Both commands operate on the archive without a GPU. Use `--benchmark --traces-only` for either earlier timing archive.

```powershell
$archive = 'docs/milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave1/visibility.zip'
Invoke-KiteM50Checked python scripts/report_m50_visibility.py --root $archive --frames
Invoke-KiteM50Checked python scripts/report_m50_visibility.py --root $archive --benchmark --frames
```

### Scope of the decision

The fused strategy is the scene default. It reduced selections from 80,000 to 5,000 and lowered visibility p95 by 34.19–37.05% on the rejection layout. Its worst visible-layout increase was 1.66% on D3D12 and 3.25% on Vulkan. Compaction was faster on the rejection layout but exceeded the 5% visible-layout cap in every trial. Both paths remain exercised. Fades are disabled, so representation changes publish one owner in a frame. This milestone has no production proxy generation or live partition handoff yet. Independent shadow-distance and shadow-texel policies beyond the conservative caster path, full-scene shadow and probe reference masks, a complete High-preset frame-pacing comparison, and performance on the merged M51 revision remain open for release. No claim about 60 Hz or the 1M traversal follows from these results.

**Decision.** Accept suite B for the Wave 1 GPU visibility scope. Wave 2 starts at M50-COMMIT-15. The partition scheduler and live world lifecycle have not started on this branch.

## Wave 2 verification

**2026-12-12 · M50-COMMIT-15 through 24.** [Machine-readable results](evidence/wave2/verification.json) include the commit, architecture check and CTest timings for each step. The two exports include receipt hashes, process exit codes and player output. The missing-package case expects exit 1. Reproduce with the PowerShell definitions in [PLAN.md](PLAN.md), then run `Invoke-KiteM50Step 24`. This builds the Debug targets, runs suite C and the M43 regression, builds Release and exports the grid in a new directory.

### Live streaming checks

- **15.** A 2,000-cell synthetic world exercises priority, stable ties, overlapping discovery, multi-owner pins, shared dependency reservations, pressure and idempotent release. Two 200-byte records plus a shared 50-byte dependency consume exactly 450 logical bytes.
- **16.** The injected dispatcher reorders and duplicates completions. Tests check cancellation, stale jobs after a new epoch, shutdown, invalid records and bounded transient retries. Worker parsing carries original component blocks without creating live entities.
- **17.** A two-entity hierarchy with the smaller ID on the child publishes together under a two-spawn budget. The next group waits. Tests distinguish simulation readiness from a delayed render receipt, force duplicate UUIDs and registration failures and shut down mid-activation. Each acquired test receipt has a matching release.
- **18.** A moving source retains support through a destination timeout. A subsequent request succeeds and a soft UUID reference becomes unresolved after retirement. The fixture uses the source API for vehicle movement. It does not drive a vehicle physics simulation.
- **19.** A persistent actor transfers to the second cell at x = 262.5 m, a destroyed item stays absent, and a resettable tag reverts. The test evicts both cells before saving. Cancellation, a stale writer and an invalid storage destination preserve the previous generation. An incompatible base revision fails before activation.
- **20.** Both container readers round-trip their payloads. Tests distinguish schema versions, reject truncated or corrupt cells and retain the previous valid output. The M43 grid and legacy payload regression also runs.
- **21.** Reversed enumeration produces byte-identical manifests and cells. Cases include a negative owner coordinate, the exact 256 m boundary, a child and a prefab spanning tiles, a promoted hard link, missing targets, a missing required plugin, a recognized provider promoted to the root, duplicate UUIDs and different worlds at the same coordinates. Changing a single cell preserves the other cell's bytes.
- **22.** A standalone Release executable reads 25 store-only cells from KTPK v2. Both D3D12 and Vulkan launch with backend fallback disabled. No loose scene or cell files are available. Mount checks store mode, size, required dependency entries and root ownership. Cell reads verify identities, content revision, hashes and bounds. Destination pins and external pins occupy independent namespaces. Retiring a group detaches independently owned children before destroying its hierarchy.
- **23.** The Cooker publishes a two-cell package, stages a changed three-cell revision and receives cancellation at receipt creation. Package and receipt hashes stay unchanged. Strict VFS loads the earlier root and payloads. Additional tests cover corrupt cell identities, half-budget pressure, stale handles, independent children, pin collisions, primary camera fallback, director precedence and mandatory versus optional sections. The region fixture starts and stops a disposable Play scene, verifies failed saves and external conflicts, checks the unseen record and a visible passive section byte for byte after Save As and undoes the edit.
- **24.** Two simulated laps with delayed render receipts hold the old support until the new generation is accepted. Every step checks live UUIDs and receipt counts. A second simultaneous anchor is added and removed. All 52 acquired receipts are released. A timed-out jump keeps the last supported cell. The separate player fixture visits 25 cells in alternating directions for 16 passes on D3D12, then saves generation 1. A new Vulkan process restores that generation and repeats the route. The fixture alternates layers 4 and 5 and includes an unavailable optional extension. An independent check recomputes the save checksum, compares all 25 entity-to-cell assignments with the grid, checks the extension and persisted tag, and requires an unchanged journal after restore. Each of the 800 visits checks the expected UUID, a live collision handle, one ECS entity and one physics body. Both processes move the source outside the grid and check that entity count, physics body count and reserved bytes reach zero.

### Packaged renderer findings

The first launch stopped on four missing ForwardOpaque Pixel Depth Offset variants. After prewarming those variants, the player launched but reported missing VSM wave-operation shader keys and a visualization shader target mismatch. The Cooker now includes the wave variants, the visualization pass inherits the RHI target used by the Cooker, and the world export check rejects any reported prewarmed shader miss even when the player exits successfully. The export fixture reuses verified content-addressed shader artifacts through a dedicated derived cache. The final export contained 993 entries and 839 prewarmed shaders. Neither backend reported a missing shader. On the RTX 3070 the NRI device query for D3D12 options22 returned 0x80070057. Startup, the five-frame check and the traversal all passed on that backend. The generic cook-manifest field of the receipt is empty for this fixture. Package integrity and the world-specific manifest are checked separately.

Step 22 was run while the Step 23 CPU fixtures were in development. Step 23 was run against the final Step 22 engine sources. Step 24 reran the full CPU suite, legacy regression and packaged case on the combined changes.

### Remaining release evidence

The packaged route consists of discrete requests with static colliders. Shared terrain and foliage resources, concurrent anchors in the packaged player, the 30 m/s continuous route, full 1M workload, GPU residency, percentile frame budgets and production HLOD coverage remain open. Planner reservations use supplied estimates. The current builder uses member positions and conservative promotion of unsupported dependencies. Bounds from full geometry, transitive dependency costs, mandatory plugin resolution and unloading, streaming of all navigation, audio and script state, and partial editing through the interactive Editor need further integration checks. Save capture serializes scene records and assumes one writer per slot. Invalid storage and cancellation were injected without exhausting the system disk. Performance and compatibility on the merged M51 revision remain unverified.

**Decision.** Accept suite C for the exercised hierarchy, journal, region and packaged grid fixtures. Keep the outstanding integration and release gates in the plan. Wave 3 starts at M50-COMMIT-25.

## Wave 3 implementation and measured results

**12 December 2026 · Release on hold.** The [per-step record](evidence/wave3/verification.json) contains the Git identities, exact CTest names, elapsed seconds and log hashes. The commands below use the [plan functions](PLAN.md#per-commit-verification) on Windows x64. Each step used the 120-second inactivity watchdog, Debug builds and CPU tests with eight jobs, and serial Release GPU validation where registered. GPU validation is separate from the six timing trials.

| M50-COMMIT | Revision | Direct prerequisite revisions | Command | Observed result |
|---|---|---|---|---|
| 25 | `c02a26bf` | `fe888e37`, `f08e5d9b` | `Invoke-KiteM50Step 25` | D CPU passed for typed static coverage, invalid payloads, winding and deterministic geometry. |
| 26 | `8c29d636` | `c02a26bf` | `Invoke-KiteM50Step 26` | D CPU and two GPU cases passed for atlases, texture mips, cache and appearance. |
| 27 | `f706eeee` | `8c29d636` | `Invoke-KiteM50Step 27` | 19 cases passed. After interruption following D, the remaining A, B and M51 suite commands resumed in a separate log. |
| 28 | `50797039` | `f706eeee` | `Invoke-KiteM50Step 28` | Three D cases and the Release Editor probe passed. A dedicated owner thread fixed the Debug preview's scheduler-boundary rejection. |
| 29 | `7fa8cdec` | `50797039` | `Invoke-KiteM50Step 29` | 22 cases passed, including M43 W004–W006, CookerLint H001–H004, the M50 suites selected by the plan and the baseline M51 tests. |
| 30 | `7b1100ff` | `7fa8cdec` | `Invoke-KiteM50Step 30` | D CPU and both backend cases, Editor and all 12 expected process outcomes in the detached export passed. |
| 31 · measurement only | `c6523b29` | `7b1100ff` | [Six Release CLI invocations](PLAN.md#commands-to-support-during-implementation) and `python scripts/report_m50_world.py <scorecard-directory>` | All six datasets were complete. All six failed frame and streaming limits. |

### Scope of the implementation

- Tier 0 SHLD uses a separate KTDC domain, double-precision cell origin, sorted UUID and submesh coverage, simplified geometry and three mipmapped atlas products. The authored path accepts a bounded subset of immutable single meshes with solid opaque color. Tier 1 and fading remain disabled. Cache hits reuse the cooked products. Geometry preparation can still run on a cache hit.
- A submitted render snapshot advances the selected representation. A stale or dropped snapshot cannot advance the current generation. Partial coverage or mismatched view masks keep detail. This implementation loads the proxy with its cell. Fully independent far-field loading, exhaustive GPU-ready receipts for detail, and arbitrary graph material baking remain open.
- The [Editor probe](evidence/wave3/editor.csv) verified a two-cell preview with load, pin, unload, layer protection, source demand, wrong-generation isolation, undo, redo, cancellation, build failure, stale input and byte-identical products against the headless builder. The separate authoring and preview scenes keep transient eviction out of source serialization. The interactive walkthrough still requires review.
- The [package inventory](evidence/wave3/world-inventory.json) covers 26 cells, one SHLD, three atlas textures and the manifest. Both players rendered two members, one proxy and two members again. Deliberately damaged copies exercised successful detail fallback followed by a verification error for a missing proxy, and rejection of a corrupt mandatory cell. The script restored and rehashed the package. D3D12 saved after 400 visits and Vulkan restored in a new process for another 400. See the [process receipts](evidence/wave3/packaged-player.json).
- The first timing attempt exceeded the Windows file path limit before measurement. `c6523b29` shortened only the fixture's physical object paths. The [scorecard](../../reviews/M50_OPEN_WORLD_SCORECARD.md), [run manifest](evidence/wave3/traversal.json) and [raw data](evidence/wave3/traversal.zip) record the subsequent trials. The [release review](../../reviews/M50_CLOSURE_REPORT.md) tracks open evidence. This branch has not integrated the concurrent M51 worktree.

### Integrated release check

- `840566c0` archived the first six timing results. The first `Invoke-KiteM50Step 31` attempt failed linking the M49 CPU checks. Commit `54f309b4` added the existing source to its test target. The next Debug build and 89 CPU tests passed. The GPU run stopped during test 14 after five completed processes. One process logged a device loss and another failed the Vulkan subpixel comparison. The latter passed in isolation. All eleven M50 tests passed in each configuration when the remaining M50 cases ran separately.
- A regression test reproduced a scene-wide hierarchy rebuild when publishing two small groups next to 256 unrelated entities. Commit `2c5c2934` refreshes each new hierarchy before registration, propagates inherited visibility from its root and avoids proxy ownership lookups on excluded meshes. The test verifies child-first UUID ordering, inherited visibility, scale inheritance, immediate transform values, fixed-phase parity and retirement without rebuilding the forest. A distant source triggers eviction. An empty source list alone retains resident cells.
- On `2c5c2934`, the four M50 targets built for Debug and Release. Each configuration passed seven CPU and four serial GPU cases. Debug M43 world partition and grid, Release Editor automation and architecture checks passed. M26 raster passed. The M26 contract test again logged `0x887A0005` and `RHI DEVICE_LOST` despite a successful process exit. See the [integration record](evidence/wave3/integration.json). The release helper now rejects graphics errors and retains completed, over-budget trials for analysis. Replays of the Editor, GPU, device loss, budget and unrelated failure logs verified the helper.
- The [second measurement set](evidence/wave3/traversal-local.json) and [frame archive](evidence/wave3/traversal-local.zip) use the same camera, profile and cell hashes as the first set. The median pump p99 fell from 4.78 to 2.68 ms. The median frame p95 rose from 28.00 to 29.85 ms. No measured trial met all budgets. Each drained to zero live entities and reserved planner bytes. The full regression matrix, production coverage and reviewed walkthrough remain open.
- The fresh Release `world_partition` export on `2c5c2934` passed all 12 process checks, including both handoffs, the damaged atlas and cell, 400 save visits and 400 restore visits. Comparing both KTPK directories and stored payload hashes found 997 unchanged entries out of 998. Only `Project.kiteproj` differed. The frozen project text matched after excluding `RuntimeSnapshot`. All 31 world entries and the saved journal matched. See the [integration record](evidence/wave3/integration.json) for sizes, checksums and fault receipts.
