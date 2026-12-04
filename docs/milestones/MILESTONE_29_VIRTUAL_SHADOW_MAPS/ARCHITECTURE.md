# Milestone 29 — Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite Architecture

- **Status:** Proposed (`Phase 58.0`–`58.4` — `5` Release Waves / `10` Batches / `16` Atomic Checkpoints `M29-A0.1`..`M29-E2.2`, covering `14` Canonical Requirements `C29-01`..`C29-14`).
- **Baseline:** Post-M26 ([Nanite Virtual Geometry](../MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md): quantized `CDAG` v2, Multi-Pass `DispatchIndirect` BVH culling, `FixedSlotPagePool` + `VPAG` streaming, `R64_UINT` / 64-bit `InterlockedMin` SW raster, `R32_UINT` `packedVisID`, and two-stage `VisMaterialEvaluate` + `VisDeferredLighting`) and compatible with [M28 Advanced Scene Rendering](../MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md).
- **Rationale for Separation from M26:** Virtual Shadow Maps (16K virtual page tables, toroidal directional clipmap caching, hierarchical dirty-page pyramids, soft `R32_UINT` filtering) and opt-in Compute-Deformed Skeletal Nanite (`Transient Deformed Arena`, cluster bounding refit, bone-scale error scaling) introduce distinct cache-invalidation and dynamic-deformation contracts. Isolating them in Milestone 29 lets M26 stabilize static/programmable virtual geometry cleanly first without blocking M28 Probes/Decals or overloading a single milestone.
- **Handoffs:** Feeds high-resolution Cluster-DAG Virtual Shadow Maps and optional skeletal Nanite along **`M29 → (M29B || M29C) → M30`** into [Milestone 29B (Render Architecture Hardening, Concurrency & Transient VRAM)](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md) (which modularizes `Engine/SceneRendering` into `IRenderFeature` passes and applies physical transient VRAM aliasing & multi-queue scheduling), [Milestone 29C (Animation Performance, Compression & Modularity)](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/ARCHITECTURE.md) (`48 B` `SkeletalVertex` unpacking parity in `VisBufferSkeletalSkin.hlsl`), [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md), [Milestone 37 (Open-World Lighting, Atmosphere & Color Pipeline 2.0)](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md) (extending local VSM slots to Rect/Disk Area Light soft shadows and reusing coarsest `CDAG` clusters to accelerate multi-cascade DDGI raster capture), and [Milestone 38 (Character Animation & Deformation 2.0)](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md) (GPU Morph Targets & Dual Quaternion Skinning on `ComputeDeformedArenaVisBuffer`), while keeping `M16 RT` (`RT-01`..`RT-09`) independent (`RT Off + raster fallback`). Keep VSM implementation modular inside dedicated `VirtualShadowMap*` files ahead of `M29B` decomposition.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Layered Module Ownership, Policy Contracts & `space0..space9` ABI

All Milestone 29 additions strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and must pass `python scripts/check_architecture.py --root .` with **zero allowances**.

### 1.1 Module Ownership Table (`Phase 58`)

| Layer | Module(s) | Owns in M29 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` | VSM quality preset enums, lock-free VSM cache/skeletal telemetry counters. | GPU/RHI headers |
| **Level 1** | `RHI` (`Kite::RHI`) | **Zero additional `ThirdParty/NRI` changes required.** Consumes M26 `SupportsShaderInt64`, existing native `nri::Format::R32_UINT` (`InterlockedMin` atomic UAV physical shadow pages), and `RHICompletionToken` transient deformed arena leases. | `ThirdParty/NRI` edits, `Scene`, `Asset`, `SceneRendering` |
| **Level 2** | `Asset`, `Renderer`, `Cooker` | `Renderer`: `BackendFeature::{VirtualShadowMaps, ComputeSkeletalNanite}`, `VirtualShadowMapData.hpp` (byte-locked page table, clipmap toroidal origin, dirty pyramid & VSM light constants), `GeometryVisibilityPolicy` (`ComputeDeformedArenaVisBuffer` opt-in policy), `NaniteVisualizeMode` VSM/Skeletal extensions. `Cooker`: `AssetLinter` rules `G005`–`G006` and shader prewarming for VSM & skeletal skinning shaders. | `Scene`, `RHIDevice::Init` in `Cooker` |
| **Level 3** | `Scene` | `SkeletalMeshComponent::EnableNaniteDeformation` opt-in flag + `SceneComponentCodecs` round-trip, `DirectionalLight`/`SpotLight`/`PointLight` VSM enable/cache metadata (pure CPU). | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering` (`Engine/SceneRendering`) | `VirtualShadowMapManager`, `VSMMarkPages`, `VSMDirtyPyramid`, `VSMClusterCull` (Multi-Pass `DispatchIndirect`), `VSMClusterRaster` (32-bit `InterlockedMin` SW + HW tile raster), `ComputeSkinningArena` (`VisBufferSkeletalSkin.hlsl` + cluster refit), VSM lookup integration in `VisDeferredLighting` / `ForwardPBR` / `MaterialSurface`, and VSM/Skeletal visualization overlays. | Direct `UI`/`ImGui` headers |
| **Level 5** | `UI`, `Editor`, `Runtime`, `Tests` | Inspector VSM & Skeletal Nanite toggles, Viewport VSM/Skeletal view modes (`VirtualShadowPages`, `VirtualShadowCacheHit`, `SkeletalNaniteClusters`), `RenderDiagnostics` readouts, `KiteM29VSMTests`, `KiteM29SkeletalNaniteTests`, and `KiteM29ScorecardTests`. | Direct bypass of `RenderService` |

> **NRI Scope Note:** Milestone 29 requires **no modifications to `ThirdParty/NRI`**. VSM physical shadow tiles store 32-bit Standard-Z depths in `nri::Format::R32_UINT` (`InterlockedMin`, already supported natively by NRI on D3D12 and Vulkan), and Compute-Deformed Skeletal Nanite uses standard compute buffers atop M26's VisBuffer/RHI layer.

### 1.2 `RenderBackendPolicy` & `GeometryVisibilityPolicy` Extensions

Extend `BackendFeature` ([`RenderBackendPolicy.hpp`](../../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp)):
- `VirtualShadowMaps` — enabled when `SupportsVisibilityBufferFormats && SupportsStorageTextures && SupportsComputeShaders && SupportsShaderInt64` and `SupportsDrawIndirectCount` (or bounded fixed-count fallback).
- `ComputeSkeletalNanite` — enabled when `SupportsComputeShaders && SupportsVisibilityBufferFormats` and `SupportsShaderInt64` (activates [`EffectiveSkinningRoute::ComputeDeformedArenaVisBuffer`](../../../Engine/Renderer/src/GeometryVisibilityPolicy.cpp#L373) strictly for opt-in `SkeletalMeshComponent::EnableNaniteDeformation` assets while keeping standard rigs on `VertexShaderSpace6ForwardSharedDepth`).

### 1.3 D3D12 64-DWORD Root Signature & `space0`..`space9` Compliance

All M29 passes strictly preserve the M23/M28/M26 **`space0`..`space9` register space table** and remain `<= 64` DWORDs (`ValidateM23PipelineRootSignature` enforced in CTest):
- **`space0`:** Per-pass VSM light/clipmap CBVs, `VSMFilterConstants`, and compute skinning push constants (`<= 24` DWORDs).
- **`space2`:** Pass-local VSM UAV/SRVs (`VSMPageTable`, `VSMPhysicalShadowPages` `R32_UINT`, `VSMDirtyFlagPyramid`, `VSMMarkPages` atomic mask, `VSMClusterQueue`) and transient deformed skeletal vertex/bounds UAVs during `ComputeSkinningArena`.
- **`space3` & `space4`:** Untouched by M29 raster stages; `VisDeferredLighting` binds M29's read-only `VSMPageTable` & `VSMPhysicalShadowPages` alongside M23 fallback CSM/Local Atlas SRVs (`t8`/`t9, space2` or dedicated VSM range within existing `space2` SRV budget, `0` collisions with M28 `t9..t15, space4` or `u11..u12, space2`).
- **`space8` & `space9`:** Reuses M26's `GPUInstanceData`, `FixedSlotPagePool` (`VPAG` pages), `ClusterBVHNodes`, `VisBuffer`, and persistent `RHIBindlessRegistry` (`Cutout` / `WPO` shadow alpha-testing).

---

## 2. End-to-End VSM & Compute Skeletal Nanite Pipeline Data Flow

```mermaid
flowchart TD
    RW["RenderWorld (Static/WPO Instances, M22 SceneTransformHistory Deltas, Skeletal Opt-In Rigs, Lights)"]
    SKIN["ComputeSkinningArena (VisBufferSkeletalSkin -> Transient Deformed Arena + Cluster AABB Refit + Bone-Scale Error)"]
    M26VIS["M26 Primary VisBuffer & SceneDepth (Static + Cutout/WPO + Deformed Skeletal Clusters)"]
    VSM_M["VSMMarkPages (Read SceneDepth -> Project Directional Toroidal Clipmaps & Local Lights -> Mark Requested Pages)"]
    VSM_INV["VSMCache & Dirty Invalidation (M22 Transform Deltas + Light Snap Shifts + WPO -> Hierarchical Dirty Pyramid)"]
    VSM_CULL["VSMClusterCull (Multi-Pass DispatchIndirect BVH + Dirty Pyramid O(1) Cull + VPAG PageRequests)"]
    VSM_R["VSMClusterRaster (32-bit InterlockedMin Standard-Z SW + HW Tile Raster -> Physical R32_UINT Pool)"]
    LGT["VisDeferredLighting & ForwardPBR (Receiver-Plane Bias + Soft PCF/PCSS over R32_UINT Physical Pages)"]

    RW --> SKIN
    SKIN --> M26VIS
    M26VIS --> VSM_M
    RW --> VSM_INV
    VSM_M --> VSM_INV --> VSM_CULL
    SKIN --> VSM_CULL
    VSM_CULL --> VSM_R --> LGT
```

---

## 3. Subsystem Technical Contracts (`3.1`–`3.6`)

### 3.1 Virtual Shadow Page Tables, Bounded Physical Pool & Depth-Driven `VSMMarkPages` (`M29-A0`, `M29-A1`)
- **Virtual & Physical Layout (`VirtualShadowMapData.hpp`):**
  - Virtual shadow address space: **`16,384 × 16,384` virtual resolution** (`128 × 128` virtual pages of **`128 × 128` texels** each) per directional clipmap level or local light projection.
  - Bounded Physical Shadow Page Pool: **`4,096 × 4,096` `R32_UINT` texture** (`1,024` physical pages of `128 × 128` texels = **`64 MB` VRAM**, configurable via project quality preset).
  - **Standard-Z Depth Consistency:** Physical shadow pages store IEEE-754 Standard-Z float depths (`0.0` near → `1.0` far) bit-cast as `uint` (`asuint(depth)`). Dirty pages clear to **`0x3F800000u`** (`asuint(1.0f)`), and compute SW shadow writes commit via **`InterlockedMin`** (matching M26's Standard-Z contract).
- **Toroidal / Wraparound Page-Aligned Directional Clipmaps:**
  - Directional sunlight uses `4–6` clipmap levels (`Clipmap 0..N`) snapped to exact virtual page texel increments in light space.
  - Virtual page coordinates wrap toroidally (`(pageXY + ClipmapPageOffset) & 127`) as the camera translates, invalidating **only the newly exposed perimeter strip of virtual pages** rather than wiping the entire clipmap every frame—enabling `>= 90%` cached static page reuse even during active camera fly-throughs.
- **Depth-Driven `VSMMarkPages` & Priority Allocation:**
  - `VSMMarkPages.hlsl` samples `SceneDepth` (`D32_FLOAT`), reconstructs world positions, determines the appropriate directional clipmap level and overlapping local spot/point shadow maps, and atomically marks `VSMPageRequested` bits in the virtual page table.
  - Local lights share the physical pool under priority allocation (near directional clipmaps > hero/closest local lights > distant lights); if physical pages saturate, distant local lights gracefully step up one mip/coarser page tier or clamp safely without overflowing pool bounds.

### 3.2 Static/Dynamic Page Caching, Selective Dirty Invalidation & Hierarchical Flag Pyramid (`M29-B1`)
- **LRU Physical Cache & Selective Invalidation:**
  - Each physical page tracks `(LightID, MipOrClipLevel, VirtualPageCoord, LastUsedFrame, StaticValid, DirtyMask)`.
  - Pages invalidate selectively only when:
    1. Toroidal clipmap scroll exposes new virtual perimeter pages or a light rotates/moves beyond its snap threshold.
    2. Instances flagged dirty by M22 `SceneTransformHistory` (moved world AABB overlap, `WorldPositionOffset` animated bounds, or skeletal deformed bounds) intersect the virtual page's frustum.
    3. Newly streamed `VPAG` pages upgrade geometry resolution inside an active page (`PageUpgradeInvalidation`).
- **Hierarchical Dirty-Page Flag Pyramid:**
  - Build a `7`-level hierarchical bitmask/mip pyramid (`128×128 -> 64×64 -> ... -> 1×1`) over `(Requested && Dirty)` virtual page flags immediately before VSM culling.
  - During `VSMClusterCull`, any BVH node or cluster whose projected shadow AABB touches only clean or unrequested pages is rejected in `O(1)` before vertex/triangle work begins.

### 3.3 Multi-View Cluster-DAG HW/SW Shadow Rasterization (`M29-B2`)
- **Unified Multi-Pass `DispatchIndirect` Shadow Culling:**
  - Reuses M26's deadlock-free Multi-Pass `DispatchIndirect` BVH traversal (`NodeQueueA <-> NodeQueueB`) across active VSM views (`VSMViewDescriptors`), testing against both light frusta and the `VSMDirtyFlagPyramid`.
  - Shares M26's `PageRequest` ring buffer so VSM shadow casters also stream finer `VPAG` pages when needed, falling back cleanly to resident coarse ancestor clusters when pages are in-flight.
- **Hybrid 32-Bit SW + HW Tile Shadow Rasterizer:**
  - Micro-clusters (`<= NaniteVSMSWThresholdPx`, opaque non-Cutout/non-WPO) dispatch to **`VSMClusterRasterSW.hlsl`**, clipping triangles to dirty physical `128×128` tile rects and committing `asuint(depth)` via **`InterlockedMin`** on `R32_UINT` physical pages.
  - Large clusters, `Cutout` (`alpha-test`), and `WorldPositionOffset` casters dispatch to HW shadow rasterization (`MeshShader` / `IndexedIndirect` with scissor/viewport or layer routing into physical tiles, writing atomic min or depth-merged tiles).

### 3.4 Soft VSM Filtering, Receiver-Plane Bias & Unified Lighting Sampling (`M29-C1`, `M29-C2`)
- Because `VSMPhysicalShadowPages` is stored as `R32_UINT` (required for `InterlockedMin` atomic depth writes), hardware `SamplerComparisonState` bilinear PCF cannot sample it directly. M29 defines an explicit software filtering contract:
  - **Receiver-Plane Depth Bias + Normal Offset Bias:** Compute per-pixel shadow-space depth gradient (`ddx`/`ddy` or analytic VisBuffer depth slope) to eliminate shadow acne on grazing surfaces without peter-panning.
  - **Virtual-Space Soft Shadow Filtering (`PCF` / `PCSS` / Optional `SMRT`):** Sample `Texture2D<uint>` via `Load()` + `asfloat()`, perform rotated Poisson-disk PCF (with optional blocker search PCSS radius / short-ray SMRT refinement for sharp-to-soft contact hardening) cleanly across virtual page boundaries.
  - **Unified Lighting Integration & Fallback:** Wire `SampleVirtualShadowMap()` into `VisDeferredLighting.hlsl`, `ForwardPBR.hlsl` (for transparent/SSS/Skeletal `space6` receivers), and `MaterialSurface.hlsl`, preserving automatic runtime downgrade to M23 `RHICascadedShadows`/`RHILocalShadows` when `BackendFeature::VirtualShadowMaps` is disabled or unsupported.

### 3.5 Opt-In Compute-Deformed Skeletal Nanite (`M29-D1`, `M29-D2`)
- **Opt-In Policy (`EffectiveSkinningRoute::ComputeDeformedArenaVisBuffer`):**
  - Activated only for high-poly skeletal assets authored with `SkeletalMeshComponent::EnableNaniteDeformation = true` and cooked `CDAG` v2 payloads; standard skeletal rigs continue using M19/M23's fast `space6` VS Forward+ shared-depth path (`0` regression).
- **Transient Deformed Arena & Conservative Cluster Refit (`VisBufferSkeletalSkin.hlsl`):**
  - Allocates frame-ringed storage in a **dedicated `TransientDeformedArena`** (managed behind `RHICompletionToken`, completely isolated from M26's `FixedSlotPagePool` static pages).
  - Pre-pass compute kernel skins unique cluster vertices (`g_SkinBonePalette` `space6`) for both current frame `t` and (optionally cached/re-evaluated) `t-1` bone matrices, computes conservative per-cluster bounding spheres/AABBs from deformed vertices, and computes a **dynamic bone-scale error multiplier** (`maxActiveBoneScale * clusterError`) so non-uniformly scaled or stretched meshes never over-simplify or tear.
- **Unified Raster, Material & VSM Integration:**
  - Clusters tagged `kClusterFlagDeformedArena` redirect vertex loads in `VisBufferMeshShader.hlsl`, `VisBufferSWRaster.hlsl`, `VisMaterialEvaluate.hlsl` (emitting accurate skin-deformed `ReceiverMotionValidity` motion vectors), and `VSMClusterCull`/`VSMClusterRaster` without disrupting static quantized `CDAG` v2 reads.

### 3.6 Visual Diagnostics & `AssetLinter` `G005`–`G006` (`M29-E1`)
- Extend M26's `NaniteVisualizeMode` enum with: `VirtualShadowPages`, `VirtualShadowCacheHit`, and `SkeletalNaniteClusters`, wired into `NaniteVisualizePass`, Editor Viewport dropdown, and `RenderDiagnostics` telemetry (cache hit %, dirty pages/frame, physical pool utilization, deformed arena bytes).
- Extend `Engine/Cooker/src/AssetLinter.cpp` with rules `G005`–`G006`:
  - `G005`: Invalid or undersized VSM physical shadow page pool configuration warning.
  - `G006`: Opt-in skeletal Nanite mesh missing `CDAG` v2 or exceeding configured `TransientDeformedArena` per-frame vertex budget.

---

## 4. Fallback Matrix & Platform Degradation Policy

| Hardware / Config Capability | Effective Shadow & Skeletal Route | Notes |
|---|---|---|
| D3D12 `SM 6.5/6.6` / Vulkan `1.3` (`VirtualShadowMaps` + `ComputeSkeletalNanite` + M26 Nanite) | **Full M29:** `16K×16K` Toroidal Clipmap + Local VSM (`4K×4K` `R32_UINT` physical pool, SW+HW Cluster-DAG shadow raster, soft PCF/PCSS) + Opt-In `ComputeDeformedArenaVisBuffer` | `>= 90%` static & toroidal moving-camera cache hit; crisp sub-pixel shadows |
| `SupportsMeshShaderInterface == false` (`VirtualShadowMaps` active) | **VSM with Indexed/Compute-SW Cluster-DAG Shadow Raster** + soft PCF/PCSS | Preserves VSM quality without Mesh Shaders |
| `VirtualShadowMaps == false` or forced `M23_Shadows` | **M23 `RHICascadedShadows` + `RHILocalShadows` Atlas** + `space6` Skeletal Forward+ | Seamless fallback with explicit `RenderDiagnostics` tag |
| `CPUForward` (or `BindlessTier == 0` on D3D12/Vulkan) | **M23 `CPUForward` CSM/Local Shadows** + CPU/VS skinning | Unchanged RHI compatibility path |
