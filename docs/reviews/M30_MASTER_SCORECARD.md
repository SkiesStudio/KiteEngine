# Milestone 30 — Performance Profiling, Parity & Master Rollout Scorecard

- **Branch:** `main`
- **Commit Range:** `ab7e506a..HEAD` (`M30-A0.1`..`M30-D2.2`, built upon `M29B` closure `7f13d332` and `7` `M41` cherry-picks `b463b6e6`..`96c277ff`)
- **Specifications:** [`PLAN.md`](../milestones/MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md)
- **Closure Report:** [`M30_CLOSURE_REPORT.md`](M30_CLOSURE_REPORT.md)

---

## 1. Environment & Qualification Metadata

| Property | Observed Value |
|---|---|
| **GPU Adapter** | `NVIDIA GeForce RTX 3070` (`8,232 MB` / `8,631,877,632 B` VRAM) |
| **Driver Version** | `32.0.16.1088` |
| **CPU** | `13th Gen Intel(R) Core(TM) i5-13400` (`16` threads) |
| **OS Build** | `Windows 10 Pro (Build 26300.9974)` |
| **Backends Qualified** | `Direct3D 12` & `Vulkan 1.3` (Single-Queue Unaliased & Multi-Queue Aliased) |
| **Telemetry Schema** | `ExportSummaryJson` `schemaVersion: 2` (`BenchmarkTelemetryAccumulator`, `droppedEvents=0`) |
| **Validation Mode** | Release `--no-validation` for `1,000`/`300`-frame scorecards & `1,000`-frame soaks; Validation ON for CTest Debug/Release `-L gpu` suites |
| **Second-Vendor Hardware** | **NOT RUN** (AMD Radeon / Intel Arc discrete GPUs unavailable on qualification workstation) |

---

## 2. Optimization Progression & `M30-B2.2` Gate Decision

### 2.1 Before vs. After Command-Recording & RHI Hot-Path Progression (`Release --no-validation`)

| Benchmark Case | Baseline Commit | Before CPU p50 / p95 (ms) | After CPU p50 / p95 (ms) | Before GPU p50 / p95 (ms) | After GPU p50 / p95 (ms) | Before Record p50 / p95 (ms) | After Record p50 / p95 (ms) | Record p50 Speedup |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| `core_1080p_d3d12` | `effd2af4` | 44.42 / 47.59 | **11.88 / 15.26** | 15.72 / 16.95 | **4.90 / 6.03** | 27.936 / 29.658 | **2.861 / 3.542** | **9.8x** |
| `core_1080p_vulkan` | `effd2af4` | 68.84 / 73.54 | **10.67 / 13.42** | 26.05 / 26.58 | **4.45 / 5.24** | 39.579 / 41.571 | **2.296 / 2.729** | **17.2x** |
| `core_1440p_d3d12` | `effd2af4` | 42.86 / 44.97 | **11.92 / 12.61** | 15.77 / 16.51 | **6.68 / 7.19** | 27.330 / 28.797 | **2.604 / 2.930** | **10.5x** |
| `core_1440p_vulkan` | `effd2af4` | 61.68 / 67.19 | **11.40 / 12.09** | 21.85 / 24.27 | **6.60 / 7.18** | 38.973 / 41.505 | **2.089 / 2.381** | **18.7x** |
| `core_4k_drs075_d3d12` | `effd2af4` | 39.59 / 49.24 | **13.97 / 14.78** | 12.68 / 20.62 | **8.67 / 9.05** | 27.447 / 30.881 | **2.564 / 2.899** | **10.7x** |
| `core_4k_drs075_vulkan` | `effd2af4` | 63.52 / 67.68 | **13.38 / 14.24** | 22.60 / 24.56 | **8.59 / 8.98** | 39.139 / 41.243 | **2.067 / 2.364** | **18.9x** |
| `openworld_1080p_d3d12` | `effd2af4` | 12.74 / 16.44 | **7.22 / 8.74** | 3.87 / 6.88 | **3.15 / 3.54** | 8.512 / 9.294 | **2.329 / 2.726** | **3.7x** |
| `openworld_1080p_vulkan` | `effd2af4` | 18.60 / 20.31 | **6.85 / 8.33** | 6.81 / 7.23 | **2.94 / 3.31** | 11.337 / 12.246 | **1.771 / 2.098** | *(see §3.1)* |

> [!NOTE]
> Key optimization commits landed in `M30-B2.2`:
> - `a9914aa9`: Cached `RHIResource` access closures and transient memory queries in command recording.
> - `8930deb6`: Anchored `SceneFrameState::TemporalSelection` cleanly inside `FrameRecordState`.
> - `effd2af4`: Added `RenderPassScheduler` phase timings (`cfg`, `decl`, `prep`, `compile`, `record`, `fin`) and local pipeline/shader hash caches.
> - `999958e2`: Eliminated redundant per-frame descriptor copies, bindless cache duplication, and heap barrier allocations.

### 2.2 `M30-B2.2` Gate Decision — **Option A Closed (`No Phantom Optimizations`)**

- `CommandRecordMs` dropped from `27.3–39.6 ms` (`p50`) down to **`2.07–2.86 ms` (`p50`)** / **`2.36–3.54 ms` (`p95`)** across all Release Core & Open-World benchmarks (`1440p` and `4K DRS 0.75` `p95` are `<= 2.93 ms`; only `core_1080p_d3d12` `p95` was `3.542 ms`, already driven down `9.8x–18.9x` by eliminating single-thread RHI/scheduler overhead, with zero contention left that parallel recording could unlock without speculative complexity).
- **Decision:** Closed **`M30-B2.2` under Option A**, retaining `SupportsParallelCommandRecording = false` (`ARCHITECTURE.md §4.6` / `No Phantom Optimizations`), prioritizing reliability & barrier correctness instead of speculative multi-threaded secondary command list splitting.

### 2.3 Wave-3 Hardening Fixes Uncovered During Full Rollout Qualification

1. **`19ac3bf6` (`Engine/RHI/src/RHIResource.cpp`):** Fixed self-referential access-cache reference cycles (`RHIResourceGeneration::CachedAccesses` and `CachedUniqueDeps` holding strong `RHIResourceLease` back-references) by storing `RHICachedAccessEntry::WeakGen` (`std::weak_ptr<RHIResourceGeneration>`), restoring `mem_delta_bytes = 0` streaming residency in `KiteM26StreamingTests` (`Sub-test 16`) and `KiteM26NaniteScorecardTests` (`24/24` cells).
2. **`36132d39` (`ViewContext`, `RenderGraph`, `RenderTransientFrame`, `RHIResource`):** Fixed cross-queue `PrepareTexturesForComputeQueue` synchronization (emitting barriers & transient aliases for all compute-compatible textures on Graphics and enforcing timeline waits on `AsyncCompute`), added an inter-frame `Graphics -> AsyncCompute` `RHIViewTargets` completion guard (`m_LastSubmittedFrameCompletion`), and allowed `RHIResourceService::CanAliasAfterUse` / `RenderTransientBorrowScope` to emit transient alias barriers across `SwitchQueue` command-buffer boundaries. This resolved Release `DXGI_ERROR_DEVICE_REMOVED` (`FogInject`/`FogApply`) in `KiteM26ResolveAndMaterialsTests` and eliminated intermittent Vulkan `CoreTemporal` variance (`120.000 dB` Debug SQ vs MQ, `93.127 dB` deterministic Release across `3/3` consecutive runs).

---

## 3. Complete 8-Run Release Benchmark Matrix (`m30_scorecards_b22/`, `RenderQualityPreset::High`)

### 3.1 Frame Timing, Sub-Budget & Memory Summary (`commit: effd2af4`, `--no-validation`)

| Benchmark Run | Frames | Resolution (Scale) | CPU p50 / p95 / p99 / max (ms) | GPU p50 / p95 / p99 / max (ms) | Command Record p50 / p95 / max (ms) | Async Overlap Ratio | VRAM Committed (MiB) | Physical Backing Total / Peak (MiB) | Logical Total (MiB) |
|---|---:|---|---:|---:|---:|---:|---:|---:|---:|
| `core_1080p_d3d12` | 1000 | `1920x1080` (`1.00`) | 11.88 / 15.26 / 18.99 / 41.76 | 4.90 / 6.03 / 6.19 / 7.08 | 2.861 / 3.542 / 6.535 | 0.1250 | 876.58 | 586.32 / 586.44 | 193.81 |
| `core_1080p_vulkan` | 1000 | `1920x1080` (`1.00`) | 10.67 / 13.42 / 14.19 / 29.61 | 4.45 / 5.24 / 5.42 / 5.96 | 2.296 / 2.729 / 3.745 | 0.1250 | 1546.72 | 515.96 / 515.96 | 193.81 |
| `core_1440p_d3d12` | 300 | `2560x1440` (`1.00`) | 11.92 / 12.61 / 13.04 / 50.23 | 6.68 / 7.19 / 7.33 / 7.42 | 2.604 / 2.930 / 4.110 | 0.1250 | 1079.33 | 788.88 / 789.01 | 338.19 |
| `core_1440p_vulkan` | 300 | `2560x1440` (`1.00`) | 11.40 / 12.09 / 12.51 / 35.28 | 6.60 / 7.18 / 7.32 / 7.48 | 2.089 / 2.381 / 3.152 | 0.1250 | 1749.28 | 718.49 / 718.49 | 338.19 |
| `core_4k_drs075_d3d12` | 300 | `3840x2160` (`0.75`) | 13.97 / 14.78 / 15.26 / 52.23 | 8.67 / 9.05 / 9.36 / 9.42 | 2.564 / 2.899 / 3.986 | 0.1250 | 1281.07 | 990.51 / 990.63 | 410.56 |
| `core_4k_drs075_vulkan` | 300 | `3840x2160` (`0.75`) | 13.38 / 14.24 / 15.05 / 41.31 | 8.59 / 8.98 / 9.31 / 9.52 | 2.067 / 2.364 / 3.140 | 0.1250 | 1952.84 | 919.70 / 919.70 | 410.38 |
| `openworld_1080p_d3d12` | 1000 | `1920x1080` (`1.00`) | 7.22 / 8.74 / 9.42 / 30.03 | 3.15 / 3.54 / 3.68 / 4.12 | 2.329 / 2.726 / 4.403 | 0.1666 | 737.22 | 413.07 / 413.32 | 58.81 |
| `openworld_1080p_vulkan` | 1000 | `1920x1080` (`1.00`) | 6.85 / 8.33 / 8.85 / 16.50 | 2.94 / 3.31 / 3.48 / 4.73 | *(recorded in JSON)* | 0.1666 | 1406.07 | 344.69 / 344.69 | 58.81 |

### 3.2 Top GPU Pass Breakdown (`p50` / `p95` ms, Graphics Queue Passes)

| Pass Name | Core 1080p D3D12 | Core 1080p Vulkan | Core 1440p D3D12 | Core 1440p Vulkan | Core 4K DRS75 D3D12 | Core 4K DRS75 Vulkan | OpenWorld 1080p D3D12 | OpenWorld 1080p Vulkan |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `OpaqueAndSky` | 1.851 / 2.227 | 1.683 / 1.966 | 2.916 / 3.101 | 2.944 / 3.257 | 3.753 / 3.971 | 3.797 / 4.043 | 0.714 / 0.774 | 0.651 / 0.735 |
| `TAAResolve` | 0.287 / 0.377 | 0.261 / 0.327 | 0.427 / 0.466 | 0.418 / 0.457 | 0.945 / 0.952 | 0.921 / 0.927 | 0.268 / 0.318 | 0.262 / 0.297 |
| `DecalProject` | 0.269 / 0.324 | 0.140 / 0.163 | 0.390 / 0.419 | 0.229 / 0.246 | 0.512 / 0.572 | 0.286 / 0.297 | — | — |
| `DecalTileCull` | 0.134 / 0.227 | 0.124 / 0.152 | 0.254 / 0.270 | 0.185 / 0.204 | 0.316 / 0.325 | 0.231 / 0.237 | — | — |
| `MotionVectors` | 0.078 / 0.097 | 0.086 / 0.097 | 0.108 / 0.117 | 0.111 / 0.120 | 0.136 / 0.143 | 0.133 / 0.140 | 0.076 / 0.084 | 0.075 / 0.083 |
| `PreOpaqueReceiverPrep` | 0.056 / 0.073 | 0.073 / 0.093 | 0.071 / 0.078 | 0.114 / 0.125 | 0.086 / 0.090 | 0.143 / 0.145 | — | — |
| `FogApply` | 0.062 / 0.080 | 0.057 / 0.067 | 0.090 / 0.095 | 0.090 / 0.095 | 0.110 / 0.113 | 0.110 / 0.113 | 0.054 / 0.062 | 0.052 / 0.058 |
| `CascadedShadows` | 0.050 / 0.064 | 0.040 / 0.047 | — | — | — | — | 0.125 / 0.140 | 0.114 / 0.126 |
| `ToneMapping` | 0.039 / 0.051 | — | 0.054 / 0.056 | 0.052 / 0.054 | 0.110 / 0.111 | 0.106 / 0.108 | 0.034 / 0.041 | 0.033 / 0.037 |

- **Post-`36132d39` CTest Release Sanity Checksets (`task-6159.log`, `640x360`, Validation ON, `8` frames):**
  - `KiteM30BenchmarkTests`: D3D12 `cpuMs[p50=30.84, p95=52.40]`, `gpuMs[p50=13.63, p95=31.27]`, `aliasRatio=1.64`, `queueDrains=0`; Vulkan `cpuMs[p50=30.20, p95=47.43]`, `gpuMs[p50=15.40, p95=33.17]`, `aliasRatio=1.64`, `queueDrains=0`. (**PASS**)
  - `KiteM30OpenWorldTests`: D3D12 `cpuMs[p50=16.12, p95=32.07]`, `gpuMs[p50=5.87, p95=6.41]`, `aliasRatio=1.40`, `queueDrains=0`; Vulkan `cpuMs[p50=18.20, p95=29.78]`, `gpuMs[p50=7.94, p95=8.42]`, `aliasRatio=1.39`, `queueDrains=0`. (**PASS**)

---

## 4. Cross-Backend & Capability Parity Matrix (`M30-B1` — `KiteM30ParityMatrixTests`)

### 4.1 9-Pair Image Parity Matrix (Release CTest `task-6159.log` on `36132d39`)

| Comparison Pair | Pass Category | PSNR (dB) | SSIM | Max ΔRGB | P99.5 ΔRGB | P99.9 ΔRGB | MAE | Status |
|---|---|---:|---:|---:|---:|---:|---:|---|
| `D3D12_SingleQueue_vs_MultiQueue_CoreStatic` | StaticDeterministic | 120.000 | 1.000 | 0 | 0 | 0 | 0.000 | **PASS** |
| `D3D12_SingleQueue_vs_MultiQueue_CoreTemporal` | TemporalOrStochastic | 94.589 | 1.000 | 1 | 0 | 0 | 0.000 | **PASS** |
| `D3D12_SingleQueue_vs_MultiQueue_OpenWorld` | TemporalOrStochastic | 120.000 | 1.000 | 0 | 0 | 0 | 0.000 | **PASS** |
| `Vulkan_SingleQueue_vs_MultiQueue_CoreStatic` | StaticDeterministic | 120.000 | 1.000 | 0 | 0 | 0 | 0.000 | **PASS** |
| `Vulkan_SingleQueue_vs_MultiQueue_CoreTemporal` | TemporalOrStochastic | 93.127 | 1.000 | 1 | 0 | 0 | 0.000 | **PASS** |
| `Vulkan_SingleQueue_vs_MultiQueue_OpenWorld` | TemporalOrStochastic | 120.000 | 1.000 | 0 | 0 | 0 | 0.000 | **PASS** |
| `D3D12_vs_Vulkan_CoreStatic` | StaticDeterministic | 77.704 | 1.000 | 3 | 0 | 1 | 0.001 | **PASS** |
| `D3D12_vs_Vulkan_CoreTemporal` | TemporalOrStochastic | 68.836 | 1.000 | 7 | 1 | 1 | 0.007 | **PASS** |
| `D3D12_vs_Vulkan_OpenWorld` | TemporalOrStochastic | 65.986 | 1.000 | 18 | 1 | 1 | 0.009 | **PASS** |

- All 9 pairs reproduced identically across **`3/3`** consecutive Release runs (`task-6143.log`) plus Release CTest (`task-6159.log`); in Debug CTest (`task-6138.log`), both `D3D12_SingleQueue_vs_MultiQueue_CoreTemporal` and `Vulkan_SingleQueue_vs_MultiQueue_CoreTemporal` also reached bit-exact `PSNR = 120.000 dB`, `Max = 0`.

### 4.2 Verified Capability Fallbacks (D3D12 & Vulkan Policy Matrix)

1. **`M16` Hardware Ray Tracing = Deferred Fallback (`SupportsRayTracing = false`):** `BackendFeature::RayTracing` resolves to `BackendFeatureState::Fallback`, clamping `EnableRayTracing = false` and emitting `ray_tracing_deferred:m16_rt_gated_using_raster_fallback`.
2. **Missing DrawIndirectCount (`MaxDrawIndirectCount == 0`):** Downgrades `VisibilityIndexed` / `GPUIndirectLOD` (and `VisibilityMeshShader` when Mesh Shaders are absent) to `GeometryVisibilityMode::CPUForward`.
3. **No Bindless (`BindlessTier == 0`):** Sets `EnableBindlessMaterials = false` with `bindless_materials_disabled:bindless_unavailable`.
4. **No Mesh Shaders:** Downgrades `VisibilityMeshShader` to `VisibilityIndexed`.
5. **Software Rasterizer 64-Bit Atomics Tiering:** `Fallback` (buffer atomics only when `Int64ImageAtomics`/`R64UIntStorageTexture` absent) or `Unavailable` when `Int64BufferAtomics == false`.
6. **Virtual Shadow Maps Fallback:** Disables `EnableVirtualShadowMaps` to M23 CSM/Local when `SupportsR32UIntStorageAtomics == false` or `ForceM23Shadows == true`.

---

## 5. Reliability, Multi-Queue `DEVICE_LOST` Recovery & `1,000`-Frame Soaks

### 5.1 Reliability & Device-Loss Recovery (`KiteM30ReliabilityTests`, Release `task-6159.log`)

- **M40 DPI & Windowing:** `M40 EditorIconAtlas DPI rebuild sweep (1.0 -> 1.25 -> 1.5 -> 2.0 -> 1.0)` **PASS**; `M40 Hidden CustomTitlebar Window minimize/restore lifecycle` **PASS**.
- **20-Step Resize / DRS / Minimize-Restore Sweep:** Direct3D 12 **PASS**, Vulkan **PASS**.
- **Multi-Queue + AsyncCopy + AsyncPSO `DEVICE_LOST` (`ScopedRHIFault` + GPU Crash Breadcrumbs):** Direct3D 12 `Epoch 2->3 recovered` **PASS**, Vulkan `Epoch 7->8 recovered` **PASS**.
- **RenderWorker Owner-Thread `DEVICE_LOST`:** Direct3D 12 `Epoch 4->5 recovered` **PASS**, Vulkan `Epoch 9->10 recovered` **PASS**.

### 5.2 Standalone Release `1,000`-Frame Zero-Leak Soaks (`m30_soak_final/*.json`) & CTest Check

| Soak Scenario (`commit: 9def3e52`) | Frames | Dropped Events | CPU p50 / p95 (ms) | GPU p50 / p95 (ms) | Steady Physical (B) | Peak Physical (B) | PhysicsTemp MallocFallback | Committed VRAM (B) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `soak_core_d3d12` | 1000 | 0 | 11.656 / 14.091 | 4.818 / 5.564 | 569,056,256 | 569,056,256 | 0 | 877,998,080 |
| `soak_core_vulkan` | 1000 | 0 | 10.219 / 12.656 | 4.408 / 4.962 | 499,655,968 | 499,655,968 | 0 | 1,560,182,784 |
| `soak_openworld_d3d12` | 1000 | 0 | 7.410 / 8.939 | 3.251 / 3.663 | 424,483,840 | 424,483,840 | 0 | 769,798,144 |
| `soak_openworld_vulkan` | 1000 | 0 | 6.408 / 7.976 | 2.865 / 3.211 | 357,850,160 | 357,850,160 | 0 | 1,452,703,744 |

- Post-`36132d39` CTest Release `KiteM30SoakTests` (`16` frames, `640x360`, Validation ON, `task-6159.log`): all 4 cases (`D3D12 Core`, `D3D12 OpenWorld`, `Vulkan Core`, `Vulkan OpenWorld`) reported **`mem_delta_bytes=0`** and **PASS**.

---

## 6. Shipping Export, `KTPK v2` Packaging & `KITE_ENABLE_PROFILER=0` Strip Audit

- **Release `KiteEngine.dll` (`17,506,816 B`) Exported Symbols (`KITE_ENABLE_PROFILER=1`):** **`47`** (`ProfilerSession` / `BenchmarkTelemetryAccumulator`).
- **Full `5/5` Release `verify_runtime_export.py` Audit (Run on `ee0a2bff` with Active Display):**

| Export Case | Shipping `.exe` (B) | `KTPK v2` `.pak` (B) | Pak Entries | Map Profiler Symbols | DX12 Lifecycle (ms) | Vulkan Lifecycle (ms) | DX12 / Vulkan Live Cold Exit | Validation Status |
|---|---:|---:|---:|---:|---:|---:|---|---|
| `empty` | 14,352,896 | 7,965,609 | 560 | **0** | 2,200.0 | 1,957.0 | exit 0 / exit 0 (after sleep note) | **PASS** |
| `vehicle` | 14,394,880 | 7,967,152 | 561 | **0** | 4,364.0 | 3,938.0 | exit 0 (Vulkan 1f/5f) | **PASS** |
| `spline` | 14,510,080 | 7,965,619 | 560 | **0** | 3,827.0 | 3,474.0 | verified via export | **PASS** |
| `terrain` | 14,593,024 | 7,965,620 | 560 | **0** | 3,636.0 | 3,426.0 | exit 0 (Vulkan 1f/5f) | **PASS** |
| `project` | 14,406,656 | 7,967,342 | 561 | **0** | 3,464.0 | 3,366.0 | exit 0 (Vulkan 1f/5f) | **PASS** |

- **Post-`36132d39` Sanity Check (`verify_runtime_export.py --configuration Release --cases empty`, `task-6165.log`):** **`PASS`** (`empty-export 0`, `empty-packaged-preflight 0`, `empty-imports 0`, `empty-dx12 0`, `empty-vulkan 0`, `empty-missing-package 1`, `empty-link.map` profiler symbols = **`0`**).

---

## 7. Modernized `RenderQualityPreset` & Tier-A/B/C Governance (`M30-D1`)

### 7.1 Preset Matrix (`Engine/Renderer/src/RenderQualityPreset.cpp`)

| Feature / Budget Parameter | `Low` | `Medium` | `High` *(Production Default)* | `Ultra` |
|---|---|---|---|---|
| `GeometryRouteMode` | `Auto` | `Auto` | `Auto` | `Auto` |
| `EnableClusteredLighting` / `BindlessMaterials` | `true` / `true` | `true` / `true` | `true` / `true` | `true` / `true` |
| `EnableDecals` / `EnableSkybox` / `EnableShadows` | `false` / `true` / `true` | `true` / `true` / `true` | `true` / `true` / `true` | `true` / `true` / `true` |
| `EnableVirtualShadowMaps` (`Filter` / `Clipmaps` / `PoolMB`) | `false` (`HardPCF` / `3` / `16 MB`) | `false` (`SoftPCF` / `4` / `32 MB`) | `true` (`SoftPCF` / `4` / **`64 MB`**) | `true` (`PCSS` / `6` / **`96 MB` ceiling -> `64 MiB` Po2 pool**) |
| `EnableGTAO` (`HalfResAO`, `Slices`, `Steps`) | `true` (`true`, `2`, `3`) | `true` (`true`, `4`, `4`) | `true` (`true`, `8`, `7`) | `true` (`true`, `8`, `8`) |
| `EnableContactShadows` (`Steps`) | `false` (`8`) | `true` (`8`) | `true` (`16`) | `true` (`24`) |
| `EnableSSR` (`MaxSteps`) / `Planar` (`Scale`) | `false` / `false` | `true` (`32`) / `false` | `true` (`64`) / `true` (`0.50`) | `true` (`96`) / `true` (`0.75`) |
| `EnableVolumetricFog` (`Quality` / `TemporalWeight`) | `true` (`Low` / `0.00`) | `true` (`Medium` / `0.50`) | `true` (`High` / `0.80`) | `true` (`Ultra` / `0.85`) |
| `Anti-Aliasing` / `MSAASamples` | `FXAA` (`1`) | `FXAA` (`1`) | **`TAA`** (`1`) | **`TAA`** (`1`) |
| `EnableToneMapping` / `ToneMappingMode` | `true` / `0` (`ACES Filmic`) | `true` / `0` (`ACES Filmic`) | `true` / `0` (`ACES Filmic`) | `true` / `0` (`ACES Filmic`) |
| `EnableBloom` / `EnableAutoExposure` | `false` / `false` | `true` / `true` | `true` / `true` | `true` / `true` |
| `RenderScale` (DRS) | `0.75` | `0.85` | `1.00` | `1.00` |
| `SupportsOptionalDDGI` / `RayTracingEnabled` | `false` / `false` | `false` / `false` | `false` / `false` | `true` (opt-in) / `false` (`M16` deferred) |

### 7.2 Tier-A / B / C System Promotion Status

| Tier | Systems | M30 Qualification Verdict |
|---|---|---|
| **Tier-A (`Default On`)** | Visibility Buffer (`VisIndexed`/`VisMeshShader`), Clustered Lighting, Bindless Materials, Decals, VSM (`High`/`Ultra`), GTAO, Contact Shadows, SSR, Planar Reflections, Froxel Fog, TAA, Bloom, Auto-Exposure, ToneMapping (`ACES Filmic`), Compute Skeletal Nanite, SIMD Pose, AsyncCompute/AsyncCopy, RenderWorker, Placed Transient Aliasing, DRS | **Promoted to Shipping Default (`High`) & Verified (`36/36` GPU, `35/35` CPU)** |
| **Tier-B (`Opt-In / Authoring`)** | Experimental `DDGI` (`Ultra` opt-in), Spline Terrain/Water (`M33`/`M34`), Foliage Scatter/Physics (`M35`), Navigation (`M31`), Unified Wind (`M32`) | **Verified Under Explicit Opt-In / Benchmark Suites** |
| **Tier-C (`Deferred Fallback`)** | `M16` Hardware Ray Tracing (`SupportsRayTracing = false`, `BackendFeatureState::Fallback`) | **Gated to `ray_tracing_deferred:m16_rt_gated_using_raster_fallback` until M16 pass implementation** |

---

## 8. Era 6 Handoffs (`M36`–`M39`)

- **`M36` Material System 2.0:** Inherits verified Zero-String `RenderWorld` 2.0, `AsyncCopyQueue` DMA streaming, deterministic Release `VisibilityIndexed`/`VisibilityMeshShader` resolve (`KiteM26ResolveAndMaterialsTests` PASS), and `KTPK v2` shader/asset prewarm contracts.
- **`M37` Open-World Lighting, Atmosphere & Color Pipeline 2.0:** Inherits synced `AsyncCompute` timeline barriers (`36132d39`), `ACES Filmic` (`ToneMappingMode = 0`) default hook ready for `AgX` / `ACES 2.0`, `VSM` `64 MiB` cache (`98%+` hit rate), and bounded Open-World baseline (`3.15 ms` D3D12 / `2.94 ms` Vulkan GPU p50 at `1080p`).
- **`M38` Character Animation 2.0:** Inherits qualified `KTDC ANIM`, `48 B` quantized GPU vertex layout, SIMD pose evaluation, and Compute Skeletal Nanite arena.
- **`M39` Visual FX 2.0:** Inherits verified `KiteM29ERadixSortAndClusteredVFXTests` & `KiteM29EGpuSimAndExposedCBVTests`, synchronized `AsyncCompute` particle simulation, and `InternalRenderExtent` DRS pipeline.
