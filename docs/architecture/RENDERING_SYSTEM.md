# KiteEngine Rendering System Architecture

This document provides the complete architectural reference for **KiteEngine's current Rendering System** across `Direct3D 12` and `Vulkan 1.3` (through **Milestone 47**: M28 Decals/Probes, M29 Virtual Shadow Maps, M29B Unified RDG & Concurrency, M29C `48 B` Skeletal Vertex, M30 Parity & Reliability, M32 Unified Wind, M33–M35 World/Water/Foliage, M36 Material System 2.0, M36B Reversed-Z & Zero-Alloc Blackboard, M37 Lighting/Atmosphere/Color 2.0, M37B Deferred Shading-Tile Binning & Live `RenderWorker`, M38 Morph Targets & DQS, M39 VFX 2.0, M44 Nanite 2.0 & Tessellation, M45 Foliage Impostors & `GrassBendMap`, M46 Physical SkyAtmosphere 2.0, and **M47 Hardware Ray Tracing 2.0**).

For Material authoring, `MaterialInstance`/`MaterialFunction`, Material Graph IR/HLSL compilation, and PBR BRDF internals, see [`MATERIAL_SYSTEM.md`](MATERIAL_SYSTEM.md). For low-level NVIDIA NRI hardware contracts, see [`NRI_INTEGRATION_CONTRACT.md`](../design/NRI_INTEGRATION_CONTRACT.md).

---

## 1. Overview, Architectural Principles & Layer Boundaries

KiteEngine is **100% RHI-native** on **Direct3D 12** and **Vulkan 1.3** via NVIDIA NRI. The rendering stack enforces strict unidirectional dependencies across [`scripts/architecture_rules.json`](../../scripts/architecture_rules.json) (`0` baseline allowances) and maintains **`<= 1,000` lines/file** across every translation unit in `Engine/RHI/src`, `Engine/Renderer/src`, and `Engine/SceneRendering/src`:

- **ECS & Simulation Isolation:** Pure-CPU simulation (`Engine/Scene`, Level 3) and `CameraDirector` never include GPU/RHI or `SceneRendering` headers. Instead, [`SceneExtraction`](../../Engine/SceneRendering/include/Kite/SceneExtraction.hpp) snapshots ECS components into a zero-string/pooled [`RenderWorld`](../../Engine/Renderer/include/Kite/RenderWorld.hpp) value (with M44 camera-relative `ViewOriginD` LWC rebase), uploaded incrementally by [`GPUInstanceStream`](../../Engine/SceneRendering/include/Kite/GPUInstanceStream.hpp) and passed into [`RenderService`](../../Engine/SceneRendering/include/Kite/RenderService.hpp).
- **Live Pipelined `RenderWorker` Execution:** Dedicated [`RenderWorker`](../../Engine/SceneRendering/include/Kite/RenderWorker.hpp) (`QueueCapacity = 2`, registered as an external `enkiTS` task thread via `JobSystem::ScopedExternalThread` so worker-side `ParallelFor` jobs run across all cores) is active by default in both [`KiteRuntime`](../../Runtime/src/RuntimeRenderContext.hpp) (`--sync-render` fallback) and [`KiteEditor`](../../Editor/src/EditorRenderContext.hpp) (via deep-copied [`ImGuiDrawDataSnapshot`](../../Editor/UI/include/Kite/ImGuiDrawDataSnapshot.hpp), async `RHIObjectPicker`, and live `UseAsyncRenderThread` toggle), with `DrainAndWait()` / `StopAndReleaseDevice()` barriers across resize, minimize (`0x0`), DPI rebuilds, and `DeviceEpoch` recovery.
- **Host-Driven Multi-View Execution:** One unified [`RHISceneRenderer`](../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp) executes Main editor/game viewports, Asset/VFX previews, Thumbnails, Camera PiP, and Secondary Camera `rt://` offscreen targets through [`SceneViewDispatcher`](../../Engine/SceneRendering/include/Kite/SceneViewDispatcher.hpp) and [`ViewRequest`](../../Engine/Renderer/include/Kite/ViewRequest.hpp).
- **Zero-Alloc Frame Graph, Blackboard & Transient Aliasing:** Per-frame resource handles are published via [`RenderFrameBlackboard`](../../Engine/Renderer/include/Kite/RenderFrameBlackboard.hpp), scheduled through [`RenderPassScheduler`](../../Engine/Renderer/include/Kite/RenderPass.hpp) (`Configure` -> `Declare` -> `Prepare` -> `Record` -> `Finalize`), dead-pass culled and compiled with zero steady-state allocations in [`RenderGraph`](../../Engine/Renderer/include/Kite/RenderGraph.hpp) (with M47 acceleration-structure dependency barriers), and memory-packed across `Graphics` and `AsyncCompute` queues via [`RenderTransientGraph`](../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp).
- **Main-View Reversed-Z:** Main perspective cameras use `Near -> 1.0`, `Far -> 0.0` via [`KiteDepthCommon.hlsli`](../../Engine/Resources/Shaders/KiteDepthCommon.hlsli) (`0.0f` depth clear, `Greater`/`GreaterEqual` PSO comparisons, `InterlockedMax` 64-bit SW VisBuffer, conservative `min`-pyramid Hi-Z), while orthographic directional shadow projections remain isolated on standard depth.
- **Hardware Portability (`<= 64` DWORDs):** All D3D12 Root Signatures and Vulkan pipeline layouts strictly respect `space0`–`space9` ownership and remain `<= 64` DWORDs (`ValidateM23PipelineRootSignature` in [`GeometryVisibilityPolicy.hpp`](../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp)).

```mermaid
flowchart LR
    subgraph MainThread ["Main Thread (Frame N: ECS, LWC Extraction, UI Snapshot)"]
        Scene["Engine/Scene (EnTT ECS, CameraDirector, Animation, Physics)"] -->|"ViewDispatchParams"| Dispatcher["SceneViewDispatcher"]
        Dispatcher -->|"Per-View Camera, ViewOriginD and CullingMask"| Extract["SceneExtraction -> RenderWorld + CanvasRenderPacket"]
        RTReg["RuntimeRenderTargetRegistry (rt:// Targets)"] --> Dispatcher
        ImGui["ImGuiLayer -> ImGuiDrawDataSnapshot"] --> WorkerQ
    end

    subgraph WorkerThread ["RenderWorker Thread (Registered enkiTS Context — Frame N-1)"]
        WorkerQ["RenderWorker (QueueCapacity = 2)"] --> Service["RenderService + RenderBackendPolicy"]
        Service --> Renderer["RHISceneRenderer + ViewContext + RenderFrameBlackboard"]
        Renderer --> Scheduler["RenderPassScheduler + IRenderFeature Modules"]
        Scheduler --> Graph["RenderGraph v2 (Zero-Alloc Compile, Dead-Pass Cull, AS & Aliasing Barriers)"]
    end

    subgraph RHIAndGPU ["Engine/RHI (Level 1) + Multi-Queue GPU & Hardware RT"]
        Graph -->|"D3D12 DXIL and Vulkan 1.3 SPIR-V (SM 6_0 / lib_6_6 <= 64 DWORDs)"| NRI["Graphics + AsyncCompute + AsyncCopy + RayQuery / AS + Breadcrumbs"]
    end
```

### 1.1 Module Ownership & File Catalog

| Layer | Module | Key Files | Responsibilities |
| :--- | :--- | :--- | :--- |
| **Level 0** | `Engine/Core` | [`Profiler.hpp`](../../Engine/Core/include/Kite/Profiler.hpp), [`MemoryTelemetry.hpp`](../../Engine/Core/include/Kite/MemoryTelemetry.hpp), [`JobSystem.hpp`](../../Engine/Core/include/Kite/JobSystem.hpp), [`FileSystem.hpp`](../../Engine/Core/include/Kite/FileSystem.hpp) | GPU/CPU timing export (`ExportSummaryJson` `schemaVersion: 2` incl. M37B tile, M44 VPAG, M47 RT counters), `ScopedExternalThread` for `RenderWorker`, memory telemetry, and `KTPK` v2 Strict VFS slice I/O. |
| **Level 1** | `Engine/RHI` | [`RHIDevice.hpp`](../../Engine/RHI/include/Kite/RHI/RHIDevice.hpp), [`RHIAccelerationStructure.hpp`](../../Engine/RHI/include/Kite/RHI/RHIAccelerationStructure.hpp), [`RHIMorphDeltaArena.hpp`](../../Engine/RHI/include/Kite/RHI/RHIMorphDeltaArena.hpp), [`RHICommandBuffer.hpp`](../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp), [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp), [`RHIShader.hpp`](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp), [`RHIResource.hpp`](../../Engine/RHI/include/Kite/RHI/RHIResource.hpp), [`RHITransientResources.hpp`](../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp), [`RHIDiagnostics.hpp`](../../Engine/RHI/include/Kite/RHI/RHIDiagnostics.hpp) | NVIDIA NRI 3-queue device + `nri::RayTracingInterface` (BLAS/TLAS build, refit, compaction, `RHICompletionToken` retirement), sparse `MRPH` delta arena, `space9` bindless tables, VFS DXC compiler (`lib_6_6` / `SPV_KHR_ray_query`), placed transient aliasing, and GPU crash breadcrumbs. |
| **Level 2** | `Engine/Renderer` | [`RenderWorld.hpp`](../../Engine/Renderer/include/Kite/RenderWorld.hpp), [`RenderFrameBlackboard.hpp`](../../Engine/Renderer/include/Kite/RenderFrameBlackboard.hpp), [`RayTracingData.hpp`](../../Engine/Renderer/include/Kite/RayTracingData.hpp), [`AtmosphereMath.hpp`](../../Engine/Renderer/include/Kite/AtmosphereMath.hpp), [`ViewRequest.hpp`](../../Engine/Renderer/include/Kite/ViewRequest.hpp), [`ViewContext.hpp`](../../Engine/Renderer/include/Kite/ViewContext.hpp), [`RenderGraph.hpp`](../../Engine/Renderer/include/Kite/RenderGraph.hpp), [`RenderPass.hpp`](../../Engine/Renderer/include/Kite/RenderPass.hpp), [`RenderTransientGraph.hpp`](../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp), [`RenderBackendPolicy.hpp`](../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp), [`GeometryVisibilityPolicy.hpp`](../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp), [`RenderQualityPreset.hpp`](../../Engine/Renderer/include/Kite/RenderQualityPreset.hpp), [`RenderDiagnostics.hpp`](../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp), [`CanvasRenderer.hpp`](../../Engine/Renderer/include/Kite/CanvasRenderer.hpp) | Pure data contracts, typed frame blackboard, M47 RT instance/AS telemetry structs, Hillaire atmosphere math, multi-view requests, zero-alloc frame graph & transient aliasing planner, capability (`20` `BackendFeature` flags) & route policies, quality presets (`RenderQualityPreset` & `RayTracingQualityPreset`), and Canvas2D renderer. |
| **Level 3** | `Engine/Scene` | [`CameraDirector.hpp`](../../Engine/Scene/include/Kite/CameraDirector.hpp), [`CameraComponents.hpp`](../../Engine/Scene/include/Kite/CameraComponents.hpp) | Pure-CPU camera rigs (`CameraFollow`, `SpringArm`, `CameraShake`), active view selection, `CameraPiP` / `RenderTarget` descriptors, and LWC `TranslationD` propagation (`0` RHI/SceneRendering imports). |
| **Level 4** | `Engine/SceneRendering` | [`RenderService.hpp`](../../Engine/SceneRendering/include/Kite/RenderService.hpp), [`RenderWorker.hpp`](../../Engine/SceneRendering/include/Kite/RenderWorker.hpp), [`RenderFeature.hpp`](../../Engine/SceneRendering/include/Kite/RenderFeature.hpp), [`SceneViewDispatcher.hpp`](../../Engine/SceneRendering/include/Kite/SceneViewDispatcher.hpp), [`SceneExtraction.hpp`](../../Engine/SceneRendering/include/Kite/SceneExtraction.hpp), [`RHISceneRenderer.hpp`](../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp), [`RayTracingASManager.hpp`](../../Engine/SceneRendering/include/Kite/RayTracingASManager.hpp), [`VirtualShadowMapManager.hpp`](../../Engine/SceneRendering/include/Kite/VirtualShadowMapManager.hpp), [`UnifiedGeometryArena.hpp`](../../Engine/SceneRendering/include/Kite/UnifiedGeometryArena.hpp), [`VisibilityBufferPass.hpp`](../../Engine/SceneRendering/include/Kite/VisibilityBufferPass.hpp), [`FixedSlotPagePool.hpp`](../../Engine/SceneRendering/include/Kite/FixedSlotPagePool.hpp), [`VirtualGeometryStreamer.hpp`](../../Engine/SceneRendering/include/Kite/VirtualGeometryStreamer.hpp), [`FoliageImpostorPass.hpp`](../../Engine/SceneRendering/include/Kite/FoliageImpostorPass.hpp), [`ClusterLightCuller.hpp`](../../Engine/SceneRendering/include/Kite/ClusterLightCuller.hpp), [`RHIObjectPicker.hpp`](../../Engine/SceneRendering/include/Kite/RHIObjectPicker.hpp), [`TextureStreamingManager.hpp`](../../Engine/SceneRendering/include/Kite/TextureStreamingManager.hpp) | Owner-thread gate, live pipelined `RenderWorker`, modular `IRenderFeature` registration (`VisibilityAndLighting`, `AtmosphereAndPost`, `RayTracing`), LWC extraction, delta `GPUInstanceStream`, Nanite 2.0 (`VPAG` + Tessellation + Terrain Splat), VSM, Physical Atmosphere 2.0, 3-Cascade DDGI / `RT-DDGI`, M47 BLAS/TLAS + RT Shadows/Reflections/`RTSVGFDenoiser`/`RTDebugView`, Foliage Impostors, and mip streaming. |
| **Level 5** | `Editor`, `Editor/UI`, `Runtime` | [`ProfilerPanel.hpp`](../../Editor/UI/include/Kite/ProfilerPanel.hpp), [`ImGuiDrawDataSnapshot.hpp`](../../Editor/UI/include/Kite/ImGuiDrawDataSnapshot.hpp), [`EditorRenderContext.hpp`](../../Editor/src/EditorRenderContext.hpp), [`RuntimeRenderContext.hpp`](../../Runtime/src/RuntimeRenderContext.hpp) | Pipelined Editor & Runtime composition hosts, deep-copied ImGui snapshots, `ProfilerPanel` (CPU/GPU, DRS, M37B tiles, M44 VPAG, M47 AS/VRAM telemetry), and Shipping `KiteRuntime.exe` player. |

---

## 2. Multi-View Orchestration, Extraction & Pipelined Concurrency

### 2.1 Immutable LWC Snapshot Extraction & Delta GPU Instance Streaming

[`SceneExtraction`](../../Engine/SceneRendering/include/Kite/SceneExtraction.hpp) translates active `Scene` state into an immutable [`RenderWorld`](../../Engine/Renderer/include/Kite/RenderWorld.hpp) snapshot once per frame using pooled containers and stable integer keys (`ViewOriginD` subtracts the active camera double-precision origin so GPU instance matrices remain `float32`-accurate to `<= 0.5 mm` at `±100 km`), while [`GPUInstanceStream`](../../Engine/SceneRendering/include/Kite/GPUInstanceStream.hpp) uploads modified/added instances incrementally to VRAM. Extracted collections include:

- Static `RenderMeshInstance` and skeletal `RenderSkinnedMeshInstance` entries (`PrevWorldTransform`, `HasMotionHistory`, `EntityID`, `StableUUID`, `DecalReceiverMask`, `MaxWPOExtent`, `RTParticipation`, `CastRTShadows`, `VisibleInRTReflections`, `SubmeshMaterials`, M38 `MorphWeights` / `PrevMorphWeights`, and M33–M35 / M43–M45 Terrain/Water/`InstancedBatches`).
- Lights (`RenderDirectionalLight` with M46 `AtmosphereSunLight`/Kelvin/AngularRadius, `AdditionalDirectionalLights`, `PointLights`, `SpotLights`, `RectLights` with `LightChannelMask`, `.ies` profile indices, and cookie indices), `ReflectionProbes`, `PlanarReflections`, `DecalVolumes`, 3-cascade `DDGIProbeGrid`, `VolumetricFog`, `PhysicalAtmosphere`, `VolumetricClouds`, M32 `Wind` environment, `VFX` emitters, and unified `RenderDebugLine` lists.

### 2.2 Multi-View Dispatch & Per-View Temporal Isolation (`ViewContext`)

[`SceneViewDispatcher::SubmitViews`](../../Engine/SceneRendering/include/Kite/SceneViewDispatcher.hpp#L48) consumes pure-CPU camera descriptors from [`CameraDirector`](../../Engine/Scene/include/Kite/CameraDirector.hpp), acquires `rt://` offscreen targets from [`RuntimeRenderTargetRegistry`](../../Engine/Renderer/include/Kite/RuntimeRenderTargetRegistry.hpp), and dispatches [`ViewRequest`](../../Engine/Renderer/include/Kite/ViewRequest.hpp) across 7 view kinds (`Main`, `AssetPreview`, `VFXPreview`, `AssemblyPreview`, `Thumbnail`, `CameraPiP`, and `SecondaryCamera`) with Dynamic Resolution Scaling (`RenderScale` `[0.5..1.0]` driven by `DRSBudget`).

[`ViewContext`](../../Engine/Renderer/include/Kite/ViewContext.hpp) isolates temporal history buffers (TAA color/depth, `FroxelHistoryFrame`, `DDGIHistoryFrame`, `ExposureHistoryFrame`, `VolumetricCloud` temporal history, Stochastic SSR & M47 `RTSVGFDenoiser` variance histories, and per-object `TemporalObjectKey` transforms) per `ViewInstanceKey` and tracks 9 `ViewResetReason` invalidation flags. Note that [`EnvironmentCoordinator`](../../Engine/SceneRendering/src/Passes/EnvironmentCoordinator.cpp#L596-L631) snapshots only the active environment selection across nested Dynamic Probe / Planar capture views (`SelectionSnapshot`) so newly baked environment maps in `RHIEnvironment` stay cached for the parent `Main` view.

### 2.3 Live `RenderWorker`, SwapChain Hardening & Fault Recovery

- **`RenderWorker` (`QueueCapacity = 2`):** Runs the dedicated RHI owner thread by default in `KiteRuntime` (`InitializeDevice = true`) and `KiteEditor` (`AdoptExistingDevice = true`), automatically registering with `JobSystem` via `JobSystem::ScopedExternalThread` so heavy CPU passes (such as IBL baking) execute across `enkiTS` workers. Main Thread executes ECS, `PhysicsScene`, extraction, `CanvasRenderPacket`, and [`ImGuiDrawDataSnapshot`](../../Editor/UI/include/Kite/ImGuiDrawDataSnapshot.hpp) capture (`N`), while `RenderWorker` records/submits GPU passes, runs async `RHIObjectPicker` readback, and presents (`N-1`).
- **Synchronization & Handback Barriers:** SwapChain resize, minimize (`0x0`), live OS DPI rebuild, and live `--sync-render` / `UseAsyncRenderThread` toggles synchronize via `DrainAndWait()` and `StopAndReleaseDevice()`. On `nri::Result::DEVICE_LOST`, GPU crash breadcrumbs identify the incomplete pass per queue, `DeviceEpoch` increments on re-initialization, and adopted workers safely release device ownership back to the Main Thread.

---

## 3. Frame Graph, `IRenderFeature` Modularity & Multi-Queue Scheduling

### 3.1 `IRenderFeature`, `IRenderPass` & Zero-Alloc `RenderGraph`

Each rendering subsystem registers onto `RHISceneRenderer` via modular [`IRenderFeature`](../../Engine/SceneRendering/include/Kite/RenderFeature.hpp) units (`RenderFeature.cpp`, `RenderFeature_VisibilityAndLighting.cpp`, `RenderFeature_AtmosphereAndPost.cpp`, and `RenderFeature_RayTracing.cpp`), publishing typed resources onto [`RenderFrameBlackboard`](../../Engine/Renderer/include/Kite/RenderFrameBlackboard.hpp).

Every pass implements [`IRenderPass`](../../Engine/Renderer/include/Kite/RenderPass.hpp) (`Configure` -> `Declare` -> `Prepare` -> `Record` -> `Finalize`) executed through [`RenderPassScheduler`](../../Engine/Renderer/include/Kite/RenderPass.hpp):

- **Zero Steady-State Compile/Record Allocations:** [`RenderGraph::Compile()`](../../Engine/Renderer/src/RenderGraphCompile.cpp) and [`RenderGraph::BeginPass()`](../../Engine/Renderer/src/RenderGraphExecute.cpp) reuse arena-backed `CompileScratch`, FNV `PassNameHash` lookups, cached `UniqueDeps`, retained descriptor barriers, and acceleration-structure (`RHIAccelerationStructure`) read/write hazard tracking (`0` steady-state CRT allocations per frame).
- **Dead-Pass Culling & Transient Aliasing:** [`RenderTransientGraph`](../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp) + [`RHITransientResources`](../../Engine/RHI/include/Kite/RHI/RHITransientResources.hpp) pack non-overlapping `AllowAlias = true` transient textures/buffers across `Graphics` and `AsyncCompute` passes onto shared placed memory heaps, reporting `RHITransientUnaliased` vs. `RHITransientAliased` to [`MemoryTelemetryRegistry`](../../Engine/Core/include/Kite/MemoryTelemetry.hpp).

### 3.2 3-Queue Hardware Scheduling

- **Graphics Queue:** Geometry culling/rasterization, VSM, BLAS/TLAS build/refit & `RayQuery` passes, Direct/Specular shading, Forward+, Transparency, Foliage Impostors, Canvas2D UI, and SwapChain presentation.
- **AsyncCompute Queue:** Offloads independent compute workloads (such as `VFXSimulation`, `PhysicalAtmosphere` LUTs / `AtmoDynamicSkyIBL`, `GTAOPass`, `FroxelFogPass`) behind cross-queue semaphore waits and `EnsureQueueForGraphPassRange()` transition fences, falling back cleanly to `Graphics` when `EnableAsyncCompute == false` or single-queue hardware is detected.
- **AsyncCopy Queue:** Dedicated DMA transfers for M26/M44 `VirtualGeometryStreamer` `VPAG` pages and M36 `TextureStreamingManager` `.kitetex` mip uploads behind `RHICompletionToken` fences.

---

## 4. Backend Policy, Effective Route Selection & Register Space ABI

- **`RenderBackendPolicy` ([`RenderBackendPolicy.hpp`](../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp)):** Translates raw `RHIDeviceCapabilities` (including M47 `SupportsRayQuery` / `SupportsRayTracingPipeline` / `SupportsOpacityMicromap`) into **20** explicit `BackendFeature` states (`Disabled`, `Fallback`, `Unavailable`, `Native`).
- **`GeometryVisibilityPolicy` ([`GeometryVisibilityPolicy.hpp`](../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp)):** Resolves effective routes per view (`CPUForward`, `GPUCulledIndexedIndirectLOD`, `VisibilityIndexedIndirect`, `VisibilityTaskMesh`, `FixedSlotSpace1` vs. `BindlessSpace9`, `VertexShaderSpace6ForwardSharedDepth` vs. opt-in `ComputeDeformedArenaVisBuffer`, `Cubemap` vs. `Octahedral` probes, `BypassedIdle` / `NativeDBuffer` / `FallbackBaseSurface` decals, `M23CascadedAndLocal` vs. `VirtualShadowMaps`, and `RayTracingIntegrationMode::ActiveM16RT` with automatic `OffRasterFallback`).

| Register Space | Enum Name | Domain Owner & Key Bindings |
| :--- | :--- | :--- |
| **`space0`** | `PerDrawAndView` | Root constants / push constants (`<= 128 B`), per-view/per-draw CBVs (`SceneConstants`, `VisResolveConstants`, `RHIMaterialConstants`, `CascadeReceiver`, `ReflectionProbes`, `FroxelFog`, `DDGI`, `PhysicalAtmosphere`, `EngineWind b12`), and static samplers. |
| **`space1`** | `MaterialFixedSlots` | Per-material fixed-slot `Texture2D` / `Texture2DArray` & `SamplerState` bindings (`ForwardPBR`, authored `MaterialGraph`, compute & `RayQuery` pass UAV/SRVs). |
| **`space2`** | `SharedSceneOrPassLocal` | Shared IBL/shadow SRVs, `OpaqueSceneColor`/`Depth` refraction snapshots, compute Extended GBuffer UAVs (`u0..u3`), receiver outputs (`u4..u7`), reflection environment/response, HDR/post-process buffers, and RT TLAS / per-pass buffers. |
| **`space3`** | `ClusteredLights` | `MultiLightBuffer` and `ClusterLightCuller` grid cells & index lists (including M39 `VFXMergeParticleLightsCS` dynamic particle lights). |
| **`space4`** | `SecondaryGIAndProbes` | Reflection Probe cubes, Area Light LTC LUT (`t6`), 3-cascade DDGI atlases & clipmap tables, Octahedral probes, and Projected Decal `DBuffer` (`t13..t15`). |
| **`space5`** | `VolumetricFroxelFog` | Froxel volumetric fog integrated & media `Texture3D` (`t0..t1`) plus M46 `PhysicalAtmosphere` LUTs (`Transmittance`, `SkyView`, `AerialPerspective`) & `CloudShadowMap`. |
| **`space6`** | `HardwareSkinning` | Packed `48 B` `SkeletalVertex`, `RHISkinningPalettePool` (`t0`), M38 `RHIMorphDeltaArena` sparse CSR buffers (`3` SRVs, `+0` DWORDs), and M39 surface emission CDFs. |
| **`space7`** | `VFXVertexPulling` | GPU particle, curve/gradient LUT (`VCRV`), & ribbon buffers (`VFXVertexPullCommon.hlsli`). |
| **`space8`** | `GeometryAndVisibility` | `UnifiedGeometryArena`, `GPUInstanceData` (`256 B` LWC), M45 `FoliageInstanceMeta` (`t11`), `VisBuffer` (`R32_UINT`), `SceneDepth` (Reversed-Z), `VisDrawRecord`, and `DecalCorrespondenceHash`. |
| **`space9`** | `BindlessMaterials` | `RHIBindlessRegistry` persistent tables: `128 B` `GPUBindlessMaterialRecord` heap (`t0`), `MaterialGraph` param heap (`t1`), `TextureCube` (`t16`), `Texture2D` (`t2048`), `SamplerState` (`s2600`), plus M44 `VirtualSplatPagePool` and M47 `g_RTInstanceMeta` LUTs. |

---

## 5. Canonical Per-Frame Pass Execution Order

[`RHISceneRendererPasses.cpp`](../../Engine/SceneRendering/src/RHISceneRendererPasses.cpp) schedules active `IRenderFeature` passes onto `m_PassScheduler` in deterministic order per view:

```mermaid
flowchart TD
    S1["1. VFX & Morph Sim + AS Maintenance (VFXSimulation -> VFXMergeParticleLights -> RayTracingASManager BLAS/TLAS Build & Refit)"] --> S2
    S2["2. Atmosphere, Clouds, VSM/RT Shadows, Clustered Lights & DDGI / RT-DDGI"] --> S3
    S3["3. M44 Reversed-Z Nanite Visibility (DAGSelect -> VPAG Feedback -> TessellateDice -> Phase1/2 -> SWRaster64 -> DepthExport -> Stage1)"] --> S4
    S4["4. Pre-Opaque, GTAO, RTShadow + SVGF, and M28 Decals (CameraIndirectCull -> PreOpaque -> GTAO -> DecalTileCull/Project)"] --> S5
    S5["5. Opaque Shading & Foliage Impostors (ForwardOpaque Shared Depth -> VisTileClassify + MaterialEval + M37B DeferredTileBinning -> FoliageImpostorPass -> MotionVectors)"] --> S6
    S6["6. Secondary Effects (SSS -> HiZ SSR or RTReflection + SVGF -> PlanarReflection -> VolumetricClouds -> FroxelFog w/ AerialPerspective & Crepuscular Rays)"] --> S7
    S7["7. Translucency, VFX (incl. Half/Quarter-Res Offscreen), Skybox (Moon/Stars) & M37 Cinema Post (Bloom -> Exposure -> TAA -> AgX/ACES2.0 -> 3D LUT -> DOF -> MotionBlur -> FXAA)"] --> S8
    S8["8. Debug Views, Captures & Export (AtmoDebugView -> RTDebugView -> NaniteVisualize -> PhysicsDebug -> CaptureCoordinator -> ObjectPicker)"]
```

---

## 6. Core Rendering & Ray Tracing Subsystems

### 6.1 M23/M26/M37B/M44 Nanite 2.0 & Binned Deferred Shading

- **Geometry, Live `VPAG` Streaming & Camera-Relative LWC ([`VirtualGeometryStreamer.hpp`](../../Engine/SceneRendering/include/Kite/VirtualGeometryStreamer.hpp), [`FixedSlotPagePool.hpp`](../../Engine/SceneRendering/include/Kite/FixedSlotPagePool.hpp)):** Offline `GeometryCooker` produces quantized `CDAG` v2 cluster DAGs, N-ary Cluster BVHs, M45 `PreserveArea` foliage clusters, M44 `"RTPR"` RT fallback proxies, and `VPAG` pages inside `.kitebin` (`KTPK` v2). `VirtualGeometryStreamer` reads `PageRequest` ring feedback on `AsyncCopy` into the `256 MB` `FixedSlotPagePool` across `65K+` instances and `524K+` clusters, extracted camera-relatively via `ViewOriginD` (`<= 0.5 mm` @ `±100 km`).
- **Nanite Landscape, Foliage & GPU Tessellation ([`VisBufferTessellateDice.hlsl`](../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl)):** `TerrainWorldGrid` chunks bridge into Nanite via Patch-LOD <-> `CDAG` swaps and LRU `space9` `VirtualSplatPagePool` shading (`TerrainVirtualSplatBlend`); instanced foliage/scatter batches execute in `VisibilityBufferScenePass` (`PreserveArea` + `FoliageInstanceMeta` `t11` + `NaniteMaxDistance` -> [`FoliageImpostorPass`](../../Engine/SceneRendering/src/Passes/FoliageImpostorPass.cpp) handoff); `Displacement`-enabled MaterialGraphs invoke adaptive compute micro-displacement in `VisBufferTessellateDice.hlsl`.
- **Hybrid Raster & M37B Shading-Tile Binning ([`VisDeferredTileClassify.hlsl`](../../Engine/Resources/Shaders/VisDeferredTileClassify.hlsl)):** [`VisibilityBufferPass`](../../Engine/SceneRendering/include/Kite/VisibilityBufferPass.hpp) routes sub-pixel/programmable clusters through 64-bit `InterlockedMax` Reversed-Z SW rasterizers (`VisBufferSWRasterProgrammable.hlsl` for Cutout/WPO) and Mesh Shaders / Indexed Indirect draws; `VisDeferredTileClassify.hlsl` bins `8×8` tiles into `Empty/Sky` (skip), [`CSMainSimplePBR`](../../Engine/Resources/Shaders/VisDeferredLighting.hlsl), and `CSMainFullExtended`.

### 6.2 Virtual Shadow Maps (M29/M36B/M45) & Direct Lighting (M37)

- **Virtual Shadow Maps ([`VirtualShadowMapManager.hpp`](../../Engine/SceneRendering/include/Kite/VirtualShadowMapManager.hpp), [`VSMRenderPass.hpp`](../../Engine/SceneRendering/src/Passes/VSMRenderPass.hpp)):** `16K×16K` toroidal directional clipmaps backed by a `4K×4K` `R32_UINT` physical page pool (`128×128` pages), clean-frame short-circuits (`GetDirtyTileCount() == 0`), SM 6.0 Wave Prefix Sum cluster compaction (`VSMClusterCull`), M45 `NearOnly` foliage cascade skip + `CullDistance`, hybrid SW/HW raster with WPO parity, and LRU eviction.
- **Clustered Lighting, Area VSM, IES & Cookies:** [`ClusterLightCuller`](../../Engine/SceneRendering/include/Kite/ClusterLightCuller.hpp) bins up to `1,024` lights (`64`/cluster, plus M39 dynamic particle lights appended via [`VFXParticleLightPass`](../../Engine/SceneRendering/src/Passes/VFXParticleLightPass.hpp)); `RectLight` / Elliptical Disk LTC area lights support `VSMSoftArea` (upgraded to `AreaLightRTShadow` when M47 RT is active); lights support `.ies` LUTs, `space9` cookies, and 32-bit `LightChannelMask`.

### 6.3 Physical SkyAtmosphere 2.0 (M37/M46), Volumetric Clouds & 3-Cascade DDGI

- **Sunlight & Physical SkyAtmosphere 2.0 ([`PhysicalAtmospherePass.hpp`](../../Engine/SceneRendering/src/Passes/PhysicalAtmospherePass.hpp), [`PhysicalAtmosphere.hlsl`](../../Engine/Resources/Shaders/PhysicalAtmosphere.hlsl)):** Fixed horizon `cosHorizon` LUT precision (`groundR/r`), `(s0, space0)` D3D12 sampler isolation, Hillaire 4-LUT scattering with chromatic `vec3` Mie & Bruneton Ozone, `Ultra` SkyView per-pixel corona, `LowerHemisphereColor` horizon blending, RGB spectral `AerialPerspectiveLUT` fused with `FroxelFogPass` + `TransparentAndRefractionPass` + Crepuscular Rays, 3D starfield & Moon disk, cloud-aware `DynamicSkyIBL`, `DirectionalLight` transmittance/Kelvin/`SourceAngleDeg` coupling, Time-of-Day presets, Sky & Sun Rig (`Ctrl+L`), and `AtmoDebugViewMode` inspection.
- **Volumetric Clouds & GI/Reflections:** [`VolumetricCloudPass`](../../Engine/SceneRendering/src/Passes/VolumetricCloudPass.cpp) renders temporal half-res clouds (`b12` `EngineWind`) + `512×512` `CloudShadowMap`; [`DDGIPass`](../../Engine/SceneRendering/src/Passes/DDGIPass.cpp) runs 3 toroidal clipmap cascades (`2m`/`6m`/`18m`, `64 MiB`) with probe relocation/classification and seamless switch to [`DDGIPass_RayTracing.cpp`](../../Engine/SceneRendering/src/Passes/DDGIPass_RayTracing.cpp) under `DDGIBackendMode::RTDDGI`; [`ScreenSpaceReflectionPass`](../../Engine/SceneRendering/src/Passes/ScreenSpaceReflectionPass.cpp) provides Stochastic Hi-Z SSR + variance denoiser complementing M28 `CaptureCoordinator` probes and `PlanarReflectionPass`.

### 6.4 Cinema Color Pipeline & Post-Processing (M37/M46)

[`PostProcessPass`](../../Engine/SceneRendering/src/Passes/PostProcessPass.cpp) and [`PostProcessPass_CinematicAndLUT.cpp`](../../Engine/SceneRendering/src/Passes/PostProcessPass_CinematicAndLUT.cpp) implement Bloom, `ExposureHistogram` / Physical Camera EV100, TAA, **AgX** (`Default` / `Punchy`) & **ACES 2.0** tonemapping with output dithering ([`ToneMapping.hlsl`](../../Engine/Resources/Shaders/ToneMapping.hlsl)), exact IEC 61966-2-1 sRGB OETF, `32³` 3D LUT Color Grading, Bradford White Balance, Lift/Gamma/Gain, Bokeh DOF, Per-Object Motion Blur, and FXAA.

### 6.5 Character Animation 2.0 (M38) & Visual FX 2.0 (M39) Rendering Seams

- **Skeletal Morph Targets (`MRPH`) & DQS (`space6`):** Compact `48 B` `SkeletalVertex` (`MorphVertexIndexOrAux`), opt-in `48 B/joint` Dual Quaternion Skinning (`DQS`), and sparse vertex-indexed CSR GPU morph buffers ([`RHIMorphDeltaArena.hpp`](../../Engine/RHI/include/Kite/RHI/RHIMorphDeltaArena.hpp)) share [`SkinningCommon.hlsli`](../../Engine/Resources/Shaders/SkinningCommon.hlsli) (`3` SRVs, `+0` Root DWORDs) across Forward+, [`VisBufferSkeletalSkin.hlsl`](../../Engine/Resources/Shaders/VisBufferSkeletalSkin.hlsl), `RHIObjectPicker`, and M47 dynamic RT BLAS refit.
- **VFX 2.0 GPU Compute Pipeline (`space7`):** [`VFXSimulationPass`](../../Engine/SceneRendering/src/Passes/VFXSimulationPass.hpp) executes `RGBA16F` Curve/Gradient LUTs (`VCRV`), `CurlNoise`/`ForceFields`/`RateOverDistance`, Reversed-Z prior-frame depth collision (including Nanite `VisBufferDepthExport`), zero-readback GPU Event Rings, [`VFXGpuRibbonCS.hlsl`](../../Engine/Resources/Shaders/VFXGpuRibbonCS.hlsl), [`VFXParticleLightPass`](../../Engine/SceneRendering/src/Passes/VFXParticleLightPass.hpp), optical-flow flipbooks, `.fga` Vector Fields (`KTDC VFLD`), `O(1)` CDF static/skinned `MeshSurface` emission, opt-in Half/Quarter-Res offscreen pass (`VFXOffscreenComposite.hlsl`), `Beam` extrusion, and `Decal` (`DecalBufferPass`) routing.

### 6.6 Hardware Ray Tracing 2.0 (M47)

Activated by [`RenderFeature_RayTracing.cpp`](../../Engine/SceneRendering/src/RenderFeature_RayTracing.cpp) atop `nri::RayTracingInterface` (`Tier >= 2` hardware `RayQuery`; gracefully falling back to M29 VSM / Hi-Z SSR / Raster DDGI when unavailable or disabled):

- **Acceleration Structures & LWC TLAS ([`RayTracingASManager.hpp`](../../Engine/SceneRendering/include/Kite/RayTracingASManager.hpp), [`RayTracingASManager_TLASAndRefit.cpp`](../../Engine/SceneRendering/src/Passes/RayTracingASManager_TLASAndRefit.cpp)):** Maintains a persistent Static BLAS cache preferring M44 cooked `"RTPR"` proxies (w/ base-mesh fallback + `RHICompletionToken` compaction/retirement), per-frame M38 skeletal/morph dynamic BLAS refit (`ComputeDeformedArena`), and camera-relative LWC (`ViewOriginD`) TLAS streaming with radius culling, VRAM/instance caps (`8,192` default), per-entity hardware inclusion masks (`kRTMask*`), and M45 foliage integration.
- **Shared Inline `RayQuery` Hit Evaluation ([`RayTracingCommon.hlsli`](../../Engine/Resources/Shaders/RayTracingCommon.hlsli)):** Binds `g_RTInstanceMeta` (`space9` LUT) across SM `6_6` / `SPV_KHR_ray_query` shaders to evaluate inline `Cutout` opacity testing, hit surface shading (`DecalRayTracingHitPolicy`), and M46 `SkyViewLUT`/`TransmittanceLUT` miss radiance.
- **Ray-Traced Effects & SVGF Reconstruction:**
  - **RT Shadows ([`RayTracedShadowPass.hpp`](../../Engine/SceneRendering/src/Passes/RayTracedShadowPass.hpp)):** Directional soft sun cones coupled to M46 `SolarAngularRadius` + bounded local point/spot rays over Reversed-Z depth.
  - **RT Reflections ([`RayTracedReflectionPass.hpp`](../../Engine/SceneRendering/src/Passes/RayTracedReflectionPass.hpp)):** GGX specular ray-traced reflections (`SSRBackendMode::RTReflection`) with M46 sky miss & roughness fade cleanly blending to Hi-Z SSR.
  - **RT-DDGI ([`DDGIPass_RayTracing.cpp`](../../Engine/SceneRendering/src/Passes/DDGIPass_RayTracing.cpp)):** Hardware `RayQuery` irradiance probe updates (`DDGIBackendMode::RTDDGI`) replacing coarse raster captures across all 3 clipmap cascades.
  - **Shared Spatiotemporal Denoiser ([`RTSVGFDenoiser.hpp`](../../Engine/SceneRendering/src/Passes/RTSVGFDenoiser.hpp), [`RTSVGFDenoise.hlsl`](../../Engine/Resources/Shaders/RTSVGFDenoise.hlsl)):** Temporal reprojection + 3-pass Atrous variance-guided spatial filtering using Reversed-Z depth, world normals, and motion vectors.
  - **Presets, Debug Views & Telemetry:** Exposed via `RayTracingQualityPreset` (`Off` / `Medium` / `High` / `Ultra` / `Custom`), per-entity RT flags, [`RTDebugViewPass.hpp`](../../Engine/SceneRendering/src/Passes/RTDebugViewPass.hpp) (`ASBounds`, `RayHitDist`, `ShadowMask`, `Reflections`, `DDGI`), and `ProfilerPanel` / `RayTracingASTelemetry` (`BLASMemoryBytes`, `TLASMemoryBytes`, `ScratchMemoryBytes`, `ShaderPrewarmer::AuditM47RTShaders`).

---

## 7. Current Baseline & Trigger-Gated Future Evolution

All **M28 through M47** rendering milestones are **completed and integrated on `main`**. Only trigger-gated future expansions remain deferred:

| Area | Scope & Activation Condition | Reference |
| :--- | :--- | :--- |
| **Full Retained Render Scene (`FScene` Persistent Mirror)** | Optional graduation from per-frame `RenderWorld` + `GPUInstanceStream` delta upload to a persistent `O(N_dirty)` SoA scene mirror if dynamic entity extraction ever exceeds `2–3 ms` CPU in `50K–100K+` dynamic scenes. | [M29B Architecture](../milestones/MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md#L111-L115) |
| **Shader Binding Table Ray Tracing Pipelines (`RayGen`/`Miss`/`HitGroup`)** | `SupportsRayTracingPipeline` / `SupportsOpacityMicromap` hardware flags are already probed; active M47 production passes standardize on lower-complexity **Inline `RayQuery` (`SM 6_6`)** across D3D12 & Vulkan unless future multi-bounce path tracing / OMM micromap paths require SBT pipelines. | [M47 Closure Report](../reviews/M47_CLOSURE_REPORT.md) |
