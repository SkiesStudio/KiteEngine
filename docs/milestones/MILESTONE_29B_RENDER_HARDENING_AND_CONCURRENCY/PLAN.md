# Milestone 29B — Render Architecture Hardening, Concurrency & Transient VRAM Plan

- **Status:** Proposed — executes immediately after [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md), **in parallel with [M29C](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/PLAN.md), [M29D](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/PLAN.md), and [M29E](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/PLAN.md)** directly before [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) (`M29 → (M29B || M29C || M29D || M29E) → M30`; M29B owns `VFXTranslucentPass.cpp` decomposition & `AsyncComputeQueue` RDG scheduling cleanly alongside M29E's compute/CPU VFX optimizations); execution starts only when explicitly released.
- **Execution Structure:** **5 Release Waves / 10 Batches (`M29B-A0`..`M29B-E2`) / 20 Atomic Checkpoints (`M29B-A0.1` → `M29B-E2.2`)** across Phases `58B.0`–`58B.4`, covering all **14 canonical requirements (`C29B-01`..`C29B-14`)**.
- **Baseline:** Post-[M24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/PLAN.md) (100% NRI core, M24 telemetry/timestamps), [M25](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/PLAN.md) (god-file decomposition discipline), [M26](../MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/PLAN.md) (Nanite Two-Stage VisBuffer & `VPAG` streaming), [M28](../MILESTONE_28_SCENE_RENDERING/PLAN.md) (Probes/Decals/Routes), and [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) (Virtual Shadow Maps & Compute Skeletal Nanite).
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Watchdog Governance:** Wrap every multi-second build, CTest, capture, benchmark, and soak command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & `-L cpu` tests, and keep `-L gpu` tests sequential (`-j 1`) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves, Non-Goals & Handoffs

1. **Wave 0 (`M29B-A0`–`A1`, Phase `58B.0`) — `Engine/SceneRendering` Feature Modularization & Legacy Cleanup:** Refactor monolithic `RHISceneRenderer` + `RHISceneRendererPasses.cpp` into composable **`IRenderFeature`** modules (`RenderFeatureRegistry`), mechanically split oversized translation units (`VisibilityBufferPass.cpp`, `VisibilityBufferScenePass.cpp`, `RHISceneRendererPasses.cpp`, `VFXTranslucentPass.cpp`, `SceneExtraction.cpp`, `RHISceneRenderer.cpp`, `SceneDrawListBuilder.cpp`, `VirtualGeometryStreamer.cpp`, `ForwardOpaquePass.cpp`) to `<= 1,000` lines each, remove obsolete single-stage `VisResolve` fallback + duplicate `AlbedoPath`, and unify `RenderCapabilities` with live `RHIDeviceCapabilities`.
2. **Wave 1 (`M29B-B1`–`B2`, Phase `58B.1`) — Zero-String `RenderWorld` 2.0, Texture/Material Cache Fast-Paths, Scratch Arena & Delta GPU Upload:** Replace per-instance heap `std::string`s and small vectors in `RenderWorld` with compact handle-indexed `RenderMaterialTable` / `RenderMeshTable` records (preserving M33/M35 plugin contracts); replace `ImageTextureCache`'s hardcoded `256`-texture eviction limit with a VRAM-budgeted LRU pool (`M24` telemetry) and fix `MaterialTextureCache::Get()` fast-path lookup + `MaterialDedupeKey` integer-only `TextureHandles` + cached `FilterCustomCapabilities`; allocate snapshot slices from a M24 linear scratch arena with `std::move` worker handoff; and wire M22 dirty-transform flags into `GPUInstanceStream` for incremental dirty-only GPU uploads.
3. **Wave 2 (`M29B-C1`–`C2`, Phase `58B.2`) — Unified RDG & Physical Transient VRAM Aliasing:** Merge `RenderGraph` and `RenderTransientGraph` into one Unified RDG managing transient allocations, enable `SupportsPlacedResources = true` and `SupportsTransientResourceAliasing = true` (D3D12 Placed Resources & Vulkan Memory Aliasing, `30%–50%` transient VRAM savings), implement per-mip/per-slice subresource barrier tracking + barrier batching + Dead-Pass Culling, and publish metrics to M24 `MemoryTelemetryRegistry`.
4. **Wave 3 (`M29B-D1`–`D2`, Phase `58B.3`) — Multi-Queue GPU (`AsyncCompute` + `AsyncCopy`), Lighting Shader Hot-Paths, `RenderWorker` & Async PSO:** Acquire hardware `AsyncComputeQueue` (`SupportsAsyncCompute = true`) and `AsyncCopyQueue` with automatic single-queue fallback; schedule independent compute (`VFXSimulation`, `ClusterLightCull`, `GTAO`, `FroxelFog`) via RDG Timeline Semaphores while optimizing `ClusterLightCull.hlsl` (depth-driven Active-Cluster mask, 1-pass cull, wave-reduced telemetry), `VolumetricFog.hlsl` (`space3` clustered light lists + `1` jittered shadow sample), and fallback CSM (`8–12`-tap rotated Poisson); offload `VPAG` / mesh / future M36 mip streaming onto DMA `AsyncCopyQueue`; enable true Async Render Thread (`SupportsRenderWorkerOwnership = true` with `2–3` frames in flight); and ship hitch-free `enkiTS` Async PSO compilation atop `RHIDriverPipelineCache`.
5. **Wave 4 (`M29B-E1`–`E2`, Phase `58B.4`) — DRS Internal/Output Scale, GPU Crash Breadcrumbs & M30 Handoff:** Decouple `InternalRenderExtent` (`50%–100%` `RenderScale`) from `OutputDisplayExtent` in `ViewContext` + temporal upscaling hook, implement per-pass/per-queue GPU Crash Breadcrumbs integrated with `DeviceEpoch` recovery, execute full Debug/Release D3D12 & Vulkan verification (`check_architecture.py` `0` violations, `verify_runtime_export.py` `5/5`), and archive `docs/reviews/M29B_CLOSURE_REPORT.md` handing cleanly off to [M30](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md).

**Explicit Non-Goals:** Multi-threaded secondary command recording (`SupportsParallelCommandRecording`) stays excluded unless M30 `C30-03` telemetry proves CPU recording exceeds `3.0 ms` (gated behind conditional `RHIPrimaryCommandBatch`); full retained `FScene` ECS proxy rewrite is deferred unless post-M34 scenes exceed `RenderWorld` 2.0 budgets; zero new visual rendering features are added here (`M36`/`M37` own those).

**Cross-Milestone Handoffs:**
- Consumes completed **M24–M29** pipelines (`Nanite`, `VSM`, `Octahedral Probes`, `DBuffer Decals`, `ComputeSkeletalNanite`).
- Feeds production-hardened modular rendering, Unified RDG, VRAM aliasing, Async Render Thread, Multi-Queue (`AsyncComputeQueue` + `AsyncCopyQueue`), Async PSO, and DRS directly into [**M30 Performance Rollout**](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) for official benchmarking/soak qualification, [**M36 Material System 2.0**](../MILESTONE_36_MATERIAL_SYSTEM_2_0/PLAN.md) (`AsyncCopyQueue` mip streaming + Async PSOs), and [**M37 Lighting & Atmosphere 2.0**](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/PLAN.md) (`IRenderFeature` registration + `AsyncComputeQueue` scheduling for Clouds/DDGI/SSR).

---

## 2. Atomic Checkpoint Schedule (`M29B-A0.1`..`M29B-E2.2`)

### Wave 0 — `Engine/SceneRendering` Feature Modularization & Legacy Cleanup (`M29B-A0.1`..`M29B-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29B-A0.1** | `C29B-01` | `Engine/Renderer/` (`RenderGraph.hpp`, `RenderPass.hpp`), `Engine/SceneRendering/` (`RHISceneRenderer.hpp`, new `RenderFeature.hpp/.cpp`) | Introduce `IRenderFeature` + `RenderFeatureRegistry` contract (`Setup` / `Record`), slim `RHISceneRenderer` down to coordinator + shared frame registry without breaking M28/M29 pass behavior. |
| **M29B-A0.2** | `C29B-01` | `Engine/SceneRendering/src/` (`RHISceneRenderer.cpp`, `RHISceneRendererPasses.cpp`, `SceneExtraction.cpp`, `VirtualGeometryStreamer.cpp`) | Mechanically extract Feature modules (`VisibilityGeometryFeature`, `VirtualShadowFeature`, `ForwardOpaqueFeature`, `LightingReflectionsFeature`, `AtmospherePostFeature`, `VFXFeature`) keeping each TU `<= 1,000` lines. |
| **M29B-A1.1** | `C29B-01` | `Engine/SceneRendering/src/` (`VisibilityBufferPass.cpp`, `Passes/VisibilityBufferScenePass.cpp`, `Passes/SceneDrawListBuilder.cpp`, `Passes/VFXTranslucentPass.cpp`, `Passes/ForwardOpaquePass.cpp`) | Mechanically decompose oversized pass implementations (`Cull/Indirect`, `Raster`, `Stage1MaterialEval`, `Stage2DeferredLight`, `Visualize`, `DrawListBuild`) to `<= 1,000` lines/file (`0` behavioral diffs). |
| **M29B-A1.2** | `C29B-02` | `Engine/Renderer/` (`RenderCapabilities.cpp`, `RenderBackendPolicy.*`, `RenderWorld.hpp`), `Engine/SceneRendering/`, `Tests/` (`Test_M29BFeatureModularity.cpp`) | Retire legacy single-stage `VisResolve` fallback + duplicate `RenderMaterialData::AlbedoPath`, unify `RenderCapabilities` with live `RHIDeviceCapabilities`, verify `KiteM29BFeatureModularityTests` (`<= 64`-DWORD parity, `0` leaks). |

### Wave 1 — Zero-String `RenderWorld` 2.0, Scratch Arena & Delta GPU Upload (`M29B-B1.1`..`M29B-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29B-B1.1** | `C29B-03` | `Engine/Renderer/` (`RenderWorld.hpp`, `RenderContracts.cpp`, `ImageTextureCache.cpp`), `Engine/SceneRendering/` (`SceneExtraction.cpp`, `MaterialTextureCache.cpp`, `Passes/SceneDrawListBuilder.cpp`) | Replace per-instance `std::string` paths & inline `std::vector`s in `RenderMeshInstance` / `RenderMaterialData` with dense handle indices (`RenderMaterialTable`, `RenderMeshTable`); lift `256`-texture cap in `ImageTextureCache` to a VRAM-budgeted LRU pool (`M24` telemetry); fix `MaterialTextureCache::Get()` cache check before `LoadImageSource`, strip `TexturePaths` from `MaterialDedupeKey`, and cache `FilterCustomCapabilities` by `(SceneRevision, MaterialGeneration)`. |
| **M29B-B1.2** | `C29B-03` | `Engine/Core/` (`MemoryTelemetry.hpp`), `Engine/SceneRendering/` (`RenderWorker.hpp/.cpp`, `SceneExtraction.cpp`, `RenderSnapshotQueue.cpp`) | Back ephemeral extraction arrays with M24 `TrackedTempAllocator` linear scratch arena and replace `RenderWorkerFrame` deep copies with zero-copy `std::move` snapshots (`0` steady-state heap allocs). |
| **M29B-B2.1** | `C29B-04` | `Engine/SceneRendering/` (`GPUInstanceStream.*`, `SceneExtraction.cpp`), `Engine/Scene/` (M22 dirty flags read-only bridge) | Implement persistent slot mapping + M22 dirty-transform delta sync in `GPUInstanceStream` so unchanged static instances skip per-frame `space1`/`space8` transform & material re-upload. |
| **M29B-B2.2** | `C29B-03`, `C29B-04` | `Tests/` (`Test_M29BExtractionAndDeltaUpload.cpp`, `Tests/CMakeLists.txt`) | Add `KiteM29BExtractionAndDeltaUploadTests` verifying `0` hot-path `std::string` allocs, `> 512` concurrent textures with `0` steady-state eviction thrashing/re-uploads, identical visual output on static/moving/added/removed/M33 procedural & M35 instanced draws, and measured extraction speedup at `N=10,000` instances. |

### Wave 2 — Unified RDG & Physical Transient VRAM Aliasing (`M29B-C1.1`..`M29B-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29B-C1.1** | `C29B-05` | `Engine/Renderer/` (`RenderGraph.hpp/.cpp`, `RenderTransientGraph.hpp/.cpp`, `RenderTransientFrame.hpp/.cpp`) | Unify `RenderGraph` + `RenderTransientGraph` into one Unified RDG managing imported leases (`Import`) and graph-owned transient allocations (`CreateTexture`/`CreateBuffer`) with Dead-Pass Culling across multi-view (`Main`, `PiP`, `Probe`, `Thumbnail`). |
| **M29B-C1.2** | `C29B-05` | `Engine/Renderer/` (`RenderGraph.*`), `Engine/RHI/` (`RHIBarrier.hpp/.cpp`) | Add subresource `(MipRange, ArraySliceRange)` transition state tracking and automatic `CmdBarrier` batching; eliminate manual ad-hoc barriers in Hi-Z mip chains, Bloom pyramid, Octahedral probe prefilter, and VSM clipmaps. |
| **M29B-C2.1** | `C29B-06` | `Engine/RHI/` (`RHIDevice.cpp`, `RHITransientResources.*`), `Engine/Core/` (`MemoryTelemetry.hpp`) | Enable `SupportsPlacedResources = true` and `SupportsTransientResourceAliasing = true` via validated `RHITransientResources::ProbeAliasing()` (D3D12 Placed & Vulkan Memory Aliasing), wiring interval-packed physical heaps + `RHITransientAliased` M24 telemetry (`30%–50%` transient savings). |
| **M29B-C2.2** | `C29B-05`, `C29B-C2.1`, `C29B-06` | `Tests/` (`Test_M29BUnifiedRDGAndAliasing.cpp`, `Tests/CMakeLists.txt`) | Add `KiteM29BUnifiedRDGAndAliasingTests` verifying D3D12 & Vulkan aliasing parity (`0` corruption/validation errors, measurable VRAM reduction), exact Dead-Pass Culling, and subresource barrier correctness. |

### Wave 3 — Multi-Queue GPU (`AsyncCompute` + `AsyncCopy`), `RenderWorker` & Async PSO (`M29B-D1.1`..`M29B-D2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29B-D1.1** | `C29B-07` | `Engine/RHI/` (`RHIDevice.hpp/.cpp`, `RHICommon.hpp`), `Engine/Renderer/` (`RenderGraph.*`, `RenderCapabilities.cpp`) | Acquire hardware `AsyncComputeQueue` (`SupportsAsyncCompute = true`) & `AsyncCopyQueue` with automatic single-queue fallback + RDG Timeline Semaphore insertion across D3D12 and Vulkan 1.3. |
| **M29B-D1.2** | `C29B-07`, `C29B-08` | `Engine/SceneRendering/` (`Passes/VFXSimulationPass.*`, `Passes/ClusterLightCullPass.*`, `Passes/GTAOPass.*`, `Passes/FroxelFogPass.*`, `VirtualGeometryStreamer.*`), `Engine/Resources/Shaders/` (`ClusterLightCull.hlsl`, `VolumetricFog.hlsl`, `SurfaceLightingCommon.hlsli`) | Schedule `VFXSimulation`, `ClusterLightCull`, `GTAO`, and `FroxelFog` onto `AsyncComputeQueue`; optimize `ClusterLightCull.hlsl` (depth Active-Cluster bitmask, single-pass cull, wave-reduced telemetry), wire `VolumetricFog.hlsl` to `space3` clustered light lists + `1`-tap jittered shadow sample, reduce fallback CSM PCF to rotated `8–12`-tap Poisson + IGN, and move `VPAG` / mesh / M36 mip streaming uploads onto `AsyncCopyQueue` DMA guarded by `RHICompletionToken`. |
| **M29B-D2.1** | `C29B-09`, `C29B-10` | `Engine/RHI/` (`RHIDevice.cpp`, `RHIDriverPipelineCache.*`, `RHIPipeline.*`), `Engine/SceneRendering/` (`RenderWorker.*`, `MaterialGraphCompileQueue.cpp`) | Complete `SupportsRenderWorkerOwnership = true` (`RenderWorker` dedicated thread + isolated `2–3` frame-in-flight upload rings running parallel to Main/ECS) and implement `enkiTS` Async PSO background compilation with deterministic placeholder fallback (`0` stutter). |
| **M29B-D2.2** | `C29B-07`..`C29B-10` | `Tests/` (`Test_M29BMultiQueueAndConcurrency.cpp`, `Tests/CMakeLists.txt`) | Add `KiteM29BMultiQueueAndConcurrencyTests` verifying Compute overlap, `ClusterLightCull`/`VolumetricFog`/`Poisson CSM` GPU speedup + `PSNR >= 40 dB` parity (`256–1,024` lights), Copy DMA parity, Async Render Thread race/leak freedom (`500`-frame stress), and hitch-free cold Async PSO fallback (`0` validation errors). |

### Wave 4 — DRS Internal/Output Scale, GPU Crash Breadcrumbs & M30 Handoff (`M29B-E1.1`..`M29B-E2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29B-E1.1** | `C29B-11` | `Engine/Renderer/` (`ViewContext.hpp/.cpp`, `SceneRenderSettings.hpp`), `Engine/SceneRendering/` (`Passes/PostProcessPass.*`), `Engine/UI/` | Split `ViewContextInput` into `InternalRenderExtent` (`RenderScale` `0.50f–1.00f`) & `OutputDisplayExtent` with clean TAA/Temporal Upscaler output prior to Post/Canvas2D HUD + Editor UI slider. |
| **M29B-E1.2** | `C29B-12` | `Engine/RHI/` (`RHIDevice.*`, `RHIFaultInjection.*`, `RHIDiagnostics.*`), `Engine/SceneRendering/` (`RHISceneRenderer.cpp`) | Add lightweight ring-buffered GPU Crash Breadcrumbs stamped at pass/queue boundaries, feeding exact `(Queue, PassName, FrameIndex)` attribution into `RHIDevice::ObserveResult` prior to multi-queue `DeviceEpoch` recovery. |
| **M29B-E2.1** | `C29B-13` | `Engine/UI/` (`ProfilerPanel.*`), `verify_runtime_export.py`, `scripts/check_architecture.py` | Surface multi-queue timeline & transient VRAM aliasing breakdown in M24 `ProfilerPanel`; run full D3D12 & Vulkan Debug/Release regression, multi-queue simulated `DEVICE_LOST` stress, `check_architecture.py` (`0` violations), and `verify_runtime_export.py` (`5/5` Shipping Strict VFS). |
| **M29B-E2.2** | `C29B-14` | `docs/reviews/M29B_CLOSURE_REPORT.md` | Archive `M29B_CLOSURE_REPORT.md` with complete commit ledger, `C29B-01`..`C29B-14` traceability audit, Measured Before/After micro-profile deltas, and clean handoff into **M30 Performance Rollout**, **M36**, and **M37**. |

---

## 3. Canonical Requirement Traceability Matrix (`C29B-01`..`C29B-14`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C29B-01` | `IRenderFeature` / `RenderFeatureRegistry` slimming + mechanical `<= 1,000`-line TU decomposition of `Engine/SceneRendering` | `M29B-A0.1`–`M29B-A1.1` | §1.1, §4.1 | `KiteM29BFeatureModularityTests` | Pending |
| `C29B-02` | Legacy single-stage `VisResolve` & `AlbedoPath` removal + unified `RenderCapabilities` / `RHIDeviceCapabilities` truth | `M29B-A1.2` | §1.1, §4.1 | `KiteM29BFeatureModularityTests` | Pending |
| `C29B-03` | Zero-String `RenderWorld` 2.0, VRAM-budgeted `ImageTextureCache` (`> 512` textures), `MaterialTextureCache` fast-path, `MaterialDedupeKey` integer handles & `TrackedTempAllocator` scratch arena | `M29B-B1.1`, `M29B-B1.2`, `M29B-B2.2` | §1.2, §4.2 | `KiteM29BExtractionAndDeltaUploadTests` | Pending |
| `C29B-04` | Incremental M22 dirty-transform delta GPU upload in `GPUInstanceStream` (`0` unchanged re-uploads) | `M29B-B2.1`, `M29B-B2.2` | §1.2, §4.2 | `KiteM29BExtractionAndDeltaUploadTests` | Pending |
| `C29B-05` | Unified RDG (Transient Allocation + Subresource Mip/Slice Barriers + Barrier Batching + Multi-View Dead-Pass Culling) | `M29B-C1.1`, `M29B-C1.2`, `M29B-C2.2` | §1.3, §4.3 | `KiteM29BUnifiedRDGAndAliasingTests` | Pending |
| `C29B-06` | `SupportsPlacedResources` & `SupportsTransientResourceAliasing` enabled across D3D12/Vulkan + M24 telemetry (`30–50%` savings) | `M29B-C2.1`, `M29B-C2.2` | §1.3, §4.3 | `KiteM29BUnifiedRDGAndAliasingTests` | Pending |
| `C29B-07` | Hardware `AsyncComputeQueue` + Timeline Semaphores (`VFXSim`/`ClusterCull`/`GTAO`/`FroxelFog`) + active-cluster culling, `space3` clustered `VolumetricFog` & rotated Poisson CSM fallback | `M29B-D1.1`, `M29B-D1.2`, `M29B-D2.2` | §1.4, §4.4 | `KiteM29BMultiQueueAndConcurrencyTests` | Pending |
| `C29B-08` | Hardware `AsyncCopyQueue` DMA streaming for `VPAG` pages, meshes & future M36 `.kitetex` mips (`0` graphics stalls) | `M29B-D1.2`, `M29B-D2.2` | §1.4, §4.4 | `KiteM29BMultiQueueAndConcurrencyTests` | Pending |
| `C29B-09` | True Async Render Thread (`SupportsRenderWorkerOwnership = true`, `2–3` frame-in-flight upload rings) parallel to Main/ECS | `M29B-D2.1`, `M29B-D2.2` | §1.5, §4.4 | `KiteM29BMultiQueueAndConcurrencyTests` | Pending |
| `C29B-10` | Hitch-free `enkiTS` Async PSO background compilation atop `RHIDriverPipelineCache` with deterministic fallback | `M29B-D2.1`, `M29B-D2.2` | §1.5, §4.4 | `KiteM29BMultiQueueAndConcurrencyTests` | Pending |
| `C29B-11` | `ViewContext` `InternalRenderExtent` (`50%–100%` Render Scale) vs native `OutputDisplayExtent` DRS/Upscaler seam + crisp HUD | `M29B-E1.1`, `M29B-E2.1` | §1.6, §4.5 | `KiteM29BUnifiedRDGAndAliasingTests`, `KiteM29BMultiQueueAndConcurrencyTests` | Pending |
| `C29B-12` | Per-pass/per-queue GPU Crash Breadcrumbs + verified multi-queue `DEVICE_LOST`/`DXGI_ERROR_DEVICE_RESET` `DeviceEpoch` recovery | `M29B-E1.2`, `M29B-E2.1` | §1.6, §4.5 | `KiteM29BMultiQueueAndConcurrencyTests` | Pending |
| `C29B-13` | Multi-queue `ProfilerPanel` telemetry, D3D12/Vulkan parity, `check_architecture.py` (`0` violations) & `verify_runtime_export.py` (`5/5`) | `M29B-E2.1` | §2, §5 | `ArchitectureBoundaryChecks`, `verify_runtime_export.py` | Pending |
| `C29B-14` | Published `docs/reviews/M29B_CLOSURE_REPORT.md` & clean empirical handoff to M30 / M36 / M37 | `M29B-E2.2` | §1, §4.6 | `KiteM29B*` Closure Audit | Pending |

---

## 4. Verification & Acceptance Gates

1. **Zero Layer Violations:** `python scripts/check_architecture.py --root .` passes with **0 allowances**.
2. **D3D12 + Vulkan 1.3 Dual-Backend Validation:** All `KiteM29B*` CPU/GPU tests pass in both `Debug` (Validation Layers enabled, `0` warnings/errors) and `Release` with `PSNR >= 40 dB` equivalence across single-queue vs multi-queue and unaliased vs aliased paths.
3. **Measurable Hardening Targets (Measured Ahead of M30 Benchmark Qualification):**
   - Steady-state `RenderWorld` extraction & handoff incurs `0` per-instance `std::string` heap allocations, and scenes with `> 512` textures sustain `0` per-frame `ImageTextureCache` eviction re-uploads.
   - Physical transient heap aliasing reduces peak transient render-target VRAM by `>= 30%` on standard `1440p`/`4K` targets where driver aliasing is supported.
   - `ClusterLightCull` active-cluster culling, `space3` clustered `VolumetricFog` (`1`-tap jittered shadow), and rotated Poisson fallback CSM match baseline visual quality (`PSNR >= 40 dB`) with measurable GPU frame-time reduction at `256–1,024` lights.
   - Multi-queue `DeviceEpoch` recovery recovers cleanly from simulated TDR (`DXGI_ERROR_DEVICE_RESET` / `VK_ERROR_DEVICE_LOST`) logging exact breadcrumb `(Queue, PassName)`.
4. **Shipping Runtime Export:** `python scripts/verify_runtime_export.py` passes **5/5** Strict VFS checks.
