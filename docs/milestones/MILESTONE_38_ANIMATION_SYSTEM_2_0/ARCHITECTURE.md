# Milestone 38 — Character Animation & Deformation 2.0 Architecture

- **Status:** Proposed (`Phase 67.0`–`67.3` — `4` Release Waves / `8` Batches `M38-A0`..`M38-D2` / `16` Atomic Checkpoints `M38-A0.1`..`M38-D2.2`, covering `12` Canonical Requirements `C38-01`..`C38-12`).
- **Baseline:** Post-M19 (Pose Graph Bytecode VM & `AnimationFloatCurve`), M22 (URO & Ancestor-Closed Bone LOD), M27 (`SceneRagdollBridge` & Foot IK), [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) (`ComputeDeformedArenaVisBuffer` seam), [M29C](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/ARCHITECTURE.md) (`KTDC ANIM`, `48 B` `SkeletalVertex` with `8 B` UV1/Morph slot headroom, 4-wide/8-wide SIMD SoA pose math), [M30](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) (Master Rollout baselines), [M32](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) (`WindField` optional secondary motion drag), [M36B](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md) (Reversed-Z & `RenderFrameBlackboard`), [M37B](../MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/ARCHITECTURE.md) (live `RenderWorker` & `8×8` tile-binned deferred shading), [M40](../MILESTONE_40_EDITOR_UI_ARCHITECTURE_AND_REDESIGN/ARCHITECTURE.md) (`Editor/UI/` `KiteEditorUI` relocation), [M43](../MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/ARCHITECTURE.md) (LWC `glm::dvec3` `TranslationD`), and [M44](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/ARCHITECTURE.md) (`Nanite 2.0`, Camera-Relative LWC, and `M44-C2.1`'s initial dense `VisBufferSkeletalSkin` morph seam).
- **Scheduling & Handoffs:** Executes in **Era 6** alongside [`M36 Material System 2.0`](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md), [`M37 Open-World Lighting, Atmosphere & Color Pipeline 2.0`](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md), and [`M39 Visual FX 2.0`](../MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md), upgrading KiteEngine's character fidelity, procedural IK, locomotion quality, and motion matching atop M29C's optimized binary/SIMD pipeline and M44's Nanite 2.0 `TransientDeformedArena` under strict `<= 64`-DWORD Root Signatures and zero `Engine/Animation` RHI/Physics coupling.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 6 Resolved Character Animation Gaps

Building atop M29C's fast compressed foundation, **Milestone 38** closes the 6 AAA character animation feature gaps while obeying [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json):

1. **GPU Morph Targets / BlendShapes & Facial Curve Pipeline (`C38-01`–`C38-03`):**
   - [`SkeletalMesh.hpp`](../../../Engine/Animation/include/Kite/SkeletalMesh.hpp#L15-L19) currently locks out blend shapes via `SkeletalDeformationSupport::UnsupportedMorphTargets`.
   - *Resolution:* Import morph targets cleanly in [`GltfSkeletalImporter.cpp`](../../../Engine/Animation/src/GltfSkeletalImporter.cpp) and [`FbxSkeletalImporter.cpp`](../../../Engine/Animation/src/FbxSkeletalImporter.cpp), cook **Vertex-Indexed CSR (Compressed Sparse Row)** quantized `MorphTargetDelta` (`deltaPos`, `deltaNormal`, `deltaTangent`) chunks into `.skelgeom` / `KTDC` `SKLG` ([`SkeletalGeometryCooker.hpp`](../../../Engine/Cooker/include/Kite/SkeletalGeometryCooker.hpp)) indexed directly by `SkeletalVertex::MorphVertexIndexOrAux` (offset 44), bind curve-driven target weights automatically from [`AnimationClip.hpp`](../../../Engine/Animation/include/Kite/AnimationClip.hpp) `AnimationFloatCurve` channels inside `CompiledControllerProgram` VM, and evaluate `O(k_v)` GPU CSR gather prior to skinning across all 6 [`SkinningCommon.hlsli`](../../../Engine/Resources/Shaders/SkinningCommon.hlsli) consumers (`ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `Velocity.hlsl`, `CascadedShadowDepth.hlsl`, `ObjectID.hlsl`, `VisBufferSkeletalSkin.hlsl`), `RHIObjectPicker`, and M29/M44 `ComputeSkinningArena`. Expanding `space6` from 1 SRV to **3 SRVs inside the existing single descriptor table (`t0` `g_SkinBonePalette`, `t1` pooled `RHIMorphDeltaArena`, `t2` frame-ring `g_MorphActiveWeights`)** and adding `16 B` morph metadata inside the `256 B` `RHISkinnedDrawConstants` slice costs **`+0` Root DWORDs** (preserving `ForwardOpaquePass`'s `58/64` ceiling and **1 `space6` bind/frame**). Reconciles and upgrades `M44-C2.1`'s initial dense `g_MorphData` seam (`t2, space2` pos/normal only in `VisBufferSkeletalSkin.hlsl`) while preserving `PrevMorphWeights` TAA velocity and `KiteM44NaniteFoliageAndSplineTests`. Enables facial expressions, lip-sync, corrective joint shapes, and character customization.

2. **Full-Body Procedural IK: Look-At / Aim, Hand/Arm Two-Bone & Multi-Bone FABRIK/CCD (`C38-04`, `C38-05`):**
   - [`AnimationIK.hpp`](../../../Engine/Animation/include/Kite/AnimationIK.hpp) currently supports only analytical Two-Bone Foot IK.
   - *Resolution:* Extend pure-CPU `AnimationIKSolver` with modular post-pose operators executed in parallel on `enkiTS`:
     - **Look-At / Aim Offset IK:** distributed weighted yaw/pitch clamped cleanly across spine/neck/head chains with target-switch damping.
     - **Two-Bone Arm / Hand IK:** analytical wrist placement with pole-vector orientation for two-handed weapons, ledges, doors, and world props (driven cleanly by socket/ECS target coordinates).
     - **Multi-Bone FABRIK / CCD Solver:** damped constraint solver for tails, spines, tentacles, and creature necks.

3. **Secondary Motion — Pure-CPU Spring / Jiggle Bones (`C38-06`):**
   - Cloth, hair, belts, scarves, and pouches currently require heavy rigid-body chains if physics-driven.
   - *Resolution:* Add `SpringBoneChainComponent` / compiled pose op solving spring-damper pendulums with cone/capsule angular limits in pure CPU (`Engine/Animation`) post-IK without allocating Jolt bodies, accepting optional M32 [`Scene` Wind](../../../Engine/Scene/include/Kite/SceneAnimationSystem.hpp) vectors via a pure-CPU wind callback/parameter passed from `SceneAnimationSystem` (matching `AnimationIKSolver::ContactTraceFn` so `Engine/Animation` maintains 0 dependency on `Engine/Scene`).

4. **Dual Quaternion Skinning (`DQS`) & Hybrid LBS/DQS Blend (`C38-07`):**
   - [`SkinningCommon.hlsli`](../../../Engine/Resources/Shaders/SkinningCommon.hlsli) currently evaluates Linear Blend Skinning (`LBS`) only, risking volume collapse ("candy-wrapper" pinching) under steep twists at shoulders, forearms, and wrists, while [`FbxSkeletalImporter.cpp`](../../../Engine/Animation/src/FbxSkeletalImporter.cpp#L213) rejects FBX dual-quaternion/blended skinning.
   - *Resolution:* Lift the `FbxSkeletalImporter.cpp` DQS/blended guard (`ufbx_skin_method` -> `SkinningMode`), and support optional **Dual Quaternion Skinning (`DQS`)** and per-mesh/per-material `SkinningMode::{LBS, DualQuaternion, HybridLBSDQS}` packing rigid 3×4 or dual-quaternion + scale/blend rows cleanly into [`RHISkinningPalettePool`](../../../Engine/RHI/include/Kite/RHI/RHISkinningPalettePool.hpp) (`space6`, preserving `48 B/joint` upload efficiency and D3D12 `<= 64` DWORDs across all 6 `SkinningCommon.hlsli` shaders & M29/M44 `ComputeSkinningArena` `VisBufferSkeletalSkin.hlsl`).

5. **Locomotion Warping (Stride & Orientation Warping + Foot Locking, `C38-08`, `C38-09`):**
   - Transitions between idle, walk, sprint, sharp turns, and uneven terrain can exhibit foot skating even with Root Motion and Foot IK.
   - *Resolution:* Add `LocomotionWarpingSolver` adjusting leg stride length, hip height, and lower-body yaw orientation dynamically against actual ground velocity from `CharacterControllerComponent` / M31 `DetourCrowd`, paired with plantar **Foot Locking** anchors released smoothly by foot-phase curves.

6. **Runtime Retargeting, Pose Search Motion Matching & `AssetLinter` `A001`–`A004` (`C38-10`–`C38-12`):**
   - [`AnimationRetargeter.hpp`](../../../Engine/Animation/include/Kite/AnimationRetargeter.hpp) currently supports offline clip baking only, and transition-heavy State Machines scale quadratically for complex realistic locomotion.
   - *Resolution:* Add **`RuntimeRetargetSolver` (`RuntimeRetargetPoseOp`)** enabling heterogeneous characters sharing a canonical [`AnimationRetargetProfileDefinition`](../../../Engine/Animation/include/Kite/AnimationDefinition.hpp) to drive one shared Animator controller live at runtime without duplicating baked clips. Add **`PoseSearchDatabase` & `CompiledPoseOpKind::MotionMatch`** querying compressed `KTDC ANIM` tracks via lightweight trajectory + bone-velocity cost metrics and switching seamlessly via M19 **Inertialization**. Upgrade [`AnimationStudioPanel.hpp`](../../../Editor/UI/include/Kite/AnimationStudioPanel.hpp) (`Editor/UI/`) with Morph sliders, IK/Spring visual gizmos, Runtime Retarget preview, and Pose Search debugger, plus Cooker [`AssetLinter`](../../../Engine/Cooker/include/Kite/AssetLinter.hpp) rules **`A001`–`A004`**.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 38 additions strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` allowances):

| Layer | Module(s) | Owns in M38 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | `MemoryTelemetryRegistry` `MorphDeltaBuffers` / `PoseSearchDatabase` domains; `SectionedBinaryContainer` sections (`MRPH`, `POSE`). | `RHI`, `Renderer`, `Animation`, `Scene` |
| **Level 1** | `RHI` (`Kite::RHI`) | Pooled global `RHIMorphDeltaArena` SRV (`t1, space6`), frame-ring `g_MorphActiveWeights` SRV (`t2, space6`), and [`RHISkinningPalettePool`](../../../Engine/RHI/include/Kite/RHI/RHISkinningPalettePool.hpp) `256 B` `RHISkinnedDrawConstants` (`+16 B` morph offset/count/flags + `SkinningMode` flags, `0` extra Root DWORDs). | `Scene`, `Asset`, `Animation`, `SceneRendering` |
| **Level 2** | `Asset`, `Animation`, `Renderer` (`OBJECT`) | **`Asset`:** `AssetKind::PoseSearchDatabase` in [`AssetDSL.hpp`](../../../Engine/Asset/include/Kite/AssetDSL.hpp) + `AssetRegistry`. **`Animation`:** Morph target CSR metadata & importers (incl. FBX DQS unlock), Look-At/Hand/FABRIK IK, Spring/Jiggle bone solver (pure-CPU wind callback), `LocomotionWarpingSolver`, `RuntimeRetargetPoseOp`, `PoseSearchDatabase` + Motion Matching VM node. **`Renderer`:** Render packet fields for active Morph Weights & `SkinningMode` (`<= 64` DWORDs). | `RHI` (from `Animation`/`Asset`), `Scene`, `SceneRendering`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | Procedural IK target components (`LookAtIKComponent`, `HandIKComponent`, `SpringBoneComponent`, `LocomotionWarpingComponent`), `SceneAnimationSystem*.cpp` parallel execution (decomposed `<= 1,000` lines/TU), `glm::dvec3` LWC target/anchor conversion, + optional M32 `WindField` drag passed into `SpringBoneSolver` callback. | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering` (`Engine/SceneRendering`) | `O(k_v)` CSR morph target gather + `DQS` evaluation across all 6 [`SkinningCommon.hlsli`](../../../Engine/Resources/Shaders/SkinningCommon.hlsli) consumers (`ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `Velocity.hlsl`, `CascadedShadowDepth.hlsl`, `ObjectID.hlsl`, `VisBufferSkeletalSkin.hlsl`), `ForwardOpaquePass` 1-bind/frame 3-SRV `space6` update (`58/64` DWORDs), `RHIObjectPicker`, and M29/M44 `ComputeSkinningArena` (`TransientDeformedArena`) + `ComputeConservativeLocalBoundsFromPalette` DQS/morph bounds. | `<imgui.h>`, `Editor` |
| **Level 5** | `Cooker`, `Editor/UI` (`KiteEditorUI`), `Editor`, `Runtime`, `Tests` | `SkeletalGeometryCooker` Vertex-Indexed CSR `MRPH` + `SKLG` packing, `PoseSearchDatabase` cooker (`CookGraphBuilder.cpp`/`ProjectCooker.cpp`), `ShaderPrewarmer.cpp`, `AssetLinter` `A001`–`A004`, `Editor/UI/` Content Browser `PoseSearchDatabase` filter & `AnimationStudioPanel` Morph/IK/Spring/Retarget/PoseSearch UI, Strict VFS `KiteRuntime` & `KiteM38*` suites. | Direct bypass of `AssetSerializer` / `RenderService` |

---

## 3. Data-Flow Pipeline

```mermaid
flowchart LR
    subgraph CPU ["Pure-CPU Pose & Procedural Stack (Engine/Animation + Engine/Scene)"]
        Clips["M29C KTDC ANIM + PoseSearchDB"] --> VM["PoseVM (States, BlendSpaces, MotionMatch, Curves, Retarget)"]
        VM --> Warp["Locomotion Warping (Stride, Orient, Foot Lock)"]
        Warp --> IK["Full-Body IK (Foot, Look-At, Hand, FABRIK)"]
        IK --> Spring["Spring / Jiggle Bones (+ M32 Wind Drag)"]
    end

    subgraph Bridges ["GPU Upload & Curve Weights (3-SRV space6 +0 DWORDs)"]
        Spring --> Palette["space6 t0 48B Joint Palette (LBS / Dual Quaternion)"]
        VM --> Curves["space6 t2 g_MorphActiveWeights (currW, prevW)"]
    end

    subgraph GPUDeform ["Dual-Path GPU Deformation (D3D12 & Vulkan)"]
        SKLG["M29C 48B SkeletalVertex (MorphVertexIndexOrAux) + space6 t1 CSR MorphDeltaArena"] --> Deform["O(k_v) CSR Morph Gather + LBS/DQS across 6 Shaders & ComputeSkinningArena"]
        Palette --> Deform
        Curves --> Deform
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.4`)

### 4.1 Vertex-Indexed CSR Morph Targets (`MRPH`), 3-SRV `space6` ABI & M29/M44 Compute Integration (`M38-A0`..`A1`)
- **Vertex-Indexed CSR Delta Encoding:** Only non-zero `(deltaPos, deltaNormal, deltaTangent)` entries are stored in **Vertex-Indexed CSR (Compressed Sparse Row)** format inside `.skelgeom`/`SKLG` `MRPH` chunks, indexed directly by M29C's `48 B` `SkeletalVertex::MorphVertexIndexOrAux` (offset 44, `0` vertex stride bloat). Because Vertex Shaders cannot scatter target-major sparse lists, CSR enables identical `O(k_v)` per-vertex gather in both Vertex Shaders and Compute Shaders.
- **3-SRV `space6` ABI (`58/64` DWORD Ceiling) & M44 Reconciliation:** `ForwardOpaquePass` currently uses `58/64` Root DWORDs (`32` Root Constants + `18` Root Descriptors + `8` Descriptor Sets) and binds `space6` once per frame, while `32` active targets × `(targetIdx, currW, prevW)` (`384 B`) exceeds `RHISkinnedDrawConstants`'s `256 B` slice. Therefore, `space6` expands inside its existing single descriptor table (**`+0` Root DWORDs**, preserving 1 bind/frame) to **3 SRVs**: `t0` `g_SkinBonePalette`, `t1` pooled global `RHIMorphDeltaArena`, and `t2` frame-ring `g_MorphActiveWeights`. `RHISkinnedDrawConstants` keeps its `256 B` slice and adds only `16 B` (`MorphDeltaBaseOffset`, `MorphWeightOffset`, `MorphActiveCount`, `MorphFlags`). All 6 `SkinningCommon.hlsli` consumers (`ForwardPBR`, `MaterialSurface`, `Velocity`, `CascadedShadowDepth`, `ObjectID`, `VisBufferSkeletalSkin`) + `RHIObjectPicker` evaluate CSR morphs prior to skinning, unifying and upgrading `M44-C2.1`'s initial dense `g_MorphData` seam while preserving `PrevMorphWeights` TAA velocity.

### 4.2 Full-Body IK, Spring Bones, Locomotion Warping & Nanite 2.0 Integration (`M38-B1`..`C2`)
- **Deterministic Post-Eval Order & Layer/LWC Hygiene:** Pose evaluation strictly runs: `PoseVM (incl. MotionMatch & RuntimeRetarget)` → `LocomotionWarping + FootLock` → `FootIK` → `LookAt / AimIK` → `Hand / FABRIK IK` → `Spring / Jiggle Bones` → `WriteBackPose & ComputeGlobal/SkinningMatrices`. `SpringBoneSolver` (Level 2 `Engine/Animation`) receives optional M32 wind vectors via a pure-CPU callback/parameter from `SceneAnimationSystem` (Level 3, mirroring `AnimationIKSolver::ContactTraceFn`) to keep `Engine/Animation` 0-dep on `Engine/Scene`. World-space targets/anchors for `LookAtIK`, `HandIK`, `FootLock`, and `SpringBone` teleport detection use post-M43 `glm::dvec3` LWC coordinates converted into actor-local space before `float` solving, and `SceneAnimationSystem.cpp` (`1,369` lines) is decomposed to `<= 1,000` lines/TU alongside Wave 1 additions.
- **`DQS` 48 B/Joint Packing & Refit Parity:** Under `SkinningMode::{DualQuaternion, HybridLBSDQS}`, `RHISkinningPalettePool` keeps `kFloat4sPerJoint = 3` (`48 B/joint`): `float4[0] = q_real`, `float4[1] = q_dual`, `float4[2] = (scale.x, scale.y, scale.z, hybridBlendFactor)`. Antipodal quaternion hemisphere consistency (`dot(q0, q_i) < 0` flip) guarantees smooth twisting without volume collapse, Gram-Schmidt preserves orthogonal tangents in `SkinningCommon.hlsli`, `CSRefitClusters` (`VisBufferSkeletalSkin.hlsl`) reads `scale.xyz` directly for conservative error scaling under DQS, and `ComputeConservativeLocalBoundsFromPalette` (`ComputeSkinningArena.cpp`) expands bounds for both DQS transforms and active Morph max-delta AABBs so Nanite frustum culling and VSM `PrevShadowCasterBounds` do not clip characters.
- **Nanite 2.0 Integration Contract:** Opt-in Skeletal Nanite characters (`EnableNaniteDeformation = true`) automatically inherit all M38 PoseVM/IK/Springs/Warping/Morph/DQS results via `ComputeSkinningArena` -> `TransientDeformedArena` (`t4, space8`), feeding `VisibilityBufferScenePass` (HW Mesh/Indexed & SW/Programmable `Cutout`/`WPO` raster), M44 `VisBufferTessellateDice.hlsl` micro-displacement, M29 `VSMClusterCull`, and M37B `8×8` tile-binned `VisDeferredLighting`. `SCLU` v1 remains single-LOD per-instance clustered (no `VPAG` streaming; LOD changes remain per-instance on CPU), and large crowds exceeding the `TransientDeformedArena` VRAM budget fall back cleanly to Forward+ `space6`.

### 4.3 Runtime Retargeting & Pose Search Motion Matching (`M38-D1`..`D2`)
- **Zero-Duplicate Runtime Retargeting:** Uses M19's `AnimationRetargetProfileDefinition` chain roles (`Root`, `Spine`, `Head`, `ArmLeft/Right`, `LegLeft/Right`) precompiled into an `O(BoneCount)` index/rotation mapping table inside `CompiledControllerProgram` so non-authored skeleton variations run any controller live.
- **Motion Matching (`AssetKind::PoseSearchDatabase`):** Registered in [`AssetDSL.hpp`](../../../Engine/Asset/include/Kite/AssetDSL.hpp) (`AssetRegistry` / `CookGraphBuilder.cpp` / `ProjectCooker.cpp` / `AssetLinter.cpp` / `Editor/UI` Content Browser filtering + `KTDC POSE` Strict VFS loading). Precomputes compact feature vectors per frame (`Root Trajectory 0.3s/0.6s/1.0s` + `Foot/Pelvis Positions & Velocities`) offline in `Engine/Cooker` (`KTDC POSE`) from tagged clip sets; at runtime searches K-D / linear chunk candidates within `< 0.1 ms` per character and feeds **Inertialization** transitions natively.

### 4.4 Cooker `AssetLinter` Rules (`A001`–`A004`)
- `A001` *(Error)*: Morph target vertex index or delta buffer corrupt / mismatches `SkeletalMesh` vertex count.
- `A002` *(Error)*: Invalid IK/Spring bone chain (cyclic parent, missing pelvis/ankle bone, zero chain length).
- `A003` *(Error)*: `PoseSearchDatabase` references uncookable/missing clips or mismatched `RigSignature` without valid `RetargetProfile`.
- `A004` *(Warning)*: Concurrent active morph count exceeds configurable GPU tier budget (`> 32` active targets/draw) or DQS requested on mesh exceeding joint normalization tolerance.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Active morph target count on an actor exceeds runtime slot cap (`> 32`) | Lowest-weight morph targets are deterministically pruned in weight-sorted order and logged as warning without frame hitch or crash. |
| Mesh lacks `MRPH` chunk or `ComputeSkeletalNanite` is inactive | Morph pass skips cleanly (`0` overhead); Forward+ `space6` still evaluates morph targets or degrades gracefully to base mesh skinning. |
| Runtime Retarget target skeleton lacks an optional chain (`Auxiliary` / fingers) | Mapped chains evaluate cleanly while unmapped bones retain target bind local transforms (`A002` warns if core `Root`/`Spine` missing). |
| `PoseSearchDatabase` empty or query yields invalid candidate | Animator node falls back cleanly to idle fallback clip / default state inside `PoseVM` without halting locomotion or triggering `NaN`. |
