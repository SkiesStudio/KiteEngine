# M52 Wave 3 · Frame cost recovery, preset budgets and evidence

**2026-12-13 · PERFORMANCE GATES PASS (Promotion HOLD pending Wave 2 visual sign-off)** · [Plan](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/PLAN.md) · [Frozen gates](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/ARCHITECTURE.md#5-performance-and-release-decisions) · [Machine-readable evidence](M52_WAVE3_EVIDENCE.json)

Wave 3 (`R13`–`R16`) resolves the two primary bottlenecks isolated in [Wave 0](M52_WAVE0.md): static asset-preview UI/disk overhead in `ImGuiRender` and serial micro-triangle tessellation bottlenecks in `VisBufferSWRaster`. All §5 numerical performance, static-preview delta, Debug regression, and heavy displacement budgets pass on both D3D12 and Vulkan (`0` validation errors, `0` leaks). Promotion remains `HOLD` only for manual/art visual sign-off carried over from [Wave 2](M52_WAVE2.md).

## 1. Delivered checkpoints (`R13`–`R16`)

- **`R13` (`d31722b3`)**: Eliminated per-frame filesystem checks and allocations in static asset preview / inspector (`AssetPreviewPanel`, `AssetInspector`, `AssetThumbnailManager`, `MaterialInspectorControls`), guarded redundant `FromDevice` queries, added collapsed early-out, and instrumented `RenderWorker::MainView`, `RenderWorker::PostRender`, and `Editor::PresentSwapChain`.
- **`R14` (`06873d92`)**: Bounded POM and height self-shadow traces by projected pixel footprint (`< 0.25 px` skip, `ceil(projPx * 2)` ray step clamp, `dot(N, L) <= 0` shadow skip, `< 0.35 px` `1..4` shadow taps) with `heightScale <= 1e-5` zero-relief fast paths across `SurfaceParallaxCommon.hlsli`, `VisMaterialEvaluate.hlsl`, `ForwardPBR.hlsl`, and `TerrainHeightfieldVis.hlsl`; added `M52POMBudgetTests_GPU`.
- **`R15` (`fae41179`)**: Replaced single-thread-per-base-triangle `CSVisBufferTessellateDice` with cooperative 128-thread micro-triangle dicing + scanline-parallel large-triangle batch rasterization (`KITE_TESS_UNIFORM_MATERIAL` uniform indexing, `4`-triangle chunks for small discrete tessellated meshes), added per-view negative-scale-safe distance hysteresis + `CameraCut` reset (`FlagsAndArena.z` fade cutoff, `TimeParams.w` resolve fade packing), suppressed double displacement (`pomHandoff = saturate(1 - tessFadeWeight)`), calibrated `Low`/`Medium`/`High`/`Ultra` tessellation budgets in `RenderQualityPreset`, and added `M52TessellationBudgetTests_GPU`.
- **`R16` (this report commit)**: Added opt-in `--preset low|medium|high|ultra` flag to `Test_M51MaterialScorecard.cpp`, ran the complete Wave 3 timing & geometry matrix on D3D12 and Vulkan against Wave 0 baselines, and archived raw traces under `../KiteEngine-Evidence/M52/Wave3/M52_WAVE3_RAW.zip` (`sha256: fc298e703620b5db3dca70faa75e2b8a42268a823a73749558e83bba4f7f1097`).

## 2. Four-baseline comparison (Light fixture + historical checkouts)

All Wave 3 Release timing runs use `120` warm-up + `1,000` timed frames per trial (`3` interleaved trials per mode), VSync off, engine cap default, and shared warmed shader/PSO cache. Historical `pre`, `main`, and `M50/integrated` columns carry over the smoothed `log_perf` snapshot cadence from [Wave 0](M52_WAVE0.md); M51 closure `97ea4d23` remains `NOT RUN`.

| Checkout / series | Config | RHI | Track | Median / Wall p50 (ms) | Worst p95 (ms) | GPU p50 (ms) | Source |
|---|---|---|---|---:|---:|---:|---|
| Pre-M51 `c2704ab1` | Debug | D3D12 | Idle (16 snapshots) | 24.99 | — | 5.20 | Wave 0 `log_perf` |
| Mainline `c0b50b75` | Debug | D3D12 | Idle (16 snapshots) | 23.53 | — | 4.665 | Wave 0 `log_perf` |
| Mainline `c0b50b75` | Release | D3D12 | Idle (51 snapshots) | 3.16 | — | 1.40 | Wave 0 `log_perf` |
| M51 closure `97ea4d23` | Release / Debug | — | — | `NOT RUN` | `NOT RUN` | `NOT RUN` | Unmeasured pinned revision |
| Wave 0 `bf8b840b/a3efa81d` | Release (Default queues) | D3D12 | Idle (`closed`) | 3.750 | 5.438 | 2.535 | Interleaved 3×1000 |
| **Wave 3 `fae41179`** | **Release (Default queues)** | **D3D12** | **Idle (`closed`)** | **3.723** | **4.743** | **2.647** | Interleaved 3×1000 (`PASS <= 5.56 / 6.94`) |
| Wave 0 `bf8b840b/a3efa81d` | Release (Default queues) | D3D12 | Orbit (`closed`) | 4.188 | 5.324 | 2.687 | 3×1000 |
| **Wave 3 `fae41179`** | **Release (Default queues)** | **D3D12** | **Orbit (`closed`)** | **3.852** | **4.975** | **2.697** | 3×1000 (`PASS <= 5.56 / 6.94`) |
| Wave 0 `bf8b840b/a3efa81d` | Release (Default queues) | Vulkan | Idle (`closed`) | 3.375 | 4.516 | 2.399 | Interleaved 3×1000 |
| **Wave 3 `fae41179`** | **Release (Default queues)** | **Vulkan** | **Idle (`closed`)** | **3.245** | **4.551** | **2.482** | Interleaved 3×1000 (`PASS <= 5.56 / 6.94`) |
| Wave 0 `bf8b840b/a3efa81d` | Release (Default queues) | Vulkan | Orbit (`closed`) | 3.727 | 4.731 | 2.557 | 3×1000 |
| **Wave 3 `fae41179`** | **Release (Default queues)** | **Vulkan** | **Orbit (`closed`)** | **3.058** | **3.638** | **2.349** | 3×1000 (`PASS <= 5.56 / 6.94`) |
| Wave 0 `bf8b840b/a3efa81d` | Debug (Default queues) | D3D12 | Idle (300 f) | 26.253 | 32.143 | 13.918 | Single 300-frame capture |
| **Wave 3 `fae41179`** | **Debug (Default queues)** | **D3D12** | **Idle (300 f)** | **22.567** | **24.735** | **13.529** | `-14.0%` vs Wave 0 (`PASS <= +10%`) |
| Wave 0 `bf8b840b/a3efa81d` | Debug (Default queues) | Vulkan | Idle (300 f) | 25.039 | 30.625 | 13.274 | Single 300-frame capture |
| **Wave 3 `fae41179`** | **Debug (Default queues)** | **Vulkan** | **Idle (300 f)** | **22.626** | **25.246** | **13.339** | `-9.6%` vs Wave 0 (`PASS <= +10%`) |

### Debug 300-frame worker / present scope attribution (`fae41179`)

| RHI | Wall p50 | `WaitForRenderSlot` p50 (calls) | `RenderWorker::MainView` p50 | `RenderWorker::PostRender` p50 | `Editor::PresentSwapChain` p50 | `ImGuiRender` p50 | Errors |
|---|---:|---:|---:|---:|---:|---:|---|
| D3D12 | 22.567 | 18.864 (294/300) | 22.115 | 0.543 | 0.527 | 1.713 | `[]` |
| Vulkan | 22.626 | 18.756 (293/300) | 22.339 | 0.393 | 0.377 | 1.820 | `[]` |

## 3. Asset Preview panel impact (Interleaved 3×1000 Release idle)

Each trial ran 1,000 timed frames in cyclic order (`closed`/`static`/`active`) with separate offscreen preview GPU queries (`previews.csv`). All `static` and `closed` runs emitted `0` preview GPU draws, `0` PSO creations, and `0` shader compiles.

| RHI | Closed wall p50 / p95 | Static wall p50 / p95 | Static − Closed Δ p50 / Δ p95 | Wave 0 Δ p95 | ImGuiRender p50 (Closed → Static) | Active wall p50 / p95 (diagnostic) | Active preview GPU p50 / p95 |
|---|---:|---:|---:|---:|---:|---:|---:|
| D3D12 | 3.723 / 4.743 | 3.699 / 4.824 | −0.024 / **+0.080** | −0.179 | 0.388 → 0.472 | 13.188 / 15.561 | 0.845 / 1.294 |
| Vulkan | 3.245 / 4.551 | 3.348 / 4.473 | +0.103 / **−0.078** | **+0.895 (FAIL)** | 0.387 → 0.496 | 12.151 / 14.626 | 1.468 / 2.236 |

- **Gate (`<= +0.250 ms` p95)**: **PASS** on D3D12 (`+0.080 ms`) and Vulkan (`−0.078 ms`), resolving the Wave 0 Vulkan regression (`+0.895 ms`).

## 4. Heavy Scorecard (`1280×720`, serial, Tessellation On vs Off)

Both `Tess On` and `Tess Off` use `--serial --frames 1000 --no-validation` aggregated across 3 trials. Parallel cooperative tessellation (`R15`) eliminates the Wave 0 `VisBufferSWRaster` stall (`18.817` / `17.870 ms` → `1.449` / `1.313 ms`), bringing total `Tess On` wall time within `< 0.03 ms` of `Tess Off` while preserving identical surface displacement.

| Wave / Config | RHI | Tessellation | Wall p50 / p95 / p99 (ms) | GPU p50 / p95 / p99 (ms) | `VisBufferSWRaster` p50 (ms) | Errors / Leaks |
|---|---|---|---:|---:|---:|---|
| Wave 0 `bf8b840b` | D3D12 | On | 20.797 / 23.096 / 24.180 | 20.742 / 21.685 / 22.056 | 18.817 | 0 / 0 |
| **Wave 3 `fae41179`** | **D3D12** | **On** | **3.863 / 4.616 / 5.048** | **3.295 / 4.163 / 4.390** | **1.449** | **0 / 0** |
| **Wave 3 `fae41179`** | **D3D12** | **Off (`--control-no-tess`)** | **3.839 / 4.671 / 5.002** | **1.812 / 2.572 / 2.824** | **0.035** | **0 / 0** |
| Wave 0 `bf8b840b` | Vulkan | On | 19.465 / 21.398 / 22.269 | 19.391 / 20.341 / 20.708 | 17.870 | 0 / 0 |
| **Wave 3 `fae41179`** | **Vulkan** | **On** | **2.911 / 3.501 / 4.256** | **2.768 / 3.441 / 3.707** | **1.313** | **0 / 0** |
| **Wave 3 `fae41179`** | **Vulkan** | **Off (`--control-no-tess`)** | **2.887 / 3.432 / 3.849** | **1.410 / 1.907 / 2.151** | **0.016** | **0 / 0** |

### Geometry & validation proof (`--frames 24`, validation ON, `m52_wave1_geometry.py`)

- **D3D12** (`24` frames): wall p50 `8.841 ms`, GPU p50 `3.278 ms`, `0` validation errors; `scene` (`65,287` depth delta / `1,006` silhouette overlap), `terrain` (`632,432` / `164`), `red`/`graph/red` (`71,922` / `12,146`), `atlas/red` (`634,510` / `1,975`), `packed` (`71,924` / `12,153`), and `0` unexpected depth shifts on `alpha`/`legacy` controls.
- **Vulkan** (`24` frames): wall p50 `7.309 ms`, GPU p50 `2.978 ms`, `0` validation errors; exact matching depth/coverage proof across all 10 captures (`65,287`, `632,432`, `71,922`, `634,510`, `71,924`).

## 5. Quality Preset Cost breakdown (`--preset low|medium|high|ultra`, `1280×720`, 1000 frames)

Each preset applies `ApplyRenderQualityPreset(settings, preset, false)` (keeping `VisibilityIndexed`, `BindlessMaterials`, and `--serial`) without RT. `High` and `Ultra` enable full tier features (`VSM` 4/6 clipmaps, `GTAO`, `SSR`, `VolumetricFog`, `Bloom`, `TAA`) which dominate total frame time (`VSMClusterCull` + `VSMShadowRaster` ≈ `5.2–6.5 ms`) beyond bare material/tessellation cost (`VisBufferSWRaster` + `VisMaterialEvaluate` ≈ `1.5–2.5 ms`). **Residual fallback**: any scene hitting the `Medium`/`High` `VisBufferSWRaster` envelope can step down to `Medium` (disables VSM) or `Low` (disables Nanite tessellation and falls back cleanly through `POM` → normal maps via `R14`/`R15` hysteresis).

| Preset | Key tier settings (`Tess`, `TargetEdgePx / MaxSubdiv / FadeEnd`, `VSM`, `RenderScale`) | D3D12 Wall p50 / p95 (ms) | D3D12 GPU p50 (`SWRast` / `MatEval`) | Vulkan Wall p50 / p95 (ms) | Vulkan GPU p50 (`SWRast` / `MatEval`) | Errors |
|---|---|---:|---:|---:|---:|---|
| `low` | Tess Off, VSM Off, FXAA, `0.75×` | 3.745 / 4.273 | 1.105 (0.026 / 0.289) | 3.061 / 3.581 | 0.961 (0.014 / 0.215) | `[]` |
| `medium` | Tess On (`4.0 px / sub3 / 16m`), VSM Off, `0.85×` | 3.876 / 4.938 | 3.906 (2.175 / 0.238) | 3.956 / 4.821 | 4.036 (2.012 / 0.228) | `[]` |
| `high` | Tess On (`2.0 px / sub4 / 24m`), VSM 4 clipmaps, TAA, `1.0×` | 10.631 / 11.541 | 10.718 (2.169 / 0.315) | 11.994 / 13.072 | 12.034 (1.847 / 0.298) | `[]` |
| `ultra` | Tess On (`1.5 px / sub5 / 36m`), VSM 6 clipmaps PCSS, `1.0×` | 9.788 / 10.830 | 9.901 (1.174 / 0.315) | 11.553 / 12.614 | 11.590 (1.328 / 0.299) | `[]` |

## 6. §5 Gate Summary and Next Wave

- **Light Editor Release (`<= 5.56 ms` p50, `<= 6.94 ms` p95)**: **PASS** (D3D12 `3.723 / 4.743 ms` idle, `3.852 / 4.975 ms` orbit; Vulkan `3.245 / 4.551 ms` idle, `3.058 / 3.638 ms` orbit).
- **Static Preview (`<= +0.25 ms` p95 over closed, 0 preview GPU draws, 0 compiles)**: **PASS** (D3D12 `+0.080 ms`; Vulkan `−0.078 ms`).
- **Debug Editor (`<= +10%` vs Wave 0)**: **PASS** (D3D12 `−14.0%`, Vulkan `−9.6%`).
- **Heavy Scorecard (`<= +5%` p95 / `<= +10%` p99 vs Wave 0, `0` leaks/errors)**: **PASS** (`−80.0%` p95 D3D12, `−83.6%` p95 Vulkan; `VisBufferSWRaster` 13× faster on both backends).
- **Scoped regression tests**: Post-fix `fae41179` verified `M52TessellationBudgetTests_GPU`, `KiteM51NaniteDisplacementSilhouetteTests_GPU`, `KiteM51MaterialScorecardTests`, `m52_wave1_geometry.py`, and `M52MeasurementContracts`; earlier Wave 3 runs (prior to the `FlagsAndArena.z` slot fix) verified `KiteM49TerrainClipmapRenderingTests_GPU`, `M52POMBudgetTests_GPU`, `KiteM51TessellationAndTerrainSyncTests_GPU`, `KiteM51StudioPreviewTests_GPU`, and CPU `5/5`.
- **Untested / NOT RUN**: M51 closure `97ea4d23` binary (`NOT RUN`), AMD/Intel GPU hardware (`NOT RUN`), interactive artist sign-off on visual gallery (`HOLD` from Wave 2). Proceed cleanly to **Wave 4 (`R17`–`R20`)** material authoring and diagnostics.
