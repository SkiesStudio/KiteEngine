# Milestone 24 — Advanced Scene Rendering (Decals, Reflection Probes & Route Unification) Plan

**Status** — Proposed execution plan. Implementation starts only at an explicitly released wave, batch, or checkpoint range.
**Execution Structure** — **5 Release Waves / 13 Batches (`M24-A1`..`M24-E2`, split into `16` Atomic Checkpoints)** across Phase `53` (`53.0` Shared Contracts & Authoring, `53.1` `M24-01` Reflection Probes & Octahedral Evaluation, `53.2` `M24-02` Projected Decal Volumes, `53.3` `M24-03` Integrated Scene Rendering & Route Acceptance), covering **`24` canonical atomic leaves (`C24-01.1`..`C24-09.3`)**.
**Baseline** — Post-M23 `main` (`eefaf60f`; [M23 `186b52d9` self-verified](../../reviews/M23_CLOSURE_REPORT.md) with independent Codex acceptance `C23-12.3` pending): accepted M14/M15 raster baseline, accepted M16 Material Graph Studio (`MAT-A`..`MAT-E` at `6b189a10`), completed M17–M22 systems, and M23's `Engine/SceneRendering`, `UnifiedGeometryArena`, `VisibilityBufferScenePass`, `space3` Clustered Forward+, and `space9` `RHIBindlessRegistry`.
**Release Dependencies & M16 RT Deferred Policy** —
1. **M23-I3 (`C23-12.3`)** accepts the native Visibility/Forward routes, final opaque receiver inputs, per-sample history validity, and effective route reporting under `RT Off`.
2. **M16 RT-08D** accepts core hardware RT shadows, reflections, and their raster fallbacks on the M23 receiver contract (`RT-09` GI remains independent).
3. Full **M24** release follows `M23-I3` and `M16 RT-08D`. An explicitly released **raster-only** scope (`M24-A1`..`M24-E1` under `RT Off + raster fallback`) may run after `M23-I3`; all live `M16 RT-On` checks remain **`DEFERRED (pending M16 RT)`** until M16 RT activates and are required before full M24 closure.
**Watchdog Governance** — Wrap every multi-second build, CTest, native GPU test, capture, benchmark, and soak command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).
**Architecture** — [Scene rendering, reflection probes, decals, and route unification](ARCHITECTURE.md).

---

## 1. Product boundary, dependencies & upstream handoffs

M24 integrates **reflection probes**, **projected decal volumes**, and **accepted Material Graphs** with the final M23 renderer under one receiver and material contract shared by raster and applicable M16 RT consumers.

- **Upstream Owners Preserved (Zero Duplication):**
  - **M15** owns `ReflectionProbeComponent`, Box/Sphere influence/parallax math (`ReflectionService`), `CaptureCoordinator`, `CubemapCapture.hlsl` / `CubemapPrefilter.hlsl`, `SSRPass`, and `PlanarReflectionPass`. [M15 Plan](../MILESTONE_15_LIGHTING_MATERIALS/PLAN.md)
  - **M16** owns Material Graph Studio (`MAT-A`..`MAT-E`), `PBRMasterOutput`, BLAS/TLAS acceleration structures, SBT hit groups, and RT hit shading (`RT-01`..`RT-09`, currently `DEFERRED`). [M16 Plan](../MILESTONE_16_RAY_TRACING/PLAN.md#material-graph-studio)
  - **M17** owns 32-bit `LayerComponent`, `EntityStateComponent`, and pure-simulation `CameraDirector`. [M17 Plan](../MILESTONE_17_CORE_SYSTEMS/PLAN.md)
  - **M18** owns `Canvas2D` and `rt://` render-to-texture UI isolation. [M18 Plan](../MILESTONE_18_CANVAS2D/PLAN.md)
  - **M19** owns `space6` skeletal skinning (`SkinningRoutePolicy`). [M19 Plan](../MILESTONE_19_ANIMATION/PLAN.md)
  - **M20** owns `VFX` (`space7`), `FilterCaptureWorld` probe rules, `Particle*` Material Graph stage nodes, and collision normal payloads consumed by M24 decal orientation helpers. [M20 Plan](../MILESTONE_20_VFX/PLAN.md)
  - **M21** owns Level 0/3 `SceneComponentCodec`, `AssetKind::Prefab` nested variants, `SceneTransactionHistory`, `CookGraphBuilder`, `ShaderPrewarmer`, and `KTPK` v2 packaged Runtime. [M21 Plan](../MILESTONE_21_COOKER/PLAN.md)
  - **M22** owns `SceneSpatialGrid`, `SceneTransformHistory`, and CPU simulation scaling. [M22 Plan](../MILESTONE_22_SIMULATION_SCALE/PLAN.md)
  - **M23** owns `Engine/SceneRendering`, `UnifiedGeometryArena` (`space8`), `VisibilityBufferScenePass` / `VisBufferResolve`, `ClusterLightCulling` (`space3`), `RHIBindlessRegistry` (`space9`), receiver `depth/normal/material/motion/correspondence`, and `ResolveEffectiveViewRoute`. [M23 Plan](../MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md)
- **M24 Ownership:** Probe parity across Visibility/Forward & derived **Octahedral** evaluation (`M24-01`), end-to-end **Projected Decal Volumes** (`DecalVolumeComponent`, `DecalBufferPass`, `ApplyDecalDBuffer`, `DecalCorrespondenceHash`, Inspector/Gizmo/Cooker; `M24-02`), and **Integrated Route Unification & Acceptance** (`M24-03`) handing frozen fixtures, tolerances, and scorecards to [M26 Performance & Rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md).

---

## 2. Release waves and atomic checkpoint schedule

Five release waves decompose the `13` batches (`M24-A1`..`M24-E2`) into **`16` single-responsibility Atomic Checkpoints** covering all `24` canonical leaves (`C24-01.1`..`C24-09.3`). Section 3 carries the canonical acceptance checklist.

### Wave 0 — Shared contracts, `space4` ABI & pure-CPU authoring foundation (`M24-A1`..`M24-A2`)

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M24-A1** | Shared | `01.1`, `01.2` | `Engine/Core` (`Types.hpp`), `Engine/Renderer` (`DecalData.hpp`, `GeometryVisibilityPolicy.hpp`, `RenderBackendPolicy.hpp`, `RenderDiagnostics.hpp`, `SceneRenderSettings.hpp`), `Engine/SceneRendering` (`VisibilityBufferPass.cpp`) | Freeze `space4` `t0..t15` float SRV layout (`0` new Root Signature DWORDs; `< 64` D3D12 limit) + `u_DecalCorrespondenceHash` in `space8`/`space2`, `PrefilterInfo.zw`, `GPUDecalVolume` ABI (`static_assert`), `EffectiveProbeStorageMode`/`EffectiveDecalRoute`, `M24GraphContract` pre-opaque ordering rules, and `check_architecture.py` (`0` allowances). |
| **M24-A2** | `M24-02` | `02.1` | `Engine/Scene` (`DecalComponents.hpp`, `Components.hpp`, `AnimationComponents.hpp`, `SceneComponentCodecs.cpp`), `Engine/MaterialGraphCompiler`, `Engine/Cooker` (`CookGraphBuilder.cpp`), `Engine/SceneRendering` (`SceneExtraction.cpp`) | Add pure-CPU `DecalVolumeComponent` (`ReceiveDecals`/`DecalReceiverMask` on `MeshInstance3D` & `SkeletalMeshComponent`), Level 0/3 `SceneComponentCodec`, Prefab Variants, zero-disk `SceneTransactionHistory` Undo/Redo, `ValidateDecalMaterialEligibility()`, `CookGraphBuilder` material dependency edges/lints, and frustum-culled sorted `SceneExtraction`. Pass headless codec/prefab/undo/cook-graph unit tests with zero `Scene -> SceneRendering` leakage. |

### Wave 1 — Reflection probe integration & octahedral evaluation (`M24-01`: `M24-B1`..`M24-B2.2`)

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M24-B1** | `M24-01` | `03.1`, `03.2` | `Engine/SceneRendering` (`VisibilityBufferPass`, `EnvironmentCoordinator`, `CaptureCoordinator`, `ReflectionCapturePass`), `VisBufferResolve.hlsl`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl` | Replace `VisibilityBufferPass` `pref`/`white` placeholders with real `EnvironmentCoordinator` probe/GTAO/DDGI SRVs and add `out_ReflectionEnvironment`/`out_ReflectionResponse` (`u5..u6, space2`) in `VisBufferResolve.hlsl`; verify Box/Sphere placement, gizmos, `.kitescene`/Prefab/`KTPK` v2 persistence, parallax, blending, and indirect-specular + `SSR`/`Planar` replacement parity; exercise overlapping probes, `FilterCaptureWorld`, re-entry guards, and failed-capture/replacement retention. |
| **M24-B2.1** | `M24-01` | `04.1` | `Engine/Resources/Shaders/OctahedralPrefilter.hlsl`, `ReflectionProbeCommon.hlsli`, `CaptureCoordinator.*`, `EnvironmentCoordinator.*`, `ShaderPrewarmer.cpp` | Implement derived equal-area Octahedral prefiltering with 1-texel mirrored mip border gutters (`t9..t12, space4`) for both dynamic captures and static `CubemapPath` probes, atomic complete-generation swap, automatic Cubemap fallback on allocation/filter failure or replacement, and per-probe `EffectiveStorageMode`/`ResidentBytes`/`FallbackReason` telemetry. |
| **M24-B2.2** | `M24-01` | `04.2` | `Tests/`, `docs/reviews/M24_OCTAHEDRAL_EVALUATION.md` | Freeze image tolerances (`PSNR >= 42.0 dB`, `max seam <= 0.015`), minimum resident VRAM saving (`>= 25%`), and conversion/sampling cost budgets (`<= +15%` / `<= +0.10 ms`); execute physical D3D12 & Vulkan Debug/Release A/B runs, exercise replacement + Cubemap fallback, and record measured results and promote-or-hold decision. |

### Wave 2 — Projected decal volumes (`M24-02`: `M24-C1.1`..`M24-C2.2`)

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M24-C1.1** | `M24-02` | `05.1` | `Engine/SceneRendering` (`Passes/DecalBufferPass.*`, `Passes/GeometrySurfacePass.*`, `RHISceneRendererPasses.cpp`), `DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl` | Force pre-opaque `Depth + GeometricNormal + ReceiverLayerMask` prepass (`SurfaceNormalStage` + hybrid VisBuffer depth-tested Forward/Skeletal prepass) when `NativeDBuffer` active; implement `16x16` tile depth-bounds culling (`<= 32` decals/tile, `<= 256` decals/view, highest-priority retention + overflow counters) and DBuffer compute projection (`t13..t15, space4` + `DecalCorrespondenceHash` `space8`/`space2`) with local OBB clipping, `SampleGrad`, grazing fade, `space9` bindless + Tier-0 `space1` fallback, and partial-channel passthrough. |
| **M24-C1.2** | `M24-02` | `05.2` | `DecalCommon.hlsli`, `SurfaceLightingCommon.hlsli`, `VisBufferResolve.hlsl`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `RHISceneRendererPasses.cpp` | Wire shared `ApplyDecalDBuffer` across `VisBufferResolve` (Generic/Wave/Binned) and `ForwardOpaquePass` (`DepthFunc::Equal`/`DepthWrite::Off`; CPU/GPUIndirect/Cutout/Skeletal `space6`/`MaterialGraph`), blending decal WS normal over receiver normal maps and proving identical linear base color, normal, and roughness composition while preserving coverage, `SceneDepth`, `ObjectID`, geometric normal, and `Velocity`. |
| **M24-C2.1** | `M24-02` | `06.1` | `DecalProjectCS.hlsl`, `VisBufferResolve.hlsl`, `Velocity.hlsl`, `DecalBufferPass.cpp`, `MaterialGraphProgram.cpp` | Wire `DecalCorrespondenceHash` (`t8, space8` / `Velocity` `space2`) into `CorrespondenceID` so adding/moving/editing/uncovering decals rejects stale TAA/SSR/RT history; verify forced downgrades (`MSAA > 1`, `DecalsOff`), missing/ineligible material, out-of-bounds projection, overflow, reload generation retention, descriptor/lease retirement, and camera-visible RT receiver vs secondary-hit base-material contract. |
| **M24-C2.2** | `M24-02` | `06.2` | `Engine/UI` (`EntityInspector`, `SceneHierarchyPanel`), `EditorLayer.cpp`, `DecalProjectionHelper`, `ShaderPrewarmer.cpp`, `Tests/` | Deliver Decal Inspector (with material validation), Hierarchy action, 3D wireframe box + `-Z` arrow gizmo, M20 collision-normal orientation helper, `.kiteshader` prewarm, and `KTPK` v2 packaged Runtime verification proving loose/cooked decal and dependency parity. |

### Wave 3 — Integrated route unification, studio & compatibility (`M24-03`: `M24-D1`..`M24-D2`)

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M24-D1** | `M24-03` | `07.1`, `07.2` | `MaterialGraphStudioPanel.cpp`, `AssetPreviewPanel.cpp`, `CaptureCoordinator.*`, `RHISceneRendererPasses.cpp`, `Tests/` | Exercise accepted M16 opaque, cutout, sheen, SSS, clearcoat/anisotropy, and refractive Material Graphs + M20 `Particle*` graphs across Visibility (`BindlessSpace9`), Forward fallback (`FixedSlotSpace1`), Material Studio Preview, and Probe/Planar capture views (including forced failed capture & missing receiver input). Verify authored vs effective route reporting, layer ordering, reflection fallback, and image parity. |
| **M24-D2** | `M24-03` | `08.1`, `08.2` | `SceneRenderBridge`, `RenderBackendPolicy`, `Runtime`, `Editor`, `Tests/` | Verify OpenGL 4.5 compatibility & full scene/material data round-trip (`Decal`/`RT` fallback diagnostics without crash), M18 `Canvas2D`/`rt://` boundary preservation, forced capability downgrades, live asset replacement, invalid input recovery, viewport resize, and D3D12/Vulkan device reset/epoch recovery. |

### Wave 4 — Consolidated matrix, soak & independent acceptance (`M24-03`: `M24-E1`..`M24-E2`)

| Checkpoint | Track | Leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|---|
| **M24-E1** | `M24-03` | `09.1`, `09.2` | `Tests/`, `Editor`, `Runtime`, `docs/reviews/M24_SCENE_RENDERING_SCORECARD.md` | Freeze integrated candidate; execute the full Section 4 Verification Matrix on physical D3D12 & Vulkan (Debug & Release), OpenGL 4.5, Material Studio Preview, loose & `KTPK` v2 Runtime, Editor GPU visual captures, and `1,000`-frame steady-state soak (`0` validation errors, `0` leaks); record pass GPU timings & memory and hand fixtures/scorecards to M26. |
| **M24-E2** | `M24-03` | `09.3` | `docs/reviews/M24_CLOSURE_REPORT.md`, `PLAN.md` | Consolidated independent review (`Codex` per `WORKING_PROTOCOL.md`), verify every leaf `C24-01.1`..`C24-09.3` on final integrated source (separating verified RT-Off/raster evidence from any `DEFERRED` M16 RT-On rows unless M16 RT-08D is already accepted), close findings, and publish final M24 defaults. |

---

## 3. Canonical atomic checklist

All items below remain unchecked `[ ]` until their corresponding implementation and verification gates pass on final source.

### Phase 53.0 — Shared Contracts, Register ABI & Pure-CPU Authoring Foundation

#### C24-01 — Register ABI, GPU structs & effective-route policy

- [ ] **C24-01.1 — Freeze `space4` (`t0..t15`) float bindings, `space8`/`space2` correspondence slot, `PrefilterInfo`, and `M24GraphContract`.** Extend `space4` descriptor range in `VisibilityBufferPass`, `ForwardPBR`, and `MaterialSurface` from `t0..t8` to `t0..t15` (`PARTIALLY_BOUND` float-only SRVs with 1x1 neutral fallback SRVs), bind `u_DecalCorrespondenceHash` (`R32_UINT`) outside `space4` (`t8, space8` in `VisBufferResolve`, `space2` in `Velocity`), assign `PrefilterInfo.zw` without growing `ReflectionProbeBuffer`, extend `M23GraphContract` with `M24PassKind` pre-opaque decal/probe ordering assertions, and add `BackendFeature::{ProjectedDecals, OctahedralProbes}` plus `EffectiveProbeStorageMode` and `EffectiveDecalRoute` to `ResolveEffectiveViewRoute`.
  - **PASS when** `ValidateM23PipelineRootSignature` confirms every M23/M24 graphics and compute pipeline stays `<= 64` DWORDs on D3D12 (`0` extra DWORDs added to `VisBufferResolve`/`ForwardPBR`), DXIL and SPIR-V reflection match across `space0`..`space9`, `M24GraphContract` rejects invalid pass orderings before submission, and `python scripts/check_architecture.py` passes with `0` allowances.
- [ ] **C24-01.2 — Freeze `DecalData.hpp` (`GPUDecalVolume`, `DecalPassConstants`) and `DecalVolume` diagnostic telemetry.** Define byte-locked `GPUDecalVolume`, `DecalPassConstants`, `kMaxDecalsPerView = 256`, `kMaxDecalsPerTile = 32`, `kDecalTileSizePx = 16`, and `RenderDiagnostics` counters (`ActiveDecalCount`, `OmittedViewDecalCount`, `TileOverflowCount`, `ProbeStorageSummary`, `EffectiveDecalRoute`).
  - **PASS when** C++ `static_assert` size/alignment checks match `DecalCommon.hlsli` HLSL structs, policy unit tests verify deterministic highest-priority retention and diagnostic strings under overflow/downgrade, and authored `SceneRenderSettings` remain unmutated.

#### C24-02 — Pure-CPU `DecalVolumeComponent`, persistence, cooker & extraction

- [ ] **C24-02.1 — Implement pure-CPU `DecalVolumeComponent`, Level 0/3 `SceneComponentCodec`, Prefab/Undo integration, `ValidateDecalMaterialEligibility`, `CookGraphBuilder` edges, and `SceneExtraction`.** Add `DecalVolumeComponent` (`Engine/Scene/include/Kite/DecalComponents.hpp`) and `ReceiveDecals`/`DecalReceiverMask` on `MeshInstance3D` (`Components.hpp`) and `SkeletalMeshComponent` (`AnimationComponents.hpp`), register codecs for `.kitescene` and `AssetKind::Prefab` variants, wire zero-disk `SceneTransactionHistory` Undo/Redo, implement `ValidateDecalMaterialEligibility()` (allowing flat PBR `Material` and canonical `GPUBindlessMaterialRecord`-lowerable `MaterialGraph` assets with diagnostics for unsupported procedural/custom graphs), emit `CookTargetKind::Material` edges and lints in `CookGraphBuilder`, and extract frustum-culled sorted `RenderDecalVolume` lists in `SceneExtraction`.
  - **PASS when** `Engine/Scene` compiles with zero GPU/RHI/`SceneRendering` headers, `SceneCodecUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests`, and `KiteCooker` headless lint tests verify round-trip serialization, variant overrides, undo/redo, and missing/ineligible decal material diagnostics, and `SceneExtraction` reproduces ascending `(SortPriority, StableUUID, EntityID)` ordering.

### Phase 53.1 — Reflection Probe Integration & Octahedral Evaluation (`M24-01`)

#### C24-03 — Unified Forward/Visibility reflection probe parity & capture lifecycle

- [ ] **C24-03.1 — Wire real probe/GTAO/DDGI SRVs + `Environment`/`Response` UAVs in `VisibilityBufferPass` and unify SSR/Planar resolve across Visibility and Forward.** Replace `VisibilityBufferPass.cpp`'s `pref`/`white` placeholders in `space4SRVs` with real `EnvironmentCoordinator` probe SRVs (plus GTAO/DDGI SRVs), add optional `out_ReflectionEnvironment` (`u5, space2`) and `out_ReflectionResponse` (`u6, space2`) in `VisBufferResolve.hlsl`, and verify Box/Sphere placement, gizmos, `.kitescene`/Prefab/`KTPK` v2 persistence, parallax, multi-probe blending (`MaxActiveReflectionProbes = 4`), and indirect-specular + `SSRPass`/`PlanarReflectionPass` replacement in `VisBufferResolve` (Generic, Wave, and Binned) against the M15 `ForwardPBR` cubemap reference.
  - **PASS when** both physical D3D12 and Vulkan (Debug & Release) match the M15 cubemap reference across Box/Sphere probes, parallax walls, overlapping blends, and SSR/Planar fallback chains within frozen image tolerances, in both loose Editor/Runtime and packaged `KTPK` v2 Runtime.
- [ ] **C24-03.2 — Verify probe capture re-entry guards, `FilterCaptureWorld`, LRU cache eviction, and failure/replacement recovery.** Exercise overlapping dynamic/manual probes, `FilterCaptureWorld` particle/overlay exclusions, `IsCaptureFeedbackTexture` / `FillCaptureFeedbackHandles` self-sampling guards, forced capture failure, mid-flight replacement, and `ReflectionCaptureCacheBudgetBytes` LRU eviction.
  - **PASS when** failed captures or replacements retain the last complete generation (`HasGeneration = true`) with accurate `DynamicReflectionProbeStatus`, zero self-feedback corruption occurs, cache bytes stay bounded, and `0` RHI validation errors occur.

#### C24-04 — Derived octahedral storage & frozen A/B promotion gate

- [ ] **C24-04.1 — Implement derived equal-area Octahedral prefiltering (`OctahedralPrefilter.hlsl`) with border gutters and Cubemap fallback.** Generate `Texture2D<float4>` (`RGBA16_SFLOAT`) mip chains with 1-texel mirrored border gutters per mip from both dynamic cubemap captures (`CaptureCoordinator`) and authored static `CubemapPath` cubemaps (`EnvironmentCoordinator`, bound to `t9..t12, space4`), share `CubemapPrefilter.hlsl`'s GGX importance kernel, publish generations atomically after all mips succeed, retain previous complete generations during replacement, and fall back to `u_ReflectionProbeCube0..3` when octahedral resources fail or `ProbeStorageMode == Cubemap`.
  - **PASS when** D3D12 and Vulkan pass seamless border/corner/pole sampling across mips `0..N`, forced octahedral allocation/filter failure cleanly activates Cubemap fallback (`storageMode = 0`) with explicit per-probe diagnostics, and `DynamicReflectionProbeStatus` reports exact `EffectiveStorageMode` and `ResidentBytes`.
- [ ] **C24-04.2 — Execute frozen Octahedral vs Cubemap A/B evaluation and record promotion decision.** Freeze thresholds before running: `PSNR >= 42.0 dB` and `max seam discontinuity <= 0.015` across roughness `{0.04, 0.15, 0.35, 0.65, 1.0}`, minimum resident VRAM saving `>= 25%`, conversion cost `<= +15%`, and `1080p` sampling delta `<= +0.10 ms`. Run on physical D3D12 and Vulkan (Debug & Release), exercise replacement and Cubemap fallback, and archive results in `docs/reviews/M24_OCTAHEDRAL_EVALUATION.md`.
  - **PASS when** `M24_OCTAHEDRAL_EVALUATION.md` records complete hardware, backend, VRAM, timing, and image metrics plus explicit `Promote` or `Hold (Cubemap Default)` verdict; `Octahedral` is promoted only if all frozen gates pass on both backends.

### Phase 53.2 — Projected Decal Volumes (`M24-02`)

#### C24-05 — View-local `DecalBufferPass` & shared surface composition

- [ ] **C24-05.1 — Implement pre-opaque receiver prepass and `DecalBufferPass` (`DecalTileCullCS` + `DecalProjectCS`) with receiver masks, clipping, analytic UVs, and overflow clamping.** Force pre-opaque `Depth + GeometricNormal + ReceiverLayerMask` (`SurfaceNormalStage` + hybrid `VisBuffer` depth-tested Forward/Skeletal prepass) whenever `NativeDBuffer` is active; cull OBBs against `16x16` depth-bounded screen tiles (`<= 32` decals/tile, `<= 256` decals/view); clip in decal-local `[-1, +1]^3` space, match `(receiverMask & decalMask) != 0`, apply grazing-angle fade and analytic depth-ray `SampleGrad` UV derivatives, support `space9` bindless and Tier-0 `space1` fixed-slot fallback for eligible flat PBR and canonical `MaterialGraph` decal materials, accumulate decal world-space normal + opacity and premultiplied albedo/roughness into DBuffer `t13..t15, space4`, and leave missing/unsupported channels on the base surface.
  - **PASS when** CPU reference vs D3D12/Vulkan readbacks match tile counts, clipping boundaries, receiver mask exclusions, ordered multi-decal overlap, partial-channel passthrough, and deterministic highest-priority retention under `> 32`/tile and `> 256`/view overflow with `0` out-of-bounds writes or RHI validation errors.
- [ ] **C24-05.2 — Integrate shared `ApplyDecalDBuffer` across Visibility Buffer and Forward+ (opaque, cutout, skeletal `space6`, MaterialGraph).** Wire the single `DecalCommon.hlsli` composition path into `VisBufferResolve` (Generic, Wave, and Binned) and `ForwardOpaquePass` (`DepthFunc::Equal`/`DepthWrite::Off`; `ForwardPBR`, `MaterialSurface`, Skeletal `space6`), blending decal world-space normal over receiver normal maps and modifying linear base color and roughness before lighting while preserving coverage, `SceneDepth`, `ObjectID` picking, geometric normal, and `Velocity` motion vectors.
  - **PASS when** identical scenes rendered via `VisibilityTaskMesh`, `VisibilityIndexedIndirect`, `GPUCulledIndexedIndirectLOD`, `CPUForward`, and Skeletal `space6` produce matching decal-modified shading (including underlying receiver normal-map preservation when `normalOpacity < 1`) within frozen image tolerances, cutout alpha boundaries reject/accept decals per final depth owner, and `ObjectID` picking + `SceneDepth` + `Velocity` remain unaltered.

#### C24-06 — Temporal correspondence, RT boundary, Editor tooling & packaged parity

- [ ] **C24-06.1 — Implement `DecalCorrespondenceHash` temporal validity, failure/downgrade handling, and M16 RT receiver/secondary-hit boundaries.** Mix `u_DecalCorrespondenceHash` (`t8, space8` in `VisBufferResolve`, `space2` in `Velocity`) into `CorrespondenceID` so moving/editing/uncovering decals invalidates TAA/SSR/RT history only on affected pixels; implement forced downgrade/fallback (`MSAA > 1`, `DecalsOff`, missing/ineligible material, out-of-bounds projection, reload retention, descriptor/lease retirement); verify camera-visible decal receiver under `RT Off` (and active `M16 RT` when available) while verifying secondary RT hits evaluate hit geometry's own material directly.
  - **PASS when** spawning, moving, re-sorting, or removing/uncovering a decal resets temporal history on affected pixels with zero ghosting on unaffected pixels, forced downgrades/missing inputs/reloads preserve base surface rendering and valid generations with `0` RHI validation errors, and deterministic RT hit tests confirm secondary hits use hit material policy.
- [ ] **C24-06.2 — Deliver Editor decal tooling, M20 collision helper, `.kiteshader` prewarm, and `KTPK` v2 packaged Runtime parity.** Add `DecalVolumeComponent` Inspector UI (with live missing/incompatible material warnings), `SceneHierarchyPanel` creation entry, 3D wireframe OBB + `-Z` projection arrow gizmo (`EditorLayer`), `DecalProjectionHelper` for M20 collision normals, `ShaderPrewarmer` coverage for all M24 shaders, and `KTPK` v2 packaged Runtime fixture tests.
  - **PASS when** Editor gizmo/Inspector/Undo/Redo workflows pass headless/UI checks, `KiteCooker` packs decals + dependent materials/textures/shaders cleanly into `KTPK` v2 (`SchemaVersion = 2`), and DXC-free packaged `KiteRuntime` renders decals identically to loose Editor/Runtime on D3D12 and Vulkan.

### Phase 53.3 — Integrated Scene Rendering, Route Unification & Acceptance (`M24-03`)

#### C24-07 — Unified Material Graph routes, Preview & capture sub-views

- [ ] **C24-07.1 — Validate all accepted M16/M20 Material Graphs across Visibility, Forward fallback, and Refractive routes.** Exercise opaque, cutout, sheen, SSS, clearcoat/anisotropy, refractive glass, and M20 `Particle*` Material Graphs across `VisibilityTaskMesh`/`VisibilityIndexedIndirect` (`BindlessSpace9`), unsupported-visibility `FixedSlotSpace1` Forward fallback, and `TransparentAndRefractionPass` / `VFXTranslucentPass` (consuming decal-lit opaque scene color). Verify authored settings vs actual effective routes, layer ordering, and reflection fallback.
  - **PASS when** every graph family renders within frozen image parity between `BindlessSpace9` and `FixedSlotSpace1` references on D3D12 and Vulkan, refractive/transparent draws sample finished decal-lit opaque color without receiving DBuffer writes, and `RenderFrameDiagnostics` reports exact effective routes and reasons.
- [ ] **C24-07.2 — Validate Material Studio Preview and Probe/Planar capture views under M24 contracts.** Run `MaterialGraphStudioPanel` / `AssetPreviewPanel` (`RenderViewKind::AssetPreview`) and Probe/Planar sub-captures (`IsSubCapture = true`) across valid inputs, forced failed captures, missing receiver inputs, and unsupported decal configurations.
  - **PASS when** Preview matches Scene material output and reports accurate route diagnostics, capture re-entry guards and complete-generation publication hold under failure, and unsupported decal/receiver configurations fall back cleanly to base surface rendering with explicit diagnostics.

#### C24-08 — OpenGL compatibility, boundary isolation, downgrades & lifecycle stress

- [ ] **C24-08.1 — Verify OpenGL 4.5 compatibility, round-trip persistence, and M18 `Canvas2D`/`rt://` isolation.** Load `M24_IntegratedSceneUnification.kitescene` (including probes, decals, and Material Graphs) in Editor Scene and packaged `KTPK` v2 Runtime on OpenGL `4.5`, alongside M18 `Canvas2D` HUD and `rt://` offscreen targets.
  - **PASS when** OpenGL `4.5` preserves Forward PBR/lighting parity with `GL_NO_ERROR`, emits clear capability fallback diagnostics for native decals/octahedral/RT without crashing, round-trips all authored scene/prefab/material data losslessly, and keeps M18 `Canvas2D` / `rt://` overlays visually and architecturally isolated.
- [ ] **C24-08.2 — Verify forced capability downgrades, live asset replacement, invalid inputs, viewport resize, and device reset.** Exercise `GeometryRouteMode` forced overrides (`CPUForward`, `GPUIndirectLOD`), `MSAA = 4`, `BindlessTier = 0`, `DecalsOff`, live material/texture/probe hot-reload (valid and invalid edits), missing files, continuous viewport resize, and D3D12/Vulkan device reset (`DeviceEpoch` increment).
  - **PASS when** every transition completes with zero crashes, zero RHI validation errors, preserved prior complete generations on invalid hot-reload, clean `DeviceEpoch` resource rebuild, and zero stale descriptor/buffer leaks.

#### C24-09 — Consolidated matrix, soak, M26 handoff & independent acceptance

- [ ] **C24-09.1 — Execute full Section 4 Verification Matrix & Editor GPU visual captures.** Run all matrix suites on physical D3D12 & Vulkan (Debug & Release), OpenGL 4.5, Material Studio Preview, and loose vs `KTPK` v2 packaged Runtime with `--no-fallback --rhi-validation`; inspect Editor PNG captures across `M24_ProbeParityAndOctahedral`, `M24_LayeredDecalsAndMasks`, and `M24_IntegratedSceneUnification`.
  - **PASS when** every matrix cell passes with `0` RHI validation errors, `0` failed views, `0` non-finite pixels, and inspected captures match frozen parity tolerances.
- [ ] **C24-09.2 — Run 1,000-frame soak, archive `M24_SCENE_RENDERING_SCORECARD.md`, and complete M26 handoff.** Measure pass-level GPU timestamps (`DecalTileCull`, `DecalProject`, `OctahedralPrefilter`, `VisBufferResolve`, `ForwardOpaque`, `SSR`, `Planar`), CPU extraction/submission times, committed & transient VRAM, and `1,000`-frame steady-state memory drift (`memDelta <= 0` / zero descriptor leaks).
  - **PASS when** `docs/reviews/M24_SCENE_RENDERING_SCORECARD.md` records reproducible hardware/backend/commit metrics, frozen fixtures/thresholds/route matrix are handed off to [M26](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md), and `check_architecture.py` passes `100%`.
- [ ] **C24-09.3 — Complete consolidated independent acceptance (`M24_CLOSURE_REPORT.md`).** Perform independent Codex review (`WORKING_PROTOCOL.md`) on final integrated source verifying every atomic leaf `C24-01.1`..`C24-09.3`, closing any findings/rechecks, and recording accepted feature matrix, promoted defaults, and explicit `DEFERRED (pending M16 RT)` status for any gated RT-On checks if M16 RT-08D is not yet active.
  - **PASS when** `docs/reviews/M24_CLOSURE_REPORT.md` maps every leaf to production callers and post-final-edit verified evidence with zero open blocking findings.

---

## 4. Verification matrix & frozen tolerance policy

Run the native matrix on physical **D3D12** and **Vulkan** in **Debug** (with strict RHI validation ON) and **Release**, plus **OpenGL 4.5** compatibility, using identical frozen scenes, camera paths, and materials. Record effective route, fallback reason, GPU pass timings, and committed/transient VRAM alongside every pass/fail result.

| Case | Views & material coverage | Required evidence |
| :--- | :--- | :--- |
| **Visibility & Forward, RT Off** | Editor Scene/Game, loose Runtime, and packaged `KTPK` v2 Runtime. Exercise `VisibilityTaskMesh` / `VisibilityIndexedIndirect`, `GPUCulledIndexedIndirectLOD` (opaque/cutout & Skeletal `space6`), `TransparentAndRefractionPass` (refractive graphs), `VFXTranslucentPass` (`Particle*` graphs), forced `CPUForward`, and `MSAA > 1` downgrades. | Decal masks, OBB clipping, RNM normal blending, and overlap order agree across Visibility and Forward routes. Probe + material output meets frozen image tolerances. Unsupported graph/decal/MSAA combinations select their declared fallback and report exact reason. |
| **Core RT effects & raster fallback** | Same fixture with `RT Off + raster fallback` (active until M16 RT-08D lands), deterministic secondary-hit material fixture, and *(when M16 RT-08D is accepted — otherwise `DEFERRED (pending M16 RT)`)* active M16 shadow/reflection modes with an off-screen reflection hit and forced RT fallback. | Camera-visible receiver materials consume decal-modified normal/roughness for BRDF while keeping geometric surface/normal for ray origin & hit bias. Secondary-hit shaders evaluate hit geometry's own material directly. Probe/SSR/Planar fallback follows M16's confidence selection without double-counting indirect specular. |
| **Material Studio & capture sub-views** | `MaterialGraphStudioPanel` / `AssetPreviewPanel` with accepted M16/M20 graphs and native Probe/Planar sub-captures (`IsSubCapture = true`), including forced failed capture and missing receiver input. | Preview material output and diagnostics match Scene effective route. Capture re-entry guards (`IsCaptureFeedbackTexture`), `FilterCaptureWorld`, and complete-generation publication hold under failure. Unsupported decal configurations render the base surface cleanly and report diagnostic reason. |
| **OpenGL 4.5 compatibility** | Editor Scene and packaged `KTPK` v2 Runtime on OpenGL `4.5` loading `M24_IntegratedSceneUnification.kitescene`. | Existing Forward PBR and lighting parity preserved with `GL_NO_ERROR`. Native decal/octahedral/RT capability fallbacks are reported cleanly, and authored scene/prefab/material data round-trips losslessly. |
| **Lifecycle, soak & M18 isolation** | Live material/probe hot-reload (valid & invalid), missing material, tile/view decal overflow, viewport resize, `DeviceEpoch` reset, `1,000`-frame steady-state soak, and M18 `Canvas2D`/`rt://` HUD overlay. | Zero leaks (`memDelta <= 0`), zero RHI validation errors, clean descriptor/buffer retirement via `RHICompletionToken`, history invalidation on moved/uncovered decals, and untouched M18 `Canvas2D`/`rt://` composition. |

### Frozen quantitative thresholds & M26 handoff

| Gate | Frozen Threshold |
| :--- | :--- |
| **Root Signature & Architecture** | All M23/M24 pipelines `<= 64` Root DWORDs on D3D12 (`0` extra DWORDs on `VisBufferResolve`/`ForwardPBR`); `check_architecture.py` `PASS` (`0` allowances). |
| **Probe / Octahedral A/B (`M24-01`)** | `PSNR >= 42.0 dB` & max seam discontinuity `<= 0.015` vs M15 cubemap reference; resident VRAM saving `>= 25%`; prefilter `<= +15%`; `1080p` sampling delta `<= +0.10 ms`. |
| **Decal & Route Parity (`M24-02`, `M24-03`)** | Visibility vs Forward decal/material parity `PSNR >= 40.0 dB` (matching M26 quality gate); `DecalBufferPass` `<= 0.50 ms` at `1080p` (`<= 32` decals/tile); `0` out-of-bounds writes. |
| **Validation & Soak Stability** | `0` D3D12/Vulkan validation errors across Debug/Release; `0` `GL_ERROR` on OpenGL `4.5`; `1,000`-frame soak `memDelta <= 0` and zero orphaned descriptor/buffer leases. |

Hand frozen `M24_*` fixtures, effective-route matrix, `M24_OCTAHEDRAL_EVALUATION.md`, `M24_SCENE_RENDERING_SCORECARD.md`, and `M24_CLOSURE_REPORT.md` directly to [M26 Performance Profiling, Parity & Master Rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md).
