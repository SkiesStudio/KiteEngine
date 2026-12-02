# Milestone 24 — Advanced Scene Rendering Architecture

**Status** — Proposed architecture for the checkpoints in [PLAN.md](PLAN.md) (Phase `53`), aligned to post-M23 `main` (`787f8541`).
**Inputs:**
- [Accepted M14 render architecture](../MILESTONE_14_RENDER_ARCHITECTURE/ARCHITECTURE.md) and [M15 raster lighting, reflection probes, planar reflections, and surface contracts](../MILESTONE_15_LIGHTING_MATERIALS/ARCHITECTURE.md#7-reflection-architecture).
- [Accepted M16 Material Graph Studio (`MAT-A`..`MAT-E` at `6b189a10`)](../MILESTONE_16_RAY_TRACING/ARCHITECTURE.md#material-graph-studio). **M16 Hardware Ray Tracing (`RT-01`..`RT-09`) remains `DEFERRED` on `main`:** M24 enforces the shared receiver, decal, and secondary-hit material boundaries for both **RT Off + raster fallback** and future **RT-On** (`RT-08D`), while keeping live RT-On trace verification `DEFERRED (pending M16 RT)`.
- [Completed M17 Core Systems](../MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md) (`LayerComponent` 32-bit layer masks, `EntityStateComponent`, `CameraDirector`), [M18 Canvas2D](../MILESTONE_18_CANVAS2D/ARCHITECTURE.md) (`rt://` and screen-space overlay isolation), [M19 Animation](../MILESTONE_19_ANIMATION/ARCHITECTURE.md) (`space6` skeletal skinning), and [M20 VFX](../MILESTONE_20_VFX/ARCHITECTURE.md) (`FilterCaptureWorld` probe rules, `Particle*` Material Graph stage nodes, collision normal payloads).
- [Completed M21 Cooker & Prefab Variants](../MILESTONE_21_COOKER/ARCHITECTURE.md) (Level 0/3 `SceneComponentCodec`, `AssetKind::Prefab` variants, zero-disk `SceneTransactionHistory`, `CookGraphBuilder`, `ShaderPrewarmer`, `KTPK` v2 packaged Runtime).
- [Completed M22 Simulation Scale](../MILESTONE_22_SIMULATION_SCALE/ARCHITECTURE.md) (`SceneSpatialGrid`, `SceneTransformHistory`), [Completed M23 Geometry, Visibility & Clustered Forward+ (`186b52d9`)](../MILESTONE_23_GEOMETRY_VISIBILITY/ARCHITECTURE.md) ([Closure Report](../../reviews/M23_CLOSURE_REPORT.md)), and [**M28 Nanite Virtual Geometry**](../MILESTONE_28_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md) (`Phase 57`, scheduled ahead of M24: preserves M24's reserved `space4 t9..t15`, `t8, space8` `u_DecalCorrespondenceHash`, `u5..u6, space2` reflection UAVs, and `GPUInstanceData::ClusterAndReserved.w` ABI slots while splitting `VisBufferResolve.hlsl` into `VisMaterialEvaluate` + `VisDeferredLighting` so M24 integrates Octahedral Probes and Projected Decals once without rework on legacy M23 `VisBufferResolve.hlsl`).

---

## 1. Module Ownership, Boundary Discipline & Codebase Baseline

M24 integrates **reflection probe evaluation (`M24-01`)**, **projected decal volumes (`M24-02`)**, and **unified Material Graph & effective view route acceptance (`M24-03`)** strictly along the 6-level module rules established in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and frozen at M23 (`M23-A0` / `C23-00`).

### 1.1 Target layered ownership & concrete files

```mermaid
flowchart TB
    Products["Level 5 Applications: Editor / Runtime / UI / Cooker / Tests"]
    SceneRendering["Level 4 Scene Rendering (Engine/SceneRendering: RenderService, SceneExtraction, DecalBufferPass, ReflectionCapturePass, VisibilityBufferScenePass, Passes/*)"]
    Scene["Level 3 Scene Simulation (Engine/Scene: DecalVolumeComponent, ReflectionProbeComponent, SceneComponentCodecs, PrefabComposer, SceneTransactionHistory)"]
    MatCompiler["Level 2 Pure-CPU/DXC Compiler (Engine/MaterialGraphCompiler: MaterialGraphProgram, layout validation)"]
    Lower["Level 0-2 Foundations (Core/Types, RHI/RHIViewTargets, SceneData, Asset/MaterialGraphHLSL, Renderer/RenderWorld/ReflectionService/DecalData/GPUInstanceData/Policy)"]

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
| **`Engine/Core`** (`Level 0`) | `Types.hpp`: `ReflectionProbeStorageMode` (`Auto`, `Cubemap`, `Octahedral`), `DecalChannelMask` flags (`BaseColor`, `Normal`, `Roughness`), `DecalNormalBlendMode` (`ReorientedNormalMapping`, `LinearBlend`). | Any rendering, GPU, or scene headers. |
| **`Engine/RHI`** (`Level 1`) | `RHIViewTargets.cpp`: enable `RHITextureUsage::Storage` UAV support on `RHIViewTarget::ReflectionEnvironment` and `RHIViewTarget::ReflectionResponse` for `VisBufferResolve` writes; optional view-scoped `DecalCorrespondenceHash[2]` (`R32_UINT`) ping-pong storage helpers. | `Engine/Renderer`, `Engine/Scene`, `Engine/SceneRendering`, `<imgui.h>`. |
| **`Engine/Asset`** (`Level 2`) | `MaterialGraphHLSL.hpp`, `MaterialGraphHLSL.cpp`: own `ValidateDecalMaterialEligibility()` and pure-IR `ExtractDecalMaterialRecord()` (lowering flat PBR `Material` or restricted canonical `MaterialGraph` assets to `GPUBindlessMaterialRecord`), plus `MaterialGraphBindlessEligibility`. | `Engine/Renderer`, `Engine/RHI`, `Engine/Scene`, `Engine/SceneRendering`, `<imgui.h>`. |
| **`Engine/MaterialGraphCompiler`** (`Level 2`) | `MaterialGraphProgram.hpp`, `MaterialGraphLayout.cpp`: `space4`/`space9` layout validation (`ValidateBindlessLayout` / `BuildLayout`) and prewarm compile descriptors across opaque, cutout, refractive, and M20 `Particle*` graphs. | `Engine/Scene`, `Engine/SceneRendering`, `RHIDevice::Init`, `<imgui.h>`. |
| **`Engine/Renderer`** (`Level 2`) | `RenderWorld.hpp` (`RenderDecalVolume`, `RenderReflectionProbe::StorageMode`, `RenderMeshInstance::DecalReceiverMask`, `RenderSkinInstance::DecalReceiverMask`); `GPUInstanceData.hpp` (pack `DecalReceiverMask` into unused `ClusterAndReserved.w` / `Reserved1`, preserving 256B ABI); `MaterialSurfaceShader.cpp` (extend `space4Names[]` whitelist `t0..t8` -> `t0..t15`); `Engine/Renderer/CMakeLists.txt` (inline `DecalCommon.hlsli` into `MaterialSurfaceSource.hpp`); `ReflectionService.hpp` (`OctahedralPrefilterStats`, per-probe `EffectiveStorageMode`, `ResidentBytes`, `FallbackReason`); new `DecalData.hpp` (byte-locked `GPUDecalVolume`, `DecalPassConstants`, `kMaxDecalsPerView = 256`, `kMaxDecalsPerTile = 32`); `GeometryVisibilityPolicy.hpp` (`EffectiveProbeStorageMode`, `EffectiveDecalRoute`, `M24GraphContract` pass-order & space4 validation); `RenderBackendPolicy.hpp` (`BackendFeature::{ProjectedDecals, OctahedralProbes}`); `RenderDiagnostics.hpp`; `SceneRenderSettings.hpp` (`EnableDecals`, `ProbeStorageMode`, `MaxDecalsPerView`). | `Engine/Scene`, `Engine/SceneRendering`, `Engine/Asset`, `<imgui.h>`. |
| **`Engine/Scene`** (`Level 3`) | `LightingComponents.hpp` (`ReflectionProbeComponent::StorageMode` defaulting to `Auto` following `SceneRenderSettings::ProbeStorageMode`, `ProbeShape`); new `DecalComponents.hpp` (`DecalVolumeComponent`); `Components.hpp` (`MeshInstance3D` / `MeshComponent` `ReceiveDecals`, `DecalReceiverMask`); `AnimationComponents.hpp` (`SkeletalMeshComponent` `ReceiveDecals`, `DecalReceiverMask`); `SceneComponentCodecs.cpp` (Level 0/3 codecs for `DecalVolumeComponent` & probe storage metadata); `PrefabComposer` / `SceneTransactionHistory` (zero-disk prefab delta & Undo/Redo); `DecalProjectionHelper` (pure-CPU M20 collision-normal orientation helper). | `Engine/SceneRendering`, `Engine/PhysicsDebug`, GPU/RHI headers, `<imgui.h>`. |
| **`Engine/SceneRendering`** (`Level 4`) | `SceneExtraction.cpp` (extract sorted/culled `RenderDecalVolume` & `DecalReceiverMask` alongside `RenderReflectionProbe`); `Passes/ReflectionCapturePass.*`, `Passes/CaptureCoordinator.*` (`CaptureViewStateGuard` saving/restoring view-local decal targets, `CachedWorldMeshStamps` hashing `world.Decals`), `Passes/EnvironmentCoordinator.*`, `OctahedralPrefilter.hlsl` (derived POT octahedral mip generation, 1-texel border gutter, atomic generation swap, Cubemap fallback); new `Passes/DecalBufferPass.*` (`DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl`); `VisibilityBufferPass.cpp` & `VisBufferResolve.hlsl` (real `EnvironmentCoordinator` probe/GTAO/DDGI SRVs + `t9..t15` + `u_DecalCorrespondenceHash` `t8, space8` + `out_ReflectionEnvironment`/`out_ReflectionResponse` `u5..u6, space2`); `Passes/SceneDrawListBuilder.cpp` & `Passes/VFXTranslucentPass.cpp` (`address.RegisterSpace == 4` switch for `t9..t15`); `Passes/ForwardOpaquePass.cpp` (`space4` 4-range expansion, `ForwardOcclusionDescriptorSet` & `DDGICaptureOcclusionSet`, `DepthFunc::Equal`/`DepthWrite::Off` variant); `Passes/VisibilityBufferScenePass.*`, `Passes/GeometrySurfacePass.*` (`Velocity.hlsl` `space2` curr/prev decal hash invalidation, `SurfaceNormalStage` post-decal normal parity skipping `HandledByVisibilityBuffer`), `Passes/PostProcessPass.*` (`TAA.hlsl` rejection via `PreviousDepth = -1.0`), `RHISceneRendererPasses.cpp` (`RenderTransientGraph` aliasing for Stage 1/2 decal targets, zero-decal bypass, unified `GTAO`/Pre-Opaque/`VisBuffer`/`Decal` ordering, lifting `!useSSS` global VisBuffer disable, wiring `Auto` `HasAdmittedMeshletProducts` to real `UnifiedGeometryArena` meshlet admission); `Engine/SceneRendering/CMakeLists.txt` (inline `DecalCommon.hlsli` into `NativeForwardSource.hpp` & `VisBufferResolveSource.hpp`); `SceneRenderBridge` (OpenGL 4.5 compatibility diagnostics). | Direct `Editor`/`UI` includes; preserves `m14_boundary_rules` (`RenderService` / `SceneViewDispatcher` remain sole product entry points). |
| **`Engine/Cooker`** (`Level 5`) | `CookGraphBuilder.cpp` (inspects `DecalVolumeComponent` via `SceneDataDocument` in `Engine/SceneData`, emitting `CookTargetKind::Material` dependency edges & missing/unsupported decal material lints); `ShaderPrewarmer.cpp` (DXIL/SPIR-V prewarming for `OctahedralPrefilter.hlsl`, `DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl`, and expanding `#include "DecalCommon.hlsli"` for inline `ForwardPBR`/`MaterialSurface`/`VisBufferResolve` sources). | `Engine/Scene`, `Engine/SceneRendering`, `RHIDevice::Init`, `<imgui.h>`. |
| **`Engine/UI` & `Editor`** (`Level 5`) | `EntityInspector.cpp` (`DecalVolumeComponent` Inspector, missing/incompatible material warnings, `ReflectionProbeComponent` `StorageMode` + active storage mode/VRAM/fallback readout); `SceneHierarchyPanel.cpp` (Create -> Effects/Rendering -> Decal Volume); `EditorLayer.cpp` (3D wireframe decal box + `-Z` projection arrow gizmo); `MaterialGraphStudioPanel.cpp` & `AssetPreviewPanel.cpp` (effective route, decal eligibility, and downgraded-feature diagnostics). | `RHISceneRenderer.hpp` / `SceneRenderer.hpp` (`m14_boundary_rules`). |

### 1.2 Baseline on `main` (`787f8541`) vs M24 delta

| Domain | Already Landed on `main` (`787f8541`) | Required M24 Additions |
| :--- | :--- | :--- |
| **Reflection Probes** | `ReflectionProbeComponent` (Box/Sphere, extents, radius, blend distance, parallax, `CaptureMode`), `ReflectionService` (`MaxActiveReflectionProbes = 4`, CPU/HLSL parity), `CaptureCoordinator` domain-stamp invalidation & LRU cache budget (`64 MiB`), `ReflectionCapturePass` (`CubemapCapture.hlsl`, `CubemapPrefilter.hlsl`), `ReflectionProbeCommon.hlsli` (`b6, space0` + `t2..t5, space4`), `FilterCaptureWorld`, and `Environment`/`Response` MRT outputs on `ForwardPBR`/`MaterialSurface`. *(Gaps on `main`: `VisibilityBufferPass.cpp` binds `pref`/`white` placeholders to `space4`; `VisBufferResolve.hlsl` omits `Environment`/`Response` UAVs; `RHIViewTargets.cpp` lacks `Storage` UAV usage on `ReflectionEnvironment`/`ReflectionResponse`; `VisBufferBinning.hlsl` uses `u5..u7, space2` and skips empty tiles.)* | Wire real `EnvironmentCoordinator` probe/GTAO/DDGI SRVs into `VisibilityBufferPass.cpp`, enable `RHITextureUsage::Storage` on `ReflectionEnvironment`/`ReflectionResponse` in `RHIViewTargets.cpp`, add optional `out_ReflectionEnvironment` (`u5, space2`) + `out_ReflectionResponse` (`u6, space2`) in `VisBufferResolve.hlsl` (coordinating empty-tile clears with `VisBufferBinning` / `ForwardOpaquePass`), publish post-decal shading normals to `SSRPass`/`PlanarReflectionPass`, add derived **POT Octahedral** `Texture2D` storage (`OctahedralPrefilter.hlsl`, 1-texel mirrored border gutter per mip, `t9..t12, space4`, manual 2-tap trilinear sampling) for dynamic & static probes, and execute frozen D3D12/Vulkan A/B evaluation (`M24-01`). |
| **Projected Decals** | **Zero decal subsystem exists** across `Engine/` & `Editor/`. `M23` publishes `SceneDepth`, `ReceiverNormal`, `ReceiverMaterial`, `ReceiverMotionValidity`, `CorrespondenceID` (`R32_UINT`), and `ObjectID` picking, while `TAA.hlsl` currently validates history via `Velocity` + `PreviousSurfaceDepth` (`MatchesHistoryDepth`) without reading `CorrespondenceID`. | Deliver pure-CPU `DecalVolumeComponent`, `ReceiveDecals`/`DecalReceiverMask` (`GPUInstanceData::ClusterAndReserved.w`), codecs/prefabs/undo/cooker linting, Editor Inspector/Hierarchy/Gizmo, M20 collision-normal helper, `DecalData.hpp`, zero-decal-bypassed Stage 1 pre-opaque `Depth + ReceiverGeometricNormal + ReceiverLayerMask` prepass (`RenderTransientGraph`-aliased, preserving post-decal `m_OpaqueSceneNormal`), **`DecalBufferPass`** (`16x16` tile culling + DBuffer compute projection into `t13..t15, space4` using `space9` bindless), unified `ApplyDecalDBuffer` in `ForwardPBR`, `MaterialSurface`, and `VisBufferResolve`, and per-view ping-pong `DecalCorrespondenceHash[2]` invalidating `Velocity`/`TAA` + `VisBufferResolve` (`M24-02`). |
| **Material Graphs & Route Unification** | M16 `MAT-E` opaque, cutout, sheen, SSS, clearcoat/anisotropy, and refractive graphs; M20 `Particle*` stage nodes; M23 `ResolveEffectiveViewRoute`, `space9` `RHIBindlessRegistry`, `space3` Clustered Forward+, and `SkinningRoutePolicy` (`space6` Forward+ shared depth). *(Gaps on `main`: `VisibilityBufferScenePass` skips all `MaterialGraph` items (`isSupportedBindlessGraph = false`), so all MaterialGraphs run in `ForwardOpaquePass` sharing `SceneDepth`; `!useSSS` globally disables `VisibilityBuffer`; `Auto` hardcodes `HasAdmittedMeshletProducts` to explicit Visibility enum modes.)* | Extend `ResolveEffectiveViewRoute` with `EffectiveProbeStorageMode` and `EffectiveDecalRoute`; lift `!useSSS` global VisBuffer disable so SSS renders in `ForwardOpaquePass` while non-SSS built-in opaques keep `Visibility*`; wire `Auto` `HasAdmittedMeshletProducts` to real `UnifiedGeometryArena` meshlet admission; explicitly validate MaterialGraphs on `ForwardOpaquePass` (`MaterialSurface.hlsl` + `BindlessSpace9`/`FixedSlotSpace1`), Studio Preview, sub-captures, downgrades, OpenGL 4.5, resize, and device reset (`M24-03`). |
| **Cooker & Packaging** | `CookGraphBuilder` tracks `MaterialComponent` and `ReflectionProbeComponent` (`KTPK` v2, `KTDC` v3, `ShaderPrewarmer`). | Add `DecalVolumeComponent` material edge + diagnostic linting (`SceneDataDocument`), prewarm all M24 compute/inline/surface shaders (`DecalCommon.hlsli`) into `.kiteshader`, and verify loose vs packaged `KTPK` v2 parity (`M24-02`, `M24-03`). |

---

## 2. D3D12 64-DWORD Root Signature & `space0`..`space9` ABI Extension

M23 locks the engine-wide register space map `space0`..`space9` under D3D12's **64-DWORD Root Signature** ceiling (currently max **`56/64`** DWORDs on indirect `ForwardOpaquePass`, **`54/64`** on non-indirect skinned, and a **7-Descriptor-Set** limit enforced in `MaterialGraphLayout.cpp:227`). On `main`, `ForwardOpaquePass` splits `space4` into 4 ranges (`t0..t1`, `t2..t5`, `t6`, `t7..t8`). M24 adds **`0` Root Signature DWORDs** and **`0` Descriptor Sets** on `ForwardPBR`, `MaterialSurface`, and `VisBufferResolve` by expanding `space4` (`SecondaryGIAndProbes`) from `t0..t8` to **`t0..t15`** (`nri::DescriptorRangeBits::PARTIALLY_BOUND` float-only SRVs) across `ForwardOpaquePass.cpp`, `VisibilityBufferPass.cpp`, `MaterialSurfaceShader.cpp`, `SceneDrawListBuilder.cpp`, and `VFXTranslucentPass.cpp`.

All three DBuffer targets (`t13..t15`) and Stage 1 `ReceiverGeometricNormal` + `ReceiverLayerMask` targets are view-local and short-lived (`Stage 1 -> Stage 3`), so `RHISceneRendererPasses.cpp` aliases them in **`RenderTransientGraph`** against post-opaque `SSS`/`SSR`/`Bloom`/`FXAA` intermediates whenever transient intermediates are active.

| Register (`space4`) | Resource Name, Type & Format | Owner / Producer | Fallback When Inactive or Downgraded |
| :--- | :--- | :--- | :--- |
| `t0` | `u_ForwardOcclusion` (`Texture2D<float2>`) | `GTAOPass` (M15/M23) | 1x1 `(1.0, 1.0)` white |
| `t1` | `u_ForwardOcclusionDepth` (`Texture2D<float>`) | `GTAOPass` (M15/M23) | 1x1 `1.0` |
| `t2..t5` | `u_ReflectionProbeCube0..3` (`TextureCube<float4>`) | `CaptureCoordinator` / `EnvironmentCoordinator` | 1x1 black `TextureCube` |
| `t6` | `u_AreaLightLTC` (`Texture2D<float4>`) | `EnvironmentCoordinator` (M15) | 1x1 identity LUT |
| `t7..t8` | `u_DDGIIrradiance`, `u_DDGIDistance` (`Texture2D<float4>`) | `DDGIPass` (M15) | 1x1 black |
| **`t9..t12`** *(New)* | **`u_ReflectionProbeOct0..3`** (`Texture2D<float4>`, `RGBA16_SFLOAT`) | `CaptureCoordinator` / `EnvironmentCoordinator` (`OctahedralPrefilter`, `M24-01`) | 1x1 black `Texture2D` (when slot uses `Cubemap` or is empty) |
| **`t13`** *(New)* | **`u_DecalDBufferAlbedo`** (`Texture2D<float4>`, **`RGBA16_SFLOAT`**) | `DecalBufferPass` (`M24-02`) — `rgb` premultiplied linear albedo, `a` accumulated albedo blend opacity | 1x1 `(0, 0, 0, 0)` |
| **`t14`** *(New)* | **`u_DecalDBufferNormal`** (`Texture2D<float4>`, **`RGBA16_SFLOAT`**) | `DecalBufferPass` (`M24-02`) — `rgb` accumulated decal WS normal (pre-blend), `a` normal opacity | 1x1 `(0, 0, 0, 0)` |
| **`t15`** *(New)* | **`u_DecalDBufferRoughness`** (`Texture2D<float4>`, **`RGBA8_UNORM`**) | `DecalBufferPass` (`M24-02`) — `r` premultiplied target roughness, `g` roughness opacity, `b` normal-blend replace weight (`0 = RNM`, `1 = LinearBlend`), `a` total decal coverage | 1x1 `(0, 0, 0, 0)` |

### 2.1 Integer Correspondence, `space2`/`space8` Slots & Standalone Compute Layouts

1. **`u_DecalCorrespondenceHash` (`Texture2D<uint>`, `R32_UINT`) Placed Outside `space4`:** Because `ForwardPBR` and `MaterialSurface` never consume temporal correspondence IDs directly, keeping `R32_UINT` out of `space4` prevents Forward passes from binding uint SRVs into float ranges:
   - `VisBufferResolve.hlsl` binds `u_DecalCorrespondenceHash` at **`t8, space8`** by adding a 3rd descriptor range (`TEXTURE`, `1` descriptor at `t8`) to `ResolveSpace8Set` in `VisibilityBufferPass.cpp` (`0` new Root DWORDs; `t3..t7, space8` remain occupied by `g_GeometryArena`..`g_BinTelemetrySRV`).
   - `VisBufferResolve.hlsl` extends `s2Ranges[0]` from `u0..u4` to `u0..u6`, adding optional UAV outputs **`out_ReflectionEnvironment` (`u5, space2`)** and **`out_ReflectionResponse` (`u6, space2`)** (requires `RHITextureUsage::Storage` in `RHIViewTargets.cpp`; uses `ReadWrite` UAV preservation when `ForwardOpaquePass` owns pixels; coordinates empty-tile clearing with `VisBufferBinning.hlsl`, which keeps `u5..u7` in its separate `m_BinningLayout`).
   - `Velocity.hlsl` (`GeometrySurfacePass::MotionVectorsStage`) adds a pass-local **`space2`** descriptor set binding `u_CurrDecalCorrespondenceHash` (`t0, space2`) and `u_PrevDecalCorrespondenceHash` (`t1, space2`) from a persistent per-view ping-pong `R32_UINT` pair (`1` Root DWORD, well below 64). On mismatch across reprojected `prevUV`, `Velocity.hlsl` emits `PreviousDepth = -1.0` so `TAA.hlsl` (`MatchesHistoryDepth`) immediately rejects stale history across both Forward+ and Visibility routes.
2. **`ReflectionProbeGPUData::PrefilterInfo` (`b6, space0` in `ReflectionProbeCommon.hlsli`):** Existing `float4` reserves `zw` (`x: maxLod, y: ready, zw: reserved`). M24 assigns **`z = storageMode`** (`0.0 = Cubemap`, `1.0 = Octahedral`) and **`w = octMip0FullSize`** (Power-of-Two full mip-0 dimension in texels, e.g. `256.0` or `128.0`; `0.0` when `Cubemap`), keeping `ReflectionProbeBuffer` byte-identical in size (`512B`, `0` extra CBV DWORDs).
3. **`DecalBufferPass` Compute Layouts (`DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl`):**
   - `DecalTileCullCS.hlsl`: `space0` (`b0` `DecalPassConstants` + `s0` linear clamp), `space2` (`t0` `SceneDepth` SRV, `t1` `GPUDecalVolume` `StructuredBuffer` SRV, `u0` `TileDecalCounts`, `u1` `TileDecalIndices`, `u2` `DecalOverflowTelemetry` UAVs). Total cost `< 16` Root DWORDs.
   - `DecalProjectCS.hlsl`: `space0` (`b0` `DecalPassConstants`, static samplers `s0..s3`), `space2` (`t0` `SceneDepth`, `t1` `ReceiverGeometricNormal`, `t2` `ReceiverLayerMask`, `t3` `GPUDecalVolume`, `t4` `TileDecalCounts`, `t5` `TileDecalIndices`, `u0..u2` `DecalDBufferAlbedo/Normal/Roughness` + `u3` `CurrDecalCorrespondenceHash` UAVs), and **`space9`** `RHIBindlessRegistry`. Total cost `<= 32` Root DWORDs, validated by `ValidateM23PipelineRootSignature` / `M24GraphContract`. When `BindlessTier == 0` (e.g. legacy/forced non-bindless Tier-0), `EffectiveDecalRoute` selects `FallbackBaseSurface` with explicit diagnostic `"decal_requires_bindless_space9_tier1"` instead of adding a multi-dispatch `space1` loop.
4. **`OctahedralPrefilter.hlsl` Compute Layout:** Mirrors `CubemapPrefilter.hlsl` (`space0` `b0` `PrefilterConstants`, `space1` `t0` source `TextureCube` + `s0` sampler, `space2` `u0` `RWTexture2D<float4>` destination mip).

---

## 3. Reflection Probe Integration & Octahedral Evaluation (`M24-01`)

### 3.1 Unified Forward & Visibility Indirect-Specular Integration

1. **Shared Probe Selection, Wiring & Weighting:** `SceneExtraction` collects `ReflectionProbeComponent` entities into `RenderWorld::ReflectionProbes`. `ReflectionService::PrepareView()` selects up to `MaxActiveReflectionProbes = 4` probes by influence coverage (`Box` / `Sphere` oriented bounds, `BlendDistance`), normalizes weights, and fills `ReflectionProbeBuffer` (`b6, space0`). `VisibilityBufferPass` (`VisResolveDispatchInputs`) replaces its `pref`/`white` placeholders in `space4SRVs` with real `EnvironmentCoordinator` probe SRVs (plus active GTAO & DDGI SRVs), so identical probe buffers and textures feed:
   - `VisBufferResolve.hlsl` (Generic, Wave Fast Path, and Tiled Material Binning families),
   - `ForwardPBR.hlsl` (CPU Forward, `GPUCulledIndexedIndirectLOD`, and Skeletal `space6` Forward+),
   - `MaterialSurface.hlsl` (`MaterialGraph` fixed-slot `space1` and `space9` bindless).
2. **Visibility Indirect-Specular & SSR/Planar Parity:** `VisBufferResolve` evaluates the exact `EvaluateMultiProbeBlendHLSL()` / `ApplyProbeParallaxHLSL()` kernel from `ReflectionProbeCommon.hlsli` as `ForwardPBR`. When SSR or Planar Reflections are active on a Visibility view (`RHIViewTarget::ReflectionEnvironment` and `RHIViewTarget::ReflectionResponse` created with `RHITextureUsage::Storage` in `RHIViewTargets.cpp`), `VisBufferResolve` writes `out_ReflectionEnvironment` (`u5, space2`) and `out_ReflectionResponse` (`u6, space2`)—preserving `ForwardOpaquePass`-owned pixels via `ReadWrite` UAV access and clearing empty background tiles cleanly alongside `VisBufferBinning`—while publishing post-decal shading normals (`m_OpaqueSceneNormal` / `ReceiverNormal`) so `ScreenSpaceReflectionPass` and `PlanarReflectionPass` replace only the local specular lobe along M16's confidence chain (**RT [deferred] -> Planar -> SSR -> Local Probe -> Sky IBL -> Neutral Ambient**) without CPU re-rasterizing `HandledByVisibilityBuffer` meshes or double-counting probe radiance.
3. **Capture Policy, Re-Entry & Failure Resilience:**
   - Probe captures enforce M20 `FilterCaptureWorld` exclusions (`IncludeTransparent`, `IncludeParticles = false`, `IncludeEditorOverlays = false`), `CaptureMode` (`Automatic` vs `Manual`), and existing re-entry guards (`CaptureCoordinator::IsCaptureFeedbackTexture`, `FillCaptureFeedbackHandles`) so a probe capture never samples itself.
   - `CaptureCoordinator` retains the last complete generation (`HasGeneration = true`) across `Stale` or `Failed` replacement captures, bounds resident cache bytes via `ReflectionCaptureCacheBudgetBytes` LRU eviction, hashes `world.Decals` inside `CachedWorldMeshStamps` so decal edits invalidate dynamic probes, and ensures `ReflectionProbeComponent` (including optional `StorageMode`) round-trips identically through `.kitescene`, M21 `AssetKind::Prefab` variants, `SceneTransactionHistory` Undo/Redo, and `KTPK` v2 packaged Runtime.

### 3.2 Power-of-Two Derived Octahedral Storage & Two-Tap Trilinear Sampling

Storage precedence is governed by `SceneRenderSettings::ProbeStorageMode` globally (`Cubemap` forces cubemap fallback/A-B parity across all probes; `Octahedral` enables derived octahedral storage when `BackendFeature::OctahedralProbes` is supported unless a probe's `ReflectionProbeComponent::StorageMode` explicitly pins `Cubemap`). Both dynamic probe captures (`CaptureCoordinator`) and authored static cubemaps (`CubemapPath` via `EnvironmentCoordinator` / `RHIEnvironment`) share the same derived octahedral conversion and caching pipeline:

1. **Strictly Power-of-Two (POT) Derived Product Pipeline:** `CaptureCoordinator` (dynamic) and `EnvironmentCoordinator` (static `CubemapPath`) produce/load the source cubemap (`Cubemap` remains canonical source & fallback) and convert into a **POT `Texture2D<float4>` (`RGBA16_SFLOAT`)** via **`OctahedralPrefilter.hlsl`** using a fixed **`Cube N -> Oct 2*N`** angular mapping:
   - Dynamic capture default `Cube 128` -> `Oct 256x256`; static `RHIEnvironment` prefilter default `Cube 64` -> `Oct 128x128` (`33.3%` texel reduction per mip level with standard POT mip alignment, avoiding non-POT padding bloat).
   - **Per-mip 1-texel mirrored border gutter:** Each mip `k` (`size_k = max(4, floor(octMip0FullSize / 2^k))`) reserves a 1-texel mirrored/wrapped octahedral border gutter populated by `FillOctahedralBorderCS` after filtering the inner `(size_k - 2) x (size_k - 2)` texels. `MipCount` is capped so the coarsest mip is **`>= 4x4`** (`>= 2x2` inner texels + 1-texel border).
   - **GGX Roughness Prefiltering & Two-Tap Manual Trilinear Sampling:** `PrefilterOctahedralMipCS` shares `CubemapPrefilter.hlsl`'s `Hammersley` / `ImportanceSampleGGX` / `DistributionGGX` kernel and mip-to-roughness mapping, writing sanitized HDR (`[0, 65000]`). Because `(size_k - 2) / size_k` shrinks at coarser mips, `SampleReflectionProbeSlot()` computes `lod0 = floor(lod)` and `lod1 = min(lod0 + 1.0, maxLod)`, remaps `octUV` independently per mip via `uv_k = (octUV * (size_k - 2.0) + 1.0) / size_k` from `PrefilterInfo.w` (`octMip0FullSize`), executes two bilinear `SampleLevel` taps (`lod0`, `lod1`), and blends via `lerp(..., frac(lod))`—eliminating cross-mip border bleeding completely.
2. **Atomic Generation & Fallback Contract:**
   - Publish a derived octahedral `RHIResourceHandle` only after **all** mip levels and border gutters finish filtering without error (`ActiveGenerationID` increments atomically).
   - If octahedral allocation, shader init, or prefiltering fails (or `Cubemap` is selected), keep `PrefilterInfo.z = 0.0` so `SampleReflectionProbeSlot()` seamlessly samples `u_ReflectionProbeCube0..3` (`t2..t5, space4`) while recording the per-probe reason in `DynamicReflectionProbeStatus::LastDiagnostic` and `RenderFrameDiagnostics`.
   - During probe replacement or invalidation, keep binding the previous complete octahedral (or cubemap) generation until the replacement generation passes readiness checks.

### 3.3 Frozen Promotion Gate Criteria (`M24-01`)

Before running the D3D12/Vulkan evaluation (`M24-B2.2`), freeze these quantitative gates (recorded in `docs/reviews/M24_OCTAHEDRAL_EVALUATION.md`):

| Metric | Frozen Promotion Gate (D3D12 & Vulkan, Debug & Release) |
| :--- | :--- |
| **Visual & Seam Parity** | Across roughness sweep `{0.04, 0.15, 0.35, 0.65, 1.0}`, Box/Sphere parallax, and overlapping probe blends: **`PSNR >= 42.0 dB`** vs M15 cubemap reference and **max octahedral seam/corner discontinuity `<= 0.015`** relative linear HDR error. |
| **Minimum Resident VRAM Saving** | **`>= 25%` resident VRAM reduction** per cached probe generation compared to equivalent `TextureCube` mip chain (`6 * N * N` vs POT `(2N) * (2N)` bordered `Texture2D` mip chain, ~33.3% theoretical texel savings). |
| **Conversion & Sampling Cost** | Octahedral conversion + mip prefilter GPU time **`<= +15%`** vs `CubemapPrefilter.hlsl`; fullscreen `1080p` indirect-specular sampling delta **`<= +0.10 ms`** measured across a fixed-camera median-of-N frame run **plus** an isolated probe-sampling microbenchmark (preventing M23's unoptimized `10.96–19.80 ms` `VisBufferResolve` variance from masking the delta). |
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
| `MaterialAssetPath` / `MaterialAssetUUID` | `std::string` / `UUID = 0` | Stable reference to an `AssetKind::Material` asset: either a **flat PBR `Material`** or a **restricted canonical `MaterialGraph` lowerable to `GPUBindlessMaterialRecord`** (`ExtractDecalMaterialRecord()` in `Engine/Asset/MaterialGraphHLSL.*` supporting constant/parameter/direct-`TextureSample2D`/tint-multiply wiring for `BaseColor`, `Normal`, `Roughness`, and `Opacity = BaseColor.a * AlbedoTex.a * decal.Opacity`). Procedural/UV-math/custom-node/refraction/particle graphs fail `ValidateDecalMaterialEligibility()` with Inspector/Cooker diagnostics and fall back to the base surface. |
| `ReceiverLayerMask` | `uint32_t = 0xFFFFFFFFu` | Bitwise AND against receiver's M17 `LayerComponent` bit (`1u << layer`) AND per-mesh `MeshInstance3D::DecalReceiverMask` (`Components.hpp`) / `SkeletalMeshComponent::DecalReceiverMask` (`AnimationComponents.hpp`, `ReceiveDecals = true` default; packed into `GPUInstanceData::ClusterAndReserved.w` for Visibility instances). |
| `SortPriority` | `int32_t = 0` | Ascending order (smaller draws first; larger composites over smaller). Deterministic tie-breaker: `(StableUUID, EntityID)`. |
| `Opacity` | `float = 1.0f` | Master decal opacity `[0, 1]` multiplied by material alpha/opacity (`BaseColor.a * AlbedoTex.a`). |
| `AngleFadeStartCos` / `AngleFadeEndCos` | `float = 0.25f` / `0.05f` | Smooth cosine fade against `abs(dot(receiverGeomNormal, decalForwardWS))` preventing severe grazing-angle texture stretching. |
| `ChannelMask` | `DecalChannelMask = All` | Independent enable bits for `BaseColor`, `Normal`, and `Roughness`. |
| `NormalBlendMode` | `DecalNormalBlendMode = ReorientedNormalMapping` | Blends decal tangent-space normal with receiver surface normal (`ReorientedNormalMapping` default or `LinearBlend` override). |

- **Editor Tooling & M20 Collision Helper:** `EntityInspector` renders `DecalVolumeComponent` controls + live missing/unsupported material diagnostics; `SceneHierarchyPanel` adds a `Decal Volume` creation action; `EditorLayer` draws a 3D wireframe box + `-Z` projection direction arrow gizmo integrated with `SceneTransactionHistory` Undo/Redo. `DecalProjectionHelper::OrientToSurfaceHit(hitPos, hitNormal, halfExtents)` aligns a decal OBB cleanly along M20 collision normal payloads.
- **Cooker & Packaging:** `CookGraphBuilder` inspects `DecalVolumeComponent` inside `.kitescene` and `.kiteasset` Prefab Variants via `SceneDataDocument` (`Engine/SceneData`, zero `Engine/Scene` dependency), emitting `CookTargetKind::Material` dependency edges (and transitive `.kitetex` textures), flagging missing/broken material refs or unsupported graphs during `KiteCooker` linting, and packaging everything into `KTPK` v2.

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
  - `BoundsMaxAndMaterialIdx` (`glm::vec4`, 16B): world-space AABB `xyz` + `uint32_t BindlessMaterialIndex` (`0xFFFFFFFF` if missing/ineligible).
  - `Params` (`glm::uvec4`, 16B): `x` = `ChannelMask | (NormalBlendMode << 8) | (MaterialFlags << 16)`, `y` = `MaterialGeneration`, `z` = `SortPriorityBitPreserving`, `w` = `StableCorrespondenceSeed` (`EntityID ^ StableUUID`).
- **Per-View Sorting, Culling & Overflow Policy:**
  1. `SceneExtraction` collects active decals inside the view frustum whose `Material` is resolved, retains the highest-priority `kMaxDecalsPerView` (`256`) valid layers if exceeded (preserving top-most visible layers over buried decals), sorts retained entries in ascending `(SortPriority, StableUUID, EntityID)` order, and records omitted count.
  2. `DecalTileCullCS.hlsl` builds `16x16` screen-tile frusta + conservative `SceneDepth` `[minZ, maxZ]` bounds, tests OBBs against each tile, caps each tile at `kMaxDecalsPerTile = 32` (retaining highest-priority valid layers on tile overflow), and writes `TileDecalCounts` / `TileDecalIndices` plus atomic overflow telemetry (`ViewOmittedCount`, `TileOverflowCount`) reported in `RenderFrameDiagnostics::Decals`. Zero out-of-bounds descriptor or buffer writes can occur.

### 4.3 Unified View-Local DBuffer Composition & Temporal History Validity

To guarantee **identical decal output across Visibility Buffer and Forward+ (including Skeletal `space6`, Cutout, and MaterialGraph)** without duplicating decal loops per material shader, without breaking `GTAO`/`SSR` normal expectations, and without zero-decal overhead:

1. **Zero-Decal Bypass & Mandatory Stage 1 Pre-Opaque Preparation (`ReceiverGeometricNormal` + `ReceiverLayerMask`):**
   - **Zero-Decal Bypass:** Whenever `activeViewDecals.empty()` (even if `EffectiveDecalRoute == NativeDBuffer`), skip Stage 1 Pre-Opaque Prepass and Stage 2 `DecalBufferPass` completely, binding 1x1 neutral zero fallbacks to `t13..t15, space4` (and clearing `CurrDecalCorrespondenceHash` to `0u` for one frame on `> 0 -> 0` transitions so removing the last decal invalidates TAA cleanly).
   - **Separate Geometric Normal from Post-Decal Shading Normal:** Do **not** overwrite normal-mapped `m_OpaqueSceneNormal` (`SurfaceNormal.hlsl`) with geometric normals. Stage 1 writes **`ReceiverGeometricNormal` (`RGBA16_SFLOAT`, `RTV + UAV`)** and **`ReceiverLayerMask` (`R32_UINT`, `RTV + UAV`)** into `RenderTransientGraph`-aliased targets, keeping `m_OpaqueSceneNormal` strictly as the post-decal shading normal consumed by `SSRPass` and `PlanarReflectionPass`.
   - **Full Pre-Opaque Coverage & Unified `GTAO` Ordering:** Whenever `EffectiveDecalRoute == NativeDBuffer && !activeViewDecals.empty()`:
     - **Pure Forward routes (`CPUForward` / `GPUCulledIndexedIndirectLOD`):** Run a dedicated pre-opaque `Depth + ReceiverGeometricNormal + ReceiverLayerMask` prepass covering **all** Forward opaque/cutout draws that transition to `DepthFunc::Equal` / `DepthWrite::Off` (`CPUForward`, `GPUCulledIndexedIndirectLOD` via `VSMainIndirectArena`, Skeletal `space6`, `Cutout` MaterialGraphs evaluating opacity mask/`clip`, and `BindlessMaterialGraph` draws).
     - **Hybrid Visibility routes (`VisibilityTaskMesh` / `VisibilityIndexedIndirect`):** First `VisBufferPhase2Raster` writes static opaque `VisBuffer` + `SceneDepth`; next the pre-opaque depth/geom-normal/mask prepass runs for all Forward-routed opaque, Cutout, `MaterialGraph`, and Skeletal `space6` draws (`DepthTest` against `VisBuffer` depth so nearer Forward/Skeletal pixels overwrite ownership cleanly), and a lightweight compute helper fills `ReceiverGeometricNormal` and `ReceiverLayerMask` for `VisBuffer`-owned pixels from `VisBuffer` + `GPUInstanceData` (`ClusterAndReserved.w`). Subsequent `ForwardOpaquePass` draws run with `DepthFunc::Equal` / `DepthWrite::Off` reading the completed DBuffer.
     - **Unified `GTAO` Ordering:** When both `GTAO` and active decals are enabled, execute `GTAOPass` strictly **after** Stage 1 publishes final `SceneDepth` and `ReceiverGeometricNormal` (eliminating the pre-`VisBuffer` `OpaqueSceneDepth` ordering cycle).
     - **Post-Decal Shading Normals:** `VisBufferResolve` writes post-decal shading normal to `ReceiverNormal` (shared with `SSR`/`Planar` without CPU re-rasterizing `HandledByVisibilityBuffer` meshes), while `SurfaceNormalStage` skips `HandledByVisibilityBuffer` items and updates `m_OpaqueSceneNormal` with post-decal shading normals for Forward/Skeletal items.
2. **`DecalBufferPass` (`DecalTileCullCS` -> `DecalProjectCS`, `BindlessTier >= 1`):**
   - Runs **once per eligible single-sample view** (including eligible probe/planar sub-captures) strictly **after** Stage 1 and **before** `ForwardOpaquePass` shading and `VisBufferResolve`.
   - Reconstructs world position from `SceneDepth`, skips sky (`ReceiverLayerMask == 0`), loops sorted tile decals in ascending order (`0..min(count, 32)-1`), transforms `worldPos` by `WorldToLocal`, clips outside `[-1, +1]^3`, checks `(receiverLayerMask & decal.ReceiverLayerMask) != 0`, computes analytic screen-space `ddx_uv` / `ddy_uv` from adjacent-pixel depth rays (falling back safely at depth discontinuities), samples eligible flat PBR or extracted `GPUBindlessMaterialRecord` decal materials via `space9` `RHIBindlessRegistry`, applies grazing-angle fade, and composites using **premultiplied-Over**:
     - **Albedo (`t13, RGBA16_SFLOAT`):** `accumRGB = accumRGB * (1 - a) + decalRGB * a`, `accumA = accumA * (1 - a) + a` (storing premultiplied linear color and accumulated albedo opacity).
     - **Roughness (`t15, RGBA8_UNORM`):** `accumR = accumR * (1 - a_r) + decalR * a_r`, `accumA_r = accumA_r * (1 - a_r) + a_r`; `b` accumulates `normalReplaceWeight` (`0 = ReorientedNormalMapping`, `1 = LinearBlend`); `a` stores total decal coverage.
     - **Normal (`t14, RGBA16_SFLOAT`):** Orthonormalize `(DecalTangent, DecalBitangent)` onto `ReceiverGeometricNormal` via **Gram-Schmidt** before transforming tangent-space decal normal to world space (preserving curved surface curvature), then accumulate `decalWSNormal` + `normalOpacity`.
   - **Missing/Unsupported Material Channels:** Only enabled valid channels accumulate; missing channels leave that channel's opacity unchanged so the base receiver channel passes through untouched.
3. **Common Surface Composition (`ApplyDecalDBuffer` in `DecalCommon.hlsli`):**
   - Both `VisBufferResolve.hlsl` and `ForwardPBR.hlsl` / `MaterialSurface.hlsl` call the exact same `ApplyDecalDBuffer(pixelCoord, baseAlbedo, baseNormalWS, baseRoughness, geomNormalWS)` helper (`SurfaceLightingCommon.hlsli`) **before** direct + indirect lighting evaluation.
   - `ApplyDecalDBuffer` un-premultiplies `DBufferAlbedo` / `DBufferRoughness` by their respective accumulated opacities and blends `DBufferNormal` onto the receiver's **already normal-mapped shading normal `N`** by interpolating between `ReorientedNormalMapping` (relative to `geomNormalWS`, preserving receiver normal-map detail) and `LinearBlend` (`normalize(lerp(N, decalN, normalOpacity))`) weighted by `DBufferRoughness.b`.
   - **Preserved Invariants:** Coverage, `SceneDepth`, `ObjectID` picking identity, geometric normal, metallic/subsurface/emissive non-decal channels, and `Velocity` motion vectors remain strictly untouched. Transparent and refractive draws consume the finished opaque scene color downstream.
4. **Temporal History Validity (`DecalCorrespondenceHash[2]`):**
   - Each eligible view maintains a persistent ping-pong **`DecalCorrespondenceHash[2]`** (`R32_UINT`, cleared on resize, camera cut, and `DeviceEpoch` reset). Sub-captures key targets by `(viewKey, width, height)` and preserve main-view targets via `CaptureViewStateGuard`.
   - `DecalProjectCS` writes a deterministic 32-bit `CurrDecalCorrespondenceHash` across every decal contributing non-zero weight at that pixel, mixing `{StableCorrespondenceSeed, MaterialGeneration, QuantizedWorldToLocalHash, ChannelMask, QuantizedDecalLocalUV}` (`0u` when no decal affects the pixel). Including `QuantizedDecalLocalUV` ensures rigid/skeletal receivers moving underneath a **stationary** decal also produce distinct hashes.
   - `Velocity.hlsl` (`GeometrySurfacePass::MotionVectorsStage`, `space2`) samples `u_CurrDecalCorrespondenceHash[px]` and reprojected `u_PrevDecalCorrespondenceHash[prevPx]`; on any mismatch (`currHash != prevHash`), it emits `PreviousDepth = -1.0` so `TAA.hlsl` (`MatchesHistoryDepth`) immediately rejects stale history on **both** Forward+ and Visibility routes. `VisBufferResolve` additionally mixes `u_DecalCorrespondenceHash` (`t8, space8`) into `out_CorrespondenceID` and `out_ReceiverMotionValidity`. *(Note: `SSR.hlsl` on `main` is single-frame with no temporal history buffer; decal invalidation guards TAA today and future M16 RT / temporal SSR.)*
5. **Unsupported Views, Recovery & Resource Lifetimes:**
   - **Unsupported configurations:** `MSAA > 1`, `BindlessTier == 0`, `OpenGL 4.5`, missing receiver inputs, or forced `EnableDecals = false` skip `DecalBufferPass`, bind 1x1 neutral zero fallbacks to `t13..t15, space4` (and `0u` fallback to `t8, space8` / `Velocity` `space2`), evaluate the base surface directly, and report `EffectiveDecalRoute = FallbackBaseSurface` + exact reason.
   - **Failed allocation / asset reload / descriptor exhaustion:** Retain the last compatible complete material/descriptor generation during reload; if DBuffer target allocation fails, fall back cleanly to base surface (`0` validation errors); retain view-local buffers, textures, and `space9` descriptors via `RHICompletionToken` leases through GPU frame completion.

---

## 5. Production Pass Graph Ordering & M16 RT Integration Boundaries

```mermaid
flowchart TD
    Extract["SceneExtraction (Probes, Sorted Decals, RenderWorld)"] --> Upload["GPU Upload, Arena Admission & ClusterLightCull (space3)"]
    Upload --> VisPhase["VisBuffer DAGSelect / Phase1 / HiZMax / Phase2"]
    VisPhase --> PreOpaque["If Decals Active: Pre-Opaque Depth + ReceiverGeometricNormal + ReceiverLayerMask (Forward/Indirect/Cutout/Graph/Skeletal + VisBuffer Extract)"]
    Upload --> PreOpaque
    PreOpaque --> GTAO["GTAOPass (Runs After Stage 1 Depth + GeomNormal Ready)"]
    GTAO --> DecalCull["If Decals Active: DecalTileCullCS (16x16 tiles, <= 32/tile)"]
    DecalCull --> DecalProj["DecalProjectCS (DBuffer t13..t15 space4 + CurrDecalHash)"]
    GTAO -. Gated M16 RT .-> RTAS["M16 BLAS/TLAS & RT Trace (Secondary Hit = Base Hit Material)"]
    DecalProj --> Shade["VisBufferResolve (HDR + Post-Decal RecNrm + Env/Resp) & ForwardOpaquePass (Depth Equal if Decals Active, SSS, Read DBuffer)"]
    Upload --> Shade
    RTAS -. Camera-Visible Receiver Uses Decal-Modified Normal/Roughness .-> Shade
    Shade --> PostOpaque["MotionVectors (Curr/PrevDecalHash -> PrevDepth=-1 on mismatch), SSS, SSR / Planar / Probe Resolve, FroxelFog"]
    PostOpaque --> Trans["TransparentForward+ & Refractive MaterialGraphs & VFXTranslucent"]
    Trans --> Post["TAA, ToneMapping, FXAA & ReflectionCapture (FilterCaptureWorld)"]
```

### 5.1 Four-Stage Graph Contract (`M24GraphContract`)

Extend `M23GraphContract` (`GeometryVisibilityPolicy.hpp`) with explicit `M24PassKind` / barrier assertions checked before `m_PassScheduler.Execute()` in `RHISceneRendererPasses.cpp`:

1. **Stage 1 — Final Opaque Coverage & Receiver Preparation (Bypassed When `0` Decals):** On Hybrid Visibility views with active decals, `VisBufferPhase2Raster` runs first, followed by the pre-opaque Forward/Indirect/Cutout/`MaterialGraph`/Skeletal `space6` depth/geom-normal/mask prepass (`DepthTest` against `VisBuffer` depth) and `VisBuffer` geometric-normal/mask extraction; on Forward-only views with active decals, the dedicated pre-opaque prepass populates `SceneDepth`, `ReceiverGeometricNormal` (`RGBA16_SFLOAT`), and `ReceiverLayerMask` (`R32_UINT`). When `GTAOPass` is enabled, it executes after Stage 1 depth and normals are published.
2. **Stage 2 — Decal Projection & DBuffer Publication (`DecalBufferPass`, Bypassed When `0` Decals):** `DecalTileCullCS` (`UAV -> SRV`) -> `DecalProjectCS` (`UAV -> SRV` for `t13..t15, space4` and `CurrDecalCorrespondenceHash` in `space8`/`space2`) executes strictly **after** Stage 1 and **before** any opaque lighting/resolve pass.
3. **Stage 3 — Opaque Shading & Gated M16 RT Receiver:**
   - `VisBufferResolve` and `ForwardOpaquePass` (`DepthFunc::Equal` / `DepthWrite::Off` when Stage 1 prepass ran; CPU, GPUIndirect, Skeletal `space6`, `SSS`, and `MaterialGraph`) read identical `space4` (`t2..t5` Cubemap, `t9..t12` Octahedral, `t13..t15` DBuffer) + `space3` clustered lights and publish post-decal shading normals (`ReceiverNormal` / `m_OpaqueSceneNormal`).
   - **M16 RT Boundary:** When M16 RT (`RT-08D`) is active, camera-visible RT receiver shading consumes the decal-modified normal and roughness from `t13..t15, space4`, while RT ray origin & shadow bias continue using the unperturbed **geometric** surface/normal. Secondary RT closest-hit shaders (`RCHitMain` / Uber hit) evaluate the **hit geometry's own hit material** directly without projecting decals in secondary bounces. While `M16 RT` remains `DEFERRED`, M24 verifies camera-visible decal receiver parity under **RT Off + raster fallback** and validates deterministic secondary-hit base-material behavior via M16/M24 unit fixtures.
4. **Stage 4 — Indirect Specular Resolve, Motion/TAA & Transparency:** `SSRPass`, `PlanarReflectionPass`, and shared probe/sky resolve consume consistent `Environment`/`Response` terms (`out_ReflectionEnvironment`/`out_ReflectionResponse` from `VisBufferResolve` and `ForwardOpaquePass` MRTs) plus post-decal shading normals across Visibility and Forward routes; `Velocity.hlsl` invalidates `PreviousDepth = -1.0` on `Curr/PrevDecalHash` mismatches before `TAA.hlsl`; `TransparentAndRefractionPass` and `VFXTranslucentPass` sample the finished decal-lit opaque scene color (`OpaqueSceneColor`).

---

## 6. Unified Material Graph & Effective View Route Matrix (`M24-03`)

`ResolveEffectiveViewRoute()` (`GeometryVisibilityPolicy.hpp`) resolves geometry, indirect count, clustered lighting, material binding, skinning, RT mode, **`EffectiveProbeStorageMode`**, and **`EffectiveDecalRoute`** strictly before command recording without mutating authored `SceneRenderSettings`:

| View / Material Context | Hardware / Policy Condition | `EffectiveGeometryRoute` | `EffectiveMaterialRoute` | `EffectiveProbeStorageMode` / `EffectiveDecalRoute` |
| :--- | :--- | :--- | :--- | :--- |
| **Built-in Opaque** | D3D12/Vulkan, `BindlessTier >= 1`, `MSAA == 1`, Admitted Meshlets (`UnifiedGeometryArena` `Auto` check) | `VisibilityTaskMesh` or `VisibilityIndexedIndirect` | `BindlessSpace9` | `Octahedral` (if promoted & ready, else `Cubemap`) / `NativeDBuffer` *(or `Bypassed/Idle` if 0 decals)* |
| **Supported Opaque `MaterialGraph`** | D3D12/Vulkan, `BindlessTier >= 1`, `<= 8` textures, `MSAA == 1` | `ForwardOpaquePass` (`MaterialSurface.hlsl` sharing `SceneDepth` with `VisBuffer`) | `BindlessSpace9` | `Octahedral` (if promoted & ready, else `Cubemap`) / `NativeDBuffer` (`ApplyDecalDBuffer` in `MaterialSurface.hlsl`) |
| **SSS `MaterialGraph` in Hybrid View** | `!useSSS` global VisBuffer disable lifted; `SurfaceType::Opaque` + SSS enabled | `ForwardOpaquePass` (`MaterialSurface.hlsl` writing SSS MRTs, sharing depth with `VisBuffer`) | `BindlessSpace9` or `FixedSlotSpace1` | `Cubemap` or `Octahedral` / `NativeDBuffer` (non-SSS built-in opaques remain on `Visibility*`) |
| **Unsupported Bindless / High Texture Graph** | `BindlessTier == 0` or `> 8` textures or unsupported node (`ClassifyMaterialVisibilityEligibility`) | `GPUCulledIndexedIndirectLOD` (Forward fallback) | `FixedSlotSpace1` | `Cubemap` or `Octahedral` / `NativeDBuffer` if `BindlessTier >= 1`, else `FallbackBaseSurface` (`decal_requires_bindless_space9_tier1`) |
| **Cutout / Two-Sided Custom Graph** | `SurfaceType::Cutout` | `GPUCulledIndexedIndirectLOD` (Forward+ prepass & shading sharing depth) | `BindlessSpace9` or `FixedSlotSpace1` | `Cubemap` or `Octahedral` / `NativeDBuffer` (samples DBuffer in `MaterialSurface.hlsl`) |
| **Refractive / Transparent Graph** | `SurfaceType::Transparent` or `UsesRefraction` | Forward Transparency (`TransparentAndRefractionPass`) | `FixedSlotSpace1` | Evaluates probes; consumes finished decal-lit `OpaqueSceneColor` (does not receive DBuffer) |
| **Skeletal Actor (`space6`)** | `HasSkeletalMeshes = true` | `GPUCulledIndexedIndirectLOD` (`space6` Forward+ shared depth) | `FixedSlotSpace1` | `Cubemap` or `Octahedral` / `NativeDBuffer` (receives decals via shared `ApplyDecalDBuffer`) |
| **VFX `Particle*` Material Graph** | `M20` `VFXTranslucentPass` (`space7`) | `VFXTranslucentPass` (Compute indirect) | `FixedSlotSpace1` / `space7` | Evaluates probes (`space4` `t0..t15`); consumes decal-lit opaque scene color |
| **Material Studio Preview** | `RenderViewKind::AssetPreview` | Matches scene policy (`Visibility*` / `ForwardOpaquePass`) | `BindlessSpace9` / `FixedSlotSpace1` | Preview HDRI/probe lighting; diagnostic readout for unsupported decal preview |
| **Probe / Planar Sub-Capture** | `IsSubCapture = true` (`CaptureCoordinator`) | `GPUCulledIndexedIndirectLOD` (M23 sub-capture policy) | `FixedSlotSpace1` | Re-entry guards exclude self-probe; keyed by `(viewKey, width, height)` & isolated via `CaptureViewStateGuard`; eligible single-sample `BindlessTier >= 1` captures run `NativeDBuffer`; failed capture keeps last generation |
| **MSAA > 1, `BindlessTier == 0`, or `DecalsOff`** | `EffectiveMSAASamples > 1`, `BindlessTier == 0`, or `!EnableDecals` | `GPUCulledIndexedIndirectLOD` or `CPUForward` | `BindlessSpace9` / `FixedSlotSpace1` | `NativeDBuffer` disabled (`FallbackBaseSurface` + explicit diagnostic reason) |
| **OpenGL 4.5 Compatibility** | `RHIType::OpenGL` | `CPUForward` | `FixedSlotSpace1` | `Cubemap` baseline / `FallbackBaseSurface` (`Decal` & `RT` unsupported diagnostics reported; authored scene/material data round-trips) |

---

## 7. Reproducible Fixtures, Frozen Tolerance Protocol & M30 Handoff

M24 freezes three canonical scenes and automated comparison thresholds before executing `M24-E1`/`E2` scorecards:

1. **`M24_ProbeParityAndOctahedral.kitescene`:** Overlapping Box & Sphere dynamic/baked `ReflectionProbeComponent`s with `BlendDistance > 0`, parallax walls, roughness sweep `{0.04..1.0}` across Forward & Visibility routes, and a forced capture-failure/replacement sequence.
2. **`M24_LayeredDecalsAndMasks.kitescene`:** Stacked overlapping `DecalVolumeComponent`s (`SortPriority` ties, `ChannelMask` subsets, `ReorientedNormalMapping` vs `LinearBlend`, grazing angles), receiver `LayerComponent` / `DecalReceiverMask` exclusions, skeletal `space6` actor + opaque + cutout + `MaterialGraph` receivers, moving camera + moving/despawning decals + moving receivers under static decals across TAA history boundaries, tile overflow (`> 32` decals in one `16x16` tile), and packaged `KTPK` v2 export.
3. **`M24_IntegratedSceneUnification.kitescene`:** Combined scene exercising accepted M16 opaque, cutout, sheen, SSS, clearcoat/anisotropy, and refractive Material Graphs, M18 Canvas2D HUD (`rt://` overlay), M19 skeletal actors, M20 `Particle*` VFX, M21 Prefab Variants, M23 Visibility/Clustered Forward+, and M24 Probes + Decals across Editor, Material Studio Preview, Probe/Planar captures, loose Runtime, packaged `KTPK` v2 Runtime, and OpenGL 4.5.

### M30 Handoff Deliverables

Upon closure (`M24-E2`), M24 archives and hands off directly to [M30 Performance Profiling, Parity & Master Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md):
- Frozen fixtures (`M24_*`), expected effective-route table, and `PSNR`/`SSIM`/VRAM/GPU-time tolerances.
- `docs/reviews/M24_OCTAHEDRAL_EVALUATION.md` (Cubemap vs Octahedral A/B measurement & promotion decision).
- `docs/reviews/M24_SCENE_RENDERING_SCORECARD.md` (D3D12, Vulkan, OpenGL, Debug/Release timings, VRAM commit/transient delta, `1,000`-frame soak).
- `docs/reviews/M24_CLOSURE_REPORT.md` (atomic leaf `C24-01.1`..`C24-09.3` final traceability ledger, requirement audit & closure).
