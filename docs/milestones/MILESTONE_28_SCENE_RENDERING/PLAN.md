# Milestone 28 — Advanced Scene Rendering (Decals, Reflection Probes & Route Unification) Plan

**Status** — **Paused at `C28-07.1`** (`79c3b90f` — Waves 0–2 & `C28-07.1` landed pre-pause on `main`; ready to resume on post-M24/M25/M26/M31/M32 `main` at `950f6264` starting with **Wave 3A** hardening & regression restoration, followed by **Wave 3B** and **Wave 4**).
**Execution Structure** — **6 Release Waves / 12 Batches (`M28-A1`..`M28-E2`, split into `24` Atomic Checkpoints)** across Phase `57` (`57.0` Shared Contracts & Authoring, `57.1` `M28-01` Reflection Probes & Octahedral Evaluation, `57.2` `M28-02` Projected Decal Volumes, `57.3A` Post-M24/M25/M26 Hardening, Bug Closure & Regression Restoration, `57.3B` `M28-03` Unified Material Routes, Studio Preview & Compatibility, `57.4` Consolidated Matrix, Soak, Export & Closure), covering **`25` canonical atomic leaves (`C28-01.1`..`C28-07.1`, `C28-07.0a`..`C28-07.0d`, `C28-07.2`..`C28-09.3`)**.
**Baseline** — Post-M24/M25/M26/M27/M31/M32 `main` (`950f6264`): accepted M14/M15 raster baseline, accepted M16 Material Graph Studio (`MAT-A`..`MAT-E` at `6b189a10`), completed M17–M23, **M24** (`7a94bbeb`: 100% RHI-native, `RHIShaderLibrary` VFS, Profiler & MemoryTelemetryRegistry), **M25** (`ab0e62e7`: `PropertyReflection` Tier-2 codecs, decomposed Editor/UI/`CaptureCoordinator`, Batch `PluginServices`), **M26** (`6966d22d`: two-stage `VisMaterialEvaluate` + `VisMaterialGraphEvaluate` + `VisDeferredLighting`, quantized `CDAG` v2, 64-bit SW raster + `VisBufferDepthExport`, `VPAG` streaming), **M27** (`09bf7f75`), **M31**, and **M32** (`EngineWind b12`).
**Release Dependencies & Clean-Slate `Tests/` Context** —
1. **Sequential Dependencies Completed:** `M23` (`186b52d9`), `M24` (`7a94bbeb`), `M25` (`ab0e62e7`), and `M26` (`6966d22d`) have all landed on `main`, and M26 preserved M28's `space4 t9..t15`, `t8, space8`, and `u11..u12, space2` ABI slots across two-stage `VisMaterialEvaluate` + `VisDeferredLighting`.
2. **Why Wave 3A Is Mandatory Before `C28-07.2`:** During the clean-slate `Tests/` purge (`aab4b746` / `4b120157`), all legacy pre-pause M28 test suites (`KiteM24*Tests`) and `M24_OCTAHEDRAL_EVALUATION.md` were removed from `main`. In addition, codebase audit against post-M26 `main` identified 6 concrete implementation defects/drift items (Roughness/Metallic coupling in `t15`, missing M17 `LayerComponent` AND masking, unimplemented `AffectStaticMeshes`/`AffectSkeletalMeshes` & `OverrideRoughness`/`OverrideMetallic`, `allowAlias = false` wasting ~64 MB transient VRAM, incomplete `CaptureViewStateGuard` & missing `RetireView` cleanup for `m_DecalViewHistories`, and missing WPO Stage 1 extract / Nanite `MotionVectorsVisComposite`). **Wave 3A (`M28-D0.1`..`M28-D0.4`) closes every defect and restores lean CTest-labeled verification before Wave 3B/4.**
3. **M16 RT-08D Deferred Policy:** The complete **M28 raster scope** runs under `RT Off + raster fallback`; live `M16 RT-On` checks remain **`DEFERRED (pending M16 RT)`** until M16 RT activates.
**Watchdog & Build/Test Governance** —
- Wrap every multi-second build, CTest, native GPU test, capture, benchmark, and export command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`GEMINI.md`](../../../GEMINI.md).
- Use `-j 8` for builds (`cmake --build build --config <Config> -j 8`) and CPU CTest runs (`-L cpu -j 8`); run GPU CTest suites sequentially (`-L gpu -j 1`).
- Keep default CTest runs lean (short sanity defaults; opt-in CLI flags such as `--frames`, `--no-validation`, `--full-eval`, `--report-file` for heavy 1,000-frame scorecards & A/B evaluations).
**Architecture** — [Scene rendering, reflection probes, decals, and route unification](ARCHITECTURE.md).

---

## 1. Product boundary, dependencies & upstream handoffs

M28 integrates **reflection probes**, **projected decal volumes**, and **accepted Material Graphs** with the post-M26 two-stage Visibility Buffer and Forward+ renderer under one receiver and material contract shared by raster and applicable M16 RT consumers.

- **Upstream Owners Preserved (Zero Duplication):**
  - **M15** owns `ReflectionProbeComponent`, Box/Sphere influence/parallax math (`ReflectionService`), `CaptureCoordinator`, `CubemapCapture.hlsl` / `CubemapPrefilter.hlsl`, `SSRPass`, and `PlanarReflectionPass`.
  - **M16** owns Material Graph Studio (`MAT-A`..`MAT-E`), `PBRMasterOutput`, BLAS/TLAS acceleration structures, and RT hit shading (`RT-01`..`RT-09`, `DEFERRED`).
  - **M17–M22** own 32-bit `LayerComponent`, `EntityStateComponent`, `CameraDirector`, `Canvas2D`/`rt://`, `space6` skeletal skinning, `VFX` (`space7`/`FilterCaptureWorld`/collision normals), `SceneDataDocument`/`AssetKind::Prefab`/`SceneTransactionHistory`/`CookGraphBuilder`/`KTPK` v2, and CPU simulation scaling.
  - **M23** owns `Engine/SceneRendering`, `UnifiedGeometryArena` (`space8`), `VisibilityBufferScenePass`, `ClusterLightCulling` (`space3`), `RHIBindlessRegistry` (`space9`), and `ResolveEffectiveViewRoute`.
  - **M24** owns 100% RHI-native backends, `RHIShaderLibrary` VFS + `VfsDxcIncludeHandler` shader hot-reload, `Kite::Engine` DLL + Shipping `KiteRuntime.exe`, `Profiler` & `MemoryTelemetryRegistry`, and `RenderWorld::DebugLines`.
  - **M25** owns `PropertyReflection` Tier-2 `ReflectedComponentCodec`, `ComponentInspectorRegistry`, decomposed `Editor/src/Services/*` & `CaptureCoordinator_*.cpp`.
  - **M26** owns two-stage `VisMaterialEvaluate` + `VisMaterialGraphEvaluate` + `VisDeferredLighting` (`R32_UINT` `packedVisID`, `Cutout`, `WPO`), quantized `CDAG` v2, 64-bit SW raster + `VisBufferDepthExport`, and `VPAG` streaming.
  - **M32** owns deterministic `WindField` + `cbuffer EngineWind : register(b12, space0)`.
- **M28 Ownership:** Probe parity across Visibility/Forward & derived **POT Octahedral** evaluation (`M28-01`), end-to-end **Projected Decal Volumes** (`M28-02`), post-M24/M25/M26 hardening & regression restoration (`Wave 3A`), and **Integrated Route Unification & Acceptance** (`M28-03`) handing frozen fixtures, tolerances, and scorecards to [M29 Virtual Shadow Maps](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) and [M30 Performance & Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md).

---

## 2. Release waves and atomic checkpoint schedule

Six release waves decompose the `12` batches (`M28-A1`..`M28-E2`) into **`24` single-responsibility Atomic Checkpoints** covering all **`25` canonical leaves**. Section 3 carries the canonical acceptance checklist.

### Wave 0 — Shared contracts, `space4` ABI & pure-CPU authoring foundation *(Landed pre-pause at `79c3b90f` — re-verified in Wave 3A)*

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M28-A1** | Shared | `01.1`, `01.2` | `Engine/Core` (`Types.hpp`), `Engine/RHI` (`RHIViewTargets.cpp`), `Engine/Renderer` (`DecalData.hpp`, `GPUInstanceData.hpp`, `MaterialSurfaceShader.cpp`, `GeometryVisibilityPolicy.hpp`, `RenderBackendPolicy.hpp`, `RenderDiagnostics.hpp`, `SceneRenderSettings.hpp`), `Engine/SceneRendering` (`VisibilityBufferPass.cpp`, `Passes/ForwardOpaquePass.cpp`, `Passes/SceneDrawListBuilder.cpp`, `Passes/VFXTranslucentPass.cpp`) | Freeze `space4` `t0..t15` float SRV layout (`<= 64` D3D12 DWORDs; `0` new Root DWORDs), `u_DecalCorrespondenceHash` (`t8, space8` / `Velocity` `space2`), `PrefilterInfo.zw`, `GPUDecalVolume` (`160B`), `DecalPassConstants` (`256B`), `GPUInstanceData::ClusterAndReserved.w` (`DecalReceiverMask`), DBuffer formats, `RHIViewTargets` `Storage` UAV flags, and `EffectiveProbeStorageMode`/`EffectiveDecalRoute`. |
| **M28-A2.1** | `M28-02` | `02.1` | `Engine/Scene` (`DecalComponents.hpp`, `LightingComponents.hpp`, `Components.hpp`, `AnimationComponents.hpp`, `SceneComponentCodecs.cpp`, `PrefabComposer`, `SceneTransactionHistory`) | Pure-CPU `DecalVolumeComponent`, `ReflectionProbeComponent::StorageMode`, `ReceiveDecals`/`DecalReceiverMask` on `MeshInstance3D` & `SkeletalMeshComponent`, serialization codecs, Prefab Variants, and zero-disk Undo/Redo with zero `Scene -> SceneRendering` leakage. |
| **M28-A2.2** | `M28-02` | `02.2` | `Engine/Asset` (`MaterialGraphHLSL.*`), `Engine/MaterialGraphCompiler`, `Engine/Cooker` (`CookGraphBuilder.cpp`), `Engine/SceneRendering` (`SceneExtraction.cpp`) | `ValidateDecalMaterialEligibility()` + `ExtractDecalMaterialRecord()`, `CookGraphBuilder` decal material edges/lints via `SceneDataDocument`, and frustum-culled sorted `RenderDecalVolume` extraction. |

### Wave 1 — Reflection probe integration & octahedral evaluation *(Landed pre-pause at `79c3b90f` — re-verified in Wave 3A)*

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M28-B1.1** | `M28-01` | `03.1` | `Engine/RHI` (`RHIViewTargets.cpp`), `Engine/SceneRendering` (`VisibilityBufferPass`, `EnvironmentCoordinator`, `SSRPass`, `PlanarReflectionPass`), `VisBufferResolve.hlsl`, `VisBufferBinning.hlsl`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl` | Wire live `EnvironmentCoordinator` probe/GTAO/DDGI SRVs, enable `RHITextureUsage::Storage` on `ReflectionEnvironment`/`ReflectionResponse`, write `u11..u12, space2` UAVs, and publish post-decal shading normals to `SSR`/`Planar`. |
| **M28-B1.2** | `M28-01` | `03.2` | `Engine/SceneRendering` (`CaptureCoordinator_*.cpp`, `ReflectionCapturePass`), `Engine/Cooker` (`KTPK` v2) | Probe capture lifecycle, `FilterCaptureWorld` exclusions, `IsCaptureFeedbackTexture` / `FillCaptureFeedbackHandles` guards, `CachedWorldMeshStamps` decal hashing, `CaptureViewStateGuard`, LRU budget, failed-capture retention, and `KTPK` v2 persistence. |
| **M28-B2.1** | `M28-01` | `04.1` | `Engine/Resources/Shaders/OctahedralPrefilter.hlsl`, `ReflectionProbeCommon.hlsli`, `CaptureCoordinator_Prefilter.cpp`, `EnvironmentCoordinator.cpp` | Derived POT equal-area Octahedral prefiltering (`Cube N -> Oct 2*N`, coarsest mip `>= 4x4`, 1-texel mirrored border gutters `t9..t12, space4`), 2-tap manual trilinear per-mip UV remapping, atomic generation swap, and automatic Cubemap fallback. |
| **M28-B2.2** | `M28-01` | `04.2` | `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md` | Pre-M26 evaluation yielded **`Hold (Cubemap Default)`** (archived at `79c3b90f:docs/reviews/M24_OCTAHEDRAL_EVALUATION.md`, purged during clean-slate `Tests/` reset; re-executed & archived as `M28_OCTAHEDRAL_EVALUATION.md` on M26 `VisDeferredLighting` in **`M28-D0.4`**). |

### Wave 2 — Projected decal volumes *(Landed pre-pause at `79c3b90f` — hardened & re-verified in Wave 3A)*

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M28-C1.1** | `M28-02` | `05.1` | `Engine/SceneRendering` (`Passes/GeometrySurfacePass.*`, `Passes/VisibilityBufferScenePass.*`, `Passes/ForwardOpaquePass.*`, `RHISceneRendererPasses.cpp`, `VisBufferStage1Extract.hlsl`) | Zero-decal-bypassed Stage 1 pre-opaque `Depth + Stage1GeomNormal + Stage1LayerMask` prepass, `VisBufferStage1Extract`, unified post-Stage-1 `GTAOPass`, and `ForwardOpaquePass` `DepthFunc::Equal`/`DepthWrite::Off`. |
| **M28-C1.2** | `M28-02` | `05.2` | `Engine/SceneRendering` (`Passes/DecalBufferPass.*`), `DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl` | `16x16` tile depth-bounds culling (`<= 32`/tile, `<= 256`/view, deterministic overflow clamping) and `space9`-bindless DBuffer compute projection (`t13..t15, space4`, OBB clip, analytic `SampleGrad`, grazing fade, Gram-Schmidt TBN). |
| **M28-C1.3** | `M28-02` | `05.3` | `DecalCommon.hlsli`, `SurfaceLightingCommon.hlsli`, `VisBufferResolve.hlsl`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `SurfaceNormal.hlsl` | Shared `KiteApplyDecalDBuffer` / `KiteApplyDecalDBufferNormal` across Visibility and Forward+, preserving `SceneDepth`, `ObjectID`, geometric normal, and `Velocity`. |
| **M28-C2.1** | `M28-02` | `06.1` | `DecalProjectCS.hlsl`, `Velocity.hlsl`, `TAA.hlsl`, `DecalBufferPass.cpp`, `DecalClearCorrespondenceCS.hlsl` | Per-view ping-pong `DecalCorrespondenceHash[2]` (`space2` + `t8, space8`), 1-frame `0u` clear on `>0 -> 0` decal removal, forced downgrades, reload retention, and RT boundary policy. |
| **M28-C2.2** | `M28-02` | `06.2` | `Engine/UI` (`CustomComponentInspectors_Rendering.cpp`, `EntityInspector.cpp`, `SceneHierarchyPanel.cpp`), `Editor/src/Services/ViewportGizmos.cpp`, `Engine/Scene` (`DecalProjectionHelper.*`) | Decal Inspector UI + live eligibility diagnostics, Hierarchy creation, 3D wireframe OBB + `-Z` arrow gizmo, and M20 collision-normal helper. |
| **M28-C2.3** | `M28-02` | `06.3` | `Engine/Cooker` (`ShaderPrewarmer.cpp`), `Engine/RHI` (`RHIShaderLibrary`) | Prewarm DXIL/SPIR-V for `OctahedralPrefilter`, `DecalTileCullCS`, `DecalProjectCS`, `DecalClearCorrespondenceCS`, `ForwardPBR`, `MaterialSurface`, `VisBufferResolve`, and M26 two-stage shaders into `.kiteshader`. |

### Wave 3A — Post-M24/M25/M26 Hardening, Bug Closure & Regression Restoration (`M28-D0.1`..`M28-D0.4`)

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M28-D0.1** | Hardening | `07.0a` | `Engine/Core` (`Types.hpp`), `Engine/Renderer` (`DecalData.hpp`), `Engine/Scene` (`DecalComponents.hpp`, `SceneComponentCodecs.cpp`), `Engine/SceneRendering` (`SceneExtraction.cpp`, `Passes/DecalBufferPass.cpp`), `Engine/UI` (`CustomComponentInspectors_Rendering.cpp`), `DecalCommon.hlsli`, `DecalProjectCS.hlsl`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `VisMaterialEvaluate.hlsl`, `VisMaterialGraphEvaluate.hlsl`, `VisBufferResolve.hlsl`, `VisBufferStage1Extract.hlsl` | Decouple `Metallic` from `Roughness`: add `DecalChannelMask::Metallic`, encode `KiteOctEncodeNormal` in `t14.rg` + replace weight in `t14.b` + normal opacity in `t14.a` (`1`-fetch `KiteApplyDecalDBufferNormal`), pack independent Roughness (`.rg`) + Metallic (`.ba`) in `t15`, wire `OverrideRoughness`/`OverrideMetallic`, AND M17 `1u << GetEntityLayerIndex()` with `DecalReceiverMask` in `SceneExtraction.cpp`, encode `Stage1GeomNormal.w` receiver class (`1.0` static, `2.0` skeletal) & enforce `AffectStaticMeshes`/`AffectSkeletalMeshes`, unify `EffectiveSortOrder`, and update M25 Tier-2 codec + Inspector UI. Pass `KiteM28ContractAndPolicyTests` + `ReflectionAndSerializationTests`. |
| **M28-D0.2** | Hardening | `07.0b` | `Engine/Renderer` (`GeometryVisibilityPolicy.hpp/.cpp`), `Engine/SceneRendering` (`RHISceneRenderer.hpp/.cpp`, `RHISceneRendererPasses.cpp`, `Passes/CaptureCoordinator.hpp`, `CaptureCoordinatorInternal.hpp`) | Enable **`allowAlias = true`** on all 5 M28 transient targets (`Stage1GeomNormal`, `Stage1LayerMask`, `DBufferBaseColor`, `DBufferNormal`, `DBufferRoughMetal`) in `RenderTransientGraph` (~64 MB 1080p VRAM saved); extend `CaptureHostFrameRefs` + `CaptureViewStateGuard` to save/restore all `m_LastStage1*`/`m_LastDecal*`/`m_LastEffectiveViewRoute` host fields; key `m_DecalViewHistories` by `(viewKey, width, height)` with `RetireView(viewKey)` cleanup; rename `M24PassKind`/`ValidateM24PassOrder` -> `M28PassKind`/`ValidateM28PassOrder` covering M26 two-stage `VisMaterialEvaluate` + `VisDeferredLighting`. Pass `KiteM28ContractAndPolicyTests` + `check_architecture.py` (`0` violations). |
| **M28-D0.3** | Hardening | `07.0c` | `Engine/Resources/Shaders` (`VisBufferStage1Extract.hlsl`, new `VisBufferStage1ExtractWPO.hlsl`, new `MotionVectorsVisComposite.hlsl`), `Engine/SceneRendering` (`VisibilityBufferPass.*`, `Passes/VisibilityBufferScenePass.*`, `Passes/GeometrySurfacePass.*`, `RHISceneRendererPasses.cpp`), `Engine/Renderer` (`MaterialSurfaceShader.*`), `Engine/MaterialGraphCompiler`, `Engine/Cooker` (`ShaderPrewarmer.cpp`) | Add per-layout `VisBufferStage1ExtractWPO_<Hash>` (evaluating M26 `KiteEvaluateWPO` + M32 `EngineWind b12`) for WPO Nanite decal projection; add `MotionVectorsVisComposite` copying `ReceiverMotionValidity` (dual-time `t`/`t-1` WPO motion + `g_DecalCorrespondenceHash` invalidation `PreviousDepth = -1.0`) into `Velocity` + `MotionPreviousDepth` while `MotionVectorsStage` skips `HandledByVisibilityBuffer` items (eliminating redundant CPU Nanite re-rasterization and guaranteeing WPO + Decal TAA parity). Prewarm new shaders into `.kiteshader`. |
| **M28-D0.4** | Verification | `07.0d` | `Tests/CMakeLists.txt`, `Tests/src/` (`Test_M28ContractAndPolicy.cpp`, `Test_M28ReflectionProbes.cpp`, `Test_M28OctahedralEval.cpp`, `Test_M28DecalBuffer.cpp`), `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md` | Restore modern lean CTest-labeled (`cpu`/`gpu`) M28 test suite replacing purged legacy tests; re-verify all pre-pause contracts (`C28-01.1`..`C28-07.1`) and Wave 3A fixes (`C28-07.0a`..`C28-07.0c`) on M26 two-stage Nanite + M24 VFS + M25 Reflection + M32 Wind across D3D12 & Vulkan (Debug & Release); execute A/B Octahedral evaluation (`--full-eval` for full sweep) on two-stage `VisDeferredLighting` and archive `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md`. |

### Wave 3B — Integrated route unification, studio & compatibility (`M28-D1.1`..`M28-D2.2`)

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M28-D1.1** *(Pre-pause)* | `M28-03` | `07.1` | `Engine/SceneRendering` (`RHISceneRendererPasses.cpp`, `VisibilityBufferScenePass.cpp`, `SceneDrawListBuilder.cpp`, `VFXTranslucentPass.cpp`), `MaterialSurface.hlsl`, `VFXParticleUber.hlsl` | Landed at `79c3b90f` (`Auto` real `UnifiedGeometryArena` meshlet admission, lifted `!useSSS` global VisBuffer disable, `t9..t12 space4` wiring, billboard particle curvature fix); re-verified under M26 two-stage VisBuffer in `Test_M28RouteUnification.cpp`. |
| **M28-D1.2** | `M28-03` | `07.2` | `Engine/UI` (`AssetPreviewPanel.cpp`, `MaterialGraphStudioPanel*.cpp`), `Engine/SceneRendering` (`CaptureCoordinator_*.cpp`, `RenderService.cpp`), `Tests/src/Test_M28RouteUnification.cpp` | Surface live `EffectiveRouteReport`, per-probe `EffectiveStorageMode`/VRAM/fallback telemetry, and `ValidateDecalMaterialEligibility` diagnostics in `AssetPreviewPanel` & `MaterialGraphStudioPanel`; verify Preview-vs-Scene parity and sub-capture `CaptureViewStateGuard` isolation across valid, forced-failed, missing-input, and unsupported decal cases. |
| **M28-D2.1** | `M28-03` | `08.1` | `SceneRenderBridge`, `Runtime`, `Editor`, `Engine/UI2D`, `Tests/src/Test_M28RouteUnification.cpp` | Verify `CPUForward` / `BindlessTier == 0` compatibility (`0` RHI validation errors, clean fallback diagnostics), lossless `.kitescene`/Prefab/Material round-trip (including `Metallic` channel + overrides), M18 `Canvas2D`/`rt://` overlay isolation, and M24 `ProfilerPanel` / `MemoryTelemetryRegistry` counters. |
| **M28-D2.2** | `M28-03` | `08.2` | `RenderBackendPolicy`, `SceneRendering`, `Tests/src/Test_M28RouteUnification.cpp` | Verify forced capability downgrades (`CPUForward`, `GPUIndirectLOD`, `MSAA = 4`, `BindlessTier = 0 -> FallbackBaseSurface`, `DecalsOff`, `ProbeStorageMode::Cubemap`), live material/probe hot-reload (valid & invalid), missing files, continuous viewport resize, `RetireView` cleanup (zero view-history leak), and D3D12/Vulkan `DeviceEpoch` reset recovery. |

### Wave 4 — Consolidated matrix, soak, export & final closure (`M28-E1.1`..`M28-E2`)

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M28-E1.1** | `M28-03` | `09.1` | `Tests/src/Test_M28AcceptanceAndScorecard.cpp`, `scripts/verify_runtime_export.py`, `Editor`, `Runtime` | Freeze integrated candidate; execute Section 4 Verification Matrix on physical D3D12 & Vulkan (Debug & Release, including forced `CPUForward`), Material Studio Preview, `verify_runtime_export.py --configuration Release` (`5/5` Shipping `KTPK` v2 export gate), and headless GPU PNG captures across all 3 frozen `M28_*` fixtures. |
| **M28-E1.2** | `M28-03` | `09.2` | `Tests/src/Test_M28AcceptanceAndScorecard.cpp`, `docs/reviews/M28_SCENE_RENDERING_SCORECARD.md` | Execute `1,000`-frame steady-state soak (`--frames 1000 --no-validation` for timing + validated check: `memDelta <= 0`, `0` validation errors, `0` descriptor/lease/`m_DecalViewHistories` leaks), record M24 pass-level GPU timestamps and `RenderTransientGraph` aliasing VRAM savings, archive `M28_SCENE_RENDERING_SCORECARD.md`, and hand frozen thresholds/fixtures to M29 & M30. |
| **M28-E2** | `M28-03` | `09.3` | `docs/reviews/M28_CLOSURE_REPORT.md`, `PLAN.md`, `ROADMAP.md` | Consolidated verification & audit on final integrated source verifying all `25` leaves (`C28-01.1`..`C28-09.3`, including `C28-07.0a`..`07.0d`), running `check_architecture.py` (`0` violations), recording `NOT RUN` / `DEFERRED (pending M16 RT)` ledger, and closing M28. |

---

## 3. Canonical atomic checklist

Items `C28-01.1`..`C28-07.1` landed pre-pause (`79c3b90f`) and require re-verification + post-M26 hardening via Wave 3A (`C28-07.0a`..`C28-07.0d`). All Wave 3A, 3B, and 4 items remain `[ ]` until verified on final integrated source.

### Phase 57.0 — Shared Contracts, Register ABI & Pure-CPU Authoring Foundation

#### C28-01 — Register ABI, GPU structs & effective-route policy

- [x] **C28-01.1 — Freeze `space4` (`t0..t15`) float bindings, `space8`/`space2` correspondence slot, `PrefilterInfo`, and `M28GraphContract`.** *(Landed pre-pause at `79c3b90f`; re-verified post-M26/M32 in `C28-07.0b`/`C28-07.0d`.)*
- [x] **C28-01.2 — Freeze `DecalData.hpp` (`GPUDecalVolume`, `DecalPassConstants`), DBuffer formats, `GPUInstanceData` mask packing, and `DecalVolume` telemetry.** *(Landed pre-pause at `79c3b90f`; upgraded with independent `Metallic` channel + `OverrideRoughness`/`OverrideMetallic` + `allowAlias = true` in `C28-07.0a`/`C28-07.0b`.)*

#### C28-02 — Pure-CPU `DecalVolumeComponent`, persistence, cooker & extraction

- [x] **C28-02.1 — Implement pure-CPU `DecalVolumeComponent`, optional `ReflectionProbeComponent::StorageMode`, `ReceiveDecals`/`DecalReceiverMask`, Level 0/3 `SceneComponentCodec`, and Prefab/Undo integration.** *(Landed pre-pause at `79c3b90f`; migrated to M25 Tier-2 `ReflectedComponentCodec`; extended in `C28-07.0a`.)*
- [x] **C28-02.2 — Implement `ValidateDecalMaterialEligibility` + `ExtractDecalMaterialRecord`, `CookGraphBuilder` decal edges/lints, and frustum-culled sorted `SceneExtraction`.** *(Landed pre-pause at `79c3b90f`; M17 `LayerComponent` masking fixed and re-verified in `C28-07.0a`/`C28-07.0d`.)*

### Phase 57.1 — Reflection Probe Integration & Octahedral Evaluation (`M28-01`)

#### C28-03 — Unified Forward/Visibility reflection probe parity & capture lifecycle

- [x] **C28-03.1 — Wire real probe/GTAO/DDGI SRVs + `Environment`/`Response` UAVs in `VisibilityBufferPass` and unify SSR/Planar resolve across Visibility and Forward.** *(Landed pre-pause at `79c3b90f` and integrated into M26 `VisDeferredLighting.hlsl`; re-verified in `C28-07.0d`.)*
- [x] **C28-03.2 — Verify probe capture re-entry guards, `FilterCaptureWorld`, LRU cache eviction, failed-capture retention, and `KTPK` v2 persistence.** *(Landed pre-pause at `79c3b90f`; `CaptureViewStateGuard` extended to decal/route host refs in `C28-07.0b` and re-verified in `C28-07.0d`.)*

#### C28-04 — Derived POT octahedral storage & frozen A/B promotion gate

- [x] **C28-04.1 — Implement derived POT equal-area Octahedral prefiltering (`OctahedralPrefilter.hlsl`) with border gutters, two-tap trilinear sampling, and Cubemap fallback.** *(Landed pre-pause at `79c3b90f`; re-verified in `C28-07.0d`.)*
- [x] **C28-04.2 — Execute frozen Octahedral vs Cubemap A/B evaluation and record promotion decision.** *(Pre-M26 evaluation yielded `Hold (Cubemap Default)`; re-executed on M26 `VisDeferredLighting` and archived as `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md` in `C28-07.0d`.)*

### Phase 57.2 — Projected Decal Volumes (`M28-02`)

#### C28-05 — Pre-opaque receiver prepass, `DecalBufferPass` & shared surface composition

- [x] **C28-05.1 — Implement zero-decal-bypassed Stage 1 pre-opaque receiver prepass (`Depth + ReceiverGeomNormal + ReceiverLayerMask`) with zero regression.** *(Landed pre-pause at `79c3b90f`; WPO Nanite extract & `Stage1GeomNormal.w` receiver-class encoding added in `C28-07.0a`/`C28-07.0c`.)*
- [x] **C28-05.2 — Implement `DecalBufferPass` (`DecalTileCullCS` + `DecalProjectCS`) with receiver masks, clipping, analytic UVs, Gram-Schmidt TBN, and overflow clamping.** *(Landed pre-pause at `79c3b90f`; independent `Metallic`, overrides, and Static/Skeletal checks added in `C28-07.0a`.)*
- [x] **C28-05.3 — Integrate shared `ApplyDecalDBuffer` across Visibility Buffer and Forward+ (opaque, cutout, skeletal `space6`, `MaterialGraph`).** *(Landed pre-pause at `79c3b90f` and wired into M26 `VisMaterialEvaluate` / `VisMaterialGraphEvaluate`; Oct-normal + independent `Metallic` decode updated in `C28-07.0a`.)*

#### C28-06 — Temporal correspondence, RT boundary, Editor tooling & packaged parity

- [x] **C28-06.1 — Implement per-view ping-pong `DecalCorrespondenceHash[2]`, `Velocity`/`TAA` & `VisBufferResolve` invalidation, failure/downgrade handling, and M16 RT receiver/secondary-hit boundaries.** *(Landed pre-pause at `79c3b90f`; `(viewKey, width, height)`/`RetireView` and `MotionVectorsVisComposite` added in `C28-07.0b`/`C28-07.0c`.)*
- [x] **C28-06.2 — Deliver Editor decal tooling and M20 collision-normal orientation helper.** *(Landed pre-pause at `79c3b90f`, updated for M25 `ViewportGizmos.cpp` + `CustomComponentInspectors_Rendering.cpp`; extended in `C28-07.0a`.)*
- [x] **C28-06.3 — Prewarm M28 shaders (`.kiteshader`) and verify `KTPK` v2 packaged Runtime decal parity.** *(Landed pre-pause at `79c3b90f` and updated to `RHIShaderLibrary` VFS in M24; new Wave 3A shaders added in `C28-07.0c` and re-verified in `C28-09.1`.)*

### Phase 57.3A — Post-M24/M25/M26 Hardening, Bug Closure & Regression Restoration (`Wave 3A`)

- [ ] **C28-07.0a — Decouple Decal `Metallic` & `Roughness`, wire `OverrideRoughness`/`OverrideMetallic`, enforce M17 `LayerComponent` + `AffectStatic/Skeletal`, and unify `EffectiveSortOrder`.**
  - Add `DecalChannelMask::Metallic = 1u << 3` (`All = 0xFu`) in `Types.hpp` and `DecalComponents.hpp`; add `OverrideRoughness = false` and `OverrideMetallic = false` to `DecalVolumeComponent` and `RenderDecalVolume`, updating M25 Tier-2 `DecalVolumeComponent` `TypeDescriptor` (`SceneComponentCodecs.cpp`) and `CustomComponentInspectors_Rendering.cpp`.
  - Encode `KiteOctEncodeNormal(normalize(accumNormal))` into `t14.rg` (`u_DecalDBufferNormal`), `replaceWeight` (`0 = RNM`, `1 = LinearBlend`) into `t14.b`, and `accumNormalA` into `t14.a` so `KiteApplyDecalDBufferNormal()` completes in 1 texture load; store premultiplied Roughness + `accumRoughA` in `t15.rg` and premultiplied Metallic + `accumMetalA` in `t15.ba` so `KITE_DECAL_CHANNEL_ROUGHNESS` never alters receiver `Metallic`.
  - Pack `ChannelMask` (`0..3`), `NormalBlendMode` (`4`), `AffectStaticMeshes` (`5`), `AffectSkeletalMeshes` (`6`), `OverrideRoughness` (`7`), `OverrideMetallic` (`8`), and biased `EffectiveSortOrder = (Priority != 0) ? Priority : SortOrder` (`16..31`) in `PackDecalGPUFlags` / `GPUDecalVolume::TextureHandlesAndFlags.w`, and consume `RoughnessOverride`/`MetallicOverride` in `DecalProjectCS.hlsl`.
  - In `SceneExtraction.cpp`, AND `(1u << GetEntityLayerIndex(registry, entity))` with `mc.ReceiveDecals ? mc.DecalReceiverMask : 0u` for both static `MeshInstance3D` and `SkeletalMeshComponent`; encode `Stage1GeomNormal.w` receiver class (`1.0` static/VisBuffer, `2.0` skeletal via `EngineDecalReceiver b9`) and enforce `AffectStaticMeshes`/`AffectSkeletalMeshes` in `DecalProjectCS.hlsl`.
  - **PASS when** `KiteM28ContractAndPolicyTests` (`cpu`), `ReflectionAndSerializationTests` (`cpu`), and `KiteM28DecalBufferTests` (`gpu`) confirm zero `Metallic` bleed when only `Roughness` is enabled, working `OverrideRoughness`/`OverrideMetallic`, exact M17 `LayerComponent` & Static/Skeletal isolation, and unified `Priority`/`SortOrder` sorting on D3D12 & Vulkan.

- [ ] **C28-07.0b — Enable M28 `RenderTransientGraph` aliasing, close `CaptureViewStateGuard` + `RetireView` view leaks, and formalize `M28PassKind`.**
  - Set `allowAlias = true` on `Stage1GeomNormal`, `Stage1LayerMask`, `DBufferBaseColor`, `DBufferNormal`, and `DBufferRoughMetal` in `RHISceneRendererPasses.cpp` and verify zero barrier/aliasing hazards across D3D12 & Vulkan.
  - Extend `CaptureHostFrameRefs` (`CaptureCoordinator.hpp`) and `CaptureViewStateGuard` (`CaptureCoordinatorInternal.hpp`) to save and restore `m_LastStage1ReceiverNormal`, `m_LastStage1ReceiverMask`, `m_LastDecalDBufferBaseColor`, `m_LastDecalDBufferNormal`, `m_LastDecalDBufferRoughMetal`, `m_LastDecalCorrespondence`, `m_LastPrevDecalCorrespondence`, `m_LastDecalDBufferLayout`, `m_LastDecalDispatchWidth`, `m_LastDecalDispatchHeight`, and `m_LastEffectiveViewRoute`.
  - Key `m_DecalViewHistories` by `(viewKey, width, height)` (instead of raw pointer address) and erase matching entries in `RHISceneRenderer::RetireView(uint64_t viewKey)`.
  - Rename `M24PassKind` / `ValidateM24PassOrder` to `M28PassKind` / `ValidateM28PassOrder` in `GeometryVisibilityPolicy.hpp/.cpp` and `RHISceneRendererPasses.cpp`, explicitly covering M26 two-stage `VisMaterialEvaluate` + `VisDeferredLighting` and `MotionVectorsVisComposite`.
  - **PASS when** `KiteM28ContractAndPolicyTests` verifies transient aliasing VRAM reduction (`allowAlias = true`), `CaptureViewStateGuard` preserves main-view decal/route state across sub-captures, `RetireView` leaves zero stale `m_DecalViewHistories` entries, `ValidateM28PassOrder` passes all routes, and `python scripts/check_architecture.py --root .` reports `0` violations.

- [ ] **C28-07.0c — Close post-M26 Nanite × M28 gaps: `VisBufferStage1ExtractWPO` and `MotionVectorsVisComposite`.**
  - Add per-layout compute variant `VisBufferStage1ExtractWPO.hlsl` (using M26 `KiteEvaluateWPO(..., u_Time)` + M32 `EngineWind b12`) dispatched only when a Visibility view has both active decals and active WPO `MaterialGraph` draws, keeping static/quantized `CDGQ` v2 meshes on `VisBufferStage1Extract.hlsl`.
  - Add `MotionVectorsVisComposite.hlsl` (and `GeometrySurfacePass::MotionVectorsVisComposite`) copying M26's `ReceiverMotionValidity` (`xy` dual-time WPO/object velocity, `z` validity encoding `g_DecalCorrespondenceHash` `t8, space8` mismatch -> `PreviousDepth = -1.0`) into `Velocity` + `MotionPreviousDepth` while `MotionVectorsStage` skips `HandledByVisibilityBuffer` items.
  - Register `VisBufferStage1Extract.hlsl`, `VisBufferStage1ExtractWPO.hlsl` template, and `MotionVectorsVisComposite.hlsl` in `ShaderPrewarmer.cpp` for `.kiteshader` prewarming.
  - **PASS when** `KiteM28DecalBufferTests` and `KiteM26ResolveAndMaterialsTests` confirm decals project cleanly onto wind-animated/WPO Nanite meshes, removing/moving a decal over WPO or static Nanite geometry invalidates TAA cleanly with zero CPU re-rasterization of `HandledByVisibilityBuffer` items, and `ShaderPrewarmer` prewarms all new shaders with `0` runtime DXC compilation in packaged mode.

- [ ] **C28-07.0d — Restore lean M28 CTest suite and re-run post-M26 Octahedral A/B evaluation (`M28_OCTAHEDRAL_EVALUATION.md`).**
  - Implement lean CTest-registered tests under `Tests/src/` (`Tests/CMakeLists.txt`): `Test_M28ContractAndPolicy.cpp` (`cpu`), `Test_M28ReflectionProbes.cpp` (`gpu`), `Test_M28OctahedralEval.cpp` (`gpu`, fast sanity default + `--full-eval` for full ABBA sweep), and `Test_M28DecalBuffer.cpp` (`gpu`).
  - Re-verify all pre-pause leaves `C28-01.1`..`C28-07.1` alongside `C28-07.0a`..`C28-07.0c` on D3D12 & Vulkan (Debug & Release).
  - Execute `Test_M28OctahedralEval --full-eval` against M26's two-stage `VisDeferredLighting` pipeline and archive `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md` with exact hardware, backend, VRAM, timing, and PSNR/seam metrics plus explicit `Promote` or `Hold (Cubemap Default)` verdict.
  - **PASS when** all restored `KiteM28*` CTest targets pass on Debug & Release (D3D12 & Vulkan, `0` `[NRI Error]`) and `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md` is complete and reproducible.

### Phase 57.3B — Integrated Scene Rendering, Route Unification & Compatibility (`M28-03`)

#### C28-07 — Unified Material Graph routes, Preview & capture sub-views

- [x] **C28-07.1 — Validate all accepted M16/M20 Material Graphs across `Auto` Visibility, `ForwardOpaquePass`, and Refractive routes.** *(Landed pre-pause at `79c3b90f`; re-verified across M26 two-stage `VisMaterialGraphEvaluate` + `VisDeferredLighting` + `ForwardOpaquePass` in `Test_M28RouteUnification.cpp`.)*
- [ ] **C28-07.2 — Surface M28 diagnostics in Material Studio / Asset Preview and validate Preview & Probe/Planar sub-capture isolation.**
  - Wire `EffectiveRouteReport`, per-probe `EffectiveStorageMode`/VRAM/fallback status, and `ValidateDecalMaterialEligibility` diagnostics into `AssetPreviewPanel.cpp` and `MaterialGraphStudioPanel*.cpp`.
  - Exercise `RenderViewKind::AssetPreview` and Probe/Planar sub-captures (`IsSubCapture = true`, `(viewKey, width, height)`, `CaptureViewStateGuard`) in `Test_M28RouteUnification.cpp` across valid inputs, forced failed captures, missing receiver inputs, and unsupported decal configs.
  - **PASS when** `KiteM28RouteUnificationTests` confirms Preview matches Scene material output, UI panels expose live route/probe/decal diagnostics, capture re-entry guards and complete-generation hold work under failure, sub-captures never corrupt main-view decal/history targets, and unsupported configurations fall back cleanly (`0` RHI validation errors).

#### C28-08 — Compatibility fallback, boundary isolation, downgrades & lifecycle stress

- [ ] **C28-08.1 — Verify `CPUForward` fallback compatibility, round-trip persistence, M18 `Canvas2D`/`rt://` isolation, and M24 Telemetry.**
  - Exercise `M28_IntegratedSceneUnification` (probes, decals with `Metallic` & overrides, M16/M20 Material Graphs, M32 wind) under forced `CPUForward` and `BindlessTier == 0` alongside M18 `Canvas2D` HUD and `rt://` offscreen targets.
  - **PASS when** `KiteM28RouteUnificationTests` preserves Forward PBR parity with `0` RHI validation errors, emits clear capability fallback diagnostics, round-trips all authored scene/prefab/material data losslessly, keeps M18 `Canvas2D`/`rt://` overlays isolated, and populates M24 `ProfilerPanel` & `MemoryTelemetryRegistry` counters accurately.
- [ ] **C28-08.2 — Verify forced capability downgrades, live asset replacement, invalid inputs, viewport resize, `RetireView`, and device reset.**
  - Exercise `GeometryRouteMode` forced overrides (`CPUForward`, `GPUIndirectLOD`), `MSAA = 4`, `BindlessTier = 0` (`EffectiveDecalRoute = FallbackBaseSurface`), `DecalsOff`, `ProbeStorageMode::Cubemap`, live material/texture/probe hot-reload (valid and invalid edits), missing files, continuous viewport resize, view creation/retirement (`RetireView`), and D3D12/Vulkan device reset (`DeviceEpoch` increment).
  - **PASS when** `KiteM28RouteUnificationTests` completes every transition with zero crashes, zero RHI validation errors, preserved prior complete generations on invalid hot-reload, clean `DeviceEpoch` resource rebuild, and zero stale descriptor/buffer/`m_DecalViewHistories` leaks.

### Phase 57.4 — Consolidated Matrix, Soak, Export & Final Closure

#### C28-09 — Consolidated matrix, soak, M29/M30 handoff & final closure

- [ ] **C28-09.1 — Execute full Section 4 Verification Matrix, `verify_runtime_export.py` (`5/5`), and headless Editor/GPU visual captures.**
  - Run all `KiteM28*` CTest targets and `KiteM28AcceptanceAndScorecardTests` on physical D3D12 & Vulkan (Debug with strict RHI validation + Release, including forced `CPUForward`), Material Studio Preview, and `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py --configuration Release` (`--no-fallback --rhi-validation` parity); capture and inspect headless GPU outputs across `M28_ProbeParityAndOctahedral`, `M28_LayeredDecalsAndMasks`, and `M28_IntegratedSceneUnification`.
  - **PASS when** every matrix cell and `verify_runtime_export.py` (`5/5`) passes with `0` RHI validation errors, `0` failed views, `0` non-finite pixels, and inspected renders meet frozen parity tolerances.
- [ ] **C28-09.2 — Run 1,000-frame steady-state soak, archive `M28_SCENE_RENDERING_SCORECARD.md`, and complete M29/M30 handoffs.**
  - Execute `KiteM28AcceptanceAndScorecardTests --frames 1000 --no-validation` (plus validated sanity), collecting M24 pass-level GPU timestamps (`VisBufferStage1Extract`, `PreOpaqueReceiverPrep`, `DecalTileCull`, `DecalProject`, `OctahedralPrefilter`, `VisMaterialEvaluate`, `VisDeferredLighting`, `MotionVectorsVisComposite`, `ForwardOpaque`, `SSR`, `Planar`), CPU extraction/submission times, committed & transient VRAM (`RenderTransientGraph` `allowAlias = true` savings), and steady-state drift (`memDelta <= 0`, zero descriptor/`m_DecalViewHistories` leaks).
  - **PASS when** soak passes, `docs/reviews/M28_SCENE_RENDERING_SCORECARD.md` records reproducible hardware/backend/commit metrics, frozen fixtures/thresholds/route matrix are handed off to [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) & [M30](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), and `check_architecture.py` passes `100%`.
- [ ] **C28-09.3 — Complete final verification, requirement audit & closure (`M28_CLOSURE_REPORT.md`).**
  - Audit all `25` atomic leaves (`C28-01.1`..`C28-09.3`, including `C28-07.0a`..`07.0d`) on final integrated source against production callers and post-final-edit verified evidence, record explicit `NOT RUN` (e.g. manual interactive desktop GUI if not run) and `DEFERRED (pending M16 RT)` items, publish promoted M28 defaults, and update `PLAN.md` + `ROADMAP.md`.
  - **PASS when** `docs/reviews/M28_CLOSURE_REPORT.md` maps every leaf to production callers and post-final-edit verified evidence with zero open blocking findings.

---

## 4. Verification matrix & frozen tolerance policy

Run the native matrix on physical **D3D12** and **Vulkan** in **Debug** (with strict RHI validation ON) and **Release** (plus forced `CPUForward` / `BindlessTier == 0` compatibility), using identical frozen scenes, camera paths, and materials. Record effective route, fallback reason, GPU pass timings, and committed/transient VRAM alongside every pass/fail result.

| Case | Views & material coverage | Required evidence |
| :--- | :--- | :--- |
| **Two-Stage Visibility & Forward, RT Off** | Editor Scene/Game, loose Runtime, and packaged `KTPK` v2 Runtime. Exercise M26 `VisibilityTaskMesh` / `VisibilityIndexedIndirect` (`VisMaterialEvaluate` + `VisMaterialGraphEvaluate` + `VisDeferredLighting` + SW 64-bit raster + `VisBufferDepthExport` + `VisBufferStage1Extract [+ WPO]`), `GPUCulledIndexedIndirectLOD` (opaque/cutout & Skeletal `space6`), `ForwardOpaquePass` SSS/unsupported MaterialGraphs (sharing `SceneDepth`), `TransparentAndRefractionPass`, `VFXTranslucentPass` (`Particle*`), M32 `EngineWind b12`, zero-decal bypass, and `MSAA > 1` / `BindlessTier == 0` downgrades. | Independent `BaseColor`/`Normal`/`Roughness`/`Metallic` channels, `OverrideRoughness`/`OverrideMetallic`, M17 `LayerComponent` + `AffectStatic/Skeletal` masks, OBB clipping, `ReorientedNormalMapping` vs `LinearBlend`, and overlap order agree across Visibility and Forward routes (and update `SSR`/`Planar` reflections). `MotionVectorsVisComposite` and `Velocity` match TAA invalidation parity without CPU Nanite re-rasterization. |
| **Core RT effects & raster fallback** | Same fixture with `RT Off + raster fallback` (active until M16 RT-08D lands), deterministic secondary-hit material fixture, and *(when M16 RT-08D is accepted — otherwise `DEFERRED (pending M16 RT)`)* active M16 shadow/reflection modes with an off-screen reflection hit. | Camera-visible receiver materials consume decal-modified albedo/normal/roughness/metallic for BRDF while keeping `Stage1GeomNormal` for ray origin & hit bias. Secondary-hit shaders evaluate hit geometry's own material directly. |
| **Material Studio & capture sub-views** | `MaterialGraphStudioPanel` / `AssetPreviewPanel` with accepted M16/M20 graphs and native Probe/Planar sub-captures (`IsSubCapture = true`), including forced failed capture, decal edits invalidating `CachedWorldMeshStamps`, and missing receiver input. | Preview material output and live UI `EffectiveRouteReport`/decal/probe diagnostics match Scene effective route. `IsCaptureFeedbackTexture`, `FilterCaptureWorld`, full `CaptureViewStateGuard` host isolation, and complete-generation publication hold under failure. |
| **`CPUForward` compatibility & Packaging** | Editor Scene and packaged `KTPK` v2 Runtime (`verify_runtime_export.py --configuration Release`) under forced `CPUForward` and `BindlessTier == 0` (D3D12/Vulkan) loading `M28_IntegratedSceneUnification`. | Forward PBR/lighting parity preserved with `0` RHI validation errors; native decal/octahedral/RT fallbacks reported cleanly; lossless round-trip of authored data; `5/5` Shipping Runtime export checks pass with zero DXC runtime compilation. |
| **Lifecycle, transient aliasing & soak** | Live material/probe hot-reload (valid & invalid), missing material, tile/view decal overflow, moving receivers & WPO meshes under static decals, `>0 -> 0` last-decal removal, viewport resize, `RetireView`, `DeviceEpoch` reset, `1,000`-frame steady-state soak, and M18 `Canvas2D`/`rt://` HUD overlay. | Zero leaks (`memDelta <= 0`, `m_DecalViewHistories` cleared on `RetireView`), zero RHI validation errors, `allowAlias = true` transient VRAM savings verified, clean `RHICompletionToken` descriptor retirement, TAA history invalidation across Forward & Visibility, and untouched M18 `Canvas2D`/`rt://` composition. |

### Frozen quantitative thresholds & M29/M30 handoff

| Gate | Frozen Threshold |
| :--- | :--- |
| **Root Signature & Architecture** | All M23/M26/M28/M32 pipelines `< 64` Root DWORDs on D3D12 (`0` extra DWORDs and `0` extra descriptor sets added by M28 on `VisMaterialEvaluate`/`VisDeferredLighting`/`ForwardPBR`/`MaterialSurface`); `check_architecture.py` `PASS` (`0` violations). |
| **Probe / Octahedral A/B (`M28-01`)** | `PSNR >= 42.0 dB` & max seam discontinuity `<= 0.015` vs M15 cubemap reference; resident VRAM saving `>= 25%` (POT `Cube N -> Oct 2*N`); prefilter `<= +15%`; `1080p` sampling delta `<= +0.10 ms` (fixed-camera ABBA median-of-N + isolated probe-sampling microbenchmark). Promote only if all gates pass on both D3D12 & Vulkan; otherwise `Hold (Cubemap Default)`. |
| **Decal & Route Parity (`M28-02`, `M28-03`)** | Visibility vs Forward decal/material parity `PSNR >= 40.0 dB` (matching M30 quality gate); canonical `M28_LayeredDecalsAndMasks` `DecalBufferPass <= 0.50 ms` at `1080p` (`<= 32` decals/tile; overflow stress verifies deterministic clamping & `0` out-of-bounds writes). |
| **Transient VRAM, Export & Soak** | `allowAlias = true` enabled for all 5 M28 transient targets; `verify_runtime_export.py --configuration Release` `5/5 PASS`; `0` D3D12/Vulkan validation errors across Debug/Release; `1,000`-frame soak `memDelta <= 0` and zero orphaned descriptor/buffer/`m_DecalViewHistories` leases. |

Hand frozen `M28_*` fixtures, effective-route matrix, `M28_OCTAHEDRAL_EVALUATION.md`, `M28_SCENE_RENDERING_SCORECARD.md`, and `M28_CLOSURE_REPORT.md` directly to [M29 Virtual Shadow Maps](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) and [M30 Performance Profiling, Parity & Master Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md).
