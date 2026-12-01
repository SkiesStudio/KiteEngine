# Milestone 24 — Advanced Scene Rendering Architecture

**Status** — Proposed architecture for the checkpoints in [PLAN.md](PLAN.md) (Phase `53`), aligned to post-M23 `main` (`eefaf60f`).
**Inputs:**
- [Accepted M14 render architecture](../MILESTONE_14_RENDER_ARCHITECTURE/ARCHITECTURE.md) and [M15 raster lighting, reflection probes, planar reflections, and surface contracts](../MILESTONE_15_LIGHTING_MATERIALS/ARCHITECTURE.md#7-reflection-architecture).
- [Accepted M16 Material Graph Studio (`MAT-A`..`MAT-E` at `6b189a10`)](../MILESTONE_16_RAY_TRACING/ARCHITECTURE.md#material-graph-studio). **M16 Hardware Ray Tracing (`RT-01`..`RT-09`) remains `DEFERRED` on `main`:** M24 enforces the shared receiver, decal, and secondary-hit material boundaries for both **RT Off + raster fallback** and future **RT-On** (`RT-08D`), while keeping live RT-On trace verification `DEFERRED (pending M16 RT)`.
- [Completed M17 Core Systems](../MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md) (`LayerComponent` 32-bit layer masks, `EntityStateComponent`, `CameraDirector`), [M18 Canvas2D](../MILESTONE_18_CANVAS2D/ARCHITECTURE.md) (`rt://` and screen-space overlay isolation), [M19 Animation](../MILESTONE_19_ANIMATION/ARCHITECTURE.md) (`space6` skeletal skinning), and [M20 VFX](../MILESTONE_20_VFX/ARCHITECTURE.md) (`FilterCaptureWorld` probe rules, `Particle*` Material Graph stage nodes, collision normal payloads).
- [Completed M21 Cooker & Prefab Variants](../MILESTONE_21_COOKER/ARCHITECTURE.md) (Level 0/3 `SceneComponentCodec`, `AssetKind::Prefab` variants, zero-disk `SceneTransactionHistory`, `CookGraphBuilder`, `ShaderPrewarmer`, `KTPK` v2 packaged Runtime).
- [Completed M22 Simulation Scale](../MILESTONE_22_SIMULATION_SCALE/ARCHITECTURE.md) (`SceneSpatialGrid`, `SceneTransformHistory`), and [Self-Verified M23 Geometry, Visibility & Clustered Forward+ (`186b52d9`, Codex `C23-12.3` pending)](../MILESTONE_23_GEOMETRY_VISIBILITY/ARCHITECTURE.md) ([Closure Report](../../reviews/M23_CLOSURE_REPORT.md)).

---

## 1. Module Ownership, Boundary Discipline & Codebase Baseline

M24 integrates **reflection probe evaluation (`M24-01`)**, **projected decal volumes (`M24-02`)**, and **unified Material Graph & effective view route acceptance (`M24-03`)** strictly along the 6-level module rules established in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and frozen at M23 (`M23-A0` / `C23-00`).

### 1.1 Target layered ownership & concrete files

```mermaid
flowchart TB
    Products["Level 5 Applications: Editor / Runtime / UI / Cooker / Tests"]
    SceneRendering["Level 4 Scene Rendering (Engine/SceneRendering: RenderService, SceneExtraction, DecalBufferPass, ReflectionCapturePass, VisibilityBufferScenePass, Passes/*)"]
    Scene["Level 3 Scene Simulation (Engine/Scene: DecalVolumeComponent, ReflectionProbeComponent, SceneComponentCodecs, PrefabComposer, SceneTransactionHistory)"]
    MatCompiler["Level 2.5 Pure-CPU/DXC Compiler (Engine/MaterialGraphCompiler: MaterialGraphProgram, decal/bindless eligibility)"]
    Lower["Level 0-2 Foundations (Core/Types, SceneData/Codec, Renderer/RenderWorld/ReflectionService/DecalData/Policy, Asset, RHI)"]

    Products --> SceneRendering
    Products --> Scene
    Products --> MatCompiler
    SceneRendering --> Scene
    SceneRendering --> MatCompiler
    SceneRendering --> Lower
    Scene --> Lower
    MatCompiler --> Lower
```

Every M24 addition and modification belongs to one explicit layer with `0` baseline dependency allowances (`python scripts/check_architecture.py`):

| Module & Layer | Concrete M24 File & Symbol Ownership | Must Exclude |
| :--- | :--- | :--- |
| **`Engine/Core`** (`Level 0`) | `Types.hpp`: `ReflectionProbeStorageMode` (`Cubemap`, `Octahedral`), `DecalChannelMask` flags (`BaseColor`, `Normal`, `Roughness`), `DecalNormalBlendMode` (`ReorientedNormalMapping`, `LinearBlend`). | Any rendering, GPU, or scene headers. |
| **`Engine/Scene`** (`Level 3`) | Existing `LightingComponents.hpp` (`ReflectionProbeComponent`, `ProbeShape`); new `DecalComponents.hpp` (`DecalVolumeComponent`); `Components.hpp` (`MeshInstance3D` / `MeshComponent` `ReceiveDecals`, `DecalReceiverMask`); `AnimationComponents.hpp` (`SkeletalMeshComponent` `ReceiveDecals`, `DecalReceiverMask`); `SceneComponentCodecs.cpp` (Level 0/3 codecs for `DecalVolumeComponent` & probe storage metadata); `PrefabComposer` / `SceneTransactionHistory` (zero-disk prefab delta & Undo/Redo); `DecalProjectionHelper` (pure-CPU M20 collision-normal orientation helper). | `Engine/SceneRendering`, `Engine/PhysicsDebug`, GPU/RHI headers, `<imgui.h>`. |
| **`Engine/Renderer`** (`Level 2`) | `RenderWorld.hpp` (`RenderDecalVolume`, `RenderReflectionProbe::StorageMode`, `RenderMeshInstance::DecalReceiverMask`, `RenderSkinnedMeshInstance::DecalReceiverMask`); `ReflectionService.hpp` (`OctahedralPrefilterStats`, per-probe `EffectiveStorageMode`, `ResidentBytes`, `FallbackReason`); new `DecalData.hpp` (byte-locked `GPUDecalVolume`, `DecalPassConstants`, `kMaxDecalsPerView = 256`, `kMaxDecalsPerTile = 32`); `GeometryVisibilityPolicy.hpp` (`EffectiveProbeStorageMode`, `EffectiveDecalRoute`, `M24GraphContract` pass-order & space4 validation); `RenderBackendPolicy.hpp` (`BackendFeature::{ProjectedDecals, OctahedralProbes}`); `RenderDiagnostics.hpp` (probe storage/VRAM + decal layer/overflow telemetry); `SceneRenderSettings.hpp` (`EnableDecals`, `ProbeStorageMode`, `MaxDecalsPerView`). | `Engine/Scene`, `Engine/SceneRendering`, `Engine/Asset`, `<imgui.h>`. |
| **`Engine/MaterialGraphCompiler`** (`Level 2.5`) | `MaterialGraphProgram.hpp`, `MaterialGraphHLSL.hpp`: `ValidateDecalMaterialEligibility()` enforcing decal compatibility (flat PBR `Material` or canonical `MaterialGraph` lowerable to `GPUBindlessMaterialRecord`, reporting explicit diagnostics for procedural/custom graphs) plus `MaterialGraphBindlessEligibility` / fixed-slot fallback diagnostics across opaque, cutout, refractive, and M20 `Particle*` graphs. | `Engine/Scene`, `RHIDevice::Init`, `<imgui.h>`. |
| **`Engine/SceneRendering`** (`Level 4`) | `SceneExtraction.cpp` (extract sorted/culled `RenderDecalVolume` & `DecalReceiverMask` alongside `RenderReflectionProbe`); `Passes/ReflectionCapturePass.*`, `Passes/CaptureCoordinator.*`, `Passes/EnvironmentCoordinator.*`, `OctahedralPrefilter.hlsl` (derived octahedral mip generation for both dynamic captures and static `CubemapPath` probes, border gutter, atomic generation swap, Cubemap fallback); new `Passes/DecalBufferPass.*` (`DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl`); `VisibilityBufferPass.cpp` & `VisBufferResolve.hlsl` (wire real `EnvironmentCoordinator` probe/GTAO/DDGI SRVs replacing `pref`/`white` placeholders + optional `out_ReflectionEnvironment`/`out_ReflectionResponse` UAVs); `Passes/VisibilityBufferScenePass.*`, `Passes/ForwardOpaquePass.*`, `Passes/GeometrySurfacePass.*`, `RHISceneRendererPasses.cpp` (pre-opaque Depth/GeometricNormal/ReceiverLayerMask prepass, shared `space4` `t0..t15`, `u_DecalCorrespondenceHash` in `space8`/`space2`); `SceneRenderBridge` (OpenGL 4.5 compatibility diagnostics). | Direct `Editor`/`UI` includes; preserves `m14_boundary_rules` (`RenderService` / `SceneViewDispatcher` remain sole product entry points). |
| **`Engine/Cooker`** (`Level 5`) | `CookGraphBuilder.cpp` (`DecalVolumeComponent` -> `CookTargetKind::Material` dependency edges, missing/unsupported decal material lint errors, `ReflectionProbeComponent` dependencies); `ShaderPrewarmer.cpp` (DXIL/SPIR-V prewarming for `OctahedralPrefilter.hlsl`, `DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl`, and `DecalCommon.hlsli`-enabled `ForwardPBR`/`VisBufferResolve`/`MaterialSurface` variants). | `Engine/Scene`, `Engine/SceneRendering`, `RHIDevice::Init`, `<imgui.h>`. |
| **`Engine/UI` & `Editor`** (`Level 5`) | `EntityInspector.cpp` (`DecalVolumeComponent` Inspector, missing/incompatible material warnings, `ReflectionProbeComponent` active storage mode/VRAM/fallback readout); `SceneHierarchyPanel.cpp` (Create -> Effects/Rendering -> Decal Volume); `EditorLayer.cpp` (3D wireframe decal box + `-Z` projection arrow gizmo); `MaterialGraphStudioPanel.cpp` & `AssetPreviewPanel.cpp` (effective route, decal eligibility, and downgraded-feature diagnostics). | `RHISceneRenderer.hpp` / `SceneRenderer.hpp` (`m14_boundary_rules`). |

### 1.2 Baseline on `main` (`eefaf60f`) vs M24 delta

| Domain | Already Landed on `main` (`eefaf60f`) | Required M24 Additions |
| :--- | :--- | :--- |
| **Reflection Probes** | `ReflectionProbeComponent` (Box/Sphere, extents, radius, blend distance, parallax, `CaptureMode`), `ReflectionService` (`MaxActiveReflectionProbes = 4`, CPU/HLSL parity), `CaptureCoordinator` domain-stamp invalidation & LRU cache budget (`64 MiB`), `ReflectionCapturePass` (`CubemapCapture.hlsl`, `CubemapPrefilter.hlsl` `DownsampleCubeCS`/`PrefilterCubeCS`), `ReflectionProbeCommon.hlsli` (`b6, space0` + `t2..t5, space4`), `FilterCaptureWorld` M20 capture exclusions, and `Environment`/`Response` MRT outputs on `ForwardPBR`/`MaterialSurface`. *(Note: `VisibilityBufferPass.cpp` currently binds `pref`/`white` placeholders to `space4` and `VisBufferResolve.hlsl` omits `Environment`/`Response` UAVs.)* | Wire real `EnvironmentCoordinator` probe/GTAO/DDGI SRVs into `VisibilityBufferPass.cpp` (`VisResolveDispatchInputs`) and add optional `out_ReflectionEnvironment` (`u5, space2`) + `out_ReflectionResponse` (`u6, space2`) in `VisBufferResolve.hlsl` for `SSR`/`PlanarReflection` parity; add derived **Octahedral** `Texture2D` storage (`OctahedralPrefilter.hlsl`, 1-texel mirrored border gutter per mip, `t9..t12, space4`) for both dynamic captures and static `CubemapPath` probes, per-probe generation/fallback reporting, and execute frozen D3D12/Vulkan A/B evaluation (`M24-01`). |
| **Projected Decals** | **Zero decal subsystem exists** (`git grep -i decal` across `Engine/` & `Editor/` returns no production types). `M23` already publishes `SceneDepth`, `ReceiverNormal`, `ReceiverMaterial`, `ReceiverMotionValidity`, `CorrespondenceID` (`R32_UINT`), and `ObjectID` picking. | Deliver pure-CPU `DecalVolumeComponent`, `ReceiveDecals`/`DecalReceiverMask` on `MeshInstance3D` & `SkeletalMeshComponent`, codecs/prefabs/undo/cooker linting, Editor Inspector/Hierarchy/Gizmo, M20 collision-normal helper, `DecalData.hpp`, pre-opaque `Depth + GeometricNormal + ReceiverLayerMask` prepass, **`DecalBufferPass`** (`16x16` tile culling + DBuffer compute projection into `t13..t15, space4` & `DecalCorrespondenceHash` in `space8`/`space2`), unified `ApplyDecalDBuffer` in `ForwardPBR`, `MaterialSurface`, and `VisBufferResolve`, and temporal history invalidation (`M24-02`). |
| **Material Graphs & Route Unification** | M16 `MAT-E` opaque, cutout, sheen, SSS, clearcoat/anisotropy, and refractive graphs; M20 `Particle*` stage nodes; M23 `ResolveEffectiveViewRoute` (`VisibilityTaskMesh`, `VisibilityIndexedIndirect`, `GPUCulledIndexedIndirectLOD`, `CPUForward`), `space9` `RHIBindlessRegistry`, `space3` Clustered Forward+, and `SkinningRoutePolicy` (`space6` Forward+ shared depth). | Extend `ResolveEffectiveViewRoute` with `EffectiveProbeStorageMode` and `EffectiveDecalRoute`; verify every accepted M16/M20 Material Graph class, Material Studio Preview, probe/planar sub-captures, forced downgrades (`MSAA > 1`, `BindlessTier == 0`, `CPUForward`, `DecalsOff`), OpenGL 4.5 compatibility, asset replacement, resize, and device reset in one integrated matrix (`M24-03`). |
| **Cooker & Packaging** | `CookGraphBuilder` tracks `MaterialComponent` and `ReflectionProbeComponent` (`KTPK` v2, `KTDC` v3, `ShaderPrewarmer`). | Add `DecalVolumeComponent` material edge + diagnostic linting, prewarm all M24 compute/surface shaders into `.kiteshader`, and verify loose vs packaged `KTPK` v2 parity across M18 UI, M19 skeletal, M20 VFX, M21 prefab variants, M23 visibility, and M24 probes/decals. |

---

## 2. D3D12 64-DWORD Root Signature & `space0`..`space9` ABI Extension

M23 locks the engine-wide register space map `space0`..`space9` under D3D12's **64-DWORD Root Signature** ceiling (currently max **`54/64`** DWORDs on `KiteSkinnedRenderingTests` and `VisibilityBufferPass`). M24 preserves **zero additional Root Signature DWORDs** on `ForwardPBR`, `MaterialSurface`, and `VisBufferResolve` by expanding the existing float/unorm `TEXTURE` descriptor range inside **`space4`** (`SecondaryGIAndProbes`) from `9` SRVs (`t0..t8`) to **`16` SRVs (`t0..t15`, `nri::DescriptorRangeBits::PARTIALLY_BOUND`)**, keeping `space4` strictly float-sampled:

| Register (`space4`) | Resource Name & Type | Owner / Producer | Fallback When Inactive or Downgraded |
| :--- | :--- | :--- | :--- |
| `t0` | `u_ForwardOcclusion` (`Texture2D<float2>`) | `GTAOPass` (M15/M23) | 1x1 `(1.0, 1.0)` white |
| `t1` | `u_ForwardOcclusionDepth` (`Texture2D<float>`) | `GTAOPass` (M15/M23) | 1x1 `1.0` |
| `t2..t5` | `u_ReflectionProbeCube0..3` (`TextureCube<float4>`) | `CaptureCoordinator` / `EnvironmentCoordinator` | 1x1 black `TextureCube` |
| `t6` | `u_AreaLightLTC` (`Texture2D<float4>`) | `EnvironmentCoordinator` (M15) | 1x1 identity LUT |
| `t7..t8` | `u_DDGIIrradiance`, `u_DDGIDistance` (`Texture2D<float4>`) | `DDGIPass` (M15) | 1x1 black |
| **`t9..t12`** *(New)* | **`u_ReflectionProbeOct0..3`** (`Texture2D<float4>`) | `CaptureCoordinator` / `EnvironmentCoordinator` (`OctahedralPrefilter`, `M24-01`) | 1x1 black `Texture2D` (when slot uses `Cubemap` or is empty) |
| **`t13`** *(New)* | **`u_DecalDBufferAlbedo`** (`Texture2D<float4>`) | `DecalBufferPass` (`M24-02`) — `rgb` premultiplied linear albedo, `a` albedo blend opacity | 1x1 `(0, 0, 0, 0)` |
| **`t14`** *(New)* | **`u_DecalDBufferNormal`** (`Texture2D<float4>`) | `DecalBufferPass` (`M24-02`) — `rgb` accumulated decal WS normal (pre-blend), `a` normal opacity | 1x1 `(0, 0, 0, 0)` |
| **`t15`** *(New)* | **`u_DecalDBufferRoughness`** (`Texture2D<float4>`) | `DecalBufferPass` (`M24-02`) — `r` target roughness, `g` roughness opacity, `b` reserved (`0`), `a` total decal coverage | 1x1 `(0, 0, 0, 0)` |

### 2.1 Integer Correspondence, `space2`/`space8` Slots & Standalone Compute Layouts

1. **`u_DecalCorrespondenceHash` (`Texture2D<uint>`, `R32_UINT`) Placed Outside `space4`:** Because `ForwardPBR` and `MaterialSurface` never consume temporal correspondence IDs, keeping `R32_UINT` out of `space4` prevents Forward passes from binding dummy uint SRVs into float texture ranges. Instead:
   - `VisBufferResolve.hlsl` binds `u_DecalCorrespondenceHash` at **`t8, space8`** (extending `space8` texture range `t0..t2` -> `t0..t2` + `t8` or contiguous `t0..t3`, `0` new Root DWORDs),
   - `VisBufferResolve.hlsl` adds optional UAV outputs **`out_ReflectionEnvironment` (`u5, space2`)** and **`out_ReflectionResponse` (`u6, space2`)** (written when `SSR`/`PlanarReflection` is active on a Visibility view), and
   - `Velocity.hlsl` (`GeometrySurfacePass::MotionVectorsStage`) binds `u_DecalCorrespondenceHash` in pass-local **`space2`** alongside `MotionPreviousDepth` to emit per-pixel decal history validity.
2. **`ReflectionProbeGPUData::PrefilterInfo` (`b6, space0` in `ReflectionProbeCommon.hlsli`):** Existing `float4` already reserves `zw` (`x: maxLod, y: ready, zw: reserved`). M24 assigns **`z = storageMode`** (`0.0 = Cubemap`, `1.0 = Octahedral`) and **`w = octBorderGutterScale`** (`innerSize / fullMipSize` for border-gutter UV remapping), keeping `ReflectionProbeBuffer` byte-identical in size (`0` extra CBV DWORDs).
3. **`DecalBufferPass` Compute Layouts (`DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl`):**
   - `DecalTileCullCS.hlsl`: `space0` (`b0` `DecalPassConstants` + `s0` linear clamp), `space2` (`t0` `SceneDepth` SRV, `t1` `GPUDecalVolume` `StructuredBuffer` SRV, `u0` `TileDecalCounts`, `u1` `TileDecalIndices`, `u2` `DecalOverflowTelemetry` UAVs). Total cost `< 16` Root DWORDs.
   - `DecalProjectCS.hlsl`: `space0` (`b0` `DecalPassConstants`, static samplers `s0..s3`), `space2` (`t0` `SceneDepth`, `t1` `ReceiverGeometricNormal`, `t2` `ReceiverLayerMask`, `t3` `GPUDecalVolume`, `t4` `TileDecalCounts`, `t5` `TileDecalIndices`, `u0..u2` `DecalDBufferAlbedo/Normal/Roughness` + `u3` `DecalCorrespondenceHash` UAVs), and **`space9`** `RHIBindlessRegistry` (when `BindlessTier >= 1`) **or** Tier-0 **`space1`** fixed-slot fallback binding per unique decal material when bindless is unavailable/downgraded. Total cost `<= 32` Root DWORDs, validated by `ValidateM23PipelineRootSignature` / `M24GraphContract`.
4. **`OctahedralPrefilter.hlsl` Compute Layout:** Mirrors `CubemapPrefilter.hlsl` (`space0` `b0` `PrefilterConstants`, `space1` `t0` source `TextureCube` + `s0` sampler, `space2` `u0` `RWTexture2D<float4>` destination mip).

---

## 3. Reflection Probe Integration & Octahedral Evaluation (`M24-01`)

### 3.1 Unified Forward & Visibility Indirect-Specular Integration

1. **Shared Probe Selection, Wiring & Weighting:** `SceneExtraction` collects `ReflectionProbeComponent` entities into `RenderWorld::ReflectionProbes`. `ReflectionService::PrepareView()` selects up to `MaxActiveReflectionProbes = 4` probes by influence coverage (`Box` / `Sphere` oriented bounds, `BlendDistance`), normalizes weights, and fills `ReflectionProbeBuffer` (`b6, space0`). `VisibilityBufferPass` (`VisResolveDispatchInputs`) replaces its existing `pref`/`white` placeholders in `space4SRVs` with the real `EnvironmentCoordinator` probe SRVs (plus active GTAO & DDGI SRVs), so identical probe buffers and textures feed:
   - `VisBufferResolve.hlsl` (Generic, Wave Fast Path, and Tiled Material Binning families),
   - `ForwardPBR.hlsl` (CPU Forward, `GPUCulledIndexedIndirectLOD`, and Skeletal `space6` Forward+),
   - `MaterialSurface.hlsl` (`MaterialGraph` fixed-slot `space1` and `space9` bindless).
2. **Visibility Indirect-Specular & SSR/Planar Parity:** `VisBufferResolve` evaluates the same `EvaluateMultiProbeEnvironmentHLSL()` / `ApplyProbeParallaxHLSL()` kernel from `ReflectionProbeCommon.hlsli` as `ForwardPBR`. When SSR or Planar Reflections are active on a Visibility view, `VisBufferResolve` writes `out_ReflectionEnvironment` (`u5, space2`, added indirect specular) and `out_ReflectionResponse` (`u6, space2`, Fresnel F0 / roughness response) so `ScreenSpaceReflectionPass` and `PlanarReflectionPass` replace only the local specular lobe along M16's confidence chain (**RT [deferred] -> Planar -> SSR -> Local Probe -> Sky IBL -> Neutral Ambient**) without double-counting probe radiance.
3. **Capture Policy, Re-Entry & Failure Resilience:**
   - Probe captures enforce M20 `FilterCaptureWorld` exclusions (`IncludeTransparent`, `IncludeParticles = false`, `IncludeEditorOverlays = false`), `CaptureMode` (`Automatic` vs `Manual`), and existing re-entry guards (`CaptureCoordinator::IsCaptureFeedbackTexture`, `FillCaptureFeedbackHandles`) so a probe capture never samples itself.
   - `CaptureCoordinator` retains the last complete generation (`HasGeneration = true`) across `Stale` or `Failed` replacement captures, bounds resident cache bytes via `ReflectionCaptureCacheBudgetBytes` LRU eviction, and ensures `ReflectionProbeComponent` round-trips identically through `.kitescene`, M21 `AssetKind::Prefab` variants, `SceneTransactionHistory` Undo/Redo, and `KTPK` v2 packaged Runtime.

### 3.2 Versioned Derived Octahedral Storage & Seam-Free Filtering

When `ProbeStorageMode == ReflectionProbeStorageMode::Octahedral` (or evaluated in A/B mode) and `BackendFeature::OctahedralProbes` is supported, **both** dynamic probe captures (`CaptureCoordinator`) and authored static cubemaps (`CubemapPath` loaded/prefiltered via `EnvironmentCoordinator` / `RHIEnvironment`) share the same derived octahedral conversion and caching pipeline:

1. **Derived Product Pipeline:** `CaptureCoordinator` (dynamic) and `EnvironmentCoordinator` (static `CubemapPath`) produce/load the source cubemap (`Cubemap` remains the canonical source and fallback) and convert mip 0 via **`OctahedralPrefilter.hlsl`**:
   - **Equal-area octahedral parameterization:** Maps unit direction $\mathbf{d} \in S^2$ to $[0, 1]^2$ inner region with a **1-texel mirrored/wrapped octahedral border gutter** around every mip level `0..MipCount-1` inside a `Texture2D<float4>` (`RGBA16_SFLOAT`). The border gutter is populated by `FillOctahedralBorderCS` after each mip is filtered so hardware bilinear/trilinear filtering (`SampleLevel`) never bleeds across opposite octahedron edges or corners.
   - **GGX Roughness Prefiltering:** `PrefilterOctahedralMipCS` shares the exact `Hammersley` / `ImportanceSampleGGX` / `DistributionGGX` kernel and mip-to-roughness mapping of `CubemapPrefilter.hlsl`, writing sanitized HDR (`[0, 65000]`).
2. **Atomic Generation & Fallback Contract:**
   - Publish a derived octahedral `RHIResourceHandle` only after **all** mip levels and border gutters finish filtering without error (`ActiveGenerationID` increments atomically).
   - If octahedral allocation, shader init, or prefiltering fails (or `ProbeStorageMode == Cubemap`), keep `PrefilterInfo.z = 0.0` so `SampleReflectionProbeSlot()` seamlessly samples `u_ReflectionProbeCube0..3` (`t2..t5, space4`) while recording the per-probe reason in `DynamicReflectionProbeStatus::LastDiagnostic` and `RenderFrameDiagnostics`.
   - During probe replacement or invalidation, keep binding the previous complete octahedral (or cubemap) generation until the replacement generation passes readiness checks.

### 3.3 Frozen Promotion Gate Criteria (`M24-01`)

Before running the D3D12/Vulkan evaluation (`M24-B2.2`), freeze these quantitative gates (recorded in `docs/reviews/M24_OCTAHEDRAL_EVALUATION.md`):

| Metric | Frozen Promotion Gate (D3D12 & Vulkan, Debug & Release) |
| :--- | :--- |
| **Visual & Seam Parity** | Across roughness sweep `{0.04, 0.15, 0.35, 0.65, 1.0}`, Box/Sphere parallax, and overlapping probe blends: **`PSNR >= 42.0 dB`** vs M15 cubemap reference and **max octahedral seam/corner discontinuity `<= 0.015`** relative linear HDR error. |
| **Minimum Resident VRAM Saving** | **`>= 25%` resident VRAM reduction** per cached probe generation compared to equivalent-angular-resolution `TextureCube` mip chain (`6 * N * N` vs single bordered `Texture2D` mip chain). |
| **Conversion & Sampling Cost** | Octahedral conversion + mip prefilter GPU time **`<= +15%`** vs `CubemapPrefilter.hlsl`; fullscreen `1080p` indirect-specular sampling delta **`<= +0.10 ms`** on `VisBufferResolve` and `ForwardPBR`. |
| **Replacement & Fallback** | Forced octahedral allocation failure, mid-capture invalidation, and `ProbeStorageMode::Cubemap` switch fall back cleanly with **`0` RHI validation errors** and zero frame drops. |

**Promotion Rule:** `Cubemap` is the default baseline and guaranteed fallback. `Octahedral` becomes eligible for default promotion **only** if all four gates pass on both physical D3D12 and Vulkan.

---

## 4. Projected Decal Volumes (`M24-02`)

### 4.1 Authoring Component, Persistence & Cooker Integration

Add **`DecalVolumeComponent`** (`Engine/Scene/include/Kite/DecalComponents.hpp`), registered with Level 0/3 **`SceneComponentCodec`**:

| Field | Type & Default | Semantics & Contract |
| :--- | :--- | :--- |
| `Enabled` | `bool = true` | Respects `EntityStateComponent` visibility/activation (`EditorOnly` / inactive entities excluded from Runtime). |
| `BoxHalfExtents` | `glm::vec3 = {1.0f, 1.0f, 1.0f}` | Local half-extents of the OBB; projection runs along local `-Z` across normalized volume `[-1, +1]^3` (`UV = localPos.xy * 0.5 + 0.5`). |
| `MaterialAssetPath` / `MaterialAssetUUID` | `std::string` / `UUID = 0` | Stable reference to an `AssetKind::Material` asset: either a **flat PBR `Material`** or a **canonical `MaterialGraph` lowerable to `GPUBindlessMaterialRecord`** (`BaseColor`, `Normal`, `Roughness`, `Opacity`). Arbitrary procedural/custom-node graphs fail `ValidateDecalMaterialEligibility()` with Inspector/Cooker diagnostics and fall back to the base surface. |
| `ReceiverLayerMask` | `uint32_t = 0xFFFFFFFFu` | Bitwise AND against receiver's M17 `LayerComponent` bit (`1u << layer`) AND per-mesh `MeshInstance3D::DecalReceiverMask` (`Components.hpp`) / `SkeletalMeshComponent::DecalReceiverMask` (`AnimationComponents.hpp`, `ReceiveDecals = true` default). |
| `SortPriority` | `int32_t = 0` | Ascending order (smaller draws first; larger composites over smaller). Deterministic tie-breaker: `(StableUUID, EntityID)`. |
| `Opacity` | `float = 1.0f` | Master decal opacity `[0, 1]` multiplied by material alpha/opacity. |
| `AngleFadeStartCos` / `AngleFadeEndCos` | `float = 0.25f` / `0.05f` | Smooth cosine fade against `abs(dot(receiverGeomNormal, decalForwardWS))` preventing severe grazing-angle texture stretching. |
| `ChannelMask` | `DecalChannelMask = All` | Independent enable bits for `BaseColor`, `Normal`, and `Roughness`. |
| `NormalBlendMode` | `DecalNormalBlendMode = ReorientedNormalMapping` | Blends decal tangent-space normal with receiver surface normal (`ReorientedNormalMapping` default or `LinearBlend`). |

- **Editor Tooling & M20 Collision Helper:** `EntityInspector` renders `DecalVolumeComponent` controls + live missing/unsupported material diagnostics; `SceneHierarchyPanel` adds a `Decal Volume` creation action; `EditorLayer` draws a 3D wireframe box + `-Z` projection direction arrow gizmo integrated with `SceneTransactionHistory` Undo/Redo. `DecalProjectionHelper::OrientToSurfaceHit(hitPos, hitNormal, halfExtents)` aligns a decal OBB cleanly along M20 collision normal payloads.
- **Cooker & Packaging:** `CookGraphBuilder` inspects `DecalVolumeComponent` inside `.kitescene` and `.kiteasset` Prefab Variants, emitting `CookTargetKind::Material` dependency edges (and transitive `.kitetex` textures), flagging missing/broken material refs or unsupported refractive/transparent decal materials during `KiteCooker` linting, and packaging everything into `KTPK` v2.

### 4.2 Packed GPU ABI, Per-View Budgets & Overflow Policy (`DecalData.hpp`)

```cpp
inline constexpr uint32_t kMaxDecalsPerView  = 256u;
inline constexpr uint32_t kMaxDecalsPerTile  = 32u;
inline constexpr uint32_t kDecalTileSizePx   = 16u;
```

- **`GPUDecalVolume` (`alignas(16)`, byte-locked `static_assert` between C++ and `DecalCommon.hlsli`):**
  - `WorldToLocal` (`glm::mat4` / `float4x4`, 64B): inverse OBB matrix mapping world space directly to normalized `[-1, +1]^3` decal box space.
  - `DecalForwardAndFade` (`glm::vec4`, 16B): `xyz` = normalized projection axis (`-localZ` in WS), `w` = `Opacity`.
  - `DecalTangentAndStartCos` (`glm::vec4`, 16B): `xyz` = normalized local `+X` WS, `w` = `AngleFadeStartCos`.
  - `DecalBitangentAndEndCos` (`glm::vec4`, 16B): `xyz` = normalized local `+Y` WS, `w` = `AngleFadeEndCos`.
  - `BoundsMinAndLayerMask` (`glm::vec4`, 16B): world-space AABB `xyz` + `uint32_t ReceiverLayerMask` (`asuint`).
  - `BoundsMaxAndMaterialIdx` (`glm::vec4`, 16B): world-space AABB `xyz` + `uint32_t BindlessMaterialIndex` (`0xFFFFFFFF` if missing/tier-0 fixed).
  - `Params` (`glm::uvec4`, 16B): `x` = `ChannelMask | (NormalBlendMode << 8) | (MaterialFlags << 16)`, `y` = `MaterialGeneration`, `z` = `SortPriorityBitPreserving`, `w` = `StableCorrespondenceSeed` (`EntityID ^ StableUUID`).
- **Per-View Sorting, Culling & Overflow Policy:**
  1. `SceneExtraction` collects active decals inside the view frustum whose `Material` is resolved, sorts in ascending `(SortPriority, StableUUID, EntityID)` order, and records omitted count if total active decals exceed `kMaxDecalsPerView` (`256`) — **retaining the highest-priority valid layers** (`256` top layers by priority or configurable highest-priority policy: keep highest `SortPriority` top-most `256` layers so visible top decals are never dropped before buried decals, while sorting retained layers ascending before dispatch).
  2. `DecalTileCullCS.hlsl` builds `16x16` screen-tile frusta + conservative `SceneDepth` `[minZ, maxZ]` bounds, tests OBBs against each tile, caps each tile at `kMaxDecalsPerTile = 32` (retaining highest-priority valid layers on tile overflow), and writes `TileDecalCounts` / `TileDecalIndices` plus atomic overflow telemetry (`ViewOmittedCount`, `TileOverflowCount`) reported in `RenderFrameDiagnostics::Decals`. Zero out-of-bounds descriptor or buffer writes can occur.

### 4.3 Unified View-Local DBuffer Composition & Temporal History Validity

To guarantee **identical decal output across Visibility Buffer and Forward+ (including Skeletal `space6` and Cutout)** without duplicating decal loops per material shader and without a chicken-and-egg depth dependency against `ForwardOpaquePass`:

1. **Mandatory Pre-Opaque Depth, GeometricNormal & ReceiverLayerMask Preparation:**
   - Whenever `EffectiveDecalRoute == NativeDBuffer`, `RHISceneRendererPasses.cpp` forces the pre-opaque receiver prepass **before** `DecalBufferPass` and `ForwardOpaquePass` (regardless of whether `GTAO` is enabled):
     - **Pure Forward routes (`CPUForward` / `GPUCulledIndexedIndirectLOD`):** Extend `GeometrySurfacePass::SurfaceNormalStage` to run pre-opaque with an additional `ReceiverLayerMask` (`R32_UINT`) MRT alongside `SceneDepth` (`D32_SFLOAT`) and `ReceiverGeometricNormal` (`RGBA16_SFLOAT`); subsequent `ForwardOpaquePass` draws execute with `DepthFunc::Equal` and `DepthWrite::Off`.
     - **Hybrid Visibility routes (`VisibilityTaskMesh` / `VisibilityIndexedIndirect`):** First `VisBufferPhase2Raster` writes static opaque `VisBuffer` + `SceneDepth`; next a lightweight pre-opaque depth/normal/mask prepass runs **only** for Forward-routed opaque, Cutout, and Skeletal `space6` draws (depth-tested against `VisBuffer` depth so nearer Forward/Skeletal pixels overwrite ownership cleanly), and a tiny compute/resolve helper (or merged pre-decal pass) fills `ReceiverGeometricNormal` and `ReceiverLayerMask` for `VisBuffer`-owned pixels directly from `VisBuffer` + `GPUInstanceData`. Subsequent `ForwardOpaquePass` shading runs with `DepthFunc::Equal`, `DepthWrite::Off`, reading the completed DBuffer.
2. **`DecalBufferPass` (`DecalTileCullCS` -> `DecalProjectCS`):**
   - Runs **once per eligible single-sample view** (including eligible probe/planar captures) strictly **after** Stage 1 final opaque depth/normal/mask ownership and **before** `ForwardOpaquePass` shading and `VisBufferResolve`.
   - Reconstructs world position from `SceneDepth`, skips sky (`ReceiverLayerMask == 0`), loops sorted tile decals in ascending order (`0..min(count, 32)-1`), transforms `worldPos` by `WorldToLocal`, clips outside `[-1, +1]^3`, checks `(receiverLayerMask & decal.ReceiverLayerMask) != 0`, computes analytic screen-space `ddx_uv` / `ddy_uv` from adjacent-pixel depth rays (falling back safely at depth discontinuities to prevent mip shimmering), samples eligible flat PBR or `GPUBindlessMaterialRecord`-lowered decal material textures via `space9` `RHIBindlessRegistry` (or Tier-0 `space1` fallback), applies grazing-angle fade, and accumulates premultiplied **`DecalDBufferAlbedo` (`t13, space4`)**, **`DecalDBufferNormal` (`t14, space4`)**, **`DecalDBufferRoughness` (`t15, space4`)**, and **`DecalCorrespondenceHash` (`t8, space8` / `space2`)**.
   - **Normal Accumulation vs Receiver Normal-Map Preservation:** `DecalProjectCS` transforms each decal's tangent-space normal into **world space** oriented via the decal OBB / `ReceiverGeometricNormal` and accumulates that decal world-space normal + `normalOpacity` into `DecalDBufferNormal` (`t14, space4`). `ApplyDecalDBuffer` later blends the accumulated decal world-space normal onto the receiver's **already normal-mapped shading normal `N`** (`ReorientedNormalMapping` relative to `ReceiverGeometricNormal` when available, or `normalize(lerp(N, decalN, normalOpacity))`), preserving underlying receiver normal-map micro-detail whenever `normalOpacity < 1` or the decal normal channel is disabled.
   - **Missing/Unsupported Material Channels:** If a decal material omits normal or roughness (or is a partial graph missing a channel), only enabled valid channels accumulate; missing channels leave `opacity = 0` so the base receiver channel passes through untouched. Incompatible procedural/custom-node graphs are rejected by `ValidateDecalMaterialEligibility()` with explicit Inspector/Cooker diagnostics.
3. **Common Surface Composition (`ApplyDecalDBuffer` in `DecalCommon.hlsli`):**
   - Both `VisBufferResolve.hlsl` and `ForwardPBR.hlsl` / `MaterialSurface.hlsl` call the exact same `ApplyDecalDBuffer(pixelCoord, baseAlbedo, baseNormalWS, baseRoughness, geomNormalWS)` helper (`SurfaceLightingCommon.hlsli`) **before** direct + indirect lighting evaluation.
   - **Preserved Invariants:** Coverage, `SceneDepth`, `ObjectID` picking identity, geometric normal, metallic/subsurface/emissive non-decal channels (unless explicitly configured), and `Velocity` motion vectors remain strictly untouched. Transparent and refractive draws consume the finished opaque scene color downstream.
4. **Temporal History Validity (`DecalCorrespondenceHash`):**
   - `DecalProjectCS` computes a deterministic 32-bit `DecalCorrespondenceHash` across every decal that contributed non-zero weight at that pixel (combining `{StableCorrespondenceSeed, MaterialGeneration, QuantizedWorldToLocalHash, ChannelMask}`; `0u` when no decal affects the pixel).
   - `VisBufferResolve` (`t8, space8`) and `Velocity.hlsl` (`GeometrySurfacePass::MotionVectorsStage`, `space2`) XOR/mix `u_DecalCorrespondenceHash[pixel]` into `CorrespondenceID` (`ComputeSurfaceCorrespondenceID`). Consequently, spawning, moving, re-sorting, editing, or **removing/uncovering** a decal immediately invalidates stale TAA, SSR, and future M16 RT temporal history **only at affected pixels**, while leaving unaffected surfaces 100% temporally stable.
5. **Unsupported Views, Recovery & Resource Lifetimes:**
   - **Unsupported configurations:** `MSAA > 1`, `OpenGL 4.5`, missing receiver inputs, or forced `EnableDecals = false` skip `DecalBufferPass`, bind 1x1 neutral zero fallbacks to `t13..t15, space4` (and `0u` fallback to `t8, space8` / `Velocity` `space2`), evaluate the base surface directly, and report `EffectiveDecalRoute` + exact reason.
   - **Failed allocation / asset reload / descriptor exhaustion:** Retain the last compatible complete material/descriptor generation during reload; if DBuffer target allocation fails, fall back cleanly to base surface (`0` validation errors); retain view-local buffers, textures, and `space9` descriptors via `RHICompletionToken` leases through GPU frame completion.

---

## 5. Production Pass Graph Ordering & M16 RT Integration Boundaries

```mermaid
flowchart TD
    Extract["SceneExtraction (Probes, Sorted Decals, RenderWorld)"] --> Upload["GPU Upload, Arena Admission & ClusterLightCull (space3)"]
    Upload --> VisPhase["VisBuffer DAGSelect / Phase1 / HiZMax / Phase2"]
    VisPhase --> PreOpaque["Pre-Opaque Receiver Prepass: Forward/Cutout/Skeletal Depth + GeomNormal + LayerMask"]
    Upload --> PreOpaque
    PreOpaque --> Owner["Final Opaque Depth, GeomNormal & ReceiverLayerMask"]
    Owner --> DecalCull["DecalTileCullCS (16x16 tiles, priority cap <= 32/tile)"]
    DecalCull --> DecalProj["DecalProjectCS (DBuffer t13..t15 space4 + DecalHash space8/space2)"]
    Owner -. Gated M16 RT .-> RTAS["M16 BLAS/TLAS & RT Trace (Secondary Hit = Base Hit Material)"]
    DecalProj --> Shade["VisBufferResolve (space8/9/3/4 -> HDR + Env/Resp) & ForwardOpaquePass (Depth Equal, Read DBuffer)"]
    Upload --> Shade
    RTAS -. Camera-Visible Receiver Uses Decal-Modified Normal/Roughness .-> Shade
    Shade --> PostOpaque["MotionVectors (+DecalHash), SSS, SSR / Planar / Probe Resolve, FroxelFog"]
    PostOpaque --> Trans["TransparentForward+ & Refractive MaterialGraphs & VFXTranslucent"]
    Trans --> Post["TAA, ToneMapping, FXAA & ReflectionCapture (FilterCaptureWorld)"]
```

### 5.1 Four-Stage Graph Contract (`M24GraphContract`)

Extend `M23GraphContract` (`GeometryVisibilityPolicy.hpp`) with explicit `M24PassKind` / barrier assertions checked before `m_PassScheduler.Execute()` in `RHISceneRendererPasses.cpp`:

1. **Stage 1 — Final Opaque Coverage & Receiver Preparation:** On Hybrid Visibility views, `VisBufferPhase2Raster` runs first, followed by the pre-opaque Forward/Cutout/Skeletal `space6` depth/normal/mask prepass (`DepthTest` against `VisBuffer` depth) and `VisBuffer` geometric-normal/mask extraction; on Forward-only views, `SurfaceNormalStage` runs pre-opaque with `ReceiverLayerMask`. Together they publish final `SceneDepth`, `ReceiverGeometricNormal`, and `ReceiverLayerMask` (`R32_UINT`).
2. **Stage 2 — Decal Projection & DBuffer Publication (`DecalBufferPass`):** `DecalTileCullCS` (`UAV -> SRV`) -> `DecalProjectCS` (`UAV -> SRV` for `t13..t15, space4` and `u_DecalCorrespondenceHash` in `space8`/`space2`) executes strictly **after** Stage 1 and **before** any opaque lighting/resolve pass.
3. **Stage 3 — Opaque Shading & Gated M16 RT Receiver:**
   - `VisBufferResolve` and `ForwardOpaquePass` (`DepthFunc::Equal` / `DepthWrite::Off` when DBuffer prepass ran; CPU, GPUIndirect, Skeletal `space6`, and `MaterialGraph`) read identical `space4` (`t2..t5` Cubemap, `t9..t12` Octahedral, `t13..t15` DBuffer) + `space3` clustered lights.
   - **M16 RT Boundary:** When M16 RT (`RT-08D`) is active, camera-visible RT receiver shading consumes the decal-modified normal and roughness from `t13..t15, space4`, while RT ray origin & shadow bias continue using the unperturbed **geometric** surface/normal. Secondary RT closest-hit shaders (`RCHitMain` / Uber hit) evaluate the **hit geometry's own hit material** directly without projecting decals in secondary bounces. While `M16 RT` remains `DEFERRED`, M24 verifies camera-visible decal receiver parity under **RT Off + raster fallback** and validates deterministic secondary-hit base-material behavior via M16/M24 unit fixtures.
4. **Stage 4 — Indirect Specular Resolve & Transparency:** `SSRPass`, `PlanarReflectionPass`, and shared probe/sky resolve consume consistent `Environment`/`Response` terms (`out_ReflectionEnvironment`/`out_ReflectionResponse` from `VisBufferResolve` and `ForwardOpaquePass` MRTs) across Visibility and Forward routes; `TransparentAndRefractionPass` and `VFXTranslucentPass` sample the finished decal-lit opaque scene color (`OpaqueSceneColor`).

---

## 6. Unified Material Graph & Effective View Route Matrix (`M24-03`)

`ResolveEffectiveViewRoute()` (`GeometryVisibilityPolicy.hpp`) resolves geometry, indirect count, clustered lighting, material binding, skinning, RT mode, **`EffectiveProbeStorageMode`**, and **`EffectiveDecalRoute`** strictly before command recording without mutating authored `SceneRenderSettings`:

| View / Material Context | Hardware / Policy Condition | `EffectiveGeometryRoute` | `EffectiveMaterialRoute` | `EffectiveProbeStorageMode` / `EffectiveDecalRoute` |
| :--- | :--- | :--- | :--- | :--- |
| **Opaque Built-in & Supported Graph** | D3D12/Vulkan, `BindlessTier >= 1`, `MSAA == 1`, Admitted Meshlets | `VisibilityTaskMesh` or `VisibilityIndexedIndirect` | `BindlessSpace9` | `Octahedral` (if promoted & ready, else `Cubemap`) / `NativeDBuffer` |
| **Unsupported Bindless / High Texture Graph** | `BindlessTier == 0` or `> 8` textures or unsupported node (`ClassifyMaterialVisibilityEligibility`) | `GPUCulledIndexedIndirectLOD` (Forward fallback) | `FixedSlotSpace1` | `Cubemap` or `Octahedral` / `NativeDBuffer` (Tier-0 `space1` decal material fallback) |
| **Cutout / Two-Sided Custom Graph** | `SurfaceType::Cutout` | `GPUCulledIndexedIndirectLOD` (Forward+ sharing depth) | `FixedSlotSpace1` | `Cubemap` or `Octahedral` / `NativeDBuffer` (samples DBuffer in `MaterialSurface.hlsl`) |
| **Refractive / Transparent Graph** | `SurfaceType::Transparent` or `UsesRefraction` | Forward Transparency (`TransparentAndRefractionPass`) | `FixedSlotSpace1` | Evaluates probes; consumes finished decal-lit `OpaqueSceneColor` (does not receive DBuffer) |
| **Skeletal Actor (`space6`)** | `HasSkeletalMeshes = true` | `GPUCulledIndexedIndirectLOD` (`space6` Forward+ shared depth) | `FixedSlotSpace1` | `Cubemap` or `Octahedral` / `NativeDBuffer` (receives decals via shared `ApplyDecalDBuffer`) |
| **VFX `Particle*` Material Graph** | `M20` `VFXTranslucentPass` (`space7`) | `VFXTranslucentPass` (Compute indirect) | `FixedSlotSpace1` / `space7` | Evaluates probes per policy; consumes decal-lit opaque scene color |
| **Material Studio Preview** | `RenderViewKind::AssetPreview` | Matches scene policy (`Visibility*` or Forward) | `BindlessSpace9` / `FixedSlotSpace1` | Preview HDRI/probe lighting; diagnostic readout for unsupported decal preview |
| **Probe / Planar Sub-Capture** | `IsSubCapture = true` (`CaptureCoordinator`) | `GPUCulledIndexedIndirectLOD` (M23 sub-capture policy) | `FixedSlotSpace1` | Re-entry guards exclude self-probe; eligible single-sample captures run `NativeDBuffer`; failed capture keeps last generation |
| **MSAA > 1 or Forced `DecalsOff`** | `EffectiveMSAASamples > 1` or `!EnableDecals` | `GPUCulledIndexedIndirectLOD` or `CPUForward` | `FixedSlotSpace1` | `NativeDBuffer` disabled (`FallbackBaseSurface` + explicit diagnostic reason) |
| **OpenGL 4.5 Compatibility** | `RHIType::OpenGL` | `CPUForward` | `FixedSlotSpace1` | `Cubemap` baseline / `FallbackBaseSurface` (`Decal` & `RT` unsupported diagnostics reported; authored scene/material data round-trips) |

---

## 7. Reproducible Fixtures, Frozen Tolerance Protocol & M26 Handoff

M24 freezes three canonical scenes and automated comparison thresholds before executing `M24-E1`/`E2` scorecards:

1. **`M24_ProbeParityAndOctahedral.kitescene`:** Overlapping Box & Sphere dynamic/baked `ReflectionProbeComponent`s with `BlendDistance > 0`, parallax walls, roughness sweep `{0.04..1.0}` across Forward & Visibility routes, and a forced capture-failure/replacement sequence.
2. **`M24_LayeredDecalsAndMasks.kitescene`:** Stacked overlapping `DecalVolumeComponent`s (`SortPriority` ties, `ChannelMask` subsets, RNM normal blending, grazing angles), receiver `LayerComponent` / `DecalReceiverMask` exclusions, skeletal `space6` actor + opaque + cutout receivers, moving camera + moving/despawning decals across TAA/SSR history boundaries, tile overflow (`> 32` decals in one `16x16` tile), and packaged `KTPK` v2 export.
3. **`M24_IntegratedSceneUnification.kitescene`:** Combined scene exercising accepted M16 opaque, cutout, sheen, SSS, clearcoat/anisotropy, and refractive Material Graphs, M18 Canvas2D HUD (`rt://` overlay), M19 skeletal actors, M20 `Particle*` VFX, M21 Prefab Variants, M23 Visibility/Clustered Forward+, and M24 Probes + Decals across Editor, Material Studio Preview, Probe/Planar captures, loose Runtime, packaged `KTPK` v2 Runtime, and OpenGL 4.5.

### M26 Handoff Deliverables

Upon closure (`M24-E2`), M24 archives and hands off directly to [M26 Performance Profiling, Parity & Master Rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md):
- Frozen fixtures (`M24_*`), expected effective-route table, and `PSNR`/`SSIM`/VRAM/GPU-time tolerances.
- `docs/reviews/M24_OCTAHEDRAL_EVALUATION.md` (Cubemap vs Octahedral A/B measurement & promotion decision).
- `docs/reviews/M24_SCENE_RENDERING_SCORECARD.md` (D3D12, Vulkan, OpenGL, Debug/Release timings, VRAM commit/transient delta, `1,000`-frame soak).
- `docs/reviews/M24_CLOSURE_REPORT.md` (atomic leaf `C24-01.1`..`C24-09.3` traceability ledger & independent Codex acceptance).
