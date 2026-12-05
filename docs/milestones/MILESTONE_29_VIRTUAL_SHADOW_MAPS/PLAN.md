# Milestone 29 — Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite Plan

- **Status:** Completed & Self-Verified (22/22 Checkpoints `M29-A0.1`..`M29-E2.2`; `C29-01`..`C29-14`; Scorecard & Closure Report archived).
- **Execution Structure:** **5 Release Waves / 10 Batches (`M29-A0`..`M29-E2`) / 22 Atomic Checkpoints (`M29-A0.1` → `M29-E2.2`)** across Phases `58.0`–`58.4`, covering all **14 canonical requirements (`C29-01`..`C29-14`)**.
- **Baseline:** Post-M26 ([Nanite Virtual Geometry](../MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/PLAN.md): quantized `CDAG` v2, 4-way Cluster BVH `CBVH`, Multi-Pass `DispatchIndirect` BVH culling, `FixedSlotPagePool` + `VPAG` streaming, `R64_UINT` / 64-bit `InterlockedMin` SW raster, `R32_UINT` `packedVisID`, and two-stage `VisMaterialEvaluate` + `VisDeferredLighting`), compatible with [M28 Advanced Scene Rendering](../MILESTONE_28_SCENE_RENDERING/PLAN.md) (`DecalBufferPass`, `VisBufferStage1Extract`, Octahedral probes) and [M32 Unified Wind](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md) (`b12, space0`).
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Watchdog & Build Governance:** Wrap every multi-second build, CTest, native GPU capture, benchmark, and export command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds and pure-CPU CTest (`-L cpu -j 8`), run GPU CTest sequentially (`-L gpu -j 1`), and keep default CTest runs lean per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Scope, Non-Goals & Cross-Milestone Handoffs

Milestone 29 delivers **Cluster-DAG Virtual Shadow Maps (VSM)** and **Opt-In Compute-Deformed Skeletal Nanite** directly atop M26's virtualized geometry and two-stage Visibility Buffer architecture:

1. **Wave 0 (`M29-A0`–`A1`, Phase `58.0`, 4 Checkpoints) — VSM ABI, Depth Pre-Pass, Toroidal Clipmaps & `VSMMarkPages`:** Probe `SupportsR32UIntStorageAtomics`, freeze `VirtualShadowMapData.hpp`, `BackendFeature::{VirtualShadowMaps, ComputeSkeletalNanite}`, `EffectiveShadowRoute`, `ProjectCookProfileConfig` budgets, `MemoryTelemetryRegistry` domains, and `< 64`-DWORD `space2` Root Signatures (zero `ThirdParty/NRI` edits, zero int64 atomic dependency); decouple `ForwardDepthPrepassStage` (when `useVSM && !useDecals`), isolate multi-view VSM state (`Main` vs previews/PiP/sub-captures), and whitelist VSM `space2` in `MaterialSurfaceShader.cpp` & `MaterialGraphLayout.cpp`; implement `16K × 16K` toroidal directional clipmaps + tiered local light virtual page tables (`<= 4K × 4K`) backed by a bounded `4K × 4K` `R32_UINT` physical page pool (`1,024` tiles = `64 MB`); implement `VSMMarkPages.hlsl` reading full opaque `SceneDepth` with priority-tiered pool allocation.
2. **Wave 1 (`M29-B1`–`B2`, Phase `58.1`, 5 Checkpoints) — LRU Cache, Edit+Play Bounds-Diff Invalidation, Dirty Pyramid & Hybrid SW/UAV-HW Raster:** Implement physical page LRU caching, toroidal strip invalidation, Edit+Play `PrevShadowCasterBounds` diffing (Augmented by M22 `SceneTransformHistory`, handling moves, spawns, deletes, visibility/`CastsShadows` toggles, WPO bounds, skeletal deformed bounds, light snaps, and `VPAG` upgrades), and Standard-Z `0x3F800000u` tile clears; build the 7-level `(Requested && Dirty)` flag mip pyramid (`128×128 -> 1×1`); run Multi-Pass `DispatchIndirect` BVH culling across `VSMViewDescriptors` + `VSMDirtyFlagPyramid` with per-dirty-page tile binning and optional `VirtualGeometryStreamer` `PageRequest` hook; implement 32-bit `InterlockedMin` compute SW micro-cluster raster (`VSMClusterRasterSW.hlsl`) and UAV-only Pixel Shader `InterlockedMin` HW tile raster (`VSMClusterRasterHW.hlsl` via `MeshShader` + `IndexedIndirect` fallback for large, `Cutout`, and `WPO` casters).
3. **Wave 2 (`M29-C1`–`C2`, Phase `58.2`, 4 Checkpoints) — Compute-Safe Bias, Soft `R32_UINT` Filtering, Consumer Wiring & Parity Gate:** Implement `VSMCommon.hlsli` with compute-safe min-slope neighbor `SceneDepth` receiver-plane bias (plus fragment `ddx`/`ddy`) and rotated Poisson PCF/PCSS/SMRT over `Texture2D<uint>` (`asfloat()`) inside `VisDeferredLighting.hlsl`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, and `VolumetricFog.hlsl` (coarse-clipmap fallback) while preserving `DDGI`/sub-capture M23 shadows and clean runtime downgrade to `M23CascadedAndLocal`; tune directional clipmaps & local budget tiers; validate `>= 90%` static & toroidal moving-camera cache hit, Edit+Play invalidation, `useDecals = false` Forward depth pre-pass, optional `VirtualGeometryStreamer` upgrade invalidation, pool exhaustion safety, and `0` RHI validation errors (`KiteM29VSMTests`).
4. **Wave 3 (`M29-D1`–`D2`, Phase `58.3`, 5 Checkpoints) — Opt-In Compute-Deformed Skeletal Nanite (`SKLG` `SCLU` + Full 6-Shader Parity):** Add pure-CPU `SkeletalMeshComponent::EnableNaniteDeformation` + M25 `TypeDescriptor` codec, optional `KTDC` `SKLG` `SCLU` cluster/BVH section referencing canonical `SkeletalVertex` (`96 B`, zero vertex duplication, ready for M29C `48 B` & M38 `MRPH`/`DQS`), and `RHISkinnedMesh` SRV accessors; implement `ComputeSkinningArena.*` + `VisBufferSkeletalSkin.hlsl` (`KiteLoadSkeletalSourceVertex` + `SkinningCommon.hlsli` `t`/`t-1`) into frame-ringed `TransientDeformedArena` (`RHICompletionToken`), conservative cluster AABB/sphere refits, and `maxActiveBoneScale` error scaling; integrate `kClusterFlagDeformedArena` across all 6 VisBuffer/VSM shader paths (`VisBufferMeshShader`, `VisBufferRaster` Indexed fallback, `VisBufferSWRaster`, `VisBufferStage1Extract`, `VisMaterialEvaluate` & `VisMaterialGraphEvaluate` `t`/`t-1` motion vectors, and `VSMClusterCull`/`SW`/`HW`) while keeping non-opt-in rigs on `space6` Forward+; verify via `KiteM29SkeletalNaniteTests` & `KiteSkinnedRenderingTests`.
5. **Wave 4 (`M29-E1`–`E2`, Phase `58.4`, 4 Checkpoints) — Diagnostics, `ShaderPrewarmer`, `AssetLinter` `G005`–`G006` & Integrated Scorecard:** Extend `NaniteVisualizeMode` (`VirtualShadowPages`, `VirtualShadowCacheHit`, `SkeletalNaniteClusters`), Editor controls (`ViewportSceneWindow.cpp`, `CustomComponentInspectors_Rendering.cpp`, `ProfilerPanel.cpp`), and `RenderDiagnostics`/`MemoryTelemetryRegistry` telemetry; add Cooker `AssetLinter` `G005`–`G006` and register all M29 shaders in `ShaderPrewarmer.cpp`; execute lean Debug/Release CTest + standalone `--frames 1000 --no-validation` `10M+`-triangle D3D12/Vulkan Release scorecard (`KiteM29ScorecardTests`), M23 CSM & `CPUForward` fallback parity, `verify_runtime_export.py` (`KTPK` v2), and `check_architecture.py` (`0` violations); archive `M29_VSM_AND_SKELETAL_SCORECARD.md` & `M29_CLOSURE_REPORT.md`.

**Non-Goals & Code Modularity:** Hardware Ray Traced shadows (`RT-01`..`RT-09`) remain owned by deferred M16 Ray Tracing *(archived in Git)*; modifying `ThirdParty/NRI`, changing M26's static `FixedSlotPagePool` format, or breaking M28 DBuffer/Octahedral slots is out of scope. Keep every newly authored M29 `.cpp` under `Engine/SceneRendering/src/` (`VirtualShadowMap*`, `VSM*`, `ComputeSkinningArena*`) modular and **`<= 1,000` lines/TU** ahead of M29B decomposition.

**Cross-Milestone Handoffs:**
- Consumes M26 `CDAG` v2 / `CBVH`, Multi-Pass `DispatchIndirect` BVH culling, `VisBufferDepthExport` (`SceneDepth`), optional `VirtualGeometryStreamer` (`VPAG`), and `VisDeferredLighting`, plus M22 `SceneTransformHistory`, M25 `TypeDescriptor` reflection, and M19 `g_SkinBonePalette` (`space6`).
- Feeds production Virtual Shadow Maps, optional skeletal Nanite, and VSM/Skeletal telemetry along **`M29 → (M29B || M29C || M29D || M29E) → M30`**: into [Milestone 29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md) (`IRenderFeature` modularization, physical transient VRAM aliasing, multi-queue scheduling), [Milestone 29C](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/PLAN.md) (`48 B` `SkeletalVertex` unpack parity inside `VisBufferSkeletalSkin.hlsl`), [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), [Milestone 37](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/PLAN.md) (Rect/Disk Area Light VSM soft shadows & coarsest-`CDAG` DDGI capture), and [Milestone 38](../MILESTONE_38_ANIMATION_SYSTEM_2_0/PLAN.md) (GPU Morph Targets & Dual Quaternion Skinning on `ComputeDeformedArenaVisBuffer`).

---

## 2. Release Waves & Atomic Checkpoint Schedule (`22` Checkpoints)

### Wave 0 — VSM ABI, Depth Pre-Pass, Toroidal Clipmaps & `VSMMarkPages` (`M29-A0.1`..`M29-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29-A0.1** | `C29-01` | `RHICommon.hpp`, `RHIDevice.cpp`, `VirtualShadowMapData.hpp`, `RenderBackendPolicy.*`, `GeometryVisibilityPolicy.*`, `Project.hpp`, `MemoryTelemetry.*`, `Tests/` | Probe `SupportsR32UIntStorageAtomics` via `GetFormatSupport(R32_UINT)`; freeze `VirtualShadowMapData.hpp` (`16K × 16K` clipmap pages, tiered local pages `<= 4K × 4K`, `128 × 128` tiles, `4K × 4K` `R32_UINT` pool = `1,024` pages); add `BackendFeature::{VirtualShadowMaps, ComputeSkeletalNanite}` (without int64 atomic gating), `EffectiveShadowRoute`, per-instance `isNaniteDeformationOptIn`, `ProjectCookProfileConfig` budgets, `MemoryTelemetryRegistry` domains, and `< 64`-DWORD `space2` Root Sig parity (`KiteM29ContractAndPolicyTests`). |
| **M29-A0.2** | `C29-01`, `C29-02` | `ForwardOpaquePass.*`, `RHISceneRendererPasses.cpp`, `MaterialSurfaceShader.cpp`, `MaterialGraphLayout.cpp`, `GeometryVisibilityPolicy.*` | Decouple `ForwardDepthPrepassStage` when `useVSM && !useDecals` so `space6` skeletal/Cutout/Forward opaques populate `SceneDepth` before `VSMMarkPages` (with `DepthFunc::Equal` on `ForwardOpaquePass`); isolate VSM state to `Main` (and opt-in `ViewContext`-isolated `SecondaryCamera`) while routing previews/PiP/sub-captures to `M23CascadedAndLocal`; whitelist VSM `space2` bindings in `MaterialSurfaceShader.cpp` & `MaterialGraphLayout.cpp` (`< 64` DWORDs, `<= 7` sets). |
| **M29-A1.1** | `C29-02` | `VirtualShadowMapManager.*`, `VSMClipmapLayout.cpp` | Allocate `128 × 128` virtual page tables per directional clipmap, tiered local spot/point virtual tables (`<= 32 × 32` pages per spot / cube face), and bounded `4K × 4K` `R32_UINT` physical page pool; implement toroidal page-aligned snapping (`ClipmapPageOffset`) so camera translation shifts page coordinates modularly without full invalidation. |
| **M29-A1.2** | `C29-02` | `VSMMarkPages.hlsl`, `VirtualShadowMapManager.*`, `VSMRenderPass.*` | Implement compute `VSMMarkPages` reading full opaque `SceneDepth` (`D32_FLOAT`), projecting visible surfaces into directional clipmaps + active local spot/point lights, marking `VSMPageRequested` atomically, and enforcing priority-tiered pool allocation with safe coarser-tier degradation on saturation. |

### Wave 1 — LRU Page Cache, Bounds-Diff Invalidation, Dirty Pyramid & Hybrid SW/UAV-HW Shadow Raster (`M29-B1.1`..`M29-B2.2b`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29-B1.1** | `C29-03` | `VSMPageCache.*`, `VirtualShadowMapManager.*`, `SceneExtraction.cpp` | Implement physical page LRU allocator, toroidal perimeter strip invalidation, Edit+Play `PrevShadowCasterBounds` diffing (augmented by M22 `SceneTransformHistory`, invalidating both old and new AABBs on moves, spawns, deletes, visibility/`CastsShadows` toggles, `WPO`, skeletal deformed bounds, light snaps, and `VPAG` page upgrades), and dirty tile clearing to `0x3F800000u` (`asuint(1.0f)` Standard-Z). |
| **M29-B1.2** | `C29-03` | `VSMDirtyPyramid.hlsl`, `VSMPageCache.*` | Build the 7-level hierarchical dirty-page flag mip pyramid (`128×128` -> `1×1`) over `(Requested && Dirty)` pages so BVH nodes/clusters projecting solely onto clean or unrequested pages cull in `O(1)`. |
| **M29-B2.1** | `C29-04` | `VSMClusterCull.hlsl`, `VirtualShadowMapManager.*`, `VirtualGeometryStreamer.*` | Reuse M26's deadlock-free Multi-Pass `DispatchIndirect` BVH traversal across active `VSMViewDescriptors` against light frusta + `VSMDirtyFlagPyramid` on `UnifiedGeometryArena` `CDAG` v2 / `CBVH`, add optional `VirtualGeometryStreamer` `PageRequest` feedback hook, bin surviving dirty shadow clusters per dirty physical tile (`VSMTileBinRecord`), and classify into `VSMSWQueue` / `VSMHWQueue`. |
| **M29-B2.2a** | `C29-04` | `VSMClusterRasterSW.hlsl`, `VSMShadowRaster.*` | Implement 32-bit Standard-Z **`InterlockedMin(asuint(depth))`** Compute SW shadow rasterizer clipping binned micro-clusters directly into dirty `128×128` `R32_UINT` physical tiles. |
| **M29-B2.2b** | `C29-04` | `VSMClusterRasterHW.hlsl`, `VSMShadowRaster.*` | Implement UAV-only Pixel Shader **`InterlockedMin(asuint(in.PositionCS.z))`** HW tile shadow rasterizer (`MeshShader` + `IndexedIndirect` fallback, zero DSV/RTV bound) for binned large, `Cutout` (`space9`), and `WPO` shadow casters into the same `R32_UINT` physical pool. |

### Wave 2 — Compute-Safe Bias, Soft `R32_UINT` Filtering, Consumer Wiring & Parity Gate (`M29-C1.1a`..`M29-C2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29-C1.1a** | `C29-05` | `VSMCommon.hlsli`, `VisDeferredLighting.hlsl`, `VisibilityBufferPass.*`, `VisibilityBufferScenePass.cpp` | Implement `VSMCommon.hlsli` with compute-safe min-slope neighbor `g_SceneDepth` receiver-plane bias + normal-offset bias and rotated Poisson PCF / optional PCSS & SMRT over `Texture2D<uint>` (`asfloat()`) bound in `space2` (`b0` + `t11..t13`) inside `VisDeferredLighting.hlsl`, preserving M23 `RHICascadedShadows` / `RHILocalShadows` fallback. |
| **M29-C1.1b** | `C29-05` | `ForwardPBR.hlsl`, `ForwardOpaquePass.cpp`, `MaterialSurface.hlsl`, `MaterialGraphRuntime.cpp`, `VolumetricFog.hlsl`, `ShadowPass.cpp`, `RHISceneRendererPasses.cpp` | Wire `VSMCommon.hlsli` into `ForwardPBR.hlsl` (`space2` `+1` DWORD -> `57` DWORDs), `MaterialSurface.hlsl` (`space2` `b0` + `t7..t9`), and `VolumetricFog.hlsl` (coarse-clipmap fallback); complete pass-order wiring (`ForwardDepthPrepassStage` -> `VSM` -> `ForwardOpaque` -> `VisDeferredLighting`) preserving `DDGI` and probe/planar M23 shadows. |
| **M29-C1.2** | `C29-05`, `C29-06` | `VirtualShadowMapManager.*`, `VSMPageCache.*`, `SceneRenderSettings.hpp`, `RenderQualityPreset.hpp` | Tune directional clipmap transitions, local spot/point tiered resolution & pool exhaustion downgrade policy, and dynamic-object invalidation responsiveness across multi-light indoor/outdoor scenes. |
| **M29-C2.1** | `C29-06` | `Tests/` (`KiteM29VSMTests`) | Verify directional toroidal clipmaps + local shadow lights against M23 CSM/Local references on D3D12 & Vulkan (`Debug` & `Release`): `>= 90%` static & toroidal moving-camera cache hit, Edit+Play mover/delete invalidation, `useDecals = false` Forward receiver depth pre-pass parity, optional `VirtualGeometryStreamer` upgrade invalidation, pool exhaustion safety, and `0` RHI validation errors. |

### Wave 3 — Opt-In Compute-Deformed Skeletal Nanite (`M29-D1.1a`..`M29-D2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29-D1.1a** | `C29-07` | `SkeletalClusterData.hpp`, `SkeletalClusterBuilder.*`, `SkeletalGeometryCooker.*`, `SkeletalMesh.*`, `RHISkinnedMesh.*`, `AnimationComponents.hpp`, `SceneComponentCodecs.cpp` | Add pure-CPU `SkeletalMeshComponent::EnableNaniteDeformation` + M25 `TypeDescriptor` codec round-trip; build optional `KTDC` `SKLG` `SCLU` cluster-index (`<= 64` verts/`<= 126` tris) + 4-way `CBVH` + bind-pose bounds/error referencing canonical `SkeletalVertex` (zero vertex duplication; M29C `48 B` & M38 `MRPH` ready); expose `RHISkinnedMesh` / `RHISkinnedMeshView` source vertex & `SCLU` SRVs. |
| **M29-D1.1b** | `C29-07` | `ComputeSkinningArena.*`, `VisBufferSkeletalSkin.hlsl` | Implement frame-ringed `TransientDeformedArena` (`RHICompletionToken`, isolated from static `VPAG` pool, tracked in `MemoryTelemetryRegistry`), `KiteLoadSkeletalSourceVertex(...)` + `SkinningCommon.hlsli` (`g_SkinBonePalette`, `t0, space6`) `t` and `t-1` compute skinning, conservative cluster AABB/sphere refits, and `maxActiveBoneScale` dynamic error scaling. |
| **M29-D1.2a** | `C29-08` | `VisBufferMeshShader.hlsl`, `VisBufferRaster.hlsl`, `VisBufferSWRaster.hlsl`, `VisBufferStage1Extract.hlsl`, `VisibilityBufferScenePass.cpp` | Route per-instance `kClusterFlagDeformedArena` opt-in rigs into M26 HW MeshShader (`VisBufferMeshShader.hlsl`), HW IndexedIndirect fallback (`VisBufferRaster.hlsl`), SW compute raster (`VisBufferSWRaster.hlsl`), and M28 `VisBufferStage1Extract.hlsl` (Decals & GTAO normals/layer masks) while keeping standard rigs on `space6` Forward+. |
| **M29-D1.2b** | `C29-08` | `VisMaterialEvaluate.hlsl`, `VisMaterialGraphEvaluate.hlsl`, `VSMClusterCull.hlsl`, `VSMClusterRasterSW.hlsl`, `VSMClusterRasterHW.hlsl` | Support `kClusterFlagDeformedArena` vertex & `t`/`t-1` position reads in `VisMaterialEvaluate` / `VisMaterialGraphEvaluate` (emitting deformed `ReceiverMotionValidity` motion vectors) and M29 VSM shadow culling & SW/HW rasterization. |
| **M29-D2.1** | `C29-07`, `C29-08` | `Tests/` (`KiteM29SkeletalNaniteTests`, `KiteSkinnedRenderingTests`) | Verify opt-in high-poly deformed skeletal meshes with extreme joint bending & non-uniform bone scaling produce valid 32-bit `packedVisID`, MeshShader + Indexed fallback parity, M28 Decal/Stage1 normal parity, accurate TAA motion vectors, and crisp VSM self-shadowing alongside standard `space6` rigs (`0` validation errors on D3D12 & Vulkan). |

### Wave 4 — Diagnostics, `ShaderPrewarmer`, `AssetLinter` `G005`–`G006` & Integrated Scorecard (`M29-E1.1`..`M29-E2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29-E1.1** | `C29-09`, `C29-10` | `NaniteVisualizePass.*`, `NaniteVisualize.hlsl`, `ViewportSceneWindow.cpp`, `CustomComponentInspectors_Rendering.cpp`, `ProfilerPanel.cpp`, `RenderDiagnostics.hpp` | Extend `NaniteVisualizeMode` (`VirtualShadowPages`, `VirtualShadowCacheHit`, `SkeletalNaniteClusters`) + `NaniteVisualize.hlsl` (including `kClusterFlagDeformedArena` support), Editor Inspector/Viewport controls, and `RenderDiagnostics` / `ProfilerPanel` / `MemoryTelemetryRegistry` VSM & Deformed Arena telemetry. |
| **M29-E1.2** | `C29-11`, `C29-13` | `AssetLinter.cpp`, `ShaderPrewarmer.cpp`, `Tests/` (`KiteM29DiagnosticsAndLintTests`, `KiteCookerLintTests`, `KiteShaderPrewarmTests`) | Add Cooker `AssetLinter` rules `G005`–`G006`, register all M29 shaders in `ShaderPrewarmer.cpp` (DXIL + SPIR-V for DXC-free `KTPK` v2), and verify view modes, lint diagnostics, prewarmed bytecode parity, and headless GPU captures. |
| **M29-E2.1** | `C29-12`, `C29-13` | `Tests/` (`KiteM29ScorecardTests`), `verify_runtime_export.py` | Execute lean Debug/Release CTest + standalone `--frames 1000 --no-validation` `10M+`-triangle + VSM + Skeletal Nanite multi-backend Release scorecard on D3D12 & Vulkan, M23 CSM/Local downgrade check, `CPUForward` fallback, `verify_runtime_export.py` (`KTPK` v2), and `check_architecture.py` (`0` violations). |
| **M29-E2.2** | `C29-14` | `docs/reviews/M29_VSM_AND_SKELETAL_SCORECARD.md`, `docs/reviews/M29_CLOSURE_REPORT.md` | Archive `M29_VSM_AND_SKELETAL_SCORECARD.md` and `M29_CLOSURE_REPORT.md` with complete commit ledger, `C29-01`..`C29-14` traceability audit, Debug/Release verification results, explicit `NOT RUN` ledger, and clean handoff into **M29B**, **M29C** & **M30** rollout. |

---

## 3. Granular Phase Checklists (`Phase 58.0`–`58.4`)

### Phase 58.0 — VSM ABI, Depth Pre-Pass, Toroidal Clipmaps & `VSMMarkPages` (`Wave 0`)
- [x] **M29-A0.1 (`C29-01`) — Freeze VSM ABI, Capabilities, Budgets & Root Signature Contract:**
  - Probe `SupportsR32UIntStorageAtomics` via `GetFormatSupport(R32_UINT)` (`STORAGE_TEXTURE | STORAGE_TEXTURE_ATOMICS`); define byte-locked `VirtualShadowMapData.hpp`; add `BackendFeature::{VirtualShadowMaps, ComputeSkeletalNanite}` (without int64 atomic gating), `EffectiveShadowRoute`, per-instance `isNaniteDeformationOptIn`, `ProjectCookProfileConfig::{VSMPhysicalPoolBudgetMB, SkeletalDeformedArenaBudgetMB}`, and `MemoryTelemetryRegistry` domains.
  - **Acceptance:** `KiteM29ContractAndPolicyTests` (`ValidateM23PipelineRootSignature`) verifies `< 64`-DWORD Root Signatures and zero collision with M28/M26 register spaces.
- [x] **M29-A0.2 (`C29-01`, `C29-02`) — Decoupled Forward Depth Pre-Pass, Multi-View Isolation & MaterialGraph Whitelisting:**
  - Add depth-only `ForwardDepthPrepassStage` when `useVSM && !useDecals` (with `DepthFunc::Equal` / `DepthWrite::Off` on `ForwardOpaquePass`); restrict VSM to `Main` (and isolated `ViewContext` `SecondaryCamera`), routing previews/PiP/sub-captures to M23 CSM/Local; whitelist VSM `space2` bindings in `MaterialSurfaceShader.cpp` & `MaterialGraphLayout.cpp`.
  - **Acceptance:** Material Graph layout validation passes (`< 64` DWORDs, `<= 7` descriptor sets) and secondary views never mutate main VSM tables.
- [x] **M29-A1.1 (`C29-02`) — `16K × 16K` Toroidal Clipmaps, Tiered Local Tables & `4K × 4K` Physical Pool:**
  - Allocate `128 × 128` virtual page tables per directional clipmap, tiered local spot/point virtual tables (`<= 32 × 32` pages per spot/face), and bounded `4,096 × 4,096` `R32_UINT` physical page pool (`1,024` tiles); implement page-aligned light snapping and toroidal wraparound offsets.
  - **Acceptance:** Unit tests verify deterministic toroidal coordinate wrapping and bounded page-table sizing across multi-kilometer camera translations.
- [x] **M29-A1.2 (`C29-02`) — Depth-Driven `VSMMarkPages` & Priority Allocation:**
  - Implement `VSMMarkPages.hlsl` reading full opaque `SceneDepth` (`D32_FLOAT`) to mark visible directional clipmap and local-light virtual pages with priority-tiered physical allocation.
  - **Acceptance:** Virtual-to-physical page allocation never overflows bounded pool budgets even when dozens of local lights overlap.

### Phase 58.1 — LRU Page Cache, Bounds-Diff Invalidation, Dirty Pyramid & Hybrid SW/UAV-HW Raster (`Wave 1`)
- [x] **M29-B1.1 (`C29-03`) — LRU Caching, Edit+Play Bounds-Diff Invalidation & Standard-Z Tile Clear:**
  - Cache VSM physical pages across frames; invalidate selectively on toroidal exposed strips, Edit+Play `PrevShadowCasterBounds` diffs (moves, spawns, deletes, visibility/`CastsShadows` toggles, M22 `SceneTransformHistory`, WPO/skeletal deformed bounds, `VPAG` page upgrades, light snaps); clear dirty tiles to `0x3F800000u` (`1.0f`).
  - **Acceptance:** Static and slowly translating cameras preserve `>= 90%` cached pages while moved/deleted shadow casters invalidate exact overlapping tiles immediately in both Edit Mode and Play Mode.
- [x] **M29-B1.2 (`C29-03`) — Hierarchical Dirty-Page Flag Pyramid (`VSMDirtyPyramid.hlsl`):**
  - Build a 7-level `(Requested && Dirty)` flag mip pyramid (`128×128 -> 1×1`) enabling `O(1)` subtree/cluster rejection against clean or unrequested VSM pages.
  - **Acceptance:** Clean static pages produce `0` redundant shadow cluster raster dispatches.
- [x] **M29-B2.1 (`C29-04`) — Multi-View Cluster-DAG Shadow Culling & Tile Binning (`VSMClusterCull.hlsl`):**
  - Run M26's Multi-Pass `DispatchIndirect` BVH culling against active `VSMViewDescriptors` and `VSMDirtyFlagPyramid` over `UnifiedGeometryArena` `CDAG` v2 / `CBVH`, support optional `VirtualGeometryStreamer` `PageRequest` feedback, bin surviving clusters per dirty physical tile (`VSMTileBinRecord`), and split `VSMSWQueue` / `VSMHWQueue`.
  - **Acceptance:** Zero queue corruption across multi-view directional + local culling; resident coarse ancestors cover any in-flight `VPAG` shadow pages.
- [x] **M29-B2.2a (`C29-04`) — 32-Bit `InterlockedMin` Compute SW Shadow Rasterizer (`VSMClusterRasterSW.hlsl`):**
  - Rasterize binned micro-clusters via `InterlockedMin(asuint(depth))` directly into dirty `128 × 128` `R32_UINT` physical tiles.
  - **Acceptance:** Micro-cluster shadows match analytic depth references with `0` tile boundary cracks or RHI validation errors on D3D12 & Vulkan.
- [x] **M29-B2.2b (`C29-04`) — UAV-Only HW Tile Shadow Rasterizer (`VSMClusterRasterHW.hlsl`):**
  - Rasterize binned large, `Cutout` (`space9`), and `WPO` clusters via HW `MeshShader` / `IndexedIndirect` fallback (zero DSV/RTV bound), committing `InterlockedMin(asuint(in.PositionCS.z))` in `PSMain` into the shared `R32_UINT` pool.
  - **Acceptance:** Crisp sub-pixel shadow silhouettes across large opaque, `Cutout`, and `WPO` meshes on both MeshShader and IndexedIndirect paths with `0` RHI validation errors.

### Phase 58.2 — Compute-Safe Bias, Soft `R32_UINT` Filtering, Consumer Wiring & Parity Gate (`Wave 2`)
- [x] **M29-C1.1a (`C29-05`) — Compute-Safe Receiver-Plane Bias, Soft `R32_UINT` PCF/PCSS & `VisDeferredLighting`:**
  - Implement `VSMCommon.hlsli` (compute-safe min-slope neighbor `g_SceneDepth` receiver-plane bias + normal-offset bias + rotated Poisson PCF/PCSS/SMRT over `Texture2D<uint>` via `asfloat()`) bound in `space2` (`b0` + `t11..t13`) inside `VisDeferredLighting.hlsl`, preserving M23 CSM/Local fallback.
  - **Acceptance:** Eliminates shadow acne on grazing slopes without depth-discontinuity halos and passes `< 64`-DWORD validation.
- [x] **M29-C1.1b (`C29-05`) — Forward, MaterialGraph, VolumetricFog & Pass-Order Integration:**
  - Wire `VSMCommon.hlsli` into `ForwardPBR.hlsl` (`space2` `57` DWORDs), `MaterialSurface.hlsl` (`space2` `t7..t9`), and `VolumetricFog.hlsl` (coarse clipmap fallback); connect `ForwardDepthPrepassStage` -> `VSM` -> `ForwardOpaque` -> `VisDeferredLighting`, preserving `DDGI` and probe/planar M23 shadows.
  - **Acceptance:** Hybrid VisBuffer + `space6` skeletal + `MaterialGraph` + `VolumetricFog` scenes match M23 brightness and color parity.
- [x] **M29-C1.2 (`C29-05`, `C29-06`) — Multi-Light Local VSM Budgeting & Dynamic Invalidation Tuning:**
  - Tune directional clipmap cascade transitions and local spot/point light tiered resolution & exhaustion fallback (`coarser tier` / `M23CascadedAndLocal`) under heavy overlapping light scenes.
  - **Acceptance:** Zero frame hitches or missing shadows under saturated physical page budgets.
- [x] **M29-C2.1 (`C29-06`) — VSM Multi-Backend Parity & Regression Gate (`KiteM29VSMTests`):**
  - Run automated Debug & Release parity, toroidal moving-camera cache hit (`>= 90%`), Edit+Play mover/delete invalidation, `useDecals = false` Forward depth pre-pass, optional `VirtualGeometryStreamer` upgrade invalidation, and pool exhaustion tests on D3D12 & Vulkan.
  - **Acceptance:** All VSM parity and stress assertions pass with `0` RHI validation errors.

### Phase 58.3 — Opt-In Compute-Deformed Skeletal Nanite (`Wave 3`)
- [x] **M29-D1.1a (`C29-07`) — Pure-CPU `SKLG` `SCLU` Clustering, `EnableNaniteDeformation` Codec & `RHISkinnedMesh` SRVs:**
  - Add `SkeletalMeshComponent::EnableNaniteDeformation` + M25 `TypeDescriptor` codec round-trip; implement `SkeletalClusterBuilder` + `SkeletalGeometryCooker` optional `KTDC` `SKLG` `SCLU` cluster/4-way `CBVH` metadata referencing canonical `SkeletalVertex` (zero vertex duplication); expose `RHISkinnedMesh` / `RHISkinnedMeshView` source vertex & `SCLU` SRVs.
  - **Acceptance:** `SceneCodecUnitTests` and skeletal cooker unit tests verify deterministic `SCLU` packing without duplicating `SkeletalVertex` buffers.
- [x] **M29-D1.1b (`C29-07`) — `ComputeSkinningArena`, Cluster AABB Refit & Dynamic Bone-Scale Error Scaling:**
  - Implement frame-ringed `TransientDeformedArena` (`RHICompletionToken`, `MemoryTelemetryRegistry`), `VisBufferSkeletalSkin.hlsl` (`KiteLoadSkeletalSourceVertex` + `SkinningCommon.hlsli` `t`/`t-1` skinning), conservative cluster AABB/sphere refit, and `maxActiveBoneScale` error scaling.
  - **Acceptance:** Extreme joint bending and non-uniform bone scaling maintain watertight cluster error cuts without false culling.
- [x] **M29-D1.2a (`C29-08`) — VisBuffer & M28 Stage1Extract Routing (`kClusterFlagDeformedArena`):**
  - Route per-instance `kClusterFlagDeformedArena` opt-in rigs across `VisBufferMeshShader.hlsl`, `VisBufferRaster.hlsl` (Indexed fallback), `VisBufferSWRaster.hlsl`, and `VisBufferStage1Extract.hlsl` (M28 Decals/GTAO) while keeping standard rigs on `space6` Forward+.
  - **Acceptance:** Hybrid scenes mixing static Nanite, opt-in skeletal Nanite (with projected decals), and standard `space6` rigs render seamlessly on both MeshShader and Indexed paths.
- [x] **M29-D1.2b (`C29-08`) — Material Evaluation, Motion Vectors & VSM Shadow Routing:**
  - Route `kClusterFlagDeformedArena` deformed vertices and `t`/`t-1` positions into `VisMaterialEvaluate.hlsl`, `VisMaterialGraphEvaluate.hlsl`, and M29 `VSMClusterCull`/`VSMClusterRasterSW`/`VSMClusterRasterHW`.
  - **Acceptance:** Deformed skeletal rigs emit accurate `ReceiverMotionValidity` motion vectors and crisp VSM self-shadows without bind-pose mismatch.
- [x] **M29-D2.1 (`C29-07`, `C29-08`) — Skeletal Nanite Verification Gate (`KiteM29SkeletalNaniteTests`):**
  - Verify deformed skeletal `packedVisID`, MeshShader + Indexed fallback parity, M28 Decal/Stage1 normal parity, temporal TAA motion validity, VSM self-shadowing, and `space6` non-opt-in parity on D3D12 & Vulkan in Debug & Release.
  - **Acceptance:** `100%` pass on `KiteM29SkeletalNaniteTests` and `KiteSkinnedRenderingTests` with `0` RHI validation errors.

### Phase 58.4 — Diagnostics, `ShaderPrewarmer`, `AssetLinter` `G005`–`G006` & Integrated Scorecard (`Wave 4`)
- [x] **M29-E1.1 (`C29-09`, `C29-10`) — VSM/Skeletal Visualizers, Editor Controls & `RenderDiagnostics` Telemetry:**
  - Extend `NaniteVisualizeMode` (`VirtualShadowPages`, `VirtualShadowCacheHit`, `SkeletalNaniteClusters`) + `NaniteVisualize.hlsl`, `ViewportSceneWindow.cpp`, `CustomComponentInspectors_Rendering.cpp`, `ProfilerPanel.cpp`, `RenderDiagnostics.hpp`, and `MemoryTelemetryRegistry` readouts.
  - **Acceptance:** All 3 new visualizer modes and live cache/pool/deformed-arena telemetry counters render cleanly in headless GPU captures.
- [x] **M29-E1.2 (`C29-11`, `C29-13`) — Cooker `AssetLinter` `G005`–`G006` & `ShaderPrewarmer` Parity:**
  - Add Cooker lint rules `G005`–`G006`, register all M29 shaders (`VSMMarkPages`, `VSMDirtyPyramid`, `VSMClusterCull`, `VSMClusterRasterSW`, `VSMClusterRasterHW`, `VisBufferSkeletalSkin`) in `ShaderPrewarmer.cpp` (DXIL + SPIR-V), and verify via `KiteM29DiagnosticsAndLintTests`, `KiteCookerLintTests`, and `KiteShaderPrewarmTests`.
  - **Acceptance:** `0` missing prewarmed shaders under Shipping `KTPK` v2 and accurate `G005`–`G006` warnings/errors.
- [x] **M29-E2.1 (`C29-12`, `C29-13`) — `10M+`-Triangle + VSM + Skeletal Nanite Multi-Backend Scorecard (`KiteM29ScorecardTests`):**
  - Execute lean Debug/Release CTest + standalone `--frames 1000 --no-validation` Release scorecard (`10M+` triangles + directional/local VSM + opt-in skeletal Nanite on D3D12 & Vulkan), M23 CSM fallback check, `CPUForward` compatibility fallback, `verify_runtime_export.py` (`KTPK` v2), and `check_architecture.py` (`0` violations).
  - **Acceptance:** Zero RHI validation errors, non-positive steady-state memory delta, `>= 90%` VSM cache reuse, and verified `5/5` Runtime exports.
- [x] **M29-E2.2 (`C29-14`) — Archive `M29_VSM_AND_SKELETAL_SCORECARD.md` & `M29_CLOSURE_REPORT.md`:**
  - Record final commit ledger, `C29-01`..`C29-14` traceability audit, explicit `NOT RUN` ledger, and clean handoff into **M29B**, **M29C** & **M30** rollout.

---

## 4. Canonical Requirement Traceability Matrix (`C29-01`..`C29-14`)

| Req ID | Requirement Summary | Owning Checkpoints | Architecture Section | Verification Suite | Status |
|---|---|---|---|---|---|
| `C29-01` | `SupportsR32UIntStorageAtomics`, VSM ABI (`VirtualShadowMapData.hpp`), `BackendFeature::{VirtualShadowMaps, ComputeSkeletalNanite}`, per-instance opt-in, & `< 64`-DWORD `space2` Root Sig parity | `M29-A0.1`, `M29-A0.2` | §1.2, §1.3 | `KiteM29ContractAndPolicyTests`, `ArchitectureBoundaryChecks` | Verified |
| `C29-02` | Decoupled Forward depth pre-pass, multi-view isolation, `16K × 16K` toroidal clipmaps, tiered local virtual pages, `4K × 4K` `R32_UINT` pool & depth-driven `VSMMarkPages` | `M29-A0.2`, `M29-A1.1`, `M29-A1.2` | §2.1, §3.1 | `KiteM29VSMTests` | Verified |
| `C29-03` | Static/dynamic LRU physical caching, Edit+Play `PrevShadowCasterBounds` + M22/WPO/light invalidation, Standard-Z tile clear & 7-level dirty-flag pyramid | `M29-B1.1`, `M29-B1.2` | §3.2 | `KiteM29VSMTests` | Verified |
| `C29-04` | Multi-view Multi-Pass `DispatchIndirect` VSM BVH culling (+ optional `VPAG` hook), dirty-tile binning & hybrid 32-bit `InterlockedMin` SW + UAV-only HW tile shadow raster | `M29-B2.1`, `M29-B2.2a`, `M29-B2.2b` | §3.3 | `KiteM29VSMTests` | Verified |
| `C29-05` | Compute-safe receiver-plane + normal-offset depth bias & virtual-space soft PCF/PCSS filtering over `R32_UINT` wired to `VisDeferredLighting`, `ForwardPBR`, `MaterialSurface`, & `VolumetricFog` | `M29-C1.1a`, `M29-C1.1b`, `M29-C1.2` | §3.4 | `KiteM29VSMTests` | Verified |
| `C29-06` | Multi-backend VSM parity (`>= 90%` static & toroidal moving-camera cache hit, Edit+Play invalidation, pool exhaustion safety) with clean `M23CascadedAndLocal` fallback | `M29-C1.2`, `M29-C2.1` | §3.4, §4 | `KiteM29VSMTests`, `verify_runtime_export.py` | Verified |
| `C29-07` | Pure-CPU `SKLG` `SCLU` cluster/BVH cooking + `EnableNaniteDeformation` codec, `RHISkinnedMesh` SRVs, & `ComputeSkinningArena` (`TransientDeformedArena`, conservative refit, bone-scale error) | `M29-D1.1a`, `M29-D1.1b`, `M29-D2.1` | §3.5 | `KiteM29SkeletalNaniteTests`, `SceneCodecUnitTests` | Verified |
| `C29-08` | `kClusterFlagDeformedArena` routing across `VisBufferMeshShader`, `VisBufferRaster`, `VisBufferSWRaster`, `VisBufferStage1Extract`, `VisMaterial*Evaluate` (`t`/`t-1` motion), VSM shadows & `space6` fallback | `M29-D1.2a`, `M29-D1.2b`, `M29-D2.1` | §3.5 | `KiteM29SkeletalNaniteTests`, `KiteSkinnedRenderingTests` | Verified |
| `C29-09` | Editor `NaniteVisualizeMode` VSM & Skeletal diagnostic overlays (`VirtualShadowPages`, `VirtualShadowCacheHit`, `SkeletalNaniteClusters`) | `M29-E1.1` | §3.6 | `KiteM29DiagnosticsAndLintTests` | Verified |
| `C29-10` | Inspector VSM/Skeletal controls (`ViewportSceneWindow`, `CustomComponentInspectors_Rendering`) & `ProfilerPanel` / `RenderDiagnostics` / `MemoryTelemetryRegistry` telemetry | `M29-E1.1` | §3.6 | `KiteM29DiagnosticsAndLintTests` | Verified |
| `C29-11` | Cooker `AssetLinter` rules `G005`–`G006` enforcing VSM physical budget & opt-in skeletal Nanite `SCLU`/deformed arena budgets | `M29-E1.2` | §3.6 | `KiteM29DiagnosticsAndLintTests`, `KiteCookerLintTests` | Verified |
| `C29-12` | Integrated `10M+`-triangle + VSM + Skeletal Nanite 1,000-frame multi-backend scorecard (`--frames 1000 --no-validation`) & lean CTest sanity | `M29-E2.1` | §4 | `KiteM29ScorecardTests` | Verified |
| `C29-13` | `ShaderPrewarmer` DXIL/SPIR-V parity, `CPUForward` / M23 fallback parity, packaged `KTPK` v2 export parity (`verify_runtime_export.py`), & `check_architecture.py` (`0` allowances) | `M29-E1.2`, `M29-E2.1` | §1.1, §3.6, §4 | `KiteShaderPrewarmTests`, `verify_runtime_export.py`, `ArchitectureBoundaryChecks` | Verified |
| `C29-14` | Archived `M29_VSM_AND_SKELETAL_SCORECARD.md` & `M29_CLOSURE_REPORT.md` with full `C29-01`..`C29-14` audit | `M29-E2.2` | §1–§4 | `M29_CLOSURE_REPORT.md` | Verified |

---

## 5. Verification Matrix, Watchdog Commands & Scale Scorecard Gates

### 5.1 Required Target Test Suites

- **CPU Unit Suites (`-L cpu -j 8`):** `KiteM29ContractAndPolicyTests`, `KiteM29DiagnosticsAndLintTests`, plus existing `KiteCookerLintTests`, `ArchitectureBoundaryChecks`, `SceneCodecUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests`.
- **Native GPU & Packaged Parity Suites (`-L gpu -j 1`, `D3D12` & `Vulkan`, Debug & Release):** `KiteM29VSMTests`, `KiteM29SkeletalNaniteTests`, `KiteSkinnedRenderingTests`, `KiteM26RasterAndCullTests`, `KiteM26StreamingTests`, `KiteShaderPrewarmTests`, `KitePackagedProductTests`, and lean default `KiteM29ScorecardTests`.
- **Consolidated `10M+`-Triangle VSM & Skeletal Scorecard (`KiteM29ScorecardTests` -> `docs/reviews/M29_VSM_AND_SKELETAL_SCORECARD.md`):**
  - Default CTest invocation stays lean (short sanity frame count); Release scorecard runs with `--frames 1000 --no-validation` evaluating `>= 10,000,000` source triangles + directional/local VSM + opt-in skeletal Nanite at `1080p` and `1440p` across `Full M26+M29 (Nanite + VSM + Skeletal)`, `M26 Nanite + M23 CSM/Local`, and `CPUForward` compatibility on D3D12 and Vulkan (`0` RHI validation errors in validated runs, `>= 90%` VSM cache reuse, bounded physical pool usage, and non-positive steady-state memory delta).

### 5.2 Mandatory Watchdog Verification Commands

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- cmake --build build --config Debug -j 8
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Debug -L cpu -j 8 -R "^(M29|KiteM29|Architecture|KiteCookerLint|SceneCodec|PrefabVariant|SceneUndo).*" --output-on-failure
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Debug -L gpu -j 1 -R "^(M29|KiteM29|M26|KiteM26|KiteSkinned|KiteShaderPrewarm|KitePackagedProduct).*" --output-on-failure
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- cmake --build build --config Release -j 8
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Release -L cpu -j 8 -R "^(M29|KiteM29|Architecture|KiteCookerLint|SceneCodec|PrefabVariant|SceneUndo).*" --output-on-failure
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Release -L gpu -j 1 -R "^(M29|KiteM29|M26|KiteM26|KiteSkinned|KiteShaderPrewarm|KitePackagedProduct).*" --output-on-failure
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ./build/Tests/Release/KiteM29ScorecardTests.exe --frames 1000 --no-validation --report-file docs/reviews/M29_VSM_AND_SKELETAL_SCORECARD.md
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- python scripts/verify_runtime_export.py --configuration Release --output build/agent-runs/m29-export build/Editor/Release/KiteEditor.exe
```

### 5.3 Deliverables
- `docs/reviews/M29_VSM_AND_SKELETAL_SCORECARD.md` — full multi-backend VSM cache hit/invalidation metrics, physical pool telemetry, skeletal compute-skinning timings, and `10M+`-triangle frame numbers.
- `docs/reviews/M29_CLOSURE_REPORT.md` — consolidated commit ledger, `C29-01`..`C29-14` traceability audit, Debug/Release verification results, and explicit `NOT RUN` ledger if any interactive UI checks remain manual.
