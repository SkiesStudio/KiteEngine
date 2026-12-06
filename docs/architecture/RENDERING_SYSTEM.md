# KiteEngine Rendering System Architecture

This document provides the complete architectural reference for **KiteEngine's current Rendering System** across `Direct3D 12` and `Vulkan 1.3` (post-M28 Decals/Octahedral Probes, M29 Virtual Shadow Maps, M29B Unified RDG & Concurrency, M29C `48 B` Packed Skeletal Vertex, M30 Parity & Reliability, M32 Unified Wind, M33–M35 World/Water/Foliage, M36 Material System 2.0, M36B Reversed-Z & Zero-Alloc Blackboard, M37 Open-World Lighting/Atmosphere/Color 2.0, and M37B Deferred Shading-Tile Binning, Live `RenderWorker` & Core TU Hygiene).

For Material authoring, `MaterialInstance`/`MaterialFunction`, Material Graph IR/HLSL compilation, and PBR BRDF internals, see [`MATERIAL_SYSTEM.md`](MATERIAL_SYSTEM.md). For low-level NVIDIA NRI hardware contracts, see [`NRI_INTEGRATION_CONTRACT.md`](../design/NRI_INTEGRATION_CONTRACT.md).

---

## 1. Overview, Architectural Principles & Layer Boundaries

KiteEngine is **100% RHI-native** on **Direct3D 12** and **Vulkan 1.3** via NVIDIA NRI. The rendering stack enforces strict unidirectional dependencies across [`scripts/architecture_rules.json`](../../scripts/architecture_rules.json) (`0` baseline allowances) and maintains **`<= 1,000` lines/file** across every translation unit in `Engine/RHI/src`, `Engine/Renderer/src`, and `Engine/SceneRendering/src`:

- **ECS & Simulation Isolation:** Pure-CPU simulation (`Engine/Scene`, Level 3) and `CameraDirector` never include GPU/RHI or `SceneRendering` headers. Instead, [`SceneExtraction`](../../Engine/SceneRendering/include/Kite/SceneExtraction.hpp) snapshots ECS components into a zero-string/pooled [`RenderWorld`](../../Engine/Renderer/include/Kite/RenderWorld.hpp) value uploaded incrementally by [`GPUInstanceStream`](../../Engine/SceneRendering/include/Kite/GPUInstanceStream.hpp) and passed into [`RenderService`](../../Engine/SceneRendering/include/Kite/RenderService.hpp).
- **Live Pipelined `RenderWorker` Execution:** Dedicated [`RenderWorker`](../../Engine/SceneRendering/include/Kite/RenderWorker.hpp) (`QueueCapacity = 2`) is active by default in both [`KiteRuntime`](../../Runtime/src/RuntimeRenderContext.hpp) (`--sync-render` fallback) and [`KiteEditor`](../../Editor/src/EditorRenderContext.hpp) (via deep-copied [`ImGuiDrawDataSnapshot`](../../Editor/UI/include/Kite/ImGuiDrawDataSnapshot.hpp), async `RHIObjectPicker`, and live `UseAsyncRenderThread` toggle), with `DrainAndWait()` / `StopAndReleaseDevice()` barriers across resize, minimize (`0x0`), M40 DPI rebuilds, and `DeviceEpoch` recovery.
- **Host-Driven Multi-View Execution:** One unified [`RHISceneRenderer`](../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp) executes Main editor/game viewports, Asset/VFX previews, Thumbnails, Camera PiP, and Secondary Camera `rt://` offscreen targets through [`SceneViewDispatcher`](../../Engine/SceneRendering/include/Kite/SceneViewDispatcher.hpp) and [`ViewRequest`](../../Engine/Renderer/include/Kite/ViewRequest.hpp).
- **Zero-Alloc Frame Graph, Blackboard & Transient Aliasing:** Per-frame resource handles are published via [`RenderFrameBlackboard`](../../Engine/Renderer/include/Kite/RenderFrameBlackboard.hpp), scheduled through [`RenderPassScheduler`](../../Engine/Renderer/include/Kite/RenderPass.hpp) (`Configure` -> `Declare` -> `Prepare` -> `Record` -> `Finalize`), dead-pass culled and compiled with zero steady-state allocations in [`RenderGraph`](../../Engine/Renderer/include/Kite/RenderGraph.hpp), and memory-packed across `Graphics` and `AsyncCompute` queues via [`RenderTransientGraph`](../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp).
- **Main-View Reversed-Z:** Main perspective cameras use `Near -> 1.0`, `Far -> 0.0` via [`KiteDepthCommon.hlsli`](../../Engine/Resources/Shaders/KiteDepthCommon.hlsli) (`0.0f` depth clear, `Greater`/`GreaterEqual` PSO comparisons, `InterlockedMax` 64-bit SW VisBuffer, conservative `min`-pyramid Hi-Z), while orthographic directional shadow projections remain isolated on standard depth.
- **Hardware Portability (`<= 64` DWORDs):** All D3D12 Root Signatures and Vulkan pipeline layouts strictly respect `space0`–`space9` ownership and remain `<= 64` DWORDs (`ValidateM23PipelineRootSignature` in [`GeometryVisibilityPolicy.hpp`](../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp)).

```mermaid
flowchart LR
    subgraph MainThread ["Main Thread (Frame N: ECS, Extraction, UI Snapshot)"]
        Scene["Engine/Scene (EnTT ECS, CameraDirector, Animation, Physics)"] -->|"ViewDispatchParams"| Dispatcher["SceneViewDispatcher"]
        Dispatcher -->|"Per-View Camera and CullingMask"| Extract["SceneExtraction -> RenderWorld + CanvasRenderPacket"]
        RTReg["RuntimeRenderTargetRegistry (rt:// Targets)"] --> Dispatcher
        ImGui["ImGuiLayer -> ImGuiDrawDataSnapshot"] --> WorkerQ
    end

    subgraph WorkerThread ["RenderWorker Thread (Frame N-1: RenderService, RDG, Present)"]
        WorkerQ["RenderWorker (QueueCapacity = 2)"] --> Service["RenderService + RenderBackendPolicy"]
        Service --> Renderer["RHISceneRenderer + ViewContext + RenderFrameBlackboard"]
        Renderer --> Scheduler["RenderPassScheduler + IRenderFeature Modules"]
        Scheduler --> Graph["RenderGraph (Zero-Alloc Compile, Dead-Pass Cull, Transient Aliasing)"]
    end

    subgraph RHIAndGPU ["Engine/RHI (Level 1) + Multi-Queue GPU"]
        Graph -->|"D3D12 DXIL and Vulkan 1.3 SPIR-V <= 64 DWORDs"| NRI["Graphics Queue + AsyncCompute Queue + AsyncCopy Queue + Breadcrumbs"]
    end
```

### 1.1 Module Ownership & File Catalog

| Layer | Module | Key Files | Responsibilities |
| :--- | :--- | :--- | :--- |
| **Level 0** | `Engine/Core` | [`Profiler.hpp`](../../Engine/Core/include/Kite/Profiler.hpp), [`MemoryTelemetry.hpp`](../../Engine/Core/include/Kite/MemoryTelemetry.hpp), [`FileSystem.hpp`](../../Engine/Core/include/Kite/FileSystem.hpp) | GPU/CPU timing export (`ExportSummaryJson` `schemaVersion: 2` including M37B tile counters), memory domain telemetry, and `KTPK` v2 Strict VFS slice I/O. |
| **Level 1** | `Engine/RHI` | [`RHIDevice.hpp`](../../Engine/RHI/include/Kite/RHI/RHIDevice.hpp), [`RHICommandBuffer.hpp`](../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp), [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp), [`RHIShader.hpp`](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp), [`RHIResource.hpp`](../../Engine/RHI/include/Kite/RHI/RHIResource.hpp), [`RHIPresentationContext.hpp`](../../Engine/RHI/include/Kite/RHI/RHIPresentationContext.hpp), [`RHITransientResources.hpp`](../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp), [`RHIDiagnostics.hpp`](../../Engine/RHI/include/Kite/RHI/RHIDiagnostics.hpp), [`RHIFaultInjection.hpp`](../../Engine/RHI/include/Kite/RHI/RHIFaultInjection.hpp) | NVIDIA NRI 3-queue device/swapchain/epochs, `RHICompletionToken` & `RHIResourceLease`, `space9` bindless tables, VFS DXC shader library/reflection, placed transient aliasing, GPU crash breadcrumbs, and fault injection. |
| **Level 2** | `Engine/Renderer` | [`RenderWorld.hpp`](../../Engine/Renderer/include/Kite/RenderWorld.hpp), [`RenderFrameBlackboard.hpp`](../../Engine/Renderer/include/Kite/RenderFrameBlackboard.hpp), [`ViewRequest.hpp`](../../Engine/Renderer/include/Kite/ViewRequest.hpp), [`ViewContext.hpp`](../../Engine/Renderer/include/Kite/ViewContext.hpp), [`RenderGraph.hpp`](../../Engine/Renderer/include/Kite/RenderGraph.hpp), [`RenderPass.hpp`](../../Engine/Renderer/include/Kite/RenderPass.hpp), [`RenderTransientGraph.hpp`](../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp), [`RenderBackendPolicy.hpp`](../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp), [`GeometryVisibilityPolicy.hpp`](../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp), [`SceneRenderSettings.hpp`](../../Engine/Renderer/include/Kite/SceneRenderSettings.hpp), [`RenderQualityPreset.hpp`](../../Engine/Renderer/include/Kite/RenderQualityPreset.hpp), [`RenderDiagnostics.hpp`](../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp), [`CanvasRenderer.hpp`](../../Engine/Renderer/include/Kite/CanvasRenderer.hpp) | Pure data contracts, typed frame blackboard, multi-view requests, zero-alloc frame graph & transient aliasing planner, capability & effective-route policies, quality presets, diagnostic structs, batched Canvas2D packet renderer. |
| **Level 3** | `Engine/Scene` | [`CameraDirector.hpp`](../../Engine/Scene/include/Kite/CameraDirector.hpp), [`CameraComponents.hpp`](../../Engine/Scene/include/Kite/CameraComponents.hpp) | Pure-CPU camera rigs (`CameraFollow`, `SpringArm`, `CameraShake`), active view selection, and `CameraPiP` / `RenderTarget` descriptors (`0` RHI/SceneRendering imports). |
| **Level 4** | `Engine/SceneRendering` | [`RenderService.hpp`](../../Engine/SceneRendering/include/Kite/RenderService.hpp), [`RenderWorker.hpp`](../../Engine/SceneRendering/include/Kite/RenderWorker.hpp), [`RenderFeature.hpp`](../../Engine/SceneRendering/include/Kite/RenderFeature.hpp), [`SceneViewDispatcher.hpp`](../../Engine/SceneRendering/include/Kite/SceneViewDispatcher.hpp), [`SceneExtraction.hpp`](../../Engine/SceneRendering/include/Kite/SceneExtraction.hpp), [`RHISceneRenderer.hpp`](../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp), [`VirtualShadowMapManager.hpp`](../../Engine/SceneRendering/include/Kite/VirtualShadowMapManager.hpp), [`UnifiedGeometryArena.hpp`](../../Engine/SceneRendering/include/Kite/UnifiedGeometryArena.hpp), [`VisibilityBufferPass.hpp`](../../Engine/SceneRendering/include/Kite/VisibilityBufferPass.hpp), [`FixedSlotPagePool.hpp`](../../Engine/SceneRendering/include/Kite/FixedSlotPagePool.hpp), [`VirtualGeometryStreamer.hpp`](../../Engine/SceneRendering/include/Kite/VirtualGeometryStreamer.hpp), [`ClusterLightCuller.hpp`](../../Engine/SceneRendering/include/Kite/ClusterLightCuller.hpp), [`RHIObjectPicker.hpp`](../../Engine/SceneRendering/include/Kite/RHIObjectPicker.hpp), [`TextureStreamingManager.hpp`](../../Engine/SceneRendering/include/Kite/TextureStreamingManager.hpp) | Owner-thread gate, live pipelined `RenderWorker`, modular `IRenderFeature` registration, ECS extraction & delta `GPUInstanceStream`, Nanite Virtual Geometry & streaming, Virtual Shadow Maps, Physical Sky/Clouds/DDGI/Post-Process passes, mip streaming, and GPU picking. |
| **Level 5** | `Editor`, `Editor/UI`, `Runtime` | [`ProfilerPanel.hpp`](../../Editor/UI/include/Kite/ProfilerPanel.hpp), [`ImGuiDrawDataSnapshot.hpp`](../../Editor/UI/include/Kite/ImGuiDrawDataSnapshot.hpp), [`EditorRenderContext.hpp`](../../Editor/src/EditorRenderContext.hpp), [`RuntimeRenderContext.hpp`](../../Runtime/src/RuntimeRenderContext.hpp) | Pipelined Editor & Runtime composition hosts, deep-copied ImGui draw snapshots, live `ProfilerPanel` (CPU/GPU timings, DRS scale, M37B deferred tile & VRAM telemetry), and Shipping `KiteRuntime.exe` player (`--sync-render` fallback). |

---

## 2. Multi-View Orchestration, Extraction & Pipelined Concurrency

### 2.1 Immutable Snapshot Extraction & Delta GPU Instance Streaming

[`SceneExtraction`](../../Engine/SceneRendering/include/Kite/SceneExtraction.hpp) translates active `Scene` state into an immutable [`RenderWorld`](../../Engine/Renderer/include/Kite/RenderWorld.hpp) snapshot once per frame using pooled containers and stable integer keys (zero steady-state string hashing), while [`GPUInstanceStream`](../../Engine/SceneRendering/include/Kite/GPUInstanceStream.hpp) uploads only modified/added instances incrementally to VRAM. Extracted collections include:

- Static `RenderMeshInstance` and skeletal `RenderSkinnedMeshInstance` entries (`PrevWorldTransform`, `HasMotionHistory`, `EntityID`, `StableUUID`, `DecalReceiverMask`, `MaxWPOExtent`, `SubmeshMaterials`, and M33/M34/M35 world/foliage instances).
- Lights (`RenderDirectionalLight`, `AdditionalDirectionalLights`, `PointLights`, `SpotLights`, `RectLights` with `LightChannelMask`, `.ies` profile indices, and cookie texture indices), `ReflectionProbes`, `PlanarReflections`, `DecalVolumes`, 3-cascade `DDGIProbeGrid`, `VolumetricFog`, `PhysicalAtmosphere`, `VolumetricClouds`, M32 `Wind` environment, `VFX` emitters, and unified `RenderDebugLine` lists (`PhysicsDebugLineSegment` collected on the Main Thread inside `Engine/Physics`).

### 2.2 Multi-View Dispatch & Per-View Temporal Isolation (`ViewContext`)

[`SceneViewDispatcher::SubmitViews`](../../Engine/SceneRendering/include/Kite/SceneViewDispatcher.hpp#L48) consumes pure-CPU camera descriptors from [`CameraDirector`](../../Engine/Scene/include/Kite/CameraDirector.hpp), acquires `rt://` offscreen targets from [`RuntimeRenderTargetRegistry`](../../Engine/Renderer/include/Kite/RuntimeRenderTargetRegistry.hpp), and dispatches [`ViewRequest`](../../Engine/Renderer/include/Kite/ViewRequest.hpp) across 7 view kinds (`Main`, `AssetPreview`, `VFXPreview`, `AssemblyPreview`, `Thumbnail`, `CameraPiP`, and `SecondaryCamera`) with Dynamic Resolution Scaling (`RenderScale` `[0.5..1.0]` driven by `DRSBudget`).

[`ViewContext`](../../Engine/Renderer/include/Kite/ViewContext.hpp) isolates temporal history buffers (TAA color/depth, `FroxelHistoryFrame`, `DDGIHistoryFrame`, `ExposureHistoryFrame`, `VolumetricCloud` temporal history, Stochastic SSR variance history, per-object `TemporalObjectKey` transforms) per `ViewInstanceKey` and tracks 9 `ViewResetReason` invalidation flags (`Initial`, `Resize`, `ViewSwitch`, `CameraCut`, `SceneRevision`, `MaterialGeneration`, `FeaturePolicy`, `TargetGeneration`, and `DeviceEpoch`).

### 2.3 Live `RenderWorker`, SwapChain Hardening & Fault Recovery

- **`RenderWorker` (`QueueCapacity = 2`):** Runs the dedicated RHI owner thread by default in `KiteRuntime` (`InitializeDevice = true`) and `KiteEditor` (`AdoptExistingDevice = true`). Main Thread executes ECS simulation, `PhysicsScene`, extraction, `CanvasRenderPacket` recording, and Dear ImGui [`ImGuiDrawDataSnapshot`](../../Editor/UI/include/Kite/ImGuiDrawDataSnapshot.hpp) capture (`N`), while `RenderWorker` records/submits GPU passes, runs async `RHIObjectPicker` readback, and presents (`N-1`).
- **Synchronization & Handback Barriers:** SwapChain resize, minimize (`0x0`), live OS DPI rebuild (`RebuildForDpiScale`), and live toggle (`--sync-render` / `UseAsyncRenderThread`) synchronize via `DrainAndWait()` and `StopAndReleaseDevice()`. On `nri::Result::DEVICE_LOST`, GPU crash breadcrumbs identify the incomplete pass per queue, `DeviceEpoch` increments on re-initialization, and adopted workers allow `StopAndReleaseDevice()` back to Main Thread for clean teardown without semaphore/command-buffer leaks.

---

## 3. Frame Graph, `IRenderFeature` Modularity & Multi-Queue Scheduling

### 3.1 `IRenderFeature`, `IRenderPass` & Zero-Alloc `RenderGraph`

Each rendering subsystem is registered modularly onto `RHISceneRenderer` via [`IRenderFeature`](../../Engine/SceneRendering/include/Kite/RenderFeature.hpp) (`RenderFeature.cpp`, `RenderFeature_VisibilityAndLighting.cpp`, `RenderFeature_AtmosphereAndPost.cpp`), publishing typed resources onto [`RenderFrameBlackboard`](../../Engine/Renderer/include/Kite/RenderFrameBlackboard.hpp) (`RenderFrameBlackboard::Publish` / `Get`).

Every pass implements [`IRenderPass`](../../Engine/Renderer/include/Kite/RenderPass.hpp) (`Configure` -> `Declare` -> `Prepare` -> `Record` -> `Finalize`) executed through [`RenderPassScheduler`](../../Engine/Renderer/include/Kite/RenderPass.hpp):

- **Zero Steady-State Compile/Record Allocations:** [`RenderGraph::Compile()`](../../Engine/Renderer/src/RenderGraphCompile.cpp) and [`RenderGraph::BeginPass()`](../../Engine/Renderer/src/RenderGraphExecute.cpp) reuse arena-backed `CompileScratch`, FNV `PassNameHash` lookups, cached `UniqueDeps`, and retained descriptor barrier fast paths (`0` steady-state CRT allocations per frame).
- **Dead-Pass Culling & Transient Aliasing:** [`RenderTransientGraph`](../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp) + [`RHITransientResources`](../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp) pack non-overlapping `AllowAlias = true` transient textures/buffers across `Graphics` and `AsyncCompute` passes onto shared placed memory heaps, reporting `RHITransientUnaliased` vs `RHITransientAliased` to [`MemoryTelemetryRegistry`](../../Engine/Core/include/Kite/MemoryTelemetry.hpp).

### 3.2 3-Queue Hardware Scheduling

- **Graphics Queue:** Geometry culling/rasterization, VSM, Direct/Specular shading, Forward+, Transparency, Canvas2D UI, and SwapChain presentation.
- **AsyncCompute Queue:** Offloads independent compute workloads (such as `VFXSimulation`, `PhysicalAtmosphere` LUTs / `AtmoDynamicSkyIBL`, `GTAOPass`, `FroxelFogPass`) behind cross-queue semaphore waits and `EnsureQueueForGraphPassRange()` transition fences, falling back identically to `Graphics` when `EnableAsyncCompute == false` or single-queue hardware is detected.
- **AsyncCopy Queue:** Dedicated DMA transfers for M26 `VirtualGeometryStreamer` `VPAG` pages and M36 `TextureStreamingManager` `.kitetex` mip uploads behind `RHICompletionToken` fences.

---

## 4. Backend Policy, Effective Route Selection & Register Space ABI

- **`RenderBackendPolicy` ([`RenderBackendPolicy.hpp`](../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp)):** Translates raw `RHIDeviceCapabilities` into 18 explicit `BackendFeature` states (`Disabled`, `Fallback`, `Unavailable`, `Native`)—covering `Compute`, `StorageTextures`, `TimestampQueries`, `DescriptorSets`, `HDRFormats`, `MSAA`, `FXAA`, `RayTracing`, `IndexedIndirect`, `DrawIndirectCount`, `VisibilityBuffer`, `BindlessMaterials`, `MeshShaders`, `ClusteredForwardPlus`, `ProjectedDecals`, `OctahedralProbes`, `SoftwareRasterizer64`, and `VirtualGeometryStreaming`.
- **`GeometryVisibilityPolicy` ([`GeometryVisibilityPolicy.hpp`](../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp)):** Resolves effective routes per view (`CPUForward`, `GPUCulledIndexedIndirectLOD`, `VisibilityIndexedIndirect`, `VisibilityTaskMesh`, `FixedSlotSpace1` vs `BindlessSpace9`, `VertexShaderSpace6ForwardSharedDepth` vs opt-in `ComputeDeformedArenaVisBuffer`, `Cubemap` vs `Octahedral` probes, `BypassedIdle` / `NativeDBuffer` / `FallbackBaseSurface` decals, and `OffRasterFallback` RT policy pending M16).

| Register Space | Enum Name | Domain Owner & Key Bindings |
| :--- | :--- | :--- |
| **`space0`** | `PerDrawAndView` | Root constants / push constants (`<= 128 B`), per-view/per-draw CBVs (`SceneConstants`, `VisResolveConstants`, `RHIMaterialConstants`, `CascadeReceiver`, `ReflectionProbes`, `FroxelFog`, `DDGI`, `PhysicalAtmosphere`, `EngineWind b12`), and static samplers. |
| **`space1`** | `MaterialFixedSlots` | Per-material fixed-slot `Texture2D` & `SamplerState` bindings (`ForwardPBR`, authored `MaterialGraph`, compute pass UAVs). |
| **`space2`** | `SharedSceneOrPassLocal` | Shared IBL/shadow SRVs, `OpaqueSceneColor`/`Depth` refraction snapshots, compute Extended GBuffer UAVs (`u0..u3`), receiver outputs (`u4..u7`), reflection environment/response, and HDR/post-process buffers. |
| **`space3`** | `ClusteredLights` | `MultiLightBuffer` and `ClusterLightCuller` grid cells & index lists. |
| **`space4`** | `SecondaryGIAndProbes` | Reflection Probe cubes, Area Light LTC LUT (`t6`), 3-cascade DDGI atlases & clipmap tables, Octahedral probes, and Projected Decal `DBuffer` (`t13..t15`). |
| **`space5`** | `VolumetricFroxelFog` | Froxel volumetric fog integrated & media `Texture3D` (`t0..t1`) plus `PhysicalAtmosphere` LUTs / `CloudShadowMap`. |
| **`space6`** | `HardwareSkinning` | Packed `48 B` `SkeletalVertex` + `RHISkinningPalettePool` `StructuredBuffer<float4> g_SkinBonePalette` (`t0, space6`). |
| **`space7`** | `VFXVertexPulling` | GPU particle & ribbon buffers (`VFXVertexPullCommon.hlsli`). |
| **`space8`** | `GeometryAndVisibility` | `UnifiedGeometryArena`, `GPUInstanceData`, `VisBuffer` (`R32_UINT` `packedVisID`), `SceneDepth` (Reversed-Z), `VisDrawRecord`, `DecalCorrespondenceHash`. |
| **`space9`** | `BindlessMaterials` | `RHIBindlessRegistry` persistent tables: `128 B` `GPUBindlessMaterialRecord` heap (`t0`), `MaterialGraph` param heap (`t1`), `TextureCube` (`t16`), `Texture2D` (`t2048`), `SamplerState` (`s2600`). |

---

## 5. Canonical Per-Frame Pass Execution Order

[`RHISceneRendererPasses.cpp`](../../Engine/SceneRendering/src/RHISceneRendererPasses.cpp) registers active `IRenderFeature` passes onto `m_PassScheduler` in deterministic order per view:

```mermaid
flowchart TD
    S1["1. VFX Sim and Per-View Prepare (VFXSimulation -> VFXViewPrepare)"] --> S2
    S2["2. Physical Sky, Clouds, Shadows, Clustered Lights and 3-Cascade DDGI"] --> S3
    S3["3. M26 Reversed-Z Nanite Visibility (DAGSelect -> Phase1 -> Raster -> HiZMin -> Phase2 -> SWRaster64 -> DepthExport -> Stage1)"] --> S4
    S4["4. Stage-1 Pre-Opaque, GTAO and M28 Decals (CameraIndirectCull -> PreOpaque -> GTAO -> DecalTileCull and Project)"] --> S5
    S5["5. Opaque Shading (ForwardOpaque Shared Depth -> VisTileClassify and Two-Stage MaterialEval + M37B DeferredTileBinning -> MotionVectors)"] --> S6
    S6["6. Secondary Effects (SubsurfaceScattering -> HiZ and StochasticHiZ SSR -> PlanarReflection -> VolumetricClouds -> FroxelFog)"] --> S7
    S7["7. Translucency, VFX, Skybox and M37 Cinema Post (Bloom -> Exposure -> TAA -> AgX or ACES2.0 -> 3D LUT -> DOF -> MotionBlur -> FXAA)"] --> S8
    S8["8. Visualizers, Debug Overlays, Sub-Captures and Export (NaniteVisualize -> PhysicsDebug -> CaptureCoordinator -> ObjectPicker or Export)"]
```

---

## 6. Core Rendering Subsystems

### 6.1 M23/M26/M37B Nanite Virtual Geometry & Binned Deferred Shading

- **Geometry, Streaming & Hybrid Reversed-Z Raster:** Offline `GeometryCooker` produces quantized `CDAG` v2 cluster DAGs, N-ary Cluster BVHs, and `VPAG` pages inside `.kitebin` (`KTPK` v2). [`FixedSlotPagePool`](../../Engine/SceneRendering/include/Kite/FixedSlotPagePool.hpp) (`256 MB` pool) + [`VirtualGeometryStreamer`](../../Engine/SceneRendering/include/Kite/VirtualGeometryStreamer.hpp) stream `VPAG` pages on `AsyncCopy` behind `RHICompletionToken`. [`VisibilityBufferPass`](../../Engine/SceneRendering/include/Kite/VisibilityBufferPass.hpp) routes sub-pixel micro-clusters to the 64-bit `InterlockedMax` Reversed-Z SW rasterizer (with automatic `R64_UINT` structured-buffer fallback when image atomics are unavailable) and larger/WPO clusters to Mesh Shaders or Indexed Indirect draws.
- **M37B Shading-Tile Binning (`VisDeferredTileClassify.hlsl`):** [`VisDeferredTileClassify.hlsl`](../../Engine/Resources/Shaders/VisDeferredTileClassify.hlsl) inspects `8x8` tiles using wave ballots (`WaveActiveBitOr` with groupshared reduction fallback) over Extended GBuffer `ShadingModelID` + Reversed-Z sky checks (`KiteIsSkyDepth`) + frame lighting flags, emitting indirect dispatches into `Empty/Sky` (skipped), [`CSMainSimplePBR`](../../Engine/Resources/Shaders/VisDeferredLighting.hlsl) (low-VGPR fast path), and `CSMainFullExtended` (Clearcoat/Anisotropy/Sheen/Area VSM/IES/Cookies/DDGI 2.0), reporting `SimpleTiles`, `ExtendedTiles`, and `SkippedTiles` to [`ProfilerPanel`](../../Editor/UI/include/Kite/ProfilerPanel.hpp) and `ExportSummaryJson` `schemaVersion: 2`.

### 6.2 Virtual Shadow Maps (M29/M36B) & Direct Lighting (M37)

- **Virtual Shadow Maps ([`VirtualShadowMapManager.hpp`](../../Engine/SceneRendering/include/Kite/VirtualShadowMapManager.hpp), [`VSMRenderPass.hpp`](../../Engine/SceneRendering/src/Passes/VSMRenderPass.hpp)):** `16K×16K` toroidal directional clipmap page tables backed by a `4K×4K` `R32_UINT` physical page pool (`128×128` pages), dirty-pyramid short-circuit when `GetDirtyTileCount() == 0`, SM 6.0 Wave Prefix Sum cluster compaction (`VSMClusterCull`), hybrid SW/HW raster with VSM WPO shadow parity, and per-frame LRU eviction.
- **Clustered Lighting, Area VSM, IES & Cookies:** [`ClusterLightCuller`](../../Engine/SceneRendering/include/Kite/ClusterLightCuller.hpp) bins up to `1,024` lights (`64`/cluster); `RectLight` / Elliptical Disk LTC area lights support soft shadows (`AreaLightShadowPolicy::VSMSoftArea`, preserving `AreaLightRTShadow` upgrade seam); Spot/Point/Directional lights support `.ies` photometric LUTs, `space9` cookie textures, and 32-bit `LightChannelMask` filtering.

### 6.3 Atmosphere, Volumetric Clouds & 3-Cascade Toroidal DDGI (M37)

- **Physical Sky & Volumetric Clouds:** [`PhysicalAtmospherePass`](../../Engine/SceneRendering/src/Passes/PhysicalAtmospherePass.cpp) computes Hillaire 2020 4-LUT atmospheric scattering (`Transmittance`, `Multi-Scattering`, `Sky-View`, `Aerial Perspective 3D`) fused with `FroxelFogPass` (`160×90×64`), plus amortized compute Dynamic Sky IBL convolution (`AtmoDynamicSkyIBL`). [`VolumetricCloudPass`](../../Engine/SceneRendering/src/Passes/VolumetricCloudPass.cpp) renders temporal half-res clouds advected by M32 `EngineWind` `b12` and a `512×512` `CloudShadowMap`.
- **3-Cascade DDGI 2.0 & Stochastic Hi-Z SSR:** [`DDGIPass`](../../Engine/SceneRendering/src/Passes/DDGIPass.cpp) maintains 3 toroidal clipmap cascades (`2m` / `6m` / `18m`) within a `64 MiB` `"DDGICascadeAtlas"` budget, perimeter-only scroll invalidation, coarse LOD / `CDAG` capture, Probe Relocation anti-leak, Active/Inactive probe classification, and `RTDDGI` upgrade seam. [`ScreenSpaceReflectionPass`](../../Engine/SceneRendering/src/Passes/ScreenSpaceReflectionPass.cpp) provides Roughness-Aware Stochastic Hi-Z raymarching + Temporal-Spatial Variance Denoising (`Roughness <= 0.45`), complementing `CaptureCoordinator`'s `64 MB` Octahedral/Cubemap probe cache and `0.5×` `PlanarReflectionPass`.

### 6.4 Cinema Color Pipeline & Post-Processing (M37)

[`PostProcessPass`](../../Engine/SceneRendering/src/Passes/PostProcessPass.cpp) and [`PostProcessPass_CinematicAndLUT.cpp`](../../Engine/SceneRendering/src/Passes/PostProcessPass_CinematicAndLUT.cpp) implement Bloom, `ExposureHistogram` / Physical Camera EV100, TAA, **AgX** (`Default` / `Punchy`) & **ACES 2.0** tonemapping, exact IEC 61966-2-1 sRGB OETF, `32×32×32` 3D LUT Color Grading (`.cube` / cooked `.kitetex`), Bradford White Balance, Lift/Gamma/Gain, quality-budgeted **Bokeh Depth of Field**, **Per-Object Motion Blur**, and FXAA.

### 6.5 Skeletal Skinning, World Extensions & Visual Debuggers

- **Packed `48 B` Skeletal Vertex & Skinning:** Compact `48 B` `SkeletalVertex` in `.skelgeom` v4 feeds [`RHISkinningPalettePool`](../../Engine/RHI/include/Kite/RHI/RHISkinningPalettePool.hpp) (`t0, space6`, up to `1,024` joints/actor) for Vertex-Shader Forward+ (active default) and opt-in `ComputeDeformedArenaVisBuffer` (`VisBufferSkeletalSkin`).
- **World & Foliage Integrations:** Host-driven Multi-LOD Terrain & `Texture2DArray` blending (M33), `WaterRibbonSurface` & streaming HLODs (M34), and `GPUIndirectCuller` foliage instancing + rolling `RG16_FLOAT` `PersistentGrassBendMap` (M35).
- **Observability:** [`ProfilerPanel`](../../Editor/UI/include/Kite/ProfilerPanel.hpp), [`EffectiveRouteReport`](../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp), `NaniteVisualizeMode`, `DDGICascades`/`DDGIProbeStates`, and [`ViewportDebugDrawSettings`](../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp) provide real-time pass, memory, route, and tile-binning inspection.

---

## 7. Future Roadmap Evolution (Post-M37B)

All M28–M37B rendering upgrades documented in prior versions of this file are now **implemented and active in mainline builds**. Only the following future milestones remain scheduled:

| Area | Planned Upgrade | Owning Milestone |
| :--- | :--- | :--- |
| **GPU Morph Targets & Dual Quaternion Skinning** | Sparse `MRPH` delta buffers driven by `AnimationFloatCurve` + opt-in `DQS` / Hybrid LBS-DQS across Forward+ `space6` & M29 `ComputeDeformedArenaVisBuffer` (`<= 64` DWORDs). | [**M38 Character Animation 2.0**](../milestones/MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md) |
| **VFX System 2.0** | GPU ribbon/mesh particle authoring & simulation extensions building atop `space7` Vertex Pulling & AsyncCompute simulation. | [**M39 VFX System 2.0**](../milestones/MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md) |
| **Hardware Ray Tracing (`RT-01`..`RT-09`)** | BLAS/TLAS acceleration structures, RT Shadows (`AreaLightRTShadow`), RT Reflections, and `RT-DDGI` (currently running `OffRasterFallback` with all M29/M37 upgrade seams in place). | **Deferred M16 Ray Tracing** ([`ROADMAP.md`](../../ROADMAP.md)) |
| **Full Retained Render Scene (`FScene` Persistent Mirror)** | Optional graduation from `RenderWorld` + `GPUInstanceStream` delta upload to a persistent `O(N_dirty)` SoA scene mirror. **Triggers (revisit only when met):** **(1)** open-world scenes with `50,000–100,000+` dynamic EnTT mesh entities where POD extraction exceeds `2–3 ms` CPU, or **(2)** activation of deferred `M16 Hardware Ray Tracing` requiring persistent proxy ownership for BLAS/TLAS lifetimes. | **Deferred / Trigger-Gated** ([`MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY`](../milestones/MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md#L111-L115)) |
