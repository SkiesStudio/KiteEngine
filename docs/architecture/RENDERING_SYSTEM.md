# KiteEngine Rendering System Architecture

This document provides the complete architectural reference for **KiteEngine's current Rendering System** across `Direct3D 12` and `Vulkan 1.3` (post-M14 Render Architecture Refactor, M15 Lighting Baseline, M17 Multi-View Camera, M18 GPU Canvas2D, M19 Skeletal Skinning, M20 GPU VFX, M23 Clustered Forward+ & Geometry, M24 RHI-Only Core Refactor & Telemetry, M26 Production Nanite Virtual Geometry, M28 Scene Rendering foundation, and M32 Unified Wind).

For Material authoring, Material Graph IR/HLSL compilation, and PBR BRDF internals, see [`MATERIAL_SYSTEM.md`](MATERIAL_SYSTEM.md). For low-level NVIDIA NRI hardware contracts, see [`NRI_INTEGRATION_CONTRACT.md`](../design/NRI_INTEGRATION_CONTRACT.md).

---

## 1. Overview, Architectural Principles & Layer Boundaries

KiteEngine is **100% RHI-native** on **Direct3D 12** and **Vulkan 1.3** via NVIDIA NRI (legacy OpenGL compatibility was retired in M24 Wave 0). The rendering stack enforces strict unidirectional dependencies across [`scripts/architecture_rules.json`](../../scripts/architecture_rules.json) (`0` baseline allowances):

- **ECS & Simulation Isolation:** Pure-CPU simulation (`Engine/Scene`, Level 3) and `CameraDirector` never include GPU/RHI or `SceneRendering` headers. Instead, [`SceneExtraction`](../../Engine/SceneRendering/include/Kite/SceneExtraction.hpp) snapshots ECS components into an immutable [`RenderWorld`](../../Engine/Renderer/include/Kite/RenderWorld.hpp) value passed into [`RenderService`](../../Engine/SceneRendering/include/Kite/RenderService.hpp).
- **Host-Driven Multi-View Execution:** One unified [`RHISceneRenderer`](../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp) executes Main editor/game viewports, Asset/VFX previews, Thumbnails, Camera PiP, and Secondary Camera `rt://` offscreen targets through [`SceneViewDispatcher`](../../Engine/SceneRendering/include/Kite/SceneViewDispatcher.hpp) and [`ViewRequest`](../../Engine/Renderer/include/Kite/ViewRequest.hpp).
- **Explicit Frame Graph & Transient Aliasing:** Every GPU frame is scheduled through [`RenderPassScheduler`](../../Engine/Renderer/include/Kite/RenderPass.hpp) (`Configure` → `Declare` → `Prepare` → `Record` → `Finalize`), validated by [`RenderGraph`](../../Engine/Renderer/include/Kite/RenderGraph.hpp), and memory-planned by [`RenderTransientGraph`](../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp).
- **Hardware Portability (`<= 64` DWORDs):** All D3D12 Root Signatures and Vulkan pipeline layouts strictly respect `space0`–`space9` ownership and remain `<= 64` DWORDs (`ValidateM23PipelineRootSignature` in [`GeometryVisibilityPolicy.hpp`](../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp)).

```mermaid
flowchart LR
    subgraph SimAndExtract["Scene Simulation and Immutable Snapshot Extraction (Levels 3 and 4)"]
        Scene["Engine/Scene (EnTT ECS + CameraDirector + Animation + VFX)"] -->|"ViewDispatchParams"| Dispatcher["SceneViewDispatcher"]
        Dispatcher -->|"Per-View Camera and CullingMask"| Extract["SceneExtraction -> Immutable RenderWorld"]
        RTReg["RuntimeRenderTargetRegistry (rt:// Targets)"] --> Dispatcher
    end

    subgraph RenderCore["Render Service, Policies and Frame Graph (Levels 2 and 4)"]
        Extract --> Service["RenderService (Owner-Thread Gate / RenderWorker Queue)"]
        Service -->|"Device Caps + Authored Settings"| Policies["RenderBackendPolicy + GeometryVisibilityPolicy"]
        Policies --> Renderer["RHISceneRenderer + ViewContext (Per-View Temporal State)"]
        Renderer --> Scheduler["RenderPassScheduler (Configure -> Declare -> Prepare -> Record -> Finalize)"]
        Scheduler --> Graph["RenderGraph + RenderTransientGraph (Barriers, Leases, VRAM Aliasing)"]
    end

    subgraph RHIAndGPU["Native RHI Backends (Level 1)"]
        Graph -->|"D3D12 DXIL and Vulkan 1.3 SPIR-V (<= 64 DWORDs)"| NRI["Engine/RHI (NVIDIA NRI Command Buffers, Bindless space9, Timestamps)"]
    end
```

### 1.1 Module Ownership & File Catalog

| Layer | Module | Key Files | Responsibilities |
| :--- | :--- | :--- | :--- |
| **Level 1** | `Engine/RHI` | [`RHIDevice.hpp`](../../Engine/RHI/include/Kite/RHI/RHIDevice.hpp), [`RHICommandBuffer.hpp`](../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp), [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp), [`RHIShaderLibrary.hpp`](../../Engine/RHI/include/Kite/RHI/RHIShaderLibrary.hpp), [`RHIViewTargets.hpp`](../../Engine/RHI/include/Kite/RHI/RHIViewTargets.hpp), [`RHISkinningPalettePool.hpp`](../../Engine/RHI/include/Kite/RHI/RHISkinningPalettePool.hpp), [`RHIStreamer.hpp`](../../Engine/RHI/include/Kite/RHI/RHIStreamer.hpp), [`RHIFaultInjection.hpp`](../../Engine/RHI/include/Kite/RHI/RHIFaultInjection.hpp) | NVIDIA NRI device/swapchain/epochs, `RHICompletionToken` & `RHIResourceLease`, `space9` bindless tables, VFS DXC shader library (`VfsDxcIncludeHandler`), per-view targets, bone palette ring, upload streamer, fault injection. |
| **Level 2** | `Engine/Renderer` | [`RenderWorld.hpp`](../../Engine/Renderer/include/Kite/RenderWorld.hpp), [`ViewRequest.hpp`](../../Engine/Renderer/include/Kite/ViewRequest.hpp), [`ViewContext.hpp`](../../Engine/Renderer/include/Kite/ViewContext.hpp), [`RenderGraph.hpp`](../../Engine/Renderer/include/Kite/RenderGraph.hpp), [`RenderPass.hpp`](../../Engine/Renderer/include/Kite/RenderPass.hpp), [`RenderTransientGraph.hpp`](../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp), [`RenderBackendPolicy.hpp`](../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp), [`GeometryVisibilityPolicy.hpp`](../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp), [`SceneRenderSettings.hpp`](../../Engine/Renderer/include/Kite/SceneRenderSettings.hpp), [`RenderQualityPreset.hpp`](../../Engine/Renderer/include/Kite/RenderQualityPreset.hpp), [`RenderDiagnostics.hpp`](../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp), [`RuntimeRenderTargetRegistry.hpp`](../../Engine/Renderer/include/Kite/RuntimeRenderTargetRegistry.hpp), [`ViewportDebugDrawSettings.hpp`](../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp), [`CanvasRenderer.hpp`](../../Engine/Renderer/include/Kite/CanvasRenderer.hpp) | Pure data contracts (`RenderWorld`), multi-view request/context types, CPU frame graph & transient aliasing planner, capability & effective-route policies, quality tiers, diagnostic structs, offscreen `rt://` registry, batched UI packet renderer. |
| **Level 3** | `Engine/Scene` | [`CameraDirector.hpp`](../../Engine/Scene/include/Kite/CameraDirector.hpp), [`CameraComponents.hpp`](../../Engine/Scene/include/Kite/CameraComponents.hpp) | Pure-CPU camera rigs (`CameraFollow`, `SpringArm`, `CameraShake`), active view selection, and `CameraPiP` / `RenderTarget` descriptors (`0` RHI/SceneRendering imports). |
| **Level 4** | `Engine/SceneRendering` | [`RenderService.hpp`](../../Engine/SceneRendering/include/Kite/RenderService.hpp), [`SceneViewDispatcher.hpp`](../../Engine/SceneRendering/include/Kite/SceneViewDispatcher.hpp), [`SceneExtraction.hpp`](../../Engine/SceneRendering/include/Kite/SceneExtraction.hpp), [`RenderWorker.hpp`](../../Engine/SceneRendering/include/Kite/RenderWorker.hpp), [`RHISceneRenderer.hpp`](../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp), [`UnifiedGeometryArena.hpp`](../../Engine/SceneRendering/include/Kite/UnifiedGeometryArena.hpp), [`VisibilityBufferPass.hpp`](../../Engine/SceneRendering/include/Kite/VisibilityBufferPass.hpp), [`FixedSlotPagePool.hpp`](../../Engine/SceneRendering/include/Kite/FixedSlotPagePool.hpp), [`VirtualGeometryStreamer.hpp`](../../Engine/SceneRendering/include/Kite/VirtualGeometryStreamer.hpp), [`ClusterLightCuller.hpp`](../../Engine/SceneRendering/include/Kite/ClusterLightCuller.hpp), [`RHIObjectPicker.hpp`](../../Engine/SceneRendering/include/Kite/RHIObjectPicker.hpp), [`NaniteVisualizePass.hpp`](../../Engine/SceneRendering/include/Kite/NaniteVisualizePass.hpp) | Scene rendering coordinator, ECS extraction, Nanite Virtual Geometry & streaming, Clustered Lighting, all `IRenderPass` stages under `src/Passes/`, GPU entity picking, and Nanite/Scene debug visualizers. |
| **Level 5** | `Engine/UI`, `Editor`, `Runtime` | [`ProfilerPanel.hpp`](../../Engine/UI/include/Kite/ProfilerPanel.hpp), [`ProfilerPanel.cpp`](../../Engine/UI/src/ProfilerPanel.cpp) | ImGui viewport integration, live `ProfilerPanel` (CPU/GPU pass timings + VRAM telemetry), debug overlays, and Shipping `KiteRuntime.exe` presentation. |

---

## 2. Multi-View Orchestration, Extraction & Concurrency

### 2.1 Immutable Snapshot Extraction (`RenderWorld` & `SceneExtraction`)

[`SceneExtraction`](../../Engine/SceneRendering/include/Kite/SceneExtraction.hpp) translates active `Scene` state into an immutable [`RenderWorld`](../../Engine/Renderer/include/Kite/RenderWorld.hpp) snapshot once per view/frame. Extracted collections include:

- Static `RenderMeshInstance` and skeletal `RenderSkinnedMeshInstance` entries (with `PrevWorldTransform`, `HasMotionHistory`, `EntityID`, `StableUUID`, `DecalReceiverMask`, `MaxWPOExtent`, and `SubmeshMaterials`).
- Lights (`RenderDirectionalLight`, `AdditionalDirectionalLights`, `PointLights`, `SpotLights`, `RectLights`), `ReflectionProbes`, `PlanarReflections`, `DecalVolumes`, `DDGIProbeGrid`, `VolumetricFog`, `Skybox`, `VFX` emitters, M32 `Wind` environment, and unified M24 `RenderDebugLine` lists.

Because GPU passes read only `RenderWorld`, no `IRenderPass` ever queries EnTT registries during `Prepare` or `Record`.

### 2.2 Multi-View Dispatch (`SceneViewDispatcher`, `ViewRequest`, `RuntimeRenderTargetRegistry`)

[`SceneViewDispatcher::SubmitViews`](../../Engine/SceneRendering/include/Kite/SceneViewDispatcher.hpp#L48) consumes pure-CPU camera descriptors from [`CameraDirector`](../../Engine/Scene/include/Kite/CameraDirector.hpp), acquires offscreen targets from [`RuntimeRenderTargetRegistry`](../../Engine/Renderer/include/Kite/RuntimeRenderTargetRegistry.hpp) (`rt://` paths), and dispatches ordered [`ViewRequest`](../../Engine/Renderer/include/Kite/ViewRequest.hpp#L65-L95) objects across 7 view kinds ([`RenderViewKind`](../../Engine/Renderer/include/Kite/ViewRequest.hpp#L18-L27)):

- `Main`, `AssetPreview`, `VFXPreview`, `AssemblyPreview`, `Thumbnail`, `CameraPiP`, and `SecondaryCamera`.
- Each request carries `ViewPixelRect` (sub-rectangle support), `ViewClearMode` (`ClearColorAndDepth`, `ClearDepthOnly`, `DontClear`), `CullingMask` (M17 32-bit layer mask), `ViewInstanceKey`, `SkipTargetTextureId` (preventing self-sampling feedback loops), `CameraCut`, `TransformsCurrent`, and `ProfilerFrameIndex`.

### 2.3 Per-View Temporal State (`ViewContext`)

[`ViewContext`](../../Engine/Renderer/include/Kite/ViewContext.hpp#L53-L89) isolates temporal state per `ViewInstanceKey` so switching between Editor viewports, Asset Previews, PiP, and Probe sub-captures never corrupts TAA or history buffers:

- **Reset Invalidation (`ViewResetReason`):** Tracks 9 flags ([`ViewContext.hpp`](../../Engine/Renderer/include/Kite/ViewContext.hpp#L24-L35)): `Initial`, `Resize`, `ViewSwitch`, `CameraCut`, `SceneRevision`, `MaterialGeneration`, `FeaturePolicy`, `TargetGeneration`, and `DeviceEpoch`.
- **Managed Temporal Histories:** TAA color/depth ping-pong, `FroxelHistoryFrame`, `DDGIHistoryFrame`, `ExposureHistoryFrame`, per-object `TemporalObjectKey` transforms, and `RenderService::RetireView(uint64_t viewKey)` retirement cleanup.

### 2.4 Ownership, Async Worker & Device Epochs (`RenderService` & `RenderWorker`)

- **`RenderService`:** Enforces single-owner-thread governance ([`RenderOwnershipReport`](../../Engine/SceneRendering/include/Kite/RenderService.hpp#L50-L63)), tracks monotonic `StateEpoch` and `DeviceEpoch`, and coordinates `CaptureCoordinator` sub-captures (Reflection Probes, Planar Reflections).
- **`RenderWorker`:** Optional dedicated render thread ([`RenderWorker.hpp`](../../Engine/SceneRendering/include/Kite/RenderWorker.hpp#L62-L107)) owning a bounded frame queue (`QueueCapacity = 3` default) with `LeaseAnchor` resource retention and asynchronous RGBA8 capture export. M13 Phase 43.3 async/parallel command recording promotion is governed by [M30 Performance Rollout](../milestones/MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md).

---

## 3. Frame Graph, Pass Lifecycle & Transient Memory Aliasing

### 3.1 `IRenderPass` & `RenderPassScheduler`

Every pass implements [`IRenderPass`](../../Engine/Renderer/include/Kite/RenderPass.hpp#L63-L74) and runs deterministically through [`RenderPassScheduler`](../../Engine/Renderer/include/Kite/RenderPass.hpp#L101-L120):

1. **`Configure(context)`:** Checks `RenderPassCapabilities` and `SceneRenderSettings`, returning `RenderPassStatus::{Supported, Disabled, Fallback, Failed}`. Disabled passes declare zero graph work.
2. **`Declare(graph)`:** Imports or declares read/write/read-write texture & buffer usages and required `BackendFeature` flags before compilation.
3. **`Prepare(context)`:** Uploads frame constants/staging buffers without mutating the compiled graph topology.
4. **`Record(context)`:** Executes `RenderGraph::BeginPass` / GPU draw & compute dispatches strictly over pre-declared resources.
5. **`Finalize(context, result)`:** Updates diagnostics and releases temporary frame state, even on failure paths.

### 3.2 `RenderGraph` & `RenderTransientGraph`

- **`RenderGraph` ([`RenderGraph.hpp`](../../Engine/Renderer/include/Kite/RenderGraph.hpp#L26-L108)):** Sequential whole-texture graph verifying `Access` (`Read`, `Write`, `ReadWrite`), `Load`/`Store` ops, `RHIResourceLayout`, and `RHIResourceLease` lifetimes at `Compile(...)` time. Zero late barriers are injected during `Record`; [`IRenderGraphPassObserver`](../../Engine/Renderer/include/Kite/RenderGraph.hpp#L16-L21) hooks M24 per-pass NRI GPU timestamp queries (`512` queries, isolated to main views) and `RHICommandBuffer` draw/dispatch counters.
- **`RenderTransientGraph` ([`RenderTransientGraph.hpp`](../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp#L15-L125)):** Computes non-overlapping pass lifetimes (`FirstPass..LastPass`) and `CompatibilityKey` matching to pack `AllowAlias = true` transient textures/buffers onto shared physical memory blocks (`IntervalPacked` vs `UnaliasedTransient`), reporting savings to M24 [`MemoryTelemetryRegistry`](../../Engine/Core/include/Kite/MemoryTelemetry.hpp) (`RHITransientUnaliased` vs `RHITransientAliased`).

---

## 4. Backend Policy, Effective Route Selection & Register Space ABI

### 4.1 Capability & Route Policies (`RenderBackendPolicy` & `GeometryVisibilityPolicy`)

- **`RenderBackendPolicy` ([`RenderBackendPolicy.hpp`](../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp#L14-L96)):** Translates raw `RHIDeviceCapabilities` into 18 explicit `BackendFeature` states (`Disabled`, `Fallback`, `Unavailable`, `Native`)—covering `Compute`, `StorageTextures`, `TimestampQueries`, `DescriptorSets`, `HDRFormats`, `MSAA`, `FXAA`, `RayTracing`, `IndexedIndirect`, `DrawIndirectCount`, `VisibilityBuffer`, `BindlessMaterials`, `MeshShaders`, `ClusteredForwardPlus`, `ProjectedDecals`, `OctahedralProbes`, `SoftwareRasterizer64`, and `VirtualGeometryStreaming`—producing safe resolved `SceneRenderSettings` without ever mutating authored settings.
- **`GeometryVisibilityPolicy` ([`GeometryVisibilityPolicy.hpp`](../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp#L73-L160)):** Resolves per-view effective execution routes and writes `EffectiveRouteReport`:
  - `EffectiveGeometryRoute`: `CPUForward`, `GPUCulledIndexedIndirectLOD`, `VisibilityIndexedIndirect`, `VisibilityTaskMesh`.
  - `EffectiveIndirectCountMode`: `None`, `FixedCount`, `HardwareCountBuffer`.
  - `EffectiveClusterLightingRoute`: `LegacyFixedArray` vs `ClusteredForwardPlus`.
  - `EffectiveMaterialBindingRoute`: `FixedSlotSpace1` vs `BindlessSpace9`.
  - `EffectiveSkinningRoute`: `VertexShaderSpace6ForwardSharedDepth` (active default) vs `ComputeDeformedArenaVisBuffer` (reserved for opt-in M29 Skeletal Nanite).
  - `EffectiveProbeStorageMode`: `Cubemap` vs `Octahedral` (M28).
  - `EffectiveDecalRoute`: `BypassedIdle`, `NativeDBuffer`, `FallbackBaseSurface` (M28).
  - `RayTracingIntegrationMode`: `OffRasterFallback`, `DeferredPendingM16RT`, `ActiveM16RT` (currently running raster fallback with M16 RT deferred).

### 4.2 Engine-Wide `space0`–`space9` Register Space ABI

Defined canonically in [`ShaderRegisterSpace`](../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp#L20-L31), every pipeline across Forward+, Compute Culling, Visibility Buffer, Clustered Lighting, and Decals (`M23PipelineFamily`) is validated under `MaxD3D12RootSignatureDwords = 64`:

| Register Space | Enum Name | Domain Owner & Key Bindings |
| :--- | :--- | :--- |
| **`space0`** | `PerDrawAndView` | Root constants / push constants (`<= 128 B`), per-view/per-draw CBVs (`SceneConstants`, `VisResolveConstants`, `RHIMaterialConstants`, `CascadeReceiver`, `ReflectionProbes`, `FroxelFog`, `DDGI`, `EngineWind b12`), and static samplers. |
| **`space1`** | `MaterialFixedSlots` | Per-material fixed-slot `Texture2D` & `SamplerState` bindings (`ForwardPBR`, authored `MaterialGraph`, compute pass UAVs). |
| **`space2`** | `SharedSceneOrPassLocal` | Shared IBL/shadow SRVs, `OpaqueSceneColor`/`Depth` refraction snapshots, compute Extended GBuffer UAVs (`u0..u3`), receiver outputs (`u4..u7`), reflection environment/response (`u11..u12`), or HDR target (`u0`). |
| **`space3`** | `ClusteredLights` | `MultiLightBuffer` (`b0, space3` in `MaterialSurface`) and M23 `ClusterLightCuller` grid cells & index lists. |
| **`space4`** | `SecondaryGIAndProbes` | Reflection Probe cubes (`t2..t5`), Area Light LTC LUT (`t6`), DDGI atlases (`t7..t8`), Octahedral probes (`t9..t12`), M28 Projected Decal DBuffer (`t13..t15`). |
| **`space5`** | `VolumetricFroxelFog` | Froxel volumetric fog integrated & media `Texture3D` (`t0..t1`). |
| **`space6`** | `HardwareSkinning` | M19 `RHISkinningPalettePool` `StructuredBuffer<float4> g_SkinBonePalette` (`t0, space6`). |
| **`space7`** | `VFXVertexPulling` | M20 GPU particle & ribbon buffers (`VFXVertexPullCommon.hlsli`). |
| **`space8`** | `GeometryAndVisibility` | `UnifiedGeometryArena`, `GPUInstanceData`, `VisBuffer` (`RG32_UINT` / `R32_UINT` `packedVisID`), `SceneDepth`, `VisDrawRecord`, `DecalCorrespondenceHash` (`t8`). |
| **`space9`** | `BindlessMaterials` | `RHIBindlessRegistry` persistent tables: 128B `GPUBindlessMaterialRecord` heap (`t0`), `MaterialGraph` param heap (`t1`), `TextureCube` (`t16`), `Texture2D` (`t2048`), `SamplerState` (`s2600`). |

---

## 5. Canonical Per-Frame Pass Execution Order

[`RHISceneRendererPasses.cpp`](../../Engine/SceneRendering/src/RHISceneRendererPasses.cpp#L2445-L2520) registers passes onto `m_PassScheduler` in an explicit, deterministic order per view:

```mermaid
flowchart TD
    S1["1. VFX Compute Sim and Per-View Prepare (VFXSimulationPass -> VFXViewPreparePass)"] --> S2
    S2["2. Shadows, Clustered Lights and GI (LightingAndShadows -> ClusterLightCull -> DDGI)"] --> S3
    S3["3. M26 Nanite Visibility (DAGSelect -> Phase1Cull -> Raster -> HiZMax -> Phase2 -> SWRaster -> DepthExport -> Stage1Extract)"] --> S4
    S4["4. Stage-1 Pre-Opaque, GTAO and M28 Decals (CameraIndirectCull -> PreOpaque -> GTAO -> DecalTileCull and Project)"] --> S5
    S5["5. Opaque Shading (ForwardOpaquePass Shared Depth -> VisBinClassify -> Two-Stage MaterialEval and DeferredLighting -> Composite -> MotionVectors)"] --> S6
    S6["6. Secondary Effects (SubsurfaceScattering -> HiZ and SSR -> PlanarReflection -> FroxelFog)"] --> S7
    S7["7. Translucency, VFX, Skybox and Post-Process (VFX Pre/Post -> TransparentRefraction -> ParticlesAndResolve -> ReactiveMask -> PostProcessPass)"] --> S8
    S8["8. Diagnostics, Sub-Captures and Output (NaniteVisualize -> Physics and M24 Debug Overlays -> ReflectionCapture -> Export)"]
```

1. **VFX GPU Simulation & Per-View Prepare:** `VFXSimulationPass` (6 compute steps on VRAM particle pools + M32 wind) and `VFXViewPreparePass` (per-camera frustum cull + GPU bitonic sort up to 131,072 particles/view).
2. **Shadows, Clustered Light Culling & GI:** `ForwardOpaquePass::LightingAndShadowsStage` (CSM cascades + Local Shadow Atlas), `ClusterLightCullPass` (`space3` 3D view-frustum grid), optional pre-pass `SurfaceNormal` / `GTAOPass`, and `DDGIPass` (6-face probe capture & irradiance/distance atlas update).
3. **M26 Nanite Virtual Geometry & Visibility Buffer:** `DAGSelect` (cluster BVH traversal + `VPAG` streaming page feedback) → Two-Phase Hi-Z occlusion (`Phase1Cull` → `Raster` → `HiZMax` → `Phase2Retest` → `Phase2Raster`) → `SWRaster` (64-bit Standard-Z `InterlockedMin` compute SW rasterizer for micro-clusters) → `DepthExport` → `Stage1Extract` (geometric normal/layer extraction for M28 decals/GTAO).
4. **Stage-1 Pre-Opaque, GTAO & M28 Decals:** `ForwardOpaquePass::CameraIndirectCullStage` & `PreOpaqueStage` → `GTAOPass` (post-Stage-1 depth + normal) → `DecalBufferPass` (`TileCull` → `Project` into DBuffer `t13..t15, space4`, or `ClearCorrespondence`).
5. **Opaque Shading & Motion:** `ForwardOpaquePass` (with `DepthFunc::Equal`/`DepthWrite::Off` sharing `SceneDepth` for Skeletal, `Cutout` MaterialGraphs, SSS, Dual-Lobe, and fallback meshes) → `VisibilityBufferScenePass` (`BinClassify` → Two-Stage `MaterialEvaluate` + `DeferredLighting` or `Resolve` → `Composite`) → `GeometrySurfacePass` (`SurfaceNormal` + `MotionVectors`).
6. **Secondary Screen-Space & Volumetric Passes:** `SubsurfaceScatteringPass` → `ScreenSpaceReflectionPass` (+ `HiZGenerationPass`) → `PlanarReflectionPass` → `FroxelFogPass` (`160×90×64` temporal froxel integration).
7. **Translucency, VFX, Skybox & Post-Processing:** `VFXTranslucentPass::PreTransparent` → `TransparentAndRefractionPass` (Snell refraction, Beer-Lambert absorption, Cauchy dispersion) → `VFXTranslucentPass::PostTransparent` → `SkyboxAndResolvePass::ParticlesAndResolveStage` → `ReactiveMask` → `PostProcessPass` (Bloom mip chain, `ExposureHistogram`, TAA, `ToneMapping`, FXAA).
8. **Visualizers, Debug Overlays, Sub-Captures & Output:** `NaniteVisualizePass` (when active) → `PhysicsDebugOverlay` (plus M24 depth-tested/X-Ray `ViewportDebugDrawSettings` lines) → `ReflectionCapturePass` (`CaptureCoordinator` amortizing probe faces) → `ExportStage` (and Editor/Runtime `CanvasRenderer` GPU 2D UI + `RHIObjectPicker` EntityID readback).

---

## 6. Core Rendering Subsystems

### 6.1 M23/M26 Nanite Virtual Geometry & Streaming

- **Geometry & DAG Representation:** Offline `GeometryCooker` produces quantized `CDAG` v2 cluster DAGs, N-ary Cluster BVHs, and `VPAG` (`64–128 KB`) pages inside `.kitebin` (`KTDC` v3 / `KTPK` v2).
- **Residency & Streaming:** [`FixedSlotPagePool`](../../Engine/SceneRendering/include/Kite/FixedSlotPagePool.hpp#L17-L63) reserves a zero-fragmentation `256 MB` VRAM pool (`2,048 × 128 KB` slots), while [`VirtualGeometryStreamer`](../../Engine/SceneRendering/include/Kite/VirtualGeometryStreamer.hpp#L65-L90) coordinates GPU `PageRequest` readback, `JobSystem` O(1) `ReadFileRange` + LZ4 decompression, and `RHIStreamer` uploads behind `RHICompletionToken` retirement. Static mesh fallback LODs and admitted meshlets reside in [`UnifiedGeometryArena`](../../Engine/SceneRendering/include/Kite/UnifiedGeometryArena.hpp).
- **Hybrid HW/SW Raster & Two-Stage Shading:** [`VisibilityBufferPass`](../../Engine/SceneRendering/include/Kite/VisibilityBufferPass.hpp) routes small triangles (`<= NaniteSWThresholdPx`, default `4.0 px`) to the 64-bit Standard-Z `InterlockedMin` compute rasterizer and larger/WPO clusters to HW Mesh Shaders or Indexed Indirect draws writing unified 32-bit `R32_UINT` `packedVisID`. [`VisMaterialEvaluate`](../../Engine/Resources/Shaders/VisMaterialEvaluate.hlsl) / [`VisMaterialGraphEvaluate`](../../Engine/Resources/Shaders/VisMaterialGraphEvaluate.hlsl) + [`VisDeferredLighting`](../../Engine/Resources/Shaders/VisDeferredLighting.hlsl) evaluate materials via `space9` bindless tables and share full scene lighting with `ForwardOpaquePass`.

### 6.2 Lighting, Shadows, Reflections, Skinning & Quality Presets

- **Direct Lighting & Shadows:** Physical photometric units (`1.0` directional sun = `100,000 lx`, `0.53°` angular disk); 3–4 Cascaded Shadow Maps ([`RHICascadedShadows`](../../Engine/SceneRendering/include/Kite/RHICascadedShadows.hpp)) + bounded `4×4` Local Shadow Atlas ([`RHILocalShadows`](../../Engine/SceneRendering/include/Kite/RHILocalShadows.hpp), `60m` default distance); [`ClusterLightCuller`](../../Engine/SceneRendering/include/Kite/ClusterLightCuller.hpp) supporting up to **1,024 lights** (`64` lights/cluster across `64px × 24` depth slices); and analytic LTC Rect/Disk area lights.
- **Reflections, GI & Atmosphere:** Parallax-corrected Box/Sphere Reflection Probes (`CaptureCoordinator` with `64 MB` LRU cache, Cubemap & M28 derived POT Octahedral storage), Planar Reflections (`0.5×` resolution scale), Hi-Z Screen-Space Reflections, GTAO + Contact Shadows, single-volume raster `DDGIPass`, Froxel Volumetric Fog (`160×90×64`), and Procedural/HDR Skybox.
- **Skeletal Skinning & Quality Tiers:** [`RHISkinningPalettePool`](../../Engine/RHI/include/Kite/RHI/RHISkinningPalettePool.hpp) uploads `3×4` affine current/previous bone matrices (up to `1,024` joints/actor) to `t0, space6` for VS skinning in Forward+, CSM Shadows, Velocity (TAA), and ObjectID picking. [`RenderQualityPreset`](../../Engine/Renderer/include/Kite/RenderQualityPreset.hpp) defines `Low`, `Medium`, `High`, `Ultra`, and `Custom` budgets (`ComputeRenderQualityBudgetReport`).

---

## 7. Observability, Fault Recovery & Planned Roadmap Evolution

### 7.1 Telemetry, Diagnostics & Visual Debuggers

- **Profiling & Memory ([`ProfilerPanel`](../../Engine/UI/include/Kite/ProfilerPanel.hpp)):** Collects M24 pass-agnostic NRI GPU timestamps, CPU pass durations, draw/indirect/dispatch counts (`RenderPassDiagnostic`), and `MemoryTelemetryRegistry` `PhysicalBacking` vs `LogicalBreakdown` counters (`NaniteFixedSlotPagePool`, `UnifiedGeometryArena`, `RHITransientUnaliased`/`Aliased`).
- **Route & Nanite Visualizers:** [`EffectiveRouteReport`](../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp#L64-L83) exposes every resolved pipeline decision and fallback reason. [`NaniteVisualizeMode`](../../Engine/Renderer/include/Kite/SceneRenderSettings.hpp#L32-L40) supports `Triangles`, `Clusters`, `DAGLevels`, `HWRasterVsSWRaster`, `OverdrawHeatmap`, and `PageStreaming`. [`ViewportDebugDrawSettings`](../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp) unifies depth-tested and X-Ray debug overlays (`ShowLightVolumes`, `ShowReflectionProbes`, `ShowNavMesh`, `ShowWindFieldGrid`, extensible `CustomChannels`).
- **Fault Recovery:** [`RHIFaultInjection`](../../Engine/RHI/include/Kite/RHI/RHIFaultInjection.hpp) validates `DXGI_ERROR_DEVICE_RESET` / `VK_ERROR_DEVICE_LOST` recovery via `DeviceEpoch` bumps across `RHISceneRenderer`, `ViewContext`, and `MaterialGraphRuntime`.

### 7.2 Planned Evolution Across Active Milestones

| Area | Planned Upgrade | Owning Milestone |
| :--- | :--- | :--- |
| **Decals, Octahedral Probes & Route Hardening** | Independent `Metallic`/`Roughness` DBuffer (`t14`/`t15`), M17 layer + static/skeletal masks, `allowAlias = true` on M28 targets, `VisBufferStage1ExtractWPO` + `MotionVectorsVisComposite`, Octahedral A/B gate, `1,000`-frame soak. | [**M28 Scene Rendering**](../milestones/MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md) *(Active)* |
| **Virtual Shadow Maps & Compute Skeletal Nanite** | `16K×16K` virtual shadow page tables + `4K×4K` `R32_UINT` physical pool, toroidal clipmaps, dirty pyramid, hybrid SW/HW shadow raster, and opt-in `ComputeDeformedArenaVisBuffer` (`VisBufferSkeletalSkin`). | [**M29 Virtual Shadow Maps**](../milestones/MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) |
| **Render Hardening, Unified RDG, Multi-Queue & VRAM Aliasing** | `IRenderFeature` modularization (`<= 1,000`-line TUs), Zero-String `RenderWorld` 2.0 + M22 delta GPU upload, Unified RDG (`SupportsPlacedResources`, subresource barriers, Dead-Pass Culling), 3-queue GPU (`AsyncComputeQueue` + `AsyncCopyQueue`), `RenderWorker` Async Render Thread + Async PSOs, and DRS `RenderScale` + GPU Crash Breadcrumbs. | [**M29B Render Hardening**](../milestones/MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md) |
| **Packed `48 B` Skeletal Vertex & Bandwidth Reduction** | Compact `96 B -> 48 B` `SkeletalVertex` (`Octahedral SNORM16` N/T, `half2` UV, `uint16x4` Joints, `UNORM8x4` Weights/Color + `8 B` M38 UV1/Morph headroom) in `.skelgeom` v4 / `space6` / M29 `VisBufferSkeletalSkin` (`50%` VRAM & bandwidth savings). | [**M29C Animation Perf**](../milestones/MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/ARCHITECTURE.md) |
| **Benchmarks, Parity & Production Defaults** | Canonical M15–M29C benchmark matrix, D3D12 vs Vulkan image parity (`PSNR >= 40 dB`), Async Render Thread / Multi-Queue / Aliasing & M29C crowd qualification, `1,000`-frame Device-Lost soak, and calibrated `RenderQualityPreset` Production Defaults. | [**M30 Performance Rollout**](../milestones/MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) |
| **World & Foliage Rendering Extensions** | Host-driven procedural Multi-LOD proxies + `Texture2DArray` (`M33`), `WaterRibbonSurface` & streaming HLODs (`M34`), and `GPUIndirectCuller` (`space8`) foliage instancing + rolling `RG16_FLOAT` Persistent Grass Bend Map (`M35`). | [**M33**](../milestones/MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md) · [**M34**](../milestones/MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/ARCHITECTURE.md) · [**M35**](../milestones/MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) |
| **Material System 2.0** | `70+` nodes, `MaterialInstance`, `MaterialFunction`, `Cutout` VisBuffer compute, mip-level `.kitetex` streaming, and async PSO fallback. | [**M36 Material System 2.0**](../milestones/MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) |
| **Open-World Lighting, Atmosphere & Color 2.0** | Hillaire 4-LUT Physical Sky + Volumetric Clouds + `CloudShadowMap`, 3-Cascade Toroidal DDGI + Probe Relocation, Area Light VSM shadows, Stochastic Hi-Z SSR Denoiser, IES/Cookies/Light Channels, and AgX / ACES 2.0 / 3D LUT / EV100 / Bokeh DOF / Motion Blur. | [**M37 Lighting & Atmosphere 2.0**](../milestones/MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md) |
| **GPU Morph Targets & Dual Quaternion Skinning** | Sparse `MRPH` delta buffers driven by `AnimationFloatCurve` + opt-in `DQS` / Hybrid LBS-DQS across Forward+ `space6` & M29 `ComputeDeformedArenaVisBuffer` (`<= 64` DWORDs). | [**M38 Character Animation 2.0**](../milestones/MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md) |
| **Hardware Ray Tracing (`RT-01`..`RT-09`)** | BLAS/TLAS acceleration structures, RT Shadows, RT Reflections, and `RT-DDGI` (currently `RT Off + raster fallback`). | **Deferred M16 Ray Tracing** ([`ROADMAP.md`](../../ROADMAP.md)) |
| **Full Retained Render Scene (`FScene` Persistent Mirror)** | Optional graduation from M29B's `RenderWorld` 2.0 + Dirty `GPUInstanceStream` to a persistent `O(N_dirty)` SoA scene mirror driven by `Add`/`Update`/`Remove` delta commands. **Triggers (suggest only when met):** **(1)** Post-M34 open-world scenes with `50,000–100,000+` independent EnTT mesh entities where POD `ExtractRenderWorld` still exceeds `2–3 ms` CPU after M29B, or **(2)** large-scale activation of deferred `M16 Hardware Ray Tracing` needing persistent proxy ownership for BLAS/TLAS instance lifetimes. | **Deferred / Trigger-Gated** (post-[**M29B**](../milestones/MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md#L111-L115)) |
