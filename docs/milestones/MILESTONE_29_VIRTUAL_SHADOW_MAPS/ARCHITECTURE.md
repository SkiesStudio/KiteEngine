# Milestone 29 — Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite Architecture

- **Status:** Proposed (`Phase 58.0`–`58.4` — `5` Release Waves / `10` Batches / `22` Atomic Checkpoints `M29-A0.1`..`M29-E2.2`, covering `14` Canonical Requirements `C29-01`..`C29-14`).
- **Baseline:** Post-M26 ([Nanite Virtual Geometry](../MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md): quantized `CDAG` v2, 4-way Cluster BVH `CBVH`, Multi-Pass `DispatchIndirect` BVH culling, `FixedSlotPagePool` + `VPAG` streaming, `R64_UINT` / 64-bit `InterlockedMin` SW raster, `R32_UINT` `packedVisID`, and two-stage `VisMaterialEvaluate` + `VisDeferredLighting`), compatible with [M28 Advanced Scene Rendering](../MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md) (`DecalBufferPass`, `VisBufferStage1Extract`, Octahedral probes) and [M32 Unified Wind](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) (`b12, space0`).
- **Rationale for Separation from M26:** Virtual Shadow Maps (`16K × 16K` directional clipmap & tiered local light virtual page tables, toroidal clipmap caching, Edit+Play bounds-diff invalidation, 7-level dirty-flag pyramid, soft `R32_UINT` filtering) and opt-in Compute-Deformed Skeletal Nanite (`SKLG` `SCLU` cluster metadata, `TransientDeformedArena`, conservative cluster refits, bone-scale error scaling) introduce distinct cache-invalidation, pass-ordering, and dynamic-deformation contracts. Isolating them in Milestone 29 allows M26 static/programmable virtual geometry to stabilize cleanly without blocking M28 Probes/Decals or overloading a single milestone.
- **Handoffs:** Feeds high-resolution Cluster-DAG Virtual Shadow Maps and optional skeletal Nanite along **`M29 → (M29B || M29C || M29D || M29E) → M30`** into [Milestone 29B (Render Architecture Hardening, Concurrency & Transient VRAM)](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md) (which modularizes `Engine/SceneRendering` into `IRenderFeature` passes and applies physical transient VRAM aliasing & multi-queue scheduling), [Milestone 29C (Animation Performance, Compression & Modularity)](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/ARCHITECTURE.md) (`48 B` `SkeletalVertex` unpacking parity in `VisBufferSkeletalSkin.hlsl`), [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md), [Milestone 37 (Open-World Lighting, Atmosphere & Color Pipeline 2.0)](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md) (extending local VSM slots to Rect/Disk Area Light soft shadows and reusing coarsest `CDAG` clusters for multi-cascade DDGI raster capture), and [Milestone 38 (Character Animation & Deformation 2.0)](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md) (GPU Morph Targets & Dual Quaternion Skinning on `ComputeDeformedArenaVisBuffer`), while keeping `M16 RT` (`RT-01`..`RT-09`) independent (`RT Off + raster fallback`). All newly authored M29 `.cpp` files under `Engine/SceneRendering/src/` are kept modular (`VirtualShadowMap*`, `VSM*`, `ComputeSkinningArena*`) and **`<= 1,000` lines/TU** ahead of `M29B`.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Layered Module Ownership, Policy Contracts & `space0`..`space9` ABI

All Milestone 29 additions strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and must pass `python scripts/check_architecture.py --root .` with **zero allowances**.

### 1.1 Module Ownership Table (`Phase 58`, Aligned with `scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M29 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` | VSM quality preset enums, lock-free VSM cache/skeletal telemetry counters, and M24 [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) logical breakdown domains (`VSMPhysicalPagePool`, `TransientDeformedArena`). | GPU/RHI headers, `Scene`, `Animation` |
| **Level 1** | `RHI` (`Kite::RHI`) | **Zero `ThirdParty/NRI` edits required.** Adds `SupportsR32UIntStorageAtomics` probe (`RHICommon.hpp` / `RHIDevice.cpp`), native `nri::Format::R32_UINT` UAV physical shadow pages, `RHICompletionToken` transient deformed arena leases, and `RHISkinnedMesh` / `RHISkinnedMeshView` read-only SRV accessors for source `SkeletalVertex` + optional `SCLU` cluster metadata buffers. | `ThirdParty/NRI` edits, `Scene`, `Asset`, `SceneRendering` |
| **Level 2** | `Animation`, `Renderer`, `Project`, `MaterialGraphCompiler` | **`Animation`:** Pure-CPU `SkeletalClusterData.hpp` & `SkeletalClusterBuilder` (`KTDC` `SKLG` `SCLU` cluster index + 4-way `CBVH` + bind-pose bounds/error referencing canonical `SkeletalVertex` indices with zero vertex duplication; compatible with M29C `48 B` and M38 `MRPH`).<br>**`Renderer`:** `BackendFeature::{VirtualShadowMaps, ComputeSkeletalNanite}`, `VirtualShadowMapData.hpp`, `EffectiveShadowRoute` (`M23CascadedAndLocal`, `VirtualShadowMaps`), per-instance `isNaniteDeformationOptIn` eligibility on `ClassifyMaterialVisibilityEligibility` and `RenderSkinInstance`, `NaniteVisualizeMode` VSM/Skeletal extensions, `RenderDiagnostics` VSM/Skeletal structs, and `MaterialSurfaceShader.cpp` VSM `space2` whitelisting.<br>**`Project`:** `ProjectCookProfileConfig::{VSMPhysicalPoolBudgetMB, SkeletalDeformedArenaBudgetMB}`.<br>**`MaterialGraphCompiler`:** `MaterialGraphLayout.cpp` validation parity (`< 64` DWORDs, `<= 7` descriptor sets) with VSM `space2` bindings. | `Scene`, `SceneRendering`, `RHIDevice::Init` in pure-CPU modules, `<imgui.h>` |
| **Level 3** | `Scene` | `SkeletalMeshComponent::EnableNaniteDeformation` (default `false`), `DirectionalLightComponent` / `LocalShadowSettings` VSM enable & cache metadata, wired through M25 `TypeDescriptor` reflection in [`SceneComponentCodecs.cpp`](../../../Engine/Scene/src/SceneComponentCodecs.cpp) (automatic serialization, Undo/Redo, Prefab deltas, Inspector). | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering` (`Engine/SceneRendering`) | Modular `<= 1,000`-line TUs (`VirtualShadowMapManager.*`, `VSMClipmapLayout.cpp`, `VSMPageCache.*`, `VSMShadowRaster.*`, `VSMRenderPass.*`, `ComputeSkinningArena.*`), decoupled `ForwardDepthPrepassStage` (when `useVSM && !useDecals`), VSM lookup integration in `VisDeferredLighting` / `ForwardPBR` / `MaterialSurface` (`MaterialGraphRuntime.cpp`), full 6-shader `kClusterFlagDeformedArena` VisBuffer/VSM integration, and `NaniteVisualizePass` overlays. | Direct `UI`/`ImGui` headers |
| **Level 5** | `Cooker`, `UI`, `Editor`, `Runtime`, `Tests` | **`Cooker`:** [`SkeletalGeometryCooker`](../../../Engine/Cooker/include/Kite/SkeletalGeometryCooker.hpp) optional `SCLU` cooking, [`AssetLinter.cpp`](../../../Engine/Cooker/src/AssetLinter.cpp) rules `G005`–`G006`, and [`ShaderPrewarmer.cpp`](../../../Engine/Cooker/src/ShaderPrewarmer.cpp) registration for all M29 shaders (DXIL + SPIR-V, DXC-free `KTPK` v2).<br>**`UI`/`Editor`:** [`CustomComponentInspectors_Rendering.cpp`](../../../Engine/UI/src/CustomComponentInspectors_Rendering.cpp), [`ProfilerPanel.cpp`](../../../Engine/UI/src/ProfilerPanel.cpp), [`ViewportSceneWindow.cpp`](../../../Editor/src/Services/ViewportSceneWindow.cpp).<br>**`Tests`:** `KiteM29*` CPU/GPU/Scorecard suites. | Direct bypass of `RenderService` or `SceneComponentCodec` |

> **NRI Scope Note:** Milestone 29 requires **no modifications to `ThirdParty/NRI`**. VSM physical shadow tiles store 32-bit Standard-Z depths in `nri::Format::R32_UINT` (`InterlockedMin` already supported natively by NRI on D3D12 and Vulkan), and `SupportsR32UIntStorageAtomics` is probed via existing `m_NRI.Core.GetFormatSupport(*m_Device, nri::Format::R32_UINT)` checking `STORAGE_TEXTURE | STORAGE_TEXTURE_ATOMICS`.

### 1.2 `RenderBackendPolicy`, `GeometryVisibilityPolicy` & Multi-View Isolation

Extend `BackendFeature` ([`RenderBackendPolicy.hpp`](../../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp)):
- **`VirtualShadowMaps`** — enabled when `modern && SupportsComputeShaders && SupportsStorageTextures && SupportsDescriptorSets && SupportsR32UIntStorageAtomics && (MaxTextureDimension2D >= 4096u)`. Does **not** depend on 64-bit integer atomics (`SupportsInt64BufferAtomics` / `SupportsInt64ImageAtomics`) or SM 6.6.
- **`ComputeSkeletalNanite`** — enabled when `modern && SupportsComputeShaders && SupportsVisibilityBufferFormats && SupportsDescriptorSets` (supports both `VisibilityTaskMesh` and `VisibilityIndexedIndirect`; pairs with `SoftwareRasterizer64` when available).

Extend [`GeometryVisibilityPolicy.hpp`](../../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp) / [`GeometryVisibilityPolicy.cpp`](../../../Engine/Renderer/src/GeometryVisibilityPolicy.cpp#L430):
- **`EffectiveShadowRoute`:** `M23CascadedAndLocal` vs `VirtualShadowMaps`, reported in [`EffectiveRouteReport`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp#L64-L83).
- **Per-Instance Skeletal Opt-In Routing:** Keep view-level `ComputeSkeletalNanite` capability separate from per-instance opt-in by adding `bool isNaniteDeformationOptIn = false` to `ClassifyMaterialVisibilityEligibility(...)` and `RenderSkinInstance::EnableNaniteDeformation`. In the same view, only opt-in `SkeletalMeshComponent::EnableNaniteDeformation == true` assets carrying cooked `SCLU` clusters (and non-WPO/non-Transparent/non-SSS opaque materials) route to `ComputeDeformedArenaVisBuffer`, while standard rigs continue on `VertexShaderSpace6ForwardSharedDepth` (`0` regression).
- **Multi-View VSM Isolation (`ViewContext`):** `VirtualShadowMaps` executes on `RenderViewKind::Main` (and optional `SecondaryCamera` only when owning an isolated `ViewContext` VSM state). `AssetPreview`, `VFXPreview`, `AssemblyPreview`, `Thumbnail`, `CameraPiP`, and `ReflectionProbe`/`PlanarReflection` sub-captures cleanly select `EffectiveShadowRoute::M23CascadedAndLocal` so secondary views never thrash the main view's `4K×4K` physical page pool.

### 1.3 `< 64`-DWORD Root Signature & `space0`..`space9` ABI (Collision-Free)

[`ValidateM23PipelineRootSignature`](../../../Engine/Renderer/src/GeometryVisibilityPolicy.cpp#L125) strictly enforces **`RootDwords < 64u`** (`MaxD3D12RootSignatureDwords = 64u`) and [`MaterialGraphLayout.cpp`](../../../Engine/MaterialGraphCompiler/src/MaterialGraphLayout.cpp#L227-L232) strictly enforces **`RootDwords < 64u`** and **`DescriptorSets.size() <= 7u`**.

To stay well below `< 64` DWORDs without colliding with M26/M28 register bindings, **all VSM read-only lighting bindings are consolidated inside `space2` (`b0, space2` CBV + 3 SRVs — `0` new `space0` root CBVs):**

| Consumer Shader / Pipeline | Current DWORDs | M29 Binding Placement (`VSMCommon.hlsli`) | Resulting DWORDs / Sets |
|---|---|---|---|
| `VisDeferredLighting.hlsl` | `20` DWORDs (`space2,3,4,5`) | Preserves `t1..t4` (GBuffer), `t5..t7` (IBL), `t8` (`u_CascadeDepth`), `t9` (`u_LocalShadowDepth`), `t10` (`g_SceneDepth`); binds VSM inside existing `space2` at **`b0, space2`** (`VSMReceiverConstants`), **`t11, space2`** (`Texture2D<uint> u_VSMPhysicalShadowPages`), **`t12, space2`** (`StructuredBuffer<uint> g_VSMPageTable`), **`t13, space2`** (`StructuredBuffer<VSMViewDesc> g_VSMViews`) via a separate `STRUCTURED_BUFFER` range | **`20` DWORDs (`4` sets — `+0` DWORDs)** |
| `ForwardPBR.hlsl` (`ForwardOpaquePass`) | `56` DWORDs (`space1,3,4,5,6,8`) | Adds one `space2` descriptor set (`b0, space2` CBV + `t0, space2` `Texture2D<uint>` + `t1..t2, space2` `StructuredBuffer`s) — no new `space0` root CBVs | **`57` DWORDs (`7` sets — `+1` DWORD)** |
| `MaterialSurface.hlsl` (`MaterialGraphLayout`) | `< 64` DWORDs (`space0..5`, `space9`) | Preserves `t0..t6` & `s0..s2` in `space2`; binds VSM inside existing `space2` at **`b0, space2`** + **`t7..t9, space2`**, whitelisted in `MaterialSurfaceShader.cpp` & `MaterialGraphLayout.cpp` | **`+0` DWORDs / `+0` sets (`<= 7` sets)** |

- **`space0`:** Standalone VSM and `ComputeSkinningArena` passes use `<= 24` DWORDs for per-pass VSM light/clipmap CBVs, `VSMMarkPages`/`VSMDirtyPyramid`/`VSMClusterCull` push constants, and compute skinning parameters.
- **`space2`:** Standalone pass-local VSM UAV/SRVs (`VSMPageTable`, `VSMPhysicalShadowPages` `R32_UINT`, `VSMDirtyFlagPyramid`, `VSMTileBinRecords`, `VSMClusterQueue`) and transient deformed skeletal vertex/bounds UAVs during `ComputeSkinningArena`.
- **`space6`:** Reuses M19 `g_SkinBonePalette` (`t0, space6`) in `VisBufferSkeletalSkin.hlsl`.
- **`space8` & `space9`:** Reuses M26 `GPUInstanceData`, `UnifiedGeometryArena`, `VisBuffer`, `SceneDepth`, and persistent `RHIBindlessRegistry` (`Cutout` / `WPO` shadow alpha-testing).

---

## 2. End-to-End VSM & Compute Skeletal Nanite Pipeline Data Flow

```mermaid
flowchart TD
    RW["RenderWorld (Static/WPO Instances, PrevShadowCasterBounds + M22 Deltas, Skeletal Opt-In Rigs, Lights)"]
    SKIN["ComputeSkinningArena (VisBufferSkeletalSkin -> Transient Deformed Arena + Cluster AABB Refit + Bone-Scale Error)"]
    M26VIS["M26 Primary VisBuffer & SceneDepth (Static + Cutout/WPO + Deformed Skeletal Clusters)"]
    FPRE["ForwardDepthPrepassStage (When useVSM and not useDecals: Fill SceneDepth for Space6/Cutout/Forward Opaques)"]
    VSM_M["VSMMarkPages (Read Full SceneDepth -> Project Toroidal Clipmaps & Local Tiered Lights -> Mark Requested Pages)"]
    VSM_INV["VSMPageCache & Invalidation (Bounds Diff + M22 Deltas + Light Snaps + WPO -> 7-Level Dirty Pyramid)"]
    VSM_CULL["VSMClusterCull (Multi-Pass DispatchIndirect BVH + Dirty Pyramid O-1 Cull + Dirty-Page Tile Binning + Optional VPAG Feedback)"]
    VSM_R["VSMClusterRaster (32-bit InterlockedMin SW + UAV-Only PS HW Tile Raster -> Physical R32_UINT Pool)"]
    LGT["ForwardOpaquePass + VisDeferredLighting (Receiver-Plane Bias + Soft PCF/PCSS over R32_UINT Physical Pages)"]

    RW --> SKIN
    SKIN --> M26VIS
    M26VIS --> FPRE
    FPRE --> VSM_M
    RW --> VSM_INV
    VSM_M --> VSM_INV --> VSM_CULL
    SKIN --> VSM_CULL
    VSM_CULL --> VSM_R --> LGT
```

### 2.1 Canonical Pass Order Integration & Non-Depth Consumers

1. **`ComputeSkinningArena` before M26 VisBuffer:** Runs prior to `VisibilityBufferScenePass::DAGSelectStage` so M26 primary visibility and M29 VSM shadow culling share current-frame refitted deformed bounds and `TransientDeformedArena` vertices (`t` and `t-1`).
2. **Decoupled Forward Opaque Depth Pre-Pass (`ForwardDepthPrepassStage`):** In the current renderer ([`ForwardOpaquePass.cpp`](../../../Engine/SceneRendering/src/Passes/ForwardOpaquePass.cpp#L1758-L1789)), `PreOpaqueStage` is skipped whenever `useDecals == false`. When `EffectiveShadowRoute == VirtualShadowMaps`:
   - If `useDecals == true`, existing `PreOpaqueStage` continues populating Forward opaque `SceneDepth` + `Stage1Receiver*`.
   - If `useDecals == false`, a lightweight depth-only `ForwardDepthPrepassStage` executes right after `VisBufferDepthExport` and before `VSMMarkPages`, writing depth for all Forward-routed opaque geometry (standard `space6` skeletal rigs, `Cutout` MaterialGraphs, SSS, non-`CDAG` meshes, and future M33 Terrain/Spline) so `VSMMarkPages` never drops shadows on Forward receivers; `ForwardOpaquePass` then shades with `DepthFunc::Equal` / `DepthWrite::Off`.
3. **VSM Build & Raster strictly before Shading:** `VSMMarkPages` → `VSMDirtyPyramid` → `VSMClusterCull` → `VSMClusterRaster (SW + HW)` execute after full opaque `SceneDepth` is complete and before `ForwardOpaquePass` and `VisDeferredLighting`.
4. **Off-Depth, Volumetric & Sub-Capture Consumers:**
   - **Volumetrics & Transparents (`VolumetricFog.hlsl`, `TransparentAndRefractionPass`):** Samples at arbitrary 3D world positions not covered by opaque `SceneDepth` query `VSMCommon.hlsli` with **pinned coarsest directional clipmap pages + smooth coarser-tier/unshadowed fallback** when local tiles are unmapped.
   - **`DDGIPass` & Probe/Planar Sub-Captures:** Because `DDGIPass` executes before `SceneDepth` and probe/planar sub-captures run off-screen views, they retain lightweight M23 `RHICascadedShadows`/`RHILocalShadows` when `CaptureShadows == true`, keeping the Main view's VSM physical page cache completely unpolluted.

---

## 3. Subsystem Technical Contracts (`3.1`–`3.6`)

### 3.1 Virtual Shadow Page Tables, Tiered Local Light Resolution & `VSMMarkPages` (`M29-A0`, `M29-A1`)
- **Virtual & Physical Layout (`VirtualShadowMapData.hpp`):**
  - **Directional Sunlight (`4–6` Toroidal Clipmaps):** Up to **`16,384 × 16,384` virtual resolution** (`128 × 128` virtual pages of **`128 × 128` texels** each) per clipmap level (`Clipmap 0..N`), snapped to exact virtual page texel increments in light space.
  - **Local Spot / Point Lights (Tiered Virtual Resolution):** Instead of allocating full `16K×16K` per cube face (`98,304` page entries per point light), local lights allocate **tiered virtual tables (`<= 4,096 × 4,096` = `32 × 32` pages per spot light or point-light face)**, stepping smoothly down through `2K` (`16×16`), `1K` (`8×8`), and `512` (`4×4`) mip tiers by screen coverage and distance so dozens of overlapping point/spot lights fit comfortably inside a compact `g_VSMPageTable` buffer.
  - **Bounded Physical Shadow Page Pool:** **`4,096 × 4,096` `R32_UINT` texture** (`1,024` physical pages of `128 × 128` texels = **`64 MB` VRAM**, configurable via `ProjectCookProfileConfig::VSMPhysicalPoolBudgetMB`), registered under M24 `MemoryTelemetryRegistry` (`VSMPhysicalPagePool`).
  - **Standard-Z Depth Consistency:** Physical shadow pages store IEEE-754 Standard-Z float depths (`0.0` near → `1.0` far) bit-cast as `uint` (`asuint(depth)`). Dirty pages clear to **`0x3F800000u`** (`asuint(1.0f)`), matching M26's Standard-Z depth convention.
- **Toroidal / Wraparound Directional Clipmaps:**
  - Virtual page coordinates wrap toroidally (`(pageXY + ClipmapPageOffset) & 127`) as the camera translates, invalidating **only the newly exposed perimeter strip of virtual pages** rather than wiping the entire clipmap every frame—enabling `>= 90%` cached static page reuse during steady camera translation/orbiting.
- **Depth-Driven `VSMMarkPages` & Priority Allocation:**
  - `VSMMarkPages.hlsl` samples complete opaque `SceneDepth` (`D32_FLOAT`), reconstructs world positions, selects the optimal directional clipmap level and overlapping local spot/point light projections, and atomically marks `VSMPageRequested` flags.
  - Physical pool allocation runs under strict priority tiers (pinned coarsest clipmap fallback > near directional clipmaps > hero/closest local lights > distant local lights); under physical page saturation, lower-priority local lights step down one virtual mip tier or clamp gracefully without overflowing `MaxPhysicalPages`.

### 3.2 Single-Layer LRU Cache, Edit+Play Bounds-Diff Invalidation & 7-Level Dirty Pyramid (`M29-B1`)
- **Single-Layer Physical Cache (M29 v1 Scope) & LRU Tracking:**
  - Each physical tile tracks `(LightID, FaceOrClipLevel, VirtualPageCoord, LastUsedFrame, Valid, Dirty)`. M29 v1 uses a single physical `R32_UINT` layer (static + dynamic casters re-render together into any invalidated tile); dual static/dynamic cache layers remain an optional post-M30 optimization if M35 large-scale animated foliage invalidation pressure warrants it.
- **Edit-Mode + Play-Mode Selective Invalidation:**
  - Because M22 `SceneTransformHistory` records transforms only inside `Scene::ExecuteFixedTickInternal` (Play Mode), `VSMPageCache` maintains a renderer-local `PrevShadowCasterBounds` table keyed by `StableUUID` (augmented by M22 `SceneTransformHistory` deltas when active), diffing `RenderWorld` every frame to invalidate **both previous and current world AABBs** on:
    1. Toroidal clipmap perimeter strip exposures or light rotation/snap threshold crossings.
    2. Moved/scaled static or dynamic casters in **both Play Mode and Editor Edit Mode** (gizmo drags, Inspector edits, Undo/Redo, entity spawn/delete, visibility/`CastsShadows` toggles, mesh swaps).
    3. `WorldPositionOffset` (`MaxWPOExtent`-inflated bounds) and active `ComputeSkinningArena` deformed bounds.
    4. Newly streamed `VPAG` page activations (`NotifyVPAGPageUpgraded`) inside an active virtual page.
- **Hierarchical Dirty-Page Flag Pyramid (`VSMDirtyPyramid.hlsl`):**
  - Builds a `7`-level hierarchical bitmask/mip pyramid (`128×128 -> 64×64 -> ... -> 1×1`) over `(Requested && Dirty)` virtual page flags immediately before `VSMClusterCull`.
  - Any BVH node or cluster whose shadow-projected AABB touches only clean or unrequested pages is rejected in `O(1)` before vertex/triangle work begins.

### 3.3 Multi-View Cluster-DAG Shadow Culling, Optional `VPAG` Hook & Hybrid SW / UAV-Only HW Raster (`M29-B2`)
- **Unified Multi-Pass `DispatchIndirect` Shadow Culling (`VSMClusterCull.hlsl`):**
  - Reuses M26's deadlock-free Multi-Pass `DispatchIndirect` BVH traversal (`NodeQueueA <-> NodeQueueB`) across active `VSMViewDescriptors` against light frusta and `VSMDirtyFlagPyramid`, operating natively on `UnifiedGeometryArena` `CDAG` v2 / `CBVH` blobs.
  - Exposes an optional `VirtualGeometryStreamer*` feedback hook (`KiteRecordPageRequest` + `NotifyVPAGPageUpgraded`) validated end-to-end when streaming is active (`KiteM29VSMTests`), while falling back to resident coarse ancestors whenever pages are in flight.
  - Bins surviving dirty shadow clusters per overlapping dirty physical tile (`VSMTileBinRecord`: `{ClusterIndex, VSMViewIndex, VirtualPageCoord, PhysicalTileCoord}` with bounded overflow clamping) and classifies into `VSMSWQueue` vs `VSMHWQueue`.
- **Hybrid 32-Bit SW + UAV-Only HW Tile Shadow Rasterizer:**
  - **SW Micro-Clusters (`VSMClusterRasterSW.hlsl`):** Opaque non-`Cutout`/non-`WPO` micro-clusters (`<= NaniteVSMSWThresholdPx`) execute compute rasterization clipped strictly to their binned `128×128` dirty physical tile rect, committing `InterlockedMin(u_VSMPhysicalShadowPages[physCoord], asuint(depth))`.
  - **UAV-Only HW Tile Raster (`VSMClusterRasterHW.hlsl`):** Large clusters, `Cutout` (`alpha-test` via `space9`), and `WPO` casters render binned `(Cluster, PhysicalTile)` instances through HW `MeshShader` (or `IndexedIndirect` fallback when `SupportsMeshShaderInterface == false`) using a **viewport/scissor matching the `128×128` physical tile rect and zero bound DSV/RTV**, committing `InterlockedMin(u_VSMPhysicalShadowPages[physCoord], asuint(in.PositionCS.z))` in `PSMain` (after `Cutout` discard). Sharing the single `R32_UINT` physical pool eliminates any secondary depth-tile allocation or SW/HW merge pass.

### 3.4 Compute-Safe Receiver-Plane Bias, Soft `R32_UINT` Filtering & Lighting Integration (`M29-C1`, `M29-C2`)
- Because `VSMPhysicalShadowPages` uses `R32_UINT` (required for atomic `InterlockedMin`), hardware `SamplerComparisonState` bilinear PCF cannot sample it directly. `VSMCommon.hlsli` defines the unified software sampling & bias contract:
  - **Compute-Safe Receiver-Plane Depth Bias + Normal Offset:** Fragment callers (`ForwardPBR.hlsl`, `MaterialSurface.hlsl`) compute shadow-space slopes via `ddx`/`ddy`; `VisDeferredLighting.hlsl` (Compute Shader `[numthreads(8,8,1)]`) computes silhouette-safe **min-slope neighbor depth derivatives directly from `g_SceneDepth.Load(px ± 1)`** (SM 6.0 portable, zero depth-discontinuity acne spikes or SM 6.6 quad dependencies) combined with normal-offset bias.
  - **Virtual-Space Soft Filtering (`PCF` / `PCSS` / Optional `SMRT`):** Reads `Texture2D<uint>` via `Load()` + `asfloat()`, resolving physical page addresses smoothly across virtual page boundaries with rotated Poisson-disk PCF, optional blocker-search PCSS penumbras, and short-ray SMRT refinement.
  - **Unified Consumers & Fallback:** Wired across `VisDeferredLighting.hlsl`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, and `VolumetricFog.hlsl` (coarse clipmap fallback), with clean runtime downgrade to M23 `RHICascadedShadows`/`RHILocalShadows` whenever `EffectiveShadowRoute == M23CascadedAndLocal`.

### 3.5 Opt-In Compute-Deformed Skeletal Nanite (`SKLG` `SCLU` + `ComputeSkinningArena` + Full 6-Shader Parity) (`M29-D1`, `M29-D2`)
- **Cooked `SCLU` Cluster Metadata without Vertex Duplication (`Engine/Animation`, `Engine/Cooker`, `Engine/RHI`):**
  - `SkeletalClusterBuilder` + `SkeletalGeometryCooker` optionally generate a `KTDC` `SKLG` `SCLU` section (`<= 64` unique vertices / `<= 126` triangles per cluster, 4-way `CBVH`, bind-pose cluster bounding spheres/AABBs, geometric error, and active-bone influence indices) referencing canonical `SkeletalVertex` indices.
  - Zero vertex duplication preserves the current `96 B` `SkeletalVertex` layout and guarantees seamless drop-in compatibility when **M29C** compacts `SkeletalVertex` to `48 B` and **M38** adds sparse `MRPH` + `DQS`. `RHISkinnedMesh` / `RHISkinnedMeshView` expose read-only vertex/index/`SCLU` SRVs for compute skinning.
- **Per-Instance Opt-In Eligibility (`Engine/Scene`, `Engine/Renderer`):**
  - `SkeletalMeshComponent::EnableNaniteDeformation` (default `false`, reflected via M25 `TypeDescriptor`) opts high-poly skeletal characters into `ComputeDeformedArenaVisBuffer` **per instance**; standard skeletal rigs and skeletal WPO/Transparent/SSS materials remain on `VertexShaderSpace6ForwardSharedDepth` (`space6` Forward+) in the same view with zero regression.
- **Transient Deformed Arena & Conservative Refit (`ComputeSkinningArena.*`, `VisBufferSkeletalSkin.hlsl`):**
  - Allocates frame-ringed storage in a dedicated **`TransientDeformedArena`** (bounded by `ProjectCookProfileConfig::SkeletalDeformedArenaBudgetMB`, managed behind `RHICompletionToken`, completely isolated from M26's static `FixedSlotPagePool` and tracked in M24 `MemoryTelemetryRegistry`).
  - `VisBufferSkeletalSkin.hlsl` wraps vertex reads in `KiteLoadSkeletalSourceVertex(...)` (isolating `96 B` -> M29C `48 B` unpack parity) and calls [`SkinningCommon.hlsli`](../../../Engine/Resources/Shaders/SkinningCommon.hlsli) (`g_SkinBonePalette`, `t0, space6`) for `t` and `t-1` bone matrices, emitting `64 B` `ArenaVertex` + previous deformed positions (`t-1`), refitting per-cluster bounding spheres/AABBs conservatively, and computing a **dynamic bone-scale error multiplier** (`maxActiveBoneScale * clusterError`) so non-uniformly scaled limbs never over-simplify or tear.
- **Full 6-Shader `kClusterFlagDeformedArena` Routing:**
  - Redirects cluster vertex/prev-position reads cleanly across all active VisBuffer and VSM passes:
    1. `VisBufferMeshShader.hlsl` (HW Task/Mesh primary visibility)
    2. `VisBufferRaster.hlsl` (HW IndexedIndirect visibility when `SupportsMeshShaderInterface == false`)
    3. `VisBufferSWRaster.hlsl` (64-bit SW micro-polygon visibility)
    4. `VisBufferStage1Extract.hlsl` (geometric normal & `DecalReceiverMask` for M28 `DecalBufferPass` + `GTAO`)
    5. `VisMaterialEvaluate.hlsl` & `VisMaterialGraphEvaluate.hlsl` (surface shading + `t`/`t-1` deformed `ReceiverMotionValidity` motion vectors)
    6. `VSMClusterCull.hlsl`, `VSMClusterRasterSW.hlsl`, `VSMClusterRasterHW.hlsl`, and `NaniteVisualize.hlsl` (VSM self-shadowing & diagnostic overlays)

### 3.6 Visual Diagnostics, `ShaderPrewarmer` & `AssetLinter` `G005`–`G006` (`M29-E1`)
- Extend M26's [`NaniteVisualizeMode`](../../../Engine/Renderer/include/Kite/SceneRenderSettings.hpp#L32-L40) with: `VirtualShadowPages`, `VirtualShadowCacheHit`, and `SkeletalNaniteClusters`, wired into [`NaniteVisualizePass`](../../../Engine/SceneRendering/include/Kite/NaniteVisualizePass.hpp), `NaniteVisualize.hlsl`, [`ViewportSceneWindow.cpp`](../../../Editor/src/Services/ViewportSceneWindow.cpp), [`CustomComponentInspectors_Rendering.cpp`](../../../Engine/UI/src/CustomComponentInspectors_Rendering.cpp), [`ProfilerPanel.cpp`](../../../Engine/UI/src/ProfilerPanel.cpp), and [`RenderDiagnostics.hpp`](../../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp) (cache hit %, dirty pages/frame, physical pool utilization, deformed arena bytes).
- Register all M29 shaders (`VSMMarkPages`, `VSMDirtyPyramid`, `VSMClusterCull`, `VSMClusterRasterSW`, `VSMClusterRasterHW`, `VisBufferSkeletalSkin`) in [`ShaderPrewarmer.cpp`](../../../Engine/Cooker/src/ShaderPrewarmer.cpp) (DXIL + SPIR-V) so `KiteRuntime.exe` Shipping runs 100% DXC-free inside `KTPK` v2.
- Extend [`Engine/Cooker/src/AssetLinter.cpp`](../../../Engine/Cooker/src/AssetLinter.cpp) with rules `G005`–`G006`:
  - `G005`: Invalid or undersized `ProjectCookProfileConfig::VSMPhysicalPoolBudgetMB` configuration warning/error.
  - `G006`: Opt-in `SkeletalMeshComponent::EnableNaniteDeformation` mesh missing cooked `SKLG` `SCLU` clusters or exceeding `ProjectCookProfileConfig::SkeletalDeformedArenaBudgetMB`.

---

## 4. Fallback Matrix & Platform Degradation Policy

| Hardware / Config Capability | Effective Shadow & Skeletal Route | Notes |
|---|---|---|
| D3D12 / Vulkan `1.3` (`VirtualShadowMaps` + `ComputeSkeletalNanite` + M26 Nanite, `RenderViewKind::Main`) | **Full M29:** `16K×16K` Toroidal Clipmaps + Tiered Local VSM (`4K×4K` `R32_UINT` pool, SW+UAV-HW Cluster-DAG raster, soft PCF/PCSS) + Per-Instance Opt-In `ComputeDeformedArenaVisBuffer` | `>= 90%` static & toroidal moving-camera cache hit; crisp sub-pixel shadows |
| `SupportsMeshShaderInterface == false` (`VirtualShadowMaps` + `ComputeSkeletalNanite` active) | **VSM with IndexedIndirect UAV-HW + SW Cluster-DAG Raster** & `VisBufferRaster.hlsl` for deformed skeletal rigs | Preserves full VSM & Skeletal Nanite parity without Mesh Shaders |
| Non-Main Views (`AssetPreview`, `PiP`, `Thumbnail`, `DDGI`, Probe/Planar Sub-Captures) | **M23 `RHICascadedShadows` + `RHILocalShadows`** | Prevents secondary views from thrashing Main view's `64 MB` VSM physical pool |
| `SupportsR32UIntStorageAtomics == false` or `VirtualShadowMaps == false` or forced `M23_Shadows` | **M23 `RHICascadedShadows` + `RHILocalShadows` Atlas** + `space6` Skeletal Forward+ | Seamless runtime fallback with explicit `RenderDiagnostics` `EffectiveShadowRoute` tag |
| `CPUForward` (or `BindlessTier == 0` on D3D12/Vulkan) | **M23 `CPUForward` CSM/Local Shadows** + CPU/VS skinning | Unchanged RHI compatibility path |
