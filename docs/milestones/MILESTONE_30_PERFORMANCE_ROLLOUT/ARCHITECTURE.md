# Milestone 30 — Performance Profiling, Parity & Master Rollout Architecture

- **Status:** **Completed & Verified** (`Phase 59.0`–`59.3` — `4` Release Waves / `8` Batches `M30-A0`..`M30-D2` / `16` Atomic Checkpoints `M30-A0.1`..`M30-D2.2`, covering `12` Canonical Requirements `C30-01`..`C30-12`; see [`M30_MASTER_SCORECARD.md`](../../reviews/M30_MASTER_SCORECARD.md) and [`M30_CLOSURE_REPORT.md`](../../reviews/M30_CLOSURE_REPORT.md)).
- **Baseline & Prerequisites:**
  - **Completed Prerequisites:** [M24 Core Refactor & Visual Diagnostics](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md), [M25 Reflection, Editor/UI Split & Batch PluginServices](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md), [M26 Nanite Virtual Geometry](../MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md), M27 Physics *(archived in Git)*, [M28 Advanced Scene Rendering](../MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md), [M29 Wave 0](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) (`M29-A0.1`..`M29-A1.2`), [M29D Physics Performance & Scale](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md), [M29E VFX Performance & Hardening](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/ARCHITECTURE.md), [M31 Navigation](../MILESTONE_31_NAVIGATION/ARCHITECTURE.md), [M32 Unified Wind](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md), [M33 Terrain & Spline](../MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md), [M34 World Streaming & Water](../MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/ARCHITECTURE.md), [M35 Production Foliage](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md), and [M40 Editor UI Extraction & Redesign](../MILESTONE_40_EDITOR_UI_ARCHITECTURE_AND_REDESIGN/ARCHITECTURE.md).
  - **Required Pre-Execution Gate:** Execution of M30 begins **only after** [M29 Waves 1–4](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) (`M29-B1.1`..`M29-E2.2`), [M29B Render Hardening, Unified RDG & Multi-Queue](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md) (`M29B-A0.1`..`M29B-E2.2`), and [M29C Animation Performance & Compression](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/ARCHITECTURE.md) (`M29C-A0.1`..`M29C-C2.2`) are completed and verified.
- **Scheduling & Handoffs:** `(M29 Waves 1–4) → (M29B || M29C) → M30 → Era 6 (M36, M37, M38, M39)`. Consumes completed Era 4 & Era 5 systems + M40 UI/Windowing and delivers empirical scorecards, qualified multi-queue/async defaults, modernized [`RenderQualityPreset`](../../../Engine/Renderer/include/Kite/RenderQualityPreset.hpp) profiles, and Shipping packaging baselines into [`M36 Material System 2.0`](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md), [`M37 Lighting & Atmosphere 2.0`](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md), [`M38 Animation 2.0`](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md), and [`M39 Visual FX 2.0`](../MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 6 Core Rollout Pillars

Following the layered boundaries audited in [`RENDERING_SYSTEM.md`](../../architecture/RENDERING_SYSTEM.md), **Milestone 30** acts as KiteEngine's empirical qualification, stabilization, and release-cutover gate (formerly `M26 / OPT-20`). Rather than adding new visual features, M30 closes **6 structural rollout gaps** across `Core`, `RHI`, `Renderer`, `SceneRendering`, `Cooker`, `Runtime`, and `Editor`:

1. **Unbounded Streaming Telemetry Aggregator & `ExportSummaryJson` Schema v2 (`C30-03`, `C30-10`):**
   - [`ProfilerSession`](../../../Engine/Core/include/Kite/Profiler.hpp#L113-L157) currently caps history at `FrameHistoryCapacity = 240`, which silently drops the first `760+` frames of a `1,000`-frame soak, and [`ProfilerSession::ExportSummaryJson`](../../../Engine/Core/src/Profiler.cpp#L670-L723) (`schemaVersion: 1`) emits only aggregate `cpuMs`, `gpuMs`, `vram`, and `transientAliasingRatio`.
   - *Resolution:* Keep the lightweight `240`-frame ring for interactive Editor UI (`ProfilerPanel`), and add a streaming `BenchmarkTelemetryAccumulator` inside `Engine/Core` feeding **`ExportSummaryJson` `schemaVersion: 2`** with unbounded `p50`/`p95`/`p99`/`max`/`min` percentiles across CPU main-thread, `RenderWorld` extraction, command recording, `enkiTS` worker jobs, `SimulationPhases`, `PhysicsTelemetry` + `TrackedTempAllocator`, per-pass GPU timestamps (`M15`–`M29E`), `AsyncComputeQueue`/`AsyncCopyQueue` overlap, [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) (`PhysicalBacking` vs `LogicalBreakdown`), and full hardware/driver/resolution/backend/commit metadata.

2. **Standardized Core (`M15`–`M29E`) & Open-World (`M31`–`M35`) Benchmark Matrix (`C30-01`, `C30-07`):**
   - Previous M30 drafts referenced non-existent `.kitescene` files (such as `MaterialReference.kitescene`) and omitted completed Era 5 open-world systems (`M31`–`M35`) and `M40` UI/windowing.
   - *Resolution:* Standardize a canonical benchmark suite pairing the repository's live `.kitescene` scenes ([`M15_Showcase.kitescene`](../../../Samples/Sandbox/assets/scenes/M15_Showcase.kitescene), [`HumanoidLocomotion.kitescene`](../../../Samples/AnimationDemo/assets/scenes/HumanoidLocomotion.kitescene), [`VFXGallery.kitescene`](../../../Samples/VFXDemo/assets/scenes/VFXGallery.kitescene), [`SampleVehicle.kitescene`](../../../Plugins/Vehicle/Content/Scenes/SampleVehicle.kitescene)) with canonical programmatic C++ benchmark scenes (`M26` `10M+`-triangle Nanite/streaming, `M28` Decals/Probes, `M29` VSM & Skeletal Nanite, `M29B` Zero-String/Multi-Queue/Aliasing, `M29C` `500`-actor SIMD crowd, `M29D` `2,000+` active / `65K`-capacity `OpenWorld` physics, `M29E` `128K` Radix Sort & clustered VFX, plus an integrated **Open-World Suite** combining `M31` NavCrowd + `M32` Wind + `M33` Terrain/Spline + `M34` Layers/WaterRibbon/Streaming + `M35` Foliage Instancing/GrassBendMap). All suites run with deterministic camera splines, fixed timestep loops, lean CTest defaults, and `--frames 1000 --no-validation` standalone Release scorecard flags across `1080p`, `1440p`, `4K`, and M29B DRS `RenderScale` tiers.

3. **Pass-Aware Multi-Backend Image Parity & Fallback Matrix (`C30-02`):**
   - A blanket whole-image `ΔRGB <= 4/255` threshold causes false failures on temporal/stochastic shaders (`TAA`, `LODTemporalDither`, `GTAO` + IGN) where single-pixel silhouette tie-breaking differs slightly between DXIL (D3D12) and SPIR-V (Vulkan 1.3).
   - *Resolution:* Consolidate a shared `ImageParity` test helper computing **PSNR** (`>= 40.0 dB`), **SSIM** (`>= 0.985`), and pass-aware channel error bounds: **`p99.9 ΔRGB <= 4/255`** for deterministic static passes and **`p99.5 ΔRGB <= 4/255`** for temporal/stochastic passes, exporting differential PNG artifacts on failure. Verify cross-backend parity across both **single-queue unaliased** references and **M29B `AsyncComputeQueue` + `AsyncCopyQueue` + Aliased** execution, plus graceful capability-downgrade verification (`CPUForward`, `BindlessTier=0`, no Mesh Shaders, no `R64_UINT` atomics, `M23` shadow fallback, and `M16 RT = Deferred Fallback` diagnostic check).

4. **Window/DPI/M40 Stress, Multi-Queue Device-Lost Recovery & `1,000+`-Frame Soak (`C30-04`):**
   - Enables and validates end-to-end stability across M29B's multi-queue timeline semaphores, physical placed aliasing pools, `RenderWorker` (`2–3` frames in flight), `enkiTS` Async PSO cache, M29 VSM physical pools, and M40's DPI-aware `EditorIconAtlas` + borderless Win32 window chrome ([`Window.cpp`](../../../Engine/Platform/src/Window.cpp)).
   - *Resolution:* Exercise rapid resize/minimize/fullscreen/DPI transitions (`M40`), inject `DXGI_ERROR_DEVICE_RESET` / `VK_ERROR_DEVICE_LOST` via [`ScopedRHIFault`](../../../Engine/RHI/include/Kite/RHI/RHIFaultInjection.hpp) verifying M29B GPU Crash Breadcrumb attribution and clean `DeviceEpoch` recovery without fatal termination, and execute `1,000+`-frame continuous soaks verifying `mem_delta_bytes == 0`, zero dangling descriptors, clean MSVC CRT heap shutdown, and `0` NRI/D3D12/Vulkan validation errors.

5. **Empirical Qualification, Conditional `RHIPrimaryCommandBatch` Gate & `RenderQualityPreset` Cutover (`C30-03`, `C30-05`, `C30-06`, `C30-09`):**
   - Today [`SceneRenderSettings.hpp`](../../../Engine/Renderer/include/Kite/SceneRenderSettings.hpp#L66-L175) defaults most modern passes (`EnableToneMapping`, `EnableGTAO`, `EnableTAA`, `EnableBloom`, `EnableAutoExposure`, `EnableClusteredLighting`, `EnableBindlessMaterials`, `EnableVirtualShadowMaps`) to `false` with `QualityPreset = Custom`, while [`RenderQualityPreset.cpp`](../../../Engine/Renderer/src/RenderQualityPreset.cpp#L131-L372) omits M23/M26/M28/M29/M29B settings and carries stale `"OpenGL compatibility"` / `"Disabled in M15"` strings. Meanwhile [`RHIDevice.cpp`](../../../Engine/RHI/src/RHIDevice.cpp#L397-L405) and [`RenderCapabilities.cpp`](../../../Engine/Renderer/src/RenderCapabilities.cpp#L23) await empirical qualification.
   - *Resolution:* Evaluate CPU command-recording telemetry (`p95 <= 3.0 ms` keeps single-thread `RenderWorker` recording; **`p95 > 3.0 ms`** activates [`RHIPrimaryCommandBatch`](../../../Engine/RHI/include/Kite/RHI/RHIParallelRecording.hpp) view/bucket splitting); promote verified `M22`–`M29E` capabilities to Tier-A defaults; modernize `RenderQualityPreset` (`Low`/`Medium`/`High`/`Ultra`) + `SceneRenderSettings` defaults using **`ACES Filmic`** (`ToneMappingMode = 0` — reserving `AgX`/`ACES 2.0` explicitly for `M37`), `TAA`, `GTAO`, `ContactShadows`, `Bloom`, `ExposureHistogram`, `ClusteredLighting`, `BindlessMaterials`, `Decals`, `M29` `VSM` (High/Ultra), and `M29B` DRS `RenderScale`; and retire obsolete fallback shims and stale OpenGL/M15 copy.

6. **Packaging/Startup Budget Audit, Reproducibility & Era 6 Handoffs (`C30-08`, `C30-10`, `C30-11`, `C30-12`):**
   - Audit `KTDC` v3/v4 (`MSHL`/`CDAG`/`VPAG`/`SKLG`/`ANIM`/`PHYS`/`TERR`/`FOLI`) compression, BCn `.kitetex` footprints, `.kiteshader` prewarm timing, and cold startup budget.
   - Verify Shipping `KiteRuntime` compiles with **`KITE_ENABLE_PROFILER=0`** (confirmed absent from `KiteRuntime.map` while Release Editor/Benchmark builds retain `KITE_ENABLE_PROFILER=1` per [`CMakeLists.txt`](../../../CMakeLists.txt#L16)), pass [`verify_runtime_export.py`](../../../scripts/verify_runtime_export.py) (`5/5`) and [`check_architecture.py`](../../../scripts/check_architecture.py) (`0` violations), clearly separate **Local Qualification** from **Multi-Vendor Sign-Off** (`NOT RUN` ledger per `GEMINI.md` when a second GPU vendor is unavailable), and publish `M30_MASTER_SCORECARD.md` & `M30_CLOSURE_REPORT.md` feeding `M36`–`M39`.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 30 changes strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` allowances):

| Layer | Module(s) | Owns in M30 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core` (`OBJECT`) | Streaming `BenchmarkTelemetryAccumulator`, `ProfilerSession::ExportSummaryJson` `schemaVersion: 2`, percentile math (`p50`/`p95`/`p99`/`max`), `MemoryTelemetryRegistry` rollup formatting. | `RHI`, `Renderer`, `Scene`, `SceneRendering`, `Editor`, `imgui.h` |
| **Level 1** | `RHI`, `Platform` (`OBJECT`) | `ScopedRHIFault` multi-queue `DeviceEpoch` recovery tests, conditional `RHIPrimaryCommandBatch` view-splitting verification (only if `p95 > 3.0 ms`), `Window.cpp` DPI/resize/fullscreen lifecycle hooks. | `Scene`, `Asset`, `SceneRendering`, `Editor`, `entt/`, `Jolt/`, `imgui.h` |
| **Level 2** | `Renderer` (`OBJECT`) | Modernized `RenderQualityPreset` (`Low`/`Medium`/`High`/`Ultra`), calibrated `SceneRenderSettings` production defaults, cleanup of stale OpenGL/M15 budget strings, unified `RenderCapabilities` verification. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor`, `Jolt/` |
| **Level 4** | `SceneRendering` (`Engine/SceneRendering`) | Per-pass GPU/CPU/VRAM telemetry wiring into `ProfilerSession`, conditional `RHIPrimaryCommandBatch` integration (if gated), obsolete prototype/shim deprecation, `RenderWorker` soak verification. | `<imgui.h>`, `Editor` headers |
| **Level 5** | `Editor`, `EditorUI`, `Runtime`, `Tests` | `ProfilerPanel` summary export parity, Editor tooltips/docs reflecting new defaults, `KiteM30*` CTest targets (`tests/CMakeLists.txt`), `ImageParity` helper, `verify_runtime_export.py` (`5/5` Shipping `KITE_ENABLE_PROFILER=0`). | Direct `Kite/RHISceneRenderer.hpp` inclusion (`RenderService.hpp` only) |

---

## 3. Qualification & Rollout Data-Flow Architecture

```mermaid
flowchart LR
    subgraph W0 ["Wave 0: Telemetry v2 & Harness"]
        Acc["BenchmarkTelemetryAccumulator<br/>(Unbounded Stream + Schema v2)"] --> Suite["Standardized Benchmark Matrix<br/>(M15-M29E + M31-M35 + M40)"]
    end

    subgraph W1 ["Wave 1: Parity & Telemetry Gate"]
        Suite --> Parity["Pass-Aware D3D12 vs Vulkan Parity<br/>(PSNR >= 40 dB, SSIM >= 0.985)"]
        Suite --> Perf["Cross-Pass GPU/CPU Scorecard<br/>(Record p95 > 3.0 ms Gate)"]
        Perf -->|"If p95 > 3.0 ms"| Batch["Qualify RHIPrimaryCommandBatch"]
        Perf -->|"If p95 <= 3.0 ms"| Single["Keep RenderWorker Single-Record"]
    end

    subgraph W2 ["Wave 2: Stress, Soak & Packaging"]
        Parity --> Stress["Multi-Queue Device-Lost Recovery<br/>+ M40 Resize/DPI + 1000-Frame Soak"]
        Stress --> Pkg["KTDC/KTPK v2 + Startup Audit<br/>+ Shipping KITE_ENABLE_PROFILER=0"]
    end

    subgraph W3 ["Wave 3: Cutover & Era 6 Handoff"]
        Batch --> Cutover["Tier-A Default Cutover<br/>+ RenderQualityPreset (ACES Filmic)"]
        Single --> Cutover
        Pkg --> Cutover
        Cutover --> Handoff["M30 Closure & Master Scorecard<br/>(Feeds M36, M37, M38, M39)"]
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.6`) & Explicit Non-Goals

### 4.1 Streaming Telemetry & `ExportSummaryJson` `schemaVersion: 2` (`C30-03`, `C30-10`)
- **Unbounded Benchmark Accumulation:** `ProfilerSession::FrameHistoryCapacity` (`240`) remains untouched for Editor live graphing, while an opt-in `BenchmarkTelemetryAccumulator` summarizes unlimited frame loops (`1,000+` frames) in `O(1)` memory per frame (running percentile reservoirs/sorted frame arrays + per-pass accumulators) so zero frames are truncated.
- **Summary JSON v2 Contract:** `ExportSummaryJson` upgrades to `"schemaVersion": 2` containing:
  - `metadata`: `gpuName`, `driverVersion`, `vramBytes`, `cpuName`, `osBuild`, `backend` (`Direct3D12`/`Vulkan`), `buildConfig` (`Debug`/`Release`), `resolution`, `renderScale`, `qualityPreset`, `commitHash`.
  - `cpuMs` & `gpuMs`: `min`, `p50`, `p95`, `p99`, `max`, `avg`, plus sub-budgets (`extractionMs`, `commandRecordMs`, `workerJobMs`, `simulationLodMs`, `physicsStepMs`, `vfxCpuMs`).
  - `gpuPasses[]`: per-pass `name`, `group`, `queue` (`Graphics`/`AsyncCompute`/`AsyncCopy`), `p50Ms`, `p95Ms`, `maxMs`, `drawCalls`, `indirectDraws`, `dispatches`, `triangles`.
  - `asyncQueueOverlapRatio` & `memory`: [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) `PhysicalBacking` vs `LogicalBreakdown` (`UnifiedGeometryArena`, `NaniteFixedSlotPagePool`, `VSMPhysicalPagePool`, `TransientDeformedArena`, `RHITransientUnaliased`, `RHITransientAliased`) + `PhysicsTempAllocator` peak/malloc-fallback counts.

### 4.2 Pass-Aware Image Parity & Fallback Matrix (`C30-02`)
- **Differential Thresholds:** Every D3D12 vs Vulkan 1.3 comparison and single-queue vs M29B multi-queue/aliased comparison evaluates:
  - **PSNR:** $\text{PSNR} \ge 40.0\text{ dB}$
  - **SSIM:** $\text{SSIM} \ge 0.985$
  - **Channel Error Tail:** **`p99.9` $\Delta\text{RGB} \le 4/255$** for deterministic static passes; **`p99.5` $\Delta\text{RGB} \le 4/255$** for temporal/stochastic/dithered passes (`TAA`, `LODTemporalDither`, `GTAO` IGN, `VolumetricFog` temporal jitter). Failures automatically save side-by-side and amplified difference PNGs under `artifacts/m30_parity/`.
- **Fallback Verification Matrix:** Automated capability overrides verify clean degradation with visible diagnostics on: `CPUForward`, `BindlessTier=0`, `MeshShaders=false`, `SoftwareRasterizer64=false`, `SupportsAsyncCompute=false`, `SupportsTransientResourceAliasing=false`, `ForceM23Shadows=true`, and `BackendFeature::RayTracing = Fallback` (confirming M16 RT remains cleanly deferred without crashes or false errors).

### 4.3 Conditional `RHIPrimaryCommandBatch` Gate (`C30-03`)
- Because M29B decouples command recording onto [`RenderWorker`](../../../Engine/SceneRendering/include/Kite/RenderWorker.hpp), multi-threaded secondary/primary command recording adds synchronization complexity without benefit unless CPU recording itself is a bottleneck.
- **Strict Quantitative Rule:** Measure `commandRecordMs.p95` across the heaviest M26/M29/M33–M35 scenes on `RenderWorker`:
  - If **`commandRecordMs.p95 > 3.0 ms`**, activate and qualify [`RHIPrimaryCommandBatch`](../../../Engine/RHI/include/Kite/RHI/RHIParallelRecording.hpp) view/bucket parallel recording (`SupportsParallelCommandRecording` qualified).
  - If **`commandRecordMs.p95 <= 3.0 ms`**, leave `SupportsParallelCommandRecording = false` and document the measured headroom (`No Phantom Optimizations`).

### 4.4 Multi-Queue Device-Lost Recovery, M40 DPI/Resize & `1,000`-Frame Soak (`C30-04`)
- **Device-Lost Fault Injection:** Uses [`ScopedRHIFault`](../../../Engine/RHI/include/Kite/RHI/RHIFaultInjection.hpp) to inject `DXGI_ERROR_DEVICE_RESET` / `VK_ERROR_DEVICE_LOST` mid-frame while `AsyncComputeQueue`, `AsyncCopyQueue`, physical transient aliasing, `RenderWorker`, and `enkiTS` Async PSO workers are active. Pass criteria: M29B GPU Crash Breadcrumbs record the active `(Queue, PassName, FrameIndex)`, timeline fences/heaps tear down cleanly, `DeviceEpoch` advances, and rendering resumes with `0` crashes or validation errors.
- **Window/DPI/Soak Matrix:** Sweeps high-frequency viewport resizes, minimize/restore, fullscreen toggle, and DPI scaling transitions (including M40 borderless custom titlebar & `EditorIconAtlas` rebuilds in [`Window.cpp`](../../../Engine/Platform/src/Window.cpp)), followed by `1,000`-frame Release standalone soaks confirming `mem_delta_bytes == 0` and clean MSVC CRT debug heap shutdown.

### 4.5 Modernized `RenderQualityPreset` & Tier-A Cutover (`C30-05`, `C30-06`)
[`RenderQualityPreset.cpp`](../../../Engine/Renderer/src/RenderQualityPreset.cpp) and [`SceneRenderSettings.hpp`](../../../Engine/Renderer/include/Kite/SceneRenderSettings.hpp) are updated to calibrate and apply complete modern presets (replacing stale OpenGL/M15 strings, and defaulting `SceneRenderSettings` to `RenderQualityPreset::High` production defaults):

| Setting | `Low` | `Medium` | `High` (Default) | `Ultra` |
|---|---|---|---|---|
| `GeometryRouteMode` | `Auto` (`GPUIndirectLOD` / `CPUForward` fallback) | `Auto` (`VisibilityIndexed`) | `Auto` (`VisibilityMeshShader` / `Indexed`) | `Auto` (`VisibilityMeshShader` / `Indexed`) |
| `EnableClusteredLighting` / `EnableBindlessMaterials` | `true` / `true` *(when native)* | `true` / `true` | `true` / `true` | `true` / `true` |
| `EnableDecals` | `false` | `true` | `true` | `true` |
| `EnableShadows` / `EnableVirtualShadowMaps` | `true` / `false` (`M23` CSM) | `true` / `false` (`M23` CSM) | `true` / `true` (`64 MB` pool) | `true` / `true` (`96–128 MB` pool) |
| `EnableToneMapping` / `ToneMappingMode` | `true` / `0` (`ACES Filmic`) | `true` / `0` (`ACES Filmic`) | `true` / `0` (`ACES Filmic`) | `true` / `0` (`ACES Filmic`) |
| `AntiAliasing` (`FXAA` / `TAA`) | `FXAA` (`TAA = false`) | `FXAA` (`TAA = false`) | `TAA` (`FXAA = false`) | `TAA` (`FXAA = false`) |
| `EnableGTAO` / `HalfResAO` | `true` (`2×3`) / `true` | `true` (`4×4`) / `true` | `true` (`8×7`) / `true` | `true` (`8×8`) / `true` |
| `EnableContactShadows` / `EnableSSR` / `EnablePlanarReflections` | `false` / `false` / `false` | `true` / `true` / `false` | `true` / `true` / `true` (`0.50`) | `true` / `true` / `true` (`0.75`) |
| `EnableVolumetricFog` / `FogQuality` | `true` / `Low` | `true` / `Medium` | `true` / `High` | `true` / `Ultra` |
| `EnableBloom` / `EnableAutoExposure` | `false` / `false` | `true` / `true` | `true` / `true` | `true` / `true` |
| `DRS RenderScale` (`M29B`) | `0.75` (or `1.0` w/ DRS) | `0.85` (or `1.0`) | `1.00` | `1.00` |
| `EnableDDGI` / `EnableRayTracing` | `false` / `false` | `false` / `false` | `false` / `false` | `opt-in` / `false` (`M16` Deferred) |

### 4.6 Promotion Governance, Reproducibility & Explicit Non-Goals (`C30-11`, `C30-12`)
- **Tiered Promotion Policy:**
  - *Tier A (Production Default):* Passes D3D12 & Vulkan 1.3 CTest + parity (`PSNR >= 40 dB`, `SSIM >= 0.985`), `0` validation errors, `p99 <= 16.6 ms` (60 FPS at calibrated target resolution/preset), and `1,000`-frame soak leak-free. Covers `M22` Sim LOD, `M23`/`M26` Nanite & `VPAG`, `M28` Decals/Cubemap Probes, `M29` VSM & opt-in Skeletal Nanite, `M29B` Unified RDG/Aliasing/`AsyncCompute`/`AsyncCopy`/`RenderWorker`/Async PSO/DRS, `M29C` `KTDC ANIM`/`48 B` vertex/SIMD pose, `M29D` Lock-Free Physics/`OpenWorld` preset, and `M29E` Parallel/Radix/Clustered VFX.
  - *Tier B (Opt-In / Experimental):* Experimental DDGI (prior to M37 3-Cascade Clipmap), optional `KITE_PHYSICS_DOUBLE_PRECISION=ON` build variant (`M29D`), `SupportsParallelCommandRecording` if un-gated, and `OctahedralProbes` (`Hold (Cubemap Default)` per M28 evaluation).
  - *Tier C (Hardware Fallback):* Classical `IndexedIndirect` / `CPUForward`, `M23CascadedAndLocal` shadows, single-queue serialization, and unaliased transient targets on constrained GPUs/drivers.
- **Local Qualification vs Multi-Vendor Sign-Off:** Single-workstation runs on one GPU vendor qualify **Local Qualification** across D3D12 + Vulkan 1.3; cross-vendor `>= 2` GPU vendor sign-off (and any unavailable interactive OS DPI harness) MUST be explicitly logged in `M30_CLOSURE_REPORT.md` under a **`NOT RUN`** ledger per [`GEMINI.md`](../../../GEMINI.md) rather than claimed or assumed.
- **Reproducibility & Optimization Discipline:** Every published number records GPU/driver/VRAM/CPU/OS/resolution/backend/Debug-vs-Release/commit hash. Micro-optimizations that complicate code without `>= 0.2 ms` measured frame-time gain are rejected (*No Phantom Optimizations*).
- **Explicit Non-Goals (Deferred Beyond M30):**
  - **`AgX` & `ACES 2.0` ToneMapping, Physical Sky, Volumetric Clouds, 3-Cascade DDGI, Stochastic SSR Denoiser, IES/Cookies, LUT/DOF/Motion Blur:** Owned by [M37](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md).
  - **Hardware Ray Tracing (`RT-01`..`RT-09`):** Deferred under M16 RT; M30 verifies only clean `Fallback` policy & diagnostics.
  - **`MaterialInstance` / `MaterialFunction` / `70+` Nodes / Mip Streaming:** Owned by [M36](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md).
  - **Morph Targets / Full-Body IK / DQS / Motion Matching:** Owned by [M38](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md).
  - **GPU `CurlNoise` / Depth Collision / Half-Res Particles / Particle Lights / Beams:** Owned by [M39](../MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md).
