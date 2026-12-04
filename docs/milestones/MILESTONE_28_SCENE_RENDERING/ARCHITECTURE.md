# Milestone 28 — Advanced Scene Rendering Architecture

**Status** — **Paused at `C28-07.1` (`79c3b90f`) — Ready to Resume on Post-M24/M25/M26/M31/M32 `main` (`950f6264`)** across Phase `57` (`57.0`–`57.4`) in [PLAN.md](PLAN.md).

**Inputs:**
- Accepted M14 render architecture *(archived in Git)* and M15 raster lighting, reflection probes, planar reflections, and surface contracts *(archived in Git)*.
- Accepted M16 Material Graph Studio (`MAT-A`..`MAT-E` at `6b189a10`) *(archived in Git)*. **M16 Hardware Ray Tracing (`RT-01`..`RT-09`) remains `DEFERRED` on `main`:** M28 enforces the shared receiver, decal, and secondary-hit material boundaries for both **RT Off + raster fallback** and future **RT-On** (`RT-08D`), while keeping live RT-On trace verification `DEFERRED (pending M16 RT)`.
- Completed M17 Core Systems *(archived in Git)* (`LayerComponent` 32-bit layer masks, `EntityStateComponent`, `CameraDirector`), M18 Canvas2D *(archived in Git)* (`rt://` and screen-space overlay isolation), M19 Animation *(archived in Git)* (`space6` skeletal skinning), M20 VFX *(archived in Git)* (`FilterCaptureWorld` probe rules, `Particle*` Material Graph stage nodes, collision normal payloads), M21 Cooker & Prefab Variants *(archived in Git)*, and M22 Simulation Scale *(archived in Git)* (`SceneSpatialGrid`, `SceneTransformHistory`).
- Completed **M23** (`186b52d9`), [**M24 RHI-Only Core Refactor & Diagnostics**](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md) (`7a94bbeb`: 100% RHI-native D3D12/Vulkan, `RHIShaderLibrary` VFS + `VfsDxcIncludeHandler`, `Kite::Engine` DLL + monolithic static Shipping `KiteRuntime.exe`, `Profiler` & `MemoryTelemetryRegistry`, unified `RenderWorld::DebugLines`), [**M25 Property Reflection, Editor/UI Decomposition & Batch PluginServices**](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md) (`ab0e62e7`: `PropertyReflection` Tier-2 `ReflectedComponentCodec`, `ComponentInspectorRegistry`, decomposed `Editor/src/Services/*` & `CaptureCoordinator_*.cpp`), [**M26 Production Nanite Virtual Geometry**](../MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md) (`6966d22d`: two-stage `VisMaterialEvaluate` + `VisMaterialGraphEvaluate` + `VisDeferredLighting`, unified `R32_UINT` `packedVisID`, quantized `CDAG` v2 `CDGQ`, 64-bit SW raster + `VisBufferDepthExport`, `VPAG` streaming), **M27 Physics** (`09bf7f75`), [**M31 Navigation**](../MILESTONE_31_NAVIGATION/ARCHITECTURE.md), and [**M32 Unified Deterministic Wind**](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) (`cbuffer EngineWind : register(b12, space0)`).

---

## 1. Module Ownership, Boundary Discipline & Post-M26 Codebase Audit

M28 integrates **reflection probe evaluation (`M28-01`)**, **projected decal volumes (`M28-02`)**, **post-M24/M25/M26 hardening & regression restoration (`Wave 3A`)**, and **unified Material Graph & effective view route acceptance (`M28-03`)** strictly along the 6-level module rules enforced by [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json).

### 1.1 Target layered ownership & concrete files

```mermaid
flowchart TB
    Products["Level 5 Applications: Editor, Runtime, Engine/UI, Engine/Cooker, Tests"]
    SceneRendering["Level 4 Scene Rendering: RenderService, SceneExtraction, DecalBufferPass, CaptureCoordinator, VisibilityBufferScenePass, Passes/*"]
    Scene["Level 3 Scene Simulation: DecalVolumeComponent, ReflectionProbeComponent, SceneComponentCodecs, PrefabComposer, DecalProjectionHelper"]
    MatCompiler["Level 2 Pure-CPU/DXC Compiler: MaterialGraphProgram, MaterialGraphLayout"]
    Lower["Level 0-2 Foundations: Core/Types, RHI/RHIViewTargets + RHIShaderLibrary, Asset/MaterialGraphHLSL, Renderer/*"]

    Products --> SceneRendering
    Products --> Scene
    Products --> MatCompiler
    SceneRendering --> Scene
    SceneRendering --> MatCompiler
    SceneRendering --> Lower
    Scene --> Lower
    MatCompiler --> Lower
```

Every M28 addition and modification belongs to one explicit layer with `0` baseline dependency allowances (`python scripts/check_architecture.py --root .`):

| Module & Layer | Concrete M28 File & Symbol Ownership | Must Exclude |
| :--- | :--- | :--- |
| **`Engine/Core`** (`Level 0`) | `Types.hpp`: `ReflectionProbeStorageMode` (`Auto`, `Cubemap`, `Octahedral`), `DecalChannelMask` flags (`BaseColor = 1 << 0`, `Normal = 1 << 1`, `Roughness = 1 << 2`, `Metallic = 1 << 3`, `All = 0xFu`), `DecalNormalBlendMode` (`ReorientedNormalMapping`, `LinearBlend`). | Any rendering, GPU, or scene headers. |
| **`Engine/RHI`** (`Level 1`) | `RHIViewTargets.cpp`: enable `RHITextureUsage::Storage` UAV support on `RHIViewTarget::ReflectionEnvironment` and `RHIViewTarget::ReflectionResponse`; `RHIShaderLibrary`: VFS `#include "DecalCommon.hlsli"` and `#include "ReflectionProbeCommon.hlsli"` resolution (zero CMake shader pasting). | `Engine/Renderer`, `Engine/Scene`, `Engine/SceneRendering`, `<imgui.h>`. |
| **`Engine/Asset`** (`Level 2`) | `MaterialGraphHLSL.hpp`, `MaterialGraphHLSL.cpp`: own `ValidateDecalMaterialEligibility()` and pure-IR `ExtractDecalMaterialRecord()` (lowering flat PBR `Material` or restricted canonical `MaterialGraph` assets to `GPUBindlessMaterialRecord`), plus `MaterialGraphBindlessEligibility`. | `Engine/Renderer`, `Engine/RHI`, `Engine/Scene`, `Engine/SceneRendering`, `<imgui.h>`. |
| **`Engine/MaterialGraphCompiler`** (`Level 2`) | `MaterialGraphProgram.hpp`, `MaterialGraphLayout.cpp`: `space4`/`space9`/`b12 EngineWind`/`b9 EngineDecalReceiver` layout validation (`<= 7` descriptor sets, `< 64` Root DWORDs) and compile descriptors across opaque, cutout, WPO, refractive, and M20 `Particle*` graphs. | `Engine/Scene`, `Engine/SceneRendering`, `RHIDevice::Init`, `<imgui.h>`. |
| **`Engine/Renderer`** (`Level 2`) | `DecalData.hpp` (byte-locked `160B` `GPUDecalVolume`, `256B` `DecalPassConstants`, `kMaxDecalsPerView = 256`, `kMaxDecalsPerTile = 32`, `kDecalTileSizePx = 16`, `PackDecalGPUFlags` encoding 4-bit `DecalChannelMask`, `DecalNormalBlendMode`, `AffectStaticMeshes`, `AffectSkeletalMeshes`, `OverrideRoughness`, `OverrideMetallic`, and biased `EffectiveSortOrder`); `RenderWorld.hpp` (`RenderDecalVolume`, `RenderReflectionProbe::StorageMode`, `RenderMeshInstance::DecalReceiverMask`, `RenderSkinInstance::DecalReceiverMask`); `GPUInstanceData.hpp` (`ClusterAndReserved.w` = `DecalReceiverMask`); `MaterialSurfaceShader.cpp` (`space4Names[16]`, `EngineDecalReceiver` `b9`, `EngineWind` `b12`, VFS `AssembleMaterialSurfaceShader` & `AssembleVisMaterialGraphEvaluateShader`); `ReflectionService.hpp`; `GeometryVisibilityPolicy.hpp/.cpp` (`EffectiveProbeStorageMode`, `EffectiveDecalRoute`, `M28PassKind` & `ValidateM28PassOrder` replacing legacy `M24PassKind`/`ValidateM24PassOrder`); `RenderBackendPolicy.hpp`; `RenderDiagnostics.hpp`; `SceneRenderSettings.hpp`. | `Engine/Scene`, `Engine/SceneRendering`, `Engine/Asset`, `<imgui.h>`. |
| **`Engine/Scene`** (`Level 3`) | `LightingComponents.hpp` (`ReflectionProbeComponent::StorageMode`); `DecalComponents.hpp` (`DecalVolumeComponent` with `BoxExtents` in `[-0.5, +0.5]^3`, unified `EffectiveSortOrder`, `OverrideRoughness`/`RoughnessOverride`, `OverrideMetallic`/`MetallicOverride`, `AffectStaticMeshes`/`AffectSkeletalMeshes`); `Components.hpp` (`MeshInstance3D::ReceiveDecals` / `DecalReceiverMask`); `AnimationComponents.hpp` (`SkeletalMeshComponent::ReceiveDecals` / `DecalReceiverMask`); `SceneComponentCodecs.cpp` (M25 Tier-2 `RegisterReflectedCodec<DecalVolumeComponent>`); `PrefabComposer` / `SceneTransactionHistory`; `DecalProjectionHelper.*`. | `Engine/SceneRendering`, `Engine/PhysicsDebug`, GPU/RHI headers, `<imgui.h>`. |
| **`Engine/SceneRendering`** (`Level 4`) | `SceneExtraction.cpp` (extract sorted frustum-culled `RenderDecalVolume` and AND M17 `1u << GetEntityLayerIndex()` with `DecalReceiverMask`); `RHISceneRenderer.hpp/.cpp` & `RHISceneRendererPasses.cpp` (`RenderTransientGraph` `allowAlias = true` on all 5 M28 targets, `(viewKey, width, height)`-keyed `m_DecalViewHistories` + `RetireView(viewKey)` cleanup, zero-decal bypass); `Passes/CaptureCoordinator_{DynamicProbes,Planar,Prefilter,Stamps}.cpp` + `CaptureCoordinatorInternal.hpp` (`CaptureViewStateGuard` saving/restoring all `m_LastStage1*`/`m_LastDecal*`/`m_LastEffectiveViewRoute` host refs, `CachedWorldMeshStamps` hashing `world.Decals`, `OctahedralPrefilter.hlsl`); `Passes/EnvironmentCoordinator.cpp`; `Passes/DecalBufferPass.*` (`DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl`, `DecalClearCorrespondenceCS.hlsl`); `VisibilityBufferPass.cpp` & `Passes/VisibilityBufferScenePass.cpp` (M26 two-stage `VisMaterialEvaluate` + `VisMaterialGraphEvaluate` + `VisDeferredLighting` + `VisBufferStage1Extract` [+ WPO variant] + legacy `VisBufferResolve` fallback); `Passes/ForwardOpaquePass.cpp`; `Passes/GeometrySurfacePass.cpp` (`SurfaceNormalVisCopy` + `MotionVectorsVisComposite` skipping `HandledByVisibilityBuffer` items); `Passes/SceneDrawListBuilder.cpp`; `Passes/VFXTranslucentPass.cpp`; `Passes/PostProcessPass.cpp`; `RenderService.cpp`; `Engine/Resources/Shaders/DecalCommon.hlsli`. | Direct `Editor`/`UI` includes; preserves `m14_boundary_rules` (`RenderService` / `SceneViewDispatcher` remain sole product entry points). |
| **`Engine/Cooker`** (`Level 5`) | `CookGraphBuilder.cpp` (inspects `DecalVolumeComponent` via `SceneDataDocument`, emitting `CookTargetKind::Material` edges & missing/unsupported decal material lints); `ShaderPrewarmer.cpp` (VFS-based DXIL/SPIR-V prewarm for `OctahedralPrefilter`, `DecalTileCullCS`, `DecalProjectCS`, `DecalClearCorrespondenceCS`, `VisBufferStage1Extract`, `VisMaterialEvaluate`, `VisDeferredLighting`, `ForwardPBR`, `MaterialSurface`, `Velocity`). | `Engine/Scene`, `Engine/SceneRendering`, `RHIDevice::Init`, `<imgui.h>`. |
| **`Engine/UI` & `Editor`** (`Level 5`) | `CustomComponentInspectors_Rendering.cpp` (`DecalVolumeComponent` inspector with `Metallic` channel, `OverrideRoughness`/`OverrideMetallic`, `AffectStaticMeshes`/`AffectSkeletalMeshes`, live `ValidateDecalMaterialEligibility` warning, `ReflectionProbeComponent` storage telemetry); `EntityInspector.cpp`; `SceneHierarchyPanel.cpp`; `Editor/src/Services/ViewportGizmos.cpp` (`RenderDebugLine` OBB + `-Z` arrow); `Editor/src/Services/SelectionService.cpp`; `AssetPreviewPanel.cpp` & `MaterialGraphStudioPanel*.cpp` (live `EffectiveRouteReport`, probe storage & decal eligibility diagnostics). | `RHISceneRenderer.hpp` / `SceneRenderer.hpp` (`m14_boundary_rules`). |

### 1.2 Current state on `main` (`950f6264`) vs required hardening & closure delta

| Domain | Already Landed on `main` (`950f6264`) | Required Hardening & Closure Delta (`Wave 3A` + `3B` + `4`) |
| :--- | :--- | :--- |
| **Reflection Probes** | `VisibilityBufferPass` wired to `EnvironmentCoordinator` probe/GTAO/DDGI SRVs + `t9..t12, space4`; `RHIViewTarget::ReflectionEnvironment`/`ReflectionResponse` have `Storage` UAV; `VisDeferredLighting.hlsl`, `VisBufferBinning.hlsl`, and `VisBufferResolve.hlsl` write `u11..u12, space2`; `OctahedralPrefilter.hlsl` + `ReflectionProbeCommon.hlsli` 2-tap trilinear implemented; pre-M26 evaluation (`79c3b90f`) yielded **`Hold (Cubemap Default)`**. | Complete `CaptureViewStateGuard` isolation across all host decal/route refs; expose per-probe storage/VRAM/fallback diagnostics in Preview & Studio; re-run and archive `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md` on M26 two-stage `VisDeferredLighting` (`C28-07.0d`). |
| **Projected Decals** | `DecalVolumeComponent` (M25 Tier-2 reflected codec), `DecalProjectionHelper`, `CustomComponentInspectors_Rendering`, `ViewportGizmos` OBB + `-Z`, `DecalBufferPass` (`DecalTileCullCS`, `DecalProjectCS`, `DecalClearCorrespondenceCS`), Stage 1 `VisBufferStage1Extract` + `PSReceiverPrepMain`, `KiteApplyDecalDBuffer` across `ForwardPBR`, `MaterialSurface`, `VisMaterialEvaluate`, `VisMaterialGraphEvaluate`, `VisBufferResolve`, and `Velocity` `space2` hash invalidation. | **Fix 6 concrete defects (`Wave 3A`):** (1) decouple `Metallic` from `Roughness` (`t14` Oct-encoded normal + `.b` replace weight; `t15` independent Roughness `.rg` + Metallic `.ba`; wire `OverrideRoughness`/`OverrideMetallic`); (2) AND M17 `LayerComponent` bit into `DecalReceiverMask` in `SceneExtraction.cpp`; (3) encode `1.0` static / `2.0` skeletal in `Stage1GeomNormal.w` & enforce `AffectStaticMeshes`/`AffectSkeletalMeshes`; (4) unify `EffectiveSortOrder`; (5) enable `allowAlias = true` on all 5 M28 transient targets in `RHISceneRendererPasses.cpp`; (6) key `m_DecalViewHistories` by `(viewKey, width, height)` with `RetireView` cleanup + add `VisBufferStage1ExtractWPO` & `MotionVectorsVisComposite`. |
| **Material Graphs & Nanite Routes** | M26 upgraded `VisBuffer` to two-stage `VisMaterialEvaluate` + `VisMaterialGraphEvaluate` (opaque/cutout/WPO) + `VisDeferredLighting`; M32 wired `EngineWind b12`; `RHISceneRendererPasses.cpp` lifted `!useSSS` global disable and wired `Auto` meshlet admission (`C28-07.1`). | Rename `M24PassKind`/`ValidateM24PassOrder` -> `M28PassKind`/`ValidateM28PassOrder` covering two-stage VisBuffer; surface `EffectiveRouteReport` & decal diagnostics in `AssetPreviewPanel` / `MaterialGraphStudioPanel`; verify Preview/Sub-capture, `CPUForward`, M18 `Canvas2D`/`rt://`, forced downgrades, resize, and `DeviceEpoch` reset (`C28-07.2`..`C28-08.2`). |
| **Cooker, Packaging & Tests** | `CookGraphBuilder` tracks `DecalVolumeComponent` material edges; `ShaderPrewarmer` compiles M28 shaders via `RHIShaderLibrary` VFS; `KTPK` v2 packaging works. *(Clean-slate `Tests/` reset at `aab4b746`/`4b120157` removed legacy M24/M28 test executables and `M24_OCTAHEDRAL_EVALUATION.md`.)* | Restore modern lean CTest-labeled (`cpu`/`gpu`) M28 test targets under `Tests/src/`, pass `KiteM28*` on D3D12 & Vulkan Debug/Release, verify `verify_runtime_export.py --configuration Release` (`5/5`), execute 1,000-frame soak, and archive `M28_OCTAHEDRAL_EVALUATION.md`, `M28_SCENE_RENDERING_SCORECARD.md`, and `M28_CLOSURE_REPORT.md` (`C28-07.0d`, `C28-09.1`..`09.3`). |

---

## 2. D3D12 64-DWORD Root Signature & `space0`..`space9` ABI Contract

M23 locks the engine-wide register space map `space0`..`space9` under D3D12's **64-DWORD Root Signature** ceiling and **7-Descriptor-Set** limit (`MaterialGraphLayout.cpp`, `ComputeAutoPipelineLayoutRootDwords`). Across post-M26 and post-M32 pipelines:
- `ForwardOpaquePass` uses **55 DWORDs** (non-indirect) / **56 DWORDs** (indirect `space8`) with `<= 6` descriptor sets (`32` root constants + `18` for 9 root CBVs `b0..b9` + `5` or `6` descriptor tables).
- `VisMaterialEvaluate` / `VisMaterialGraphEvaluate` uses **14 DWORDs** (`4` root constants `b9` + `6` for 3 root CBVs `b0, b1, b12 EngineWind` + `4` descriptor sets `space2, space4, space8, space9`).
- `VisDeferredLighting` uses **20 DWORDs** (`16` for 8 root CBVs + `4` descriptor sets `space2, space3, space4, space5`).
- `DecalTileCullCS` uses **`< 16` DWORDs**; `DecalProjectCS` uses **`<= 32` DWORDs** (`<= 3` descriptor sets).
- M28 adds **`0` Root Signature DWORDs** and **`0` Descriptor Sets** to `ForwardPBR`, `MaterialSurface`, `VisMaterialEvaluate`, `VisDeferredLighting`, and `VisBufferResolve` by expanding `space4` (`SecondaryGIAndProbes`) from `t0..t8` to **`t0..t15`** (`PARTIALLY_BOUND` float-only SRVs), preserving headroom for **M29 Virtual Shadow Maps**.

All 5 view-local Stage 1 / DBuffer textures (`Stage1GeomNormal`, `Stage1LayerMask`, `DBufferBaseColor`, `DBufferNormal`, `DBufferRoughMetal`) are short-lived (`Stage 1 -> Stage 3`). `RHISceneRendererPasses.cpp` **MUST** register them in **`RenderTransientGraph`** with **`allowAlias = true`** so they alias cleanly against post-opaque `VisGBuffer`, `SSSTemp`, `ScreenStorage`, `SSRColor`, `Bloom`, and `FXAA` targets (~64 MB reclaimed at 1080p, ~256 MB at 4K).

| Register (`space4`) | Resource Name, Type & Format | Owner / Producer | Fallback When Inactive or Downgraded |
| :--- | :--- | :--- | :--- |
| `t0` | `u_ForwardOcclusion` (`Texture2D<float2>`) | `GTAOPass` (M15/M23) | 1x1 `(1.0, 1.0)` white |
| `t1` | `u_ForwardOcclusionDepth` (`Texture2D<float>`) | `GTAOPass` (M15/M23) | 1x1 `1.0` |
| `t2..t5` | `u_ReflectionProbeCube0..3` (`TextureCube<float4>`) | `CaptureCoordinator` / `EnvironmentCoordinator` | 1x1 black/prefilter `TextureCube` |
| `t6` | `u_AreaLightLTC` (`Texture2D<float4>`) | `EnvironmentCoordinator` (M15) | 1x1 identity LUT |
| `t7..t8` | `u_DDGIIrradiance`, `u_DDGIDistance` (`Texture2D<float4>`) | `DDGIPass` (M15) | 1x1 fallback |
| **`t9..t12`** *(M28)* | **`u_ReflectionProbeOct0..3`** (`Texture2D<float4>`, `RGBA16_SFLOAT`) | `CaptureCoordinator` / `EnvironmentCoordinator` (`OctahedralPrefilter`, `M28-01`) | 1x1 black `Texture2D` (when slot uses `Cubemap` or is empty) |
| **`t13`** *(M28)* | **`u_DecalDBufferBaseColor`** (`Texture2D<float4>`, **`RGBA16_SFLOAT`**) | `DecalBufferPass` (`M28-02`) — `rgb` premultiplied linear albedo, `a` accumulated albedo opacity | 1x1 `(0, 0, 0, 0)` |
| **`t14`** *(M28)* | **`u_DecalDBufferNormal`** (`Texture2D<float4>`, **`RGBA16_SFLOAT`**) | `DecalBufferPass` (`M28-02`) — `rg` **`KiteOctEncodeNormal(normalize(accumNormal))`**, `b` normal-blend replace weight (`0 = RNM`, `1 = LinearBlend`), `a` accumulated normal opacity | 1x1 `(0, 0, 0, 0)` |
| **`t15`** *(M28)* | **`u_DecalDBufferRoughMetalWeight`** (`Texture2D<float4>`, **`RGBA8_UNORM`**) | `DecalBufferPass` (`M28-02`) — `r` premultiplied roughness, `g` accumulated roughness opacity, `b` premultiplied metallic, `a` accumulated metallic opacity | 1x1 `(0, 0, 0, 0)` |

### 2.1 Integer correspondence, `space2`/`space8` slots & standalone compute layouts

1. **`u_DecalCorrespondenceHash` (`Texture2D<uint>`, `R32_UINT`) Placed Outside `space4`:** Keeping `R32_UINT` out of `space4` avoids mixing uint SRVs into float ranges:
   - `VisMaterialEvaluate.hlsl`, `VisMaterialGraphEvaluate.hlsl`, and legacy `VisBufferResolve.hlsl` bind `g_DecalCorrespondenceHash` at **`t8, space8`** via a 3rd descriptor range (`TEXTURE`, `1` descriptor at `t8`) on `ResolveSpace8Set` (`0` new Root DWORDs).
   - `VisDeferredLighting.hlsl`, `VisBufferBinning.hlsl`, and fallback `VisBufferResolve.hlsl` bind **`out_ReflectionEnvironment` (`u11, space2`)** and **`out_ReflectionResponse` (`u12, space2`)** (`RHITextureUsage::Storage` enabled in `RHIViewTargets.cpp`; `ReadWrite` UAV preservation when `ForwardOpaquePass` owns pixels; empty-tile clears coordinated with `VisBufferBinning`).
   - `Velocity.hlsl` (`GeometrySurfacePass::MotionVectorsStage`) binds a pass-local **`space2`** descriptor set with `u_CurrDecalCorrespondenceHash` (`t0, space2`) and `u_PrevDecalCorrespondenceHash` (`t1, space2`) from the persistent per-view ping-pong `R32_UINT` pair (`1` Root DWORD). On mismatch across reprojected `prevUV`, `Velocity.hlsl` emits `PreviousDepth = -1.0` so `TAA.hlsl` (`MatchesHistoryDepth`) rejects stale history immediately on Forward+ and Skeletal routes, while `MotionVectorsVisComposite` propagates `ReceiverMotionValidity.z < 0.5` (`g_DecalCorrespondenceHash` mismatch from `VisMaterialEvaluate` / `VisMaterialGraphEvaluate`) into `PreviousDepth = -1.0` for Visibility Buffer routes.
2. **`ReflectionProbeGPUData::PrefilterInfo` (`b6, space0` in `ReflectionProbeCommon.hlsli`):** Existing `float4` assigns `x: maxLod`, `y: ready (0/1)`, **`z = storageMode`** (`1.0 = Cubemap`, `2.0 = Octahedral`), **`w = octMip0FullSize`** (POT mip-0 size in texels, e.g. `256.0` or `128.0`), keeping `ReflectionProbeBuffer` at `512B` (`0` extra CBV DWORDs).
3. **`DecalBufferPass` Compute Layouts (`DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl`, `DecalClearCorrespondenceCS.hlsl`):**
   - `DecalTileCullCS.hlsl`: `space0` (`b0` `DecalPassConstants`), `space2` (`u0..u2` `TileDecalCounts`, `TileDecalIndices`, `DecalOverflowTelemetry`; `t3` `SceneDepth`), `space8` (`t0` `GPUDecalVolume`). Total cost `< 16` Root DWORDs.
   - `DecalProjectCS.hlsl`: `space0` (`b0` `DecalPassConstants`), `space2` (`u0..u3` `DecalDBufferBaseColor/Normal/RoughMetalWeight` + `CurrDecalCorrespondenceHash`; `t4..t6` `SceneDepth`, `Stage1GeomNormal`, `Stage1LayerMask`, `t7` reserved), `space8` (`t0..t3` `GPUDecalVolume`, `TileDecalCounts`, `TileDecalIndices`, `DecalFadeParams`), and **`space9`** `RHIBindlessRegistry`. Total cost `<= 32` Root DWORDs. When `BindlessTier == 0`, `EffectiveDecalRoute` selects `FallbackBaseSurface` (`decal_requires_bindless_space9_tier1`).
   - `DecalClearCorrespondenceCS.hlsl`: `space0` (`b0` viewport dimensions), `space2` (`u0` `CurrDecalCorrespondenceHash`). Dispatched once on `>0 -> 0` decal removal transitions.
4. **`OctahedralPrefilter.hlsl` Compute Layout:** `space0` (`b0` `PrefilterConstants`), `space1` (`t0` source `TextureCube` + `s0` sampler), `space2` (`u0` `RWTexture2D<float4>` destination mip).

---

## 3. Reflection Probe Integration & Octahedral Evaluation (`M28-01`)

### 3.1 Unified Forward & Visibility Indirect-Specular Integration

1. **Shared Probe Selection, Wiring & Weighting:** `SceneExtraction` collects `ReflectionProbeComponent` entities into `RenderWorld::ReflectionProbes`. `ReflectionService::PrepareView()` selects up to `MaxActiveReflectionProbes = 4` probes by influence coverage (`Box` / `Sphere` oriented bounds, `BlendDistance`), normalizes weights, and fills `ReflectionProbeBuffer` (`b6, space0`). `VisibilityBufferPass` populates `space4SRVs` with live `EnvironmentCoordinator` probe SRVs (Cube `t2..t5`, Oct `t9..t12`), `AreaLightLTC` (`t6`), `GTAO` (`t0..t1`), and `DDGI` (`t7..t8`), so identical probe data feeds:
   - `VisDeferredLighting.hlsl` (M26 Stage 2 Visibility Buffer shading) and legacy `VisBufferResolve.hlsl` fallback,
   - `ForwardPBR.hlsl` (CPU Forward, `GPUCulledIndexedIndirectLOD`, Skeletal `space6`),
   - `MaterialSurface.hlsl` (Forward `MaterialGraph` fixed-slot `space1` and `space9` bindless),
   - `VFXTranslucentPass` (`Particle*` graphs).
2. **Visibility Indirect-Specular & SSR/Planar Parity:** `VisDeferredLighting.hlsl` (and fallback `VisBufferResolve.hlsl`) evaluates the exact `EvaluateMultiProbeBlendHLSL()` / `ApplyProbeParallaxHLSL()` kernel from `ReflectionProbeCommon.hlsli` as `ForwardPBR`. When SSR or Planar Reflections are active, `VisDeferredLighting` writes `out_ReflectionEnvironment` (`u11, space2`) and `out_ReflectionResponse` (`u12, space2`) — preserving `ForwardOpaquePass`-owned pixels via `ReadWrite` UAV access and clearing empty background tiles cleanly alongside `VisBufferBinning` — while `GeometrySurfacePass::SurfaceNormalVisCopy` copies `VisReceiverNormal` (post-decal shading normal) into `m_OpaqueSceneNormal` without CPU re-rasterizing `HandledByVisibilityBuffer` meshes. `SSRPass` and `PlanarReflectionPass` then replace only the local specular lobe along M16's confidence chain (**RT [deferred] -> Planar -> SSR -> Local Probe -> Sky IBL -> Neutral Ambient**).
3. **Capture Policy, Complete `CaptureViewStateGuard` & Failure Resilience:**
   - Probe captures enforce M20 `FilterCaptureWorld` exclusions (`IncludeTransparent`, `IncludeParticles = false`, `IncludeEditorOverlays = false`), `CaptureMode` (`Automatic` vs `Manual`), and re-entry guards (`IsCaptureFeedbackTexture`, `FillCaptureFeedbackHandles`).
   - `CaptureHostFrameRefs` + `CaptureViewStateGuard` (`CaptureCoordinatorInternal.hpp`) **MUST** save and restore all main-view transient and diagnostic decal/route state (`m_LastStage1ReceiverNormal`, `m_LastStage1ReceiverMask`, `m_LastDecalDBufferBaseColor`, `m_LastDecalDBufferNormal`, `m_LastDecalDBufferRoughMetal`, `m_LastDecalCorrespondence`, `m_LastPrevDecalCorrespondence`, `m_LastDecalDBufferLayout`, `m_LastDecalDispatchWidth`, `m_LastDecalDispatchHeight`, `m_LastEffectiveViewRoute`) in addition to existing `OpaqueScene*` and `Last*Frame` fields, guaranteeing sub-captures never overwrite main-view state.
   - `CaptureCoordinator` retains the last complete generation (`HasGeneration = true`) across `Stale` or `Failed` captures, bounds resident cache bytes via `ReflectionCaptureCacheBudgetBytes` LRU eviction, and hashes `world.Decals` inside `CachedWorldMeshStamps` so decal edits invalidate dynamic probes.

### 3.2 Power-of-Two Derived Octahedral Storage & Two-Tap Trilinear Sampling

Storage precedence is governed globally by `SceneRenderSettings::ProbeStorageMode` (`Cubemap` baseline default or forced parity; `Octahedral` opt-in when `BackendFeature::OctahedralProbes` is supported unless an individual `ReflectionProbeComponent::StorageMode` pins `Cubemap`). Dynamic captures (`CaptureCoordinator_Prefilter.cpp`) and authored static cubemaps (`EnvironmentCoordinator.cpp`) share the same derived POT octahedral pipeline:

1. **Strictly POT Derived Product Pipeline (`Cube N -> Oct 2*N`):** Dynamic default `Cube 128` -> `Oct 256x256`; static default `Cube 64` -> `Oct 128x128` (`33.33%` resident VRAM reduction per mip level). Each mip `k` (`size_k = max(4, floor(octMip0FullSize / 2^k))`) reserves a **1-texel mirrored/wrapped octahedral border gutter** populated by `FillOctahedralBorderCS` after `PrefilterOctahedralMipCS` filters the inner `(size_k - 2) x (size_k - 2)` texels (`MipCount` capped so coarsest mip `>= 4x4`).
2. **Two-Tap Manual Trilinear Sampling:** In `SampleReflectionProbeSlot()` (`ReflectionProbeCommon.hlsli`), when `PrefilterInfo.z > 1.5 && PrefilterInfo.w >= 4.0`, the shader computes `lod0 = floor(clampedLod)` and `lod1 = min(lod0 + 1.0, maxLod)`, remaps `octUV` independently per mip via `uv_k = (octUV * (size_k - 2.0) + 1.0) / size_k` using `PrefilterInfo.w = octMip0FullSize`, performs two bilinear `SampleLevel` taps, and blends via `lerp(..., fracLod)`.
3. **Atomic Generation & Fallback Contract:** Derived `Octahedral` handles publish only after all mips and borders succeed; on allocation/shader failure or `Cubemap` selection, `PrefilterInfo.z = 1.0` falls back seamlessly to `u_ReflectionProbeCube0..3` (`t2..t5, space4`) while recording `EffectiveStorageMode`, `ResidentBytes`, and `FallbackReason`.

### 3.3 Frozen Promotion Gate Criteria (`M28-01`)

| Metric | Frozen Promotion Gate (D3D12 & Vulkan, Debug & Release) |
| :--- | :--- |
| **Visual & Seam Parity** | Across roughness sweep `{0.04, 0.15, 0.35, 0.65, 1.0}`, Box/Sphere parallax, and 4-probe blend: **`PSNR >= 42.0 dB`** vs M15 cubemap reference and **max octahedral seam/corner discontinuity `<= 0.015`** relative linear HDR error. |
| **Minimum Resident VRAM Saving** | **`>= 25%` resident VRAM reduction** per cached probe generation vs equivalent `TextureCube` mip chain (`~33.33%` measured). |
| **Conversion & Sampling Cost** | Octahedral conversion + mip prefilter GPU time **`<= +15%`** vs `CubemapPrefilter.hlsl`; fullscreen `1080p` indirect-specular sampling delta **`<= +0.10 ms`** measured across a fixed-camera ABBA median-of-N frame run **plus** an isolated `ProbeSampleMicrobenchCS` microbenchmark. |
| **Replacement & Fallback** | Forced octahedral allocation failure, sliced replacement, and `ProbeStorageMode::Cubemap` switch fall back cleanly with **`0` RHI validation errors** and zero frame drops. |

**Promotion Rule:** `Cubemap` is the default baseline and guaranteed fallback. `Octahedral` becomes default **only** if all four gates pass on both physical D3D12 and Vulkan. *(Note: Pre-M26 evaluation archived at `79c3b90f` resulted in **`Hold (Cubemap Default)`** because conversion `+85–120%`, D3D12 Release sampling delta, and `ArchRoom r=0.04` `39.99 dB` failed frozen gates. Wave 3A `C28-07.0d` re-runs and archives the official post-M26 `VisDeferredLighting` evaluation in `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md`.)*

---

## 4. Projected Decal Volumes (`M28-02`)

### 4.1 Authoring Component, Persistence & Cooker Integration

`DecalVolumeComponent` (`Engine/Scene/include/Kite/DecalComponents.hpp`) is registered via M25's Tier-2 `RegisterReflectedCodec<DecalVolumeComponent>` (`SceneComponentCodecs.cpp`) and drawn in `CustomComponentInspectors_Rendering.cpp`:

| Field | Type & Default | Semantics & Contract |
| :--- | :--- | :--- |
| `Enabled` | `bool = true` | Respects `EntityStateComponent` visibility/activation (`EditorOnly` / inactive entities excluded from gameplay/Runtime). |
| `BoxExtents` | `glm::vec3 = {1.0f, 1.0f, 1.0f}` | Full local OBB extents; `WorldToLocal = glm::inverse(entityWorld * scale(BoxExtents))` maps world space into normalized **`[-0.5, +0.5]^3`** decal box space (`UV = localPos.xy + 0.5`), projecting along local `-Z`. |
| `MaterialHandle` / `MaterialPath` | `UUID = 0` / `std::string` | Stable reference to an `AssetKind::Material` asset: either flat PBR `Material` or restricted canonical `MaterialGraph` lowerable to `GPUBindlessMaterialRecord` via `ExtractDecalMaterialRecord()` (`Opacity = BaseColor.a * AlbedoTex.a * decal.Opacity * decal.TintColor.a`). Procedural/UV-math/custom/refraction/particle graphs fail `ValidateDecalMaterialEligibility()` with Inspector & Cooker diagnostics. |
| `LayerMask` | `uint32_t = 0xFFFFFFFFu` | Bitwise AND against receiver's effective mask: **`(1u << GetEntityLayerIndex(entity)) & mc.DecalReceiverMask`** (for both `MeshInstance3D` and `SkeletalMeshComponent`, where `ReceiveDecals = false` yields `0u`). |
| `Priority` / `SortOrder` | `int32_t = 0` / `int32_t = 0` | Unified **`EffectiveSortOrder = (Priority != 0) ? Priority : SortOrder`** drives both view/tile overflow retention (higher wins) and ascending bottom-to-top blending (smaller draws first; tie-broken by `(StableUUID, EntityID)`). |
| `Opacity` / `TintColor` | `float = 1.0f` / `vec4 = {1,1,1,1}` | Master decal opacity `[0, 1]` and linear color tint (`TintColor.a` multiplies master opacity). |
| `FadeDistance` / `FadeRange` | `float = 100.0f` / `10.0f` | Smooth distance fadeout starting at `FadeDistance` over `FadeRange`. |
| `AngleFadeStart` / `AngleFadeEnd` | `float = 0.05f` / `0.25f` | Smooth cosine fade against `abs(dot(receiverGeomNormal, decalForwardWS))` preventing grazing-angle texture stretching. |
| `ChannelMask` | `DecalChannelMask = All` | 4 independent bits: `BaseColor (1)`, `Normal (2)`, `Roughness (4)`, **`Metallic (8)`** (`All = 0xFu`). Enabling `Roughness` alone MUST NEVER overwrite receiver `Metallic`. |
| `NormalBlendMode` | `DecalNormalBlendMode = ReorientedNormalMapping` | Blends decal WS normal onto receiver shading normal (`ReorientedNormalMapping` default or `LinearBlend` override). |
| `OverrideRoughness` / `RoughnessOverride` | `bool = false` / `float = 0.5f` | When `OverrideRoughness == true`, forces decal roughness to `RoughnessOverride` instead of sampling material roughness (`DecalProjectCS.hlsl`). |
| `OverrideMetallic` / `MetallicOverride` | `bool = false` / `float = 0.0f` | When `OverrideMetallic == true`, forces decal metallic to `MetallicOverride` instead of sampling material metallic (`DecalProjectCS.hlsl`). |
| `NormalStrength` | `float = 1.0f` | Multiplier `[0, 4]` on decal material normal-map strength. |
| `UVScale` / `UVOffset` | `vec2 = {1,1}` / `{0,0}` | Multiplied/added with extracted material UV transform. |
| `AffectStaticMeshes` / `AffectSkeletalMeshes` | `bool = true` / `true` | Independent receiver-class filters checked in `DecalProjectCS.hlsl` against Stage 1 `ReceiverGeomNormal.w` (`1.0` = static/VisBuffer receiver, `2.0` = skeletal receiver). |

- **Editor Tooling & M20 Collision Helper:** `CustomComponentInspectors_Rendering.cpp` renders all `DecalVolumeComponent` controls (including independent `Roughness`/`Metallic` channels, overrides, static/skeletal toggles, and live `ValidateDecalMaterialEligibility` diagnostics); `SceneHierarchyPanel.cpp` provides `Decal Volume` creation; `Editor/src/Services/ViewportGizmos.cpp` draws the wireframe OBB + `-Z` arrow via `RenderDebugLine`; `DecalProjectionHelper` orients decals onto M20 particle/physics hit normals.
- **Cooker & Packaging:** `CookGraphBuilder.cpp` inspects `DecalVolumeComponent` inside `.kitescene` and `.kiteasset` Prefab Variants via `SceneDataDocument`, emitting `CookTargetKind::Material` edges, flagging missing/ineligible decal materials during `KiteCooker` linting, and packaging into `KTPK` v2.

### 4.2 Packed GPU ABI, Per-View Budgets & Overflow Policy (`DecalData.hpp`)

```cpp
inline constexpr uint32_t kMaxDecalsPerView  = 256u;
inline constexpr uint32_t kMaxDecalsPerTile  = 32u;
inline constexpr uint32_t kDecalTileSizePx   = 16u;
```

- **`GPUDecalVolume` (`160` bytes, `alignas(16)`, byte-locked `static_assert` between `DecalData.hpp` and `DecalCommon.hlsli`):**
  - `WorldToLocalRow0..3` (`4 x float4`, 64B): inverse OBB rows mapping world space to `[-0.5, +0.5]^3`.
  - `BoundsSphere` (`float4`, 16B): `xyz` = WS center, `w` = bounding sphere radius.
  - `AlbedoTintAndOpacity` (`float4`, 16B): `rgb` = linear tint, `w` = `Opacity * TintColor.a`.
  - `MaterialAndFadeParams` (`float4`, 16B): `x` = `RoughnessOverride`, `y` = `MetallicOverride`, `z` = `NormalStrength`, `w` = `AngleFadeEnd`.
  - `TextureHandlesAndFlags` (`uint4`, 16B): `x` = `BindlessMaterialIndex` (`0xFFFFFFFF` if ineligible), `y` = `MaterialGeneration`, `z` = reserved (`0xFFFFFFFF`), `w` = packed flags:
    - bits `0..3`: `ChannelMask` (`BaseColor=1`, `Normal=2`, `Roughness=4`, `Metallic=8`)
    - bit `4`: `NormalBlendMode` (`0=RNM`, `1=LinearBlend`)
    - bit `5`: `AffectStaticMeshes`
    - bit `6`: `AffectSkeletalMeshes`
    - bit `7`: `OverrideRoughness`
    - bit `8`: `OverrideMetallic`
    - bits `9..15`: reserved (`0`)
    - bits `16..31`: `(EffectiveSortOrder + 32768) & 0xFFFFu`
  - `MaskAndCorrespondence` (`uint4`, 16B): `x` = `LayerMask`, `y` = `DecalIDHash`, `z` = `BindlessMaterialIndex`, `w` = `EntityID`.
  - `UVScaleOffset` (`float4`, 16B): `xy` = combined UV scale, `zw` = combined UV offset.
- **`DecalPassConstants` (`256` bytes, `alignas(16)`):** `InvViewProjection`, `ViewProjection`, `CameraPosAndFade`, `ViewportAndTileParams`, `TileGridAndCounts`, `ViewForwardAndBias`, `Reserved0` (`xy` = TAA unjitter offsets), `Reserved1..3`.
- **Per-View Sorting, Culling & Overflow Policy:**
  1. `SceneExtraction` collects frustum-visible decals; `RHISceneRendererPasses` retains up to `kMaxDecalsPerView` (`256`) highest-priority candidates (`EffectiveSortOrder` descending, closer distance, `StableKey`).
  2. `DecalBufferPass` stages candidates ordered so `DecalTileCullCS.hlsl` (`16x16` screen tiles, conservative `SceneDepth` `[minZ, maxZ]`, `<= 32` decals/tile) deterministically keeps the top 32 highest-priority decals on overflow and insertion-sorts kept indices in ascending `EffectiveSortOrder` for bottom-to-top blending. Atomic overflow telemetry (`OverflowTiles`, `MaxTileOccupancy`, `MaxRawMatches`, `OmittedTileInstances`) is read back non-blockingly into `RenderFrameDiagnostics::Decals`.

### 4.3 Unified Stage 1 Receiver Prep, DBuffer Composition & Temporal History Validity

1. **Zero-Decal Bypass & Stage 1 Receiver Prep (`ReceiverGeomNormal` + `ReceiverLayerMask`):**
   - **Zero-Decal Bypass:** Whenever `activeViewDecals.empty()` or `EffectiveDecalRoute != NativeDBuffer`, skip Stage 1 Pre-Opaque Prepass and Stage 2 `DecalBufferPass`, bind 1x1 neutral zero fallbacks to `t13..t15, space4`, and run `DecalClearCorrespondenceCS` for 1 frame on `> 0 -> 0` transitions so removing the last decal invalidates TAA cleanly.
   - **Receiver Class Encoding in `Stage1GeomNormal.w`:** `0.0` = sky/empty; **`1.0`** = static/Visibility mesh (`VisBufferStage1Extract` / non-skinned `PSReceiverPrepMain`); **`2.0`** = skeletal mesh (skinned `PSReceiverPrepMain` via `EngineDecalReceiver b9`, and ready for M29 `ComputeDeformedArenaVisBuffer`).
   - **M26 WPO Nanite Support in Stage 1:** Static and quantized `CDGQ` v2 VisBuffer meshes extract geometric normals via `VisBufferStage1Extract.hlsl`. When a Visibility view with active decals also contains active `MaterialGraph` **WPO** dispatches (`VisMaterialGraphEvaluate` with `KITE_MATERIAL_GRAPH_HAS_WPO`), per-layout `VisBufferStage1ExtractWPO_<Hash>` compute shaders evaluate `KiteEvaluateWPO(..., u_Time)` (with `EngineWind b12`) so Stage 1 geometric normals and barycentrics match displaced geometry identically.
   - **Unified `GTAO` Ordering:** When both `GTAO` and active decals are enabled, `GTAOPass` runs strictly **after** Stage 1 publishes final `SceneDepth` and `Stage1GeomNormal`, and `ForwardOpaquePass` runs with `DepthFunc::Equal` / `DepthWrite::Off`.
2. **`DecalBufferPass` (`DecalTileCullCS` -> `DecalProjectCS`, `BindlessTier >= 1`):**
   - Filters `(receiverLayerMask & decal.LayerMask) != 0`, checks `AffectStaticMeshes` / `AffectSkeletalMeshes` against `Stage1GeomNormal.w`, clips in `[-0.5, +0.5]^3`, computes analytic depth-ray `SampleGrad` derivatives, applies grazing + distance fade, and composites independently via premultiplied-Over:
     - **BaseColor (`t13, RGBA16_SFLOAT`):** `rgb = premulAlbedo`, `a = accumAlbedoA`.
     - **Normal (`t14, RGBA16_SFLOAT`):** Gram-Schmidt orthonormalizes `(DecalTangent, DecalBitangent)` onto `geomN`, accumulates WS normal, and stores **`KiteOctEncodeNormal(normalize(accumNormal))` in `.rg`**, `replaceWeight` (`0 = RNM`, `1 = LinearBlend`) in `.b`, and `accumNormalA` in `.a`.
     - **Roughness & Metallic (`t15, RGBA8_UNORM`):** `r = premulRoughness`, `g = accumRoughA` (gated by `KITE_DECAL_CHANNEL_ROUGHNESS` and `OverrideRoughness`), `b = premulMetallic`, `a = accumMetalA` (gated by `KITE_DECAL_CHANNEL_METALLIC` and `OverrideMetallic`).
3. **Common Surface Composition (`KiteApplyDecalDBuffer` & `KiteApplyDecalDBufferNormal` in `DecalCommon.hlsli`):**
   - Called identically by `VisMaterialEvaluate.hlsl`, `VisMaterialGraphEvaluate.hlsl`, `VisBufferResolve.hlsl`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, and `SurfaceNormal.hlsl`.
   - `KiteApplyDecalDBuffer` un-premultiplies BaseColor (`t13`), Roughness (`t15.rg`), and Metallic (`t15.ba`) independently, and decodes `t14.rg` via `KiteOctDecodeNormal` + `KiteReorientDecalNormalOnSurface(geomN, N, decN, t14.a, t14.b)` (`1` texture fetch in `KiteApplyDecalDBufferNormal`).
   - Post-decal shading normals flow to `m_OpaqueSceneNormal` (`SurfaceNormalVisCopy` for VisBuffer, `SurfaceNormalStage` for Forward/Skeletal) and into `SSRPass`/`PlanarReflectionPass`.
4. **Temporal History Validity & Nanite Motion Vectors (`DecalCorrespondenceHash[2]` + `MotionVectorsVisComposite`):**
   - Each view's ping-pong **`DecalCorrespondenceHash[2]`** (`R32_UINT`) in `m_DecalViewHistories` is keyed by **`(viewKey, width, height)`** (matching `CaptureCoordinator` and `VisibilityBufferScenePass`), retired cleanly in `RHISceneRenderer::RetireView(viewKey)`, and reset on resize, camera cut, or `DeviceEpoch` increment.
   - `DecalProjectCS` hashes `{DecalIDHash, MatGen, WorldToLocalHash, Flags, QuantizedLocalUV}` for moving/static receivers under decals (`0u` if unaffected).
   - For Forward+ / Skeletal pixels, `Velocity.hlsl` (`space2` `t0`/`t1`) emits `PreviousDepth = -1.0` on `currHash != prevHash`.
   - For Visibility Buffer (`HandledByVisibilityBuffer`) pixels, `VisMaterialEvaluate` and `VisMaterialGraphEvaluate` already compute dual-time `t`/`t-1` WPO motion vectors and mix `g_DecalCorrespondenceHash` (`t8, space8`) into `out_CorrespondenceID` / `out_ReceiverMotionValidity`. **`MotionVectorsVisComposite`** copies valid VisBuffer pixels into `Velocity` + `MotionPreviousDepth` (setting `PreviousDepth = -1.0` when `validity < 0.5`), allowing `MotionVectorsStage` to skip `HandledByVisibilityBuffer` items (parity for M26 WPO + Decals + elimination of redundant CPU Nanite re-rasterization).

---

## 5. Production Pass Graph Ordering (`M28GraphContract`) & M16 RT Boundaries

```mermaid
flowchart TD
    Extract["SceneExtraction (Probes, Sorted Decals, M17 Layer + ReceiverMask)"] --> Upload["GPU Upload, Arena Admission, ClusterLightCull (space3)"]
    Upload --> VisPhase["VisBuffer DAGSelect, Phase1/2 Raster, SWRaster64, VisBufferDepthExport"]
    VisPhase --> Stage1Vis["If Decals Active: VisBufferStage1Extract + WPO Extract"]
    Upload --> PreOpaqueFwd["If Decals Active: ForwardOpaque PreOpaqueReceiverPrep"]
    Stage1Vis --> PreOpaqueFwd
    PreOpaqueFwd --> GTAO["GTAOPass (After Stage 1 Depth + GeomNormal Ready)"]
    GTAO --> DecalCull["If Decals Active: DecalTileCullCS (16x16 tiles, <= 32/tile)"]
    DecalCull --> DecalProj["DecalProjectCS (DBuffer t13..t15 space4 + CurrDecalHash)"]
    GTAO -. "Gated M16 RT" .-> RTAS["M16 BLAS/TLAS Trace (Secondary Hit = Hit Material)"]
    DecalProj --> FwdOpaque["ForwardOpaquePass (Depth Equal if Decals Active, SSS, Reads DBuffer)"]
    FwdOpaque --> VisBin["VisBinClassify"]
    VisBin --> VisMat["VisMaterialEvaluate + VisMaterialGraphEvaluate (Reads DBuffer + DecalHash t8 space8)"]
    VisMat --> VisLight["VisDeferredLighting (Reads Probes/Oct space4 + GBuffer, Writes HDR + Env/Resp u11..u12)"]
    RTAS -. "Camera Receiver Uses Decal Normal/Roughness" .-> VisLight
    VisLight --> SurfMV["SurfaceNormalVisCopy + MotionVectorsStage + MotionVectorsVisComposite"]
    SurfMV --> PostOpaque["SSS, SSR, Planar, FroxelFog"]
    PostOpaque --> Trans["TransparentForward+, Refractive MaterialGraphs, VFXTranslucent"]
    Trans --> Post["TAA, ToneMapping, FXAA, ReflectionCapture (FilterCaptureWorld)"]
```

### 5.1 Four-stage graph contract (`M28PassKind` / `ValidateM28PassOrder`)

Rename legacy `M24PassKind` / `ValidateM24PassOrder` (`GeometryVisibilityPolicy.hpp/.cpp`) to **`M28PassKind` / `ValidateM28PassOrder`**, asserting strict pass ordering before `m_PassScheduler.Execute()` across both M26 two-stage Visibility (`VisibilityDepthExport` -> `Stage1Extract [+ WPO]` -> `PreOpaqueReceiverPrep` -> `GTAO` -> `DecalTileCull` -> `DecalProject` -> `ForwardOpaque` -> `VisMaterialEvaluate` -> `VisDeferredLighting` -> `MotionVectors` + `MotionVectorsVisComposite` -> `TransparentAndRefraction` -> `PostProcess`) and Forward-only routes.

### 5.2 M16 RT integration boundary

When M16 RT (`RT-08D`) is active, camera-visible RT receiver shading consumes decal-modified albedo/normal/roughness/metallic from `t13..t15, space4`, while RT ray origin & shadow bias use unperturbed `Stage1GeomNormal`. Secondary RT closest-hit shaders evaluate the hit geometry's own material directly without projecting decals. While `M16 RT` remains `DEFERRED`, M28 verifies camera-visible decal parity under `RT Off + raster fallback` and deterministic secondary-hit base-material behavior via unit fixtures.

---

## 6. Unified Material Graph & Effective View Route Matrix (`M28-03`)

`ResolveEffectiveViewRoute()` (`GeometryVisibilityPolicy.hpp`) resolves all effective routes before command recording without mutating authored `SceneRenderSettings`:

| View / Material Context | Hardware / Policy Condition | `EffectiveGeometryRoute` | `EffectiveMaterialRoute` | `EffectiveProbeStorageMode` / `EffectiveDecalRoute` |
| :--- | :--- | :--- | :--- | :--- |
| **Built-in Opaque & Cutout** | D3D12/Vulkan, `BindlessTier >= 1`, `MSAA == 1`, Admitted Meshlets (`Auto` check) | `VisibilityTaskMesh` or `VisibilityIndexedIndirect` | `BindlessSpace9` | `Octahedral` (opt-in) or `Cubemap` / `NativeDBuffer` (`VisMaterialEvaluate` -> `VisDeferredLighting`, bypassed if 0 decals) |
| **Supported Opaque / Cutout / WPO `MaterialGraph`** | D3D12/Vulkan, `BindlessTier >= 1`, `<= 8` textures, `MSAA == 1`, M26 eligible graph | `VisibilityTaskMesh` or `VisibilityIndexedIndirect` | `BindlessSpace9` | `VisMaterialGraphEvaluate_<Hash>` (+ `VisBufferStage1ExtractWPO` when WPO + Decals active) -> `VisDeferredLighting` |
| **SSS `MaterialGraph` in Hybrid View** | `!useSSS` global VisBuffer disable lifted; `SurfaceType::Opaque` + SSS enabled | `ForwardOpaquePass` (`MaterialSurface.hlsl` sharing `SceneDepth` with `VisBuffer`) | `BindlessSpace9` or `FixedSlotSpace1` | `Cubemap` or `Octahedral` / `NativeDBuffer` (non-SSS built-in & supported graphs stay on `Visibility*`) |
| **Unsupported Bindless / High Texture / Custom HLSL** | `BindlessTier == 0`, `> 8` textures, or custom HLSL (`ClassifyMaterialVisibilityEligibility`) | `GPUCulledIndexedIndirectLOD` (Forward fallback) | `FixedSlotSpace1` | `Cubemap` or `Octahedral` / `NativeDBuffer` if `BindlessTier >= 1`, else `FallbackBaseSurface` (`decal_requires_bindless_space9_tier1`) |
| **Refractive / Transparent Graph** | `SurfaceType::Transparent` or `UsesRefraction` | `TransparentAndRefractionPass` | `FixedSlotSpace1` | Evaluates probes; consumes finished decal-lit `OpaqueSceneColor` (does not receive DBuffer) |
| **Skeletal Actor (`space6`)** | `HasSkeletalMeshes = true` (pre-M29 default; M29 adds opt-in `ComputeDeformedArenaVisBuffer`) | `GPUCulledIndexedIndirectLOD` (`space6` Forward+ shared depth) | `FixedSlotSpace1` | `Cubemap` or `Octahedral` / `NativeDBuffer` (`Stage1GeomNormal.w = 2.0`, `ApplyDecalDBuffer`) |
| **VFX `Particle*` Material Graph** | `M20` `VFXTranslucentPass` (`space7`) | `VFXTranslucentPass` (Compute indirect) | `FixedSlotSpace1` / `space7` | Evaluates probes (`space4` `t0..t15`); consumes decal-lit opaque scene color |
| **Material Studio & Asset Preview** | `RenderViewKind::AssetPreview` (`AssetPreviewPanel`, `MaterialGraphStudioPanel`) | Matches scene policy (`Visibility*` / `ForwardOpaquePass`) | `BindlessSpace9` / `FixedSlotSpace1` | Preview HDRI/probe lighting; live UI readout of `EffectiveRouteReport` + probe & decal eligibility diagnostics |
| **Probe / Planar Sub-Capture** | `IsSubCapture = true` (`CaptureCoordinator`) | `GPUCulledIndexedIndirectLOD` (M23 sub-capture policy) | `FixedSlotSpace1` | Re-entry guards exclude self-probe; keyed by `(viewKey, width, height)`; `CaptureViewStateGuard` preserves all main-view decal/route state |
| **MSAA > 1, `BindlessTier == 0`, or `DecalsOff`** | `EffectiveMSAASamples > 1`, `BindlessTier == 0`, or `!EnableDecals` | `GPUCulledIndexedIndirectLOD` or `CPUForward` | `BindlessSpace9` / `FixedSlotSpace1` | `NativeDBuffer` disabled (`FallbackBaseSurface` or `BypassedIdle` + explicit diagnostic reason) |
| **Forced `CPUForward` Compatibility** | `GeometryRouteMode::CPUForward` (D3D12/Vulkan) | `CPUForward` | `FixedSlotSpace1` | `Cubemap` baseline / `FallbackBaseSurface` (`Decal` & `RT` fallback diagnostics reported; authored data round-trips) |

---

## 7. Reproducible Fixtures, Telemetry, Export Gate & M29/M30 Handoffs

M28 freezes three canonical test fixtures (built via code-driven scene builders and packaged/cooked via `KiteCooker` into `KTPK` v2):

1. **`M28_ProbeParityAndOctahedral`:** Overlapping Box & Sphere dynamic/static `ReflectionProbeComponent`s (`BlendDistance > 0`), parallax walls, roughness sweep `{0.04..1.0}` across Forward & M26 two-stage Visibility routes, and forced capture-failure/replacement.
2. **`M28_LayeredDecalsAndMasks`:** Stacked overlapping `DecalVolumeComponent`s (`Priority`/`SortOrder` ties, independent `BaseColor`/`Normal`/`Roughness`/`Metallic` channels, `OverrideRoughness`/`OverrideMetallic`, `ReorientedNormalMapping` vs `LinearBlend`, grazing fade), M17 `LayerComponent` + `DecalReceiverMask` + `AffectStaticMeshes`/`AffectSkeletalMeshes` exclusions, skeletal `space6` + opaque + cutout + WPO `MaterialGraph` receivers, moving camera + moving/despawning decals + moving receivers under static decals across TAA history boundaries, tile overflow (`> 32`/tile), and `KTPK` v2 export.
3. **`M28_IntegratedSceneUnification`:** Combined scene exercising M16 opaque, cutout, sheen, SSS, clearcoat/anisotropy, WPO, and refractive Material Graphs, M18 Canvas2D HUD (`rt://` overlay), M19 skeletal actors, M20 `Particle*` VFX, M21 Prefab Variants, M26 Nanite two-stage VisBuffer + `CDGQ` + SW raster, M32 `EngineWind b12`, and M28 Probes + Decals across Editor/Studio Preview, Probe/Planar sub-captures, loose Runtime, `KTPK` v2 Runtime (`scripts/verify_runtime_export.py`), and forced `CPUForward`.

### M24 Telemetry, M29 & M30 Handoffs

Upon closure (`M28-E2`), M28 archives and hands off directly to [M29 Virtual Shadow Maps](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) and [M30 Performance Profiling, Parity & Master Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md):
- **To M29:** `<= 64`-DWORD Root Signatures (`ForwardOpaquePass` 55–56/64, `VisDeferredLighting` 20/64), preserved `space2`/`space4` ABI, `Stage1GeomNormal.w = 2.0` receiver-class slot ready for opt-in `ComputeDeformedArenaVisBuffer`, and clean `VisDeferredLighting` indirect specular/reflection outputs.
- **To M30:** Frozen fixtures, effective-route matrix, M24 `Profiler` pass timestamps (`PreOpaqueReceiverPrep`, `VisBufferStage1Extract`, `DecalTileCull`, `DecalProject`, `OctahedralPrefilter`, `VisMaterialEvaluate`, `VisDeferredLighting`, `MotionVectorsVisComposite`, `ForwardOpaque`, `SSR`, `Planar`), M24 `MemoryTelemetryRegistry` transient aliasing savings (`allowAlias = true`), `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md`, `docs/reviews/M28_SCENE_RENDERING_SCORECARD.md`, and `docs/reviews/M28_CLOSURE_REPORT.md`.
