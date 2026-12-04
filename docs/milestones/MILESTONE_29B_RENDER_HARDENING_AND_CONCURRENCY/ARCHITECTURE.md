# Milestone 29B — Render Architecture Hardening, Concurrency & Transient VRAM Architecture

- **Status:** Proposed (`Phase 58B.0`–`58B.4` — `5` Release Waves / `10` Batches `M29B-A0`..`M29B-E2` / `20` Atomic Checkpoints `M29B-A0.1`..`M29B-E2.2`, covering `14` Canonical Requirements `C29B-01`..`C29B-14`).
- **Baseline:** Post-[M24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md) (100% NRI D3D12/Vulkan core, [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp), pass-agnostic GPU timestamps), [M25](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md) (mechanical god-file decomposition pattern), [M26](../MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md) (Nanite Two-Stage VisBuffer & `VPAG` streaming), [M28](../MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md) (Probes, Decals & Route Unification), and [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) (Virtual Shadow Maps & Compute Skeletal Nanite).
- **Scheduling & Handoffs:** Executes strictly after **M29** and immediately before **M30** (`M28 → M29 → M29B → M30`), preserving **M30** as an independent empirical benchmark, parity, stress, and release qualification gate ([`M30 ARCHITECTURE`](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md)). Supplies modular `IRenderFeature` extensibility, Physical Transient VRAM Aliasing, `AsyncComputeQueue`, `AsyncCopyQueue`, hitch-free Async PSO compilation, and Internal/Output DRS Render Scale directly to [`M36 Material System 2.0`](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) and [`M37 Open-World Lighting, Atmosphere & Color Pipeline 2.0`](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md) while maintaining full compatibility with [`M33`](../MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md)–[`M35`](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) `RenderWorld` procedural and instanced contracts.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 6 Resolved Structural Rendering Gaps

Following the clean layer discipline audited in [`RENDERING_SYSTEM.md`](../../architecture/RENDERING_SYSTEM.md), **Milestone 29B** hardens the internal runtime architecture of `Engine/RHI`, `Engine/Renderer`, and `Engine/SceneRendering` without adding new visual effects—resolving **6 structural bottlenecks** before M30 rollout and Era 6 world-lighting expansion:

1. **`Engine/SceneRendering` Feature Modularization & God-File Decomposition (`C29B-01`, `C29B-02`):**
   - Today [`RHISceneRenderer.hpp`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp) (`781` lines), [`RHISceneRenderer.cpp`](../../../Engine/SceneRendering/src/RHISceneRenderer.cpp) (`2,346` lines), [`RHISceneRendererPasses.cpp`](../../../Engine/SceneRendering/src/RHISceneRendererPasses.cpp) (`2,935` lines), [`VisibilityBufferPass.cpp`](../../../Engine/SceneRendering/src/VisibilityBufferPass.cpp) (`4,004` lines), [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp) (`3,122` lines), [`VFXTranslucentPass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXTranslucentPass.cpp) (`2,750` lines), [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp) (`2,385` lines), [`SceneDrawListBuilder.cpp`](../../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder.cpp) (`2,331` lines), [`VirtualGeometryStreamer.cpp`](../../../Engine/SceneRendering/src/VirtualGeometryStreamer.cpp) (`2,275` lines), and [`ForwardOpaquePass.cpp`](../../../Engine/SceneRendering/src/Passes/ForwardOpaquePass.cpp) (`2,238` lines) form monolithic translation units that slow compilation and create merge hotspots.
   - *Resolution:* Slim `RHISceneRenderer` to a thin coordinator backed by composable **`IRenderFeature`** modules (`VisibilityGeometryFeature`, `VirtualShadowFeature`, `ForwardOpaqueFeature`, `LightingReflectionsFeature`, `AtmospherePostFeature`, `VFXFeature`) registered via `RenderFeatureRegistry`. Mechanically split each >`1,000`-line source file into single-responsibility TUs (`<= 1,000` lines target), retire the obsolete single-stage `VisResolve` fallback path, drop `RenderMaterialData::AlbedoPath` legacy duplication, and unify [`RenderCapabilities.cpp`](../../../Engine/Renderer/src/RenderCapabilities.cpp) with live `RHIDeviceCapabilities` + [`RenderBackendPolicy`](../../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp).

2. **Zero-Churn `RenderWorld` 2.0 & Dirty-Instance GPU Upload (`C29B-03`, `C29B-04`):**
   - [`RenderWorld.hpp`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp) currently stores heap-allocated `std::string` paths and small `std::vector`s inside every `RenderMeshInstance` / `RenderMaterialData`, and [`RenderWorkerFrame`](../../../Engine/SceneRendering/include/Kite/RenderWorker.hpp#L22-L24) accepts `RenderWorld` by value.
   - *Resolution:* Strip heap `std::string`s and per-instance vectors from hot-path `RenderMeshInstance`/`RenderMaterialData` into immutable per-frame integer handles referencing `RenderMaterialTable` and `RenderMeshTable` (preserving explicit procedural/instanced plugin seams for M33/M35). Allocate ephemeral extraction slices from a M24 linear frame scratch arena (`TrackedTempAllocator`) and hand off `RenderWorkerFrame` via `std::move` (zero deep-copy). Wire M22 dirty-transform flags into [`GPUInstanceStream`](../../../Engine/SceneRendering/include/Kite/GPUInstanceStream.hpp) so static unchanged instances skip per-frame transform/material re-upload (`Delta-Sync` to `space1`/`space8`).

3. **Unified Render Dependency Graph (RDG) + Physical Transient VRAM Aliasing (`C29B-05`, `C29B-06`):**
   - [`RenderGraph.hpp`](../../../Engine/Renderer/include/Kite/RenderGraph.hpp) (sequential whole-texture barrier tracker) and [`RenderTransientGraph.hpp`](../../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp) + [`RenderTransientFrame.hpp`](../../../Engine/Renderer/include/Kite/RenderTransientFrame.hpp) (CPU-only single-queue lifetime planner) are split, while [`RHIDevice.cpp`](../../../Engine/RHI/src/RHIDevice.cpp#L401-L405) disables `SupportsPlacedResources` and `SupportsTransientResourceAliasing`.
   - *Resolution:* Unify `RenderGraph` + `RenderTransientGraph` into one **Unified RDG** owning transient resource creation and interval-packed memory aliasing atop [`RHITransientResources`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp) (`SupportsPlacedResources = true`, `SupportsTransientResourceAliasing = true` on D3D12 Placed Resources and Vulkan Memory Aliasing, saving `30%–50%` transient render-target VRAM at 1440p/4K). Add **subresource mip/slice barrier tracking** (eliminating manual mip barriers in Hi-Z, Bloom, Cubemap/Octahedral prefilter, and VSM clipmaps), **automatic barrier batching** atop [`RHIBarrier`](../../../Engine/RHI/include/Kite/RHI/RHIBarrier.hpp), and **dead-pass culling** so unused passes in secondary views (Reflection Probes, Camera PiP, Thumbnails) are skipped automatically.

4. **Multi-Queue GPU Execution (`GraphicsQueue` + `AsyncComputeQueue` + `AsyncCopyQueue`, `C29B-07`, `C29B-08`):**
   - [`RHIDevice.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIDevice.hpp#L105) currently exposes only `m_GraphicsQueue`, forcing compute and copy uploads onto a single serial stream.
   - *Resolution:* Acquire dedicated hardware **`AsyncComputeQueue`** (`SupportsAsyncCompute = true`) and **`AsyncCopyQueue`** (Transfer/DMA queue) during `RHIDevice::Init` with automatic transparent fallback to `GraphicsQueue` when unsupported. Extend the Unified RDG compiler to insert cross-queue **Timeline Semaphores** automatically: overlap independent heavy compute (`VFXSimulation`, `ClusterLightCull`, `GTAO`, `FroxelFog`, and ready slots for M37 `VolumetricClouds`/`DDGI`) with Shadow/VSM & VisBuffer raster, and offload M26 `VPAG` geometry pages, mesh uploads, and M36 `.kitetex` top-mip streaming onto `AsyncCopyQueue` so streaming causes **0 frame-pacing stalls** on `GraphicsQueue`.

5. **Async Render Thread (`RenderWorker`) & Hitch-Free Async PSO Compilation (`C29B-09`, `C29B-10`):**
   - [`RHIDevice.cpp`](../../../Engine/RHI/src/RHIDevice.cpp#L397) gates `SupportsRenderWorkerOwnership = false` pending thread-ownership and ring-isolation proof.
   - *Resolution:* Complete RHI owner-thread handoff (`MarkRenderWorkerOwnershipSupported`), isolate per-frame upload ring buffers for `2–3` frames in flight, and run Game/ECS/Physics/Animation on Main Thread + `enkiTS` strictly in parallel with `RenderWorker` recording/submitting frame `N-1`. Pair this with hitch-free **Async PSO Compilation** atop [`RHIDriverPipelineCache`](../../../Engine/RHI/include/Kite/RHI/RHIDriverPipelineCache.hpp) and `enkiTS` background workers using deterministic placeholder materials/passes on cold cache misses (`0` gameplay shader-compilation stutters).

6. **Dynamic Resolution Scaling (DRS) Seam & GPU Crash Breadcrumbs (`C29B-11`, `C29B-12`):**
   - [`ViewContext.hpp`](../../../Engine/Renderer/include/Kite/ViewContext.hpp#L53-L68) exposes only a single `Width`/`Height` pair, and multi-queue TDR failures lack pass-level GPU breadcrumb attribution prior to `DeviceEpoch` reset.
   - *Resolution:* Split `ViewContextInput` into **`InternalRenderExtent`** (`50%–100%` Render Scale for VisBuffer, VSM depth mark, Lighting, Reflections, Volumetrics) and **`OutputDisplayExtent`** (Temporal Upscaling + Post-Process + native-resolution Canvas2D UI), creating a clean native plug point for future FSR/DLSS/XeSS/TSR. Add lightweight ring-buffered **GPU Crash Breadcrumbs** stamped before/after pass and queue boundaries so [`RHIFaultInjection`](../../../Engine/RHI/include/Kite/RHI/RHIFaultInjection.hpp) / real TDR recovery logs exact failing queue/pass identity before resetting `DeviceEpoch`.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 29B changes strictly enforce [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` allowances):

| Layer | Module(s) | Owns in M29B | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | `TrackedTempAllocator` frame scratch enhancements, [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) multi-queue/aliasing domains, lock-free Async PSO job helpers. | `RHI`, `Renderer`, `Scene`, `SceneRendering`, `Editor` |
| **Level 1** | `RHI` (`Kite::RHI`) | `AsyncComputeQueue`, `AsyncCopyQueue`, Timeline Semaphore sync, `SupportsPlacedResources` + `SupportsTransientResourceAliasing` ([`RHITransientResources`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp)), `SupportsRenderWorkerOwnership` handoff, Async PSO worker cache, GPU Crash Breadcrumbs ([`RHIDevice`](../../../Engine/RHI/include/Kite/RHI/RHIDevice.hpp)). | `Scene`, `Asset`, `SceneRendering`, `Editor`, secondary MT recording unless needed |
| **Level 2** | `Renderer` (`OBJECT`) | Zero-String `RenderWorld` 2.0 (`RenderMaterialTable`, `RenderMeshTable`), Unified RDG (Transient Allocation + Subresource Mip/Slice Barriers + Barrier Batching + Dead-Pass Culling + Multi-Queue Fence Planner), `InternalRenderExtent` / `OutputDisplayExtent` DRS contract in [`ViewContext`](../../../Engine/Renderer/include/Kite/ViewContext.hpp), unified [`RenderCapabilities`](../../../Engine/Renderer/src/RenderCapabilities.cpp). | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | Unchanged pure-CPU ECS boundary (`DirtyTransform` flags from M22 emitted cleanly to `SceneExtraction` without RHI leakage). | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering` (`Engine/SceneRendering`) | `IRenderFeature` / `RenderFeatureRegistry` slim coordinator ([`RHISceneRenderer`](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp)), modular Feature TUs (`<= 1,000` lines/file), legacy `VisResolve` removal, incremental `GPUInstanceStream` delta upload, Async Copy `VPAG` DMA upload hook, Async Render Thread [`RenderWorker`](../../../Engine/SceneRendering/include/Kite/RenderWorker.hpp), DRS upscale integration, breadcrumb diagnostics. | `<imgui.h>`, `Editor` headers |
| **Level 5** | `Editor`, `Runtime`, `Tests` | Editor Render Scale (`50%–100%`) UI control, M24 `ProfilerPanel` multi-queue timeline & transient VRAM aliasing readouts, `KiteM29B*` CPU/GPU verification suites, `verify_runtime_export.py` parity. | Bypassing `RenderService` |

---

## 3. Unified RDG & Multi-Queue Execution Architecture

```mermaid
flowchart LR
    subgraph CPU ["CPU Parallelism (Frame N vs N-1)"]
        Main["Main Thread + enkiTS<br/>(ECS, M22 Dirty Flags, Physics, Anim)"] -->|"Delta Sync + Zero-String RenderWorld (std::move)"| Worker["Async RenderWorker Thread<br/>(2-3 Frames In Flight, Scratch Arena)"]
        PSOWorker["enkiTS Async PSO Workers<br/>(RHIDriverPipelineCache + Placeholder Fallback)"] -.->|"Ready PSO Swap"| Worker
    end

    subgraph RDG ["Unified RDG Planner (Engine/Renderer)"]
        Cull["Dead-Pass Culling + IRenderFeature Passes"] --> Alias["Interval-Packed Transient VRAM Aliasing<br/>(D3D12 Placed / Vulkan Memory Alias)"]
        Alias --> Sync["Subresource Mip/Slice Barriers + Batching<br/>+ Cross-Queue Timeline Semaphores"]
    end

    subgraph GPU ["Hardware Multi-Queue Execution (Engine/RHI)"]
        GFX["Graphics Queue<br/>(M29 VSM, VisBuffer Raster, Forward+, DRS Post, Breadcrumbs)"]
        COMP["Async Compute Queue<br/>(VFXSim, ClusterLightCull, GTAO, FroxelFog, M37 Compute)"]
        COPY["Async Copy Queue (DMA)<br/>(M26 VPAG Pages, Meshes, M36 Texture Mips)"]
        COPY -->|"Timeline Fence"| GFX
        GFX <-->|"Timeline Fence"| COMP
    end

    Worker --> RDG
    Sync --> GFX
    Sync --> COMP
    Sync --> COPY
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.6`) & Explicit Non-Goals

### 4.1 `IRenderFeature` Modularity & Legacy Cleanup (`M29B-A0`..`A1`)
- **`IRenderFeature` Lifecycle:** Each feature exposes `Setup(RenderFeatureContext&, UnifiedRDGBuilder&)` (resource declarations + pass weights) and `Record(...)` callbacks isolated to its pass cluster. `RHISceneRenderer` no longer stores inline pass buffers for all 20+ stages; passes allocate transient outputs via RDG handles and persistent history via `ViewContext` slots.
- **File Size Budget:** Every non-trivial `.cpp` under `Engine/SceneRendering/src/` is decomposed to **`<= 1,000` lines**, strictly mirroring M25's mechanical refactor discipline (zero behavioral changes during split checkpoints).
- **Single Capability Truth:** [`RenderCapabilities.cpp`](../../../Engine/Renderer/src/RenderCapabilities.cpp) drops hardcoded `SupportsMeshShaders = false` / static tables in favor of direct queries against live `RHIDeviceCapabilities` + [`RenderBackendPolicy`](../../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp).

### 4.2 Zero-String `RenderWorld` 2.0 & Dirty-Instance GPU Upload (`M29B-B1`..`B2`)
- **Handle-Indexed Tables:** `RenderWorld` stores `std::vector<RenderMaterialRecord>` (`RenderMaterialTable`) and `std::vector<RenderMeshRecord>` (`RenderMeshTable`) once per unique asset/material key per snapshot; `RenderMeshInstance` becomes a compact POD-friendly struct referencing `MaterialIndex`, `MeshIndex`, `Transform`, `PrevTransform`, `EntityID`, `DirtyMask`, and optional slice offsets (`SubmeshRangeOffset`, `SubmeshRangeCount`) with **0 per-instance `std::string`s or nested `std::vector`s**.
- **Incremental `GPUInstanceStream`:** Retains slot mappings by `(EntityID / StableUUID)`; only dirty transforms, added instances, or removed swap-back slots are staged into the frame's upload ring buffer. M33 procedural LODs and M35 foliage batches plug into the same slot table cleanly.

### 4.3 Unified RDG, Placed Aliasing, Subresource Barriers & Dead-Pass Culling (`M29B-C1`..`C2`)
- **One Graph API:** Merges `RenderGraph` execution + `RenderTransientGraph` planning into `RenderGraph` v2. External buffers/textures use `Import(...)` (guarded by `RHIResourceLease` + `RHICompletionToken`); transient render targets and compute UAVs use `CreateTexture(...)` / `CreateBuffer(...)` and pack into non-overlapping heap offset intervals via [`RHITransientResources::InitPlaced`](../../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp#L57).
- **Physical Aliasing Validation:** `RHITransientResources::ProbeAliasing()` validates placed resource creation + alias barrier correctness (`RecordAlias`) across D3D12 Enhanced/Legacy and Vulkan 1.3 during init, unlocking `SupportsPlacedResources = true` and `SupportsTransientResourceAliasing = true` and reporting exact `RHITransientAliasingProbe` savings to `MemoryTelemetryRegistry`.
- **Subresource Tracking & Dead-Pass Culling:** Barrier solver tracks `(Resource, MipRange, ArraySliceRange)` independently and merges consecutive transitions into single `CmdBarrier` batches. Passes whose produced outputs have `0` transitive consumers in the target `ViewOutput` are culled automatically before execution.

### 4.4 Multi-Queue GPU (`AsyncComputeQueue` & `AsyncCopyQueue`), `RenderWorker` & Async PSO (`M29B-D1`..`D2`)
- **3-Queue NRI Ownership:** `RHIDevice` creates `m_GraphicsQueue`, `m_ComputeQueue` (`nri::CommandQueueType::COMPUTE`), and `m_CopyQueue` (`nri::CommandQueueType::COPY`), gracefully aliasing `m_ComputeQueue = m_GraphicsQueue` / `m_CopyQueue = m_GraphicsQueue` if hardware/driver exposes a single queue.
- **Selective High-ROI Compute Overlap:** Only independent compute passes verified safe across D3D12 & Vulkan (`VFXSimulation`, `ClusterLightCull`, `GTAO`, `FroxelFog`, plus future M37 `VolumetricClouds`/`DDGI`) default to `Queue::Compute` under RDG Timeline Semaphores; barrier-tight VisBuffer stages stay on `Graphics` to avoid synchronization bubbles.
- **DMA Copy Streaming & RenderWorker:** `AsyncCopyQueue` handles async chunk uploads (`VPAG` pages, procedural buffers, M36 mip tails) guarded by `RHICompletionToken` before Graphics/Compute consumption. `RenderWorker` owns frame `N-1` command recording on its dedicated thread using per-frame-in-flight rings (`QueueCapacity = 3`) without blocking Main Thread frame `N`.
- **Async PSO Compilation:** Missing graphics/compute PSOs dispatch background compilation onto `enkiTS` jobs sharing [`RHIDriverPipelineCache`](../../../Engine/RHI/include/Kite/RHI/RHIDriverPipelineCache.hpp) and substitute a deterministic lightweight fallback material/skip until ready (`0` synchronous main/render-thread hitches).

### 4.5 DRS Scale Seam & GPU Crash Breadcrumbs (`M29B-E1`..`E2`)
- **`InternalRenderExtent` vs `OutputDisplayExtent`:** `ViewContextInput` adds `RenderScale` (`0.50f..1.00f`) + derived `InternalRenderExtent` while keeping `OutputDisplayExtent` at native window/target size. Scene depth, VisBuffer, VSM mark, Lighting, SSR, and Volumetrics execute at `InternalRenderExtent`; TAA/Temporal Upscale outputs `OutputDisplayExtent` prior to Bloom/ToneMapping/Canvas2D HUD.
- **GPU Crash Breadcrumbs:** Ring-buffered small host-visible marker buffer (`WriteBuffer` / marker stamps at pass begin/end per queue) lets `RHIDevice::ObserveResult` capture the exact active queue + pass name when `DXGI_ERROR_DEVICE_RESET` or `VK_ERROR_DEVICE_LOST` occurs before `DeviceEpoch` recovery tears down and recreates pipelines.

### 4.6 Explicit Non-Goals (Intentional Scope Discipline)
- **No Multi-Threaded Secondary Command Buffer Recording (`SupportsParallelCommandRecording`) in M29B:** Because M23/M26/M29 geometry and shadows execute predominantly GPU-Driven (`DispatchIndirect` / `DrawIndexedIndirectCount`), CPU draw-call recording counts are low and secondary command merging in [`RHIParallelRecording.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIParallelRecording.hpp#L27-L30) yields minimal benefit relative to wrapper complexity. Keep optional `RHIPrimaryCommandBatch` view-splitting gated strictly on M30 `C30-03` telemetry demonstrating CPU command recording `> 3.0 ms`.
- **No Full ECS Proxy Rewrite (`Retained FScene` Persistent Mirror) in M29B:** `RenderWorld` 2.0 (Zero-String `RenderMaterialTable`/`RenderMeshTable` + M22 dirty GPU upload into persistent `EntityID`/`StableUUID` slots in [`GPUInstanceStream`](../../../Engine/SceneRendering/include/Kite/GPUInstanceStream.hpp)) delivers `~85%` of CPU extraction savings while preserving 100% compatibility with M33/M34/M35 plugin contracts and Snapshot safety against Undo/Prefab/Hot-Reload desync bugs. M29B's persistent GPU slot table and integer tables serve intentionally as the clean stepping stone if upgrading later to an Unreal `FScene`-style `O(N_dirty)` `Add`/`Update`/`Remove` mirror. **Explicit Graduation Triggers (re-propose only when met):** **(1)** Post-M34 open-world scenes exceed `50,000–100,000+` independent dynamic/static EnTT mesh entities and POD `ExtractRenderWorld` still exceeds a `2–3 ms` CPU budget after M29B, or **(2)** large-scale activation of deferred `M16 Hardware Ray Tracing` requires persistent proxy ownership for long-lived BLAS/TLAS instance updates.
- **No New Rendering Features:** Sky Atmosphere, Volumetric Clouds, Multi-Cascade DDGI, Area Light VSM, and Material Graph 2.0 remain strictly owned by M36 and M37.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Adapter/driver exposes no independent Hardware `COMPUTE` or `COPY` queue | `RHIDevice` cleanly aliases missing queue capability flags (`SupportsAsyncCompute = false`, `SupportsAsyncCopy = false`) and routes RDG passes transparently onto `GraphicsQueue` with `0` validation errors. |
| GPU/driver rejects `SupportsPlacedResources` or `ProbeAliasing()` fails parity check | `SupportsTransientResourceAliasing` stays `false`; Unified RDG falls back automatically to `Committed` / `PlacedUnaliased` backing pools without breaking any pass contract. |
| Async PSO background compilation misses deadline or fails validation | Pass renders deterministic fallback material / prior valid generation (`0` frame stall) and emits structured diagnostic without blocking `RenderWorker`. |
| Multi-queue TDR / `DXGI_ERROR_DEVICE_RESET` / `VK_ERROR_DEVICE_LOST` occurs | Breadcrumb reader logs last executed `(Queue, PassName, FrameIndex)` deterministically, then `DeviceEpoch` recovery invalidates stale transient heaps, fence tokens, and `RenderWorker` frames cleanly. |
| Requested `RenderScale` drops out of supported `[0.50, 1.00]` range | Policy clamps scale cleanly (`InternalRenderExtent >= 64×64`), emits diagnostic, and invalidates temporal `ViewContext` history cleanly via `ViewResetReason::Resize`. |
