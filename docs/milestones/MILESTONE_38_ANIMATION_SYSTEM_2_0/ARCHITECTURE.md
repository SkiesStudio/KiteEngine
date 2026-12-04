# Milestone 38 — Character Animation & Deformation 2.0 Architecture

- **Status:** Proposed (`Phase 67.0`–`67.3` — `4` Release Waves / `8` Batches `M38-A0`..`M38-D2` / `16` Atomic Checkpoints `M38-A0.1`..`M38-D2.2`, covering `12` Canonical Requirements `C38-01`..`C38-12`).
- **Baseline:** Post-M19 (Pose Graph Bytecode VM & `AnimationFloatCurve`), M22 (URO & Ancestor-Closed Bone LOD), M27 (`SceneRagdollBridge` & Foot IK), [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) (`ComputeDeformedArenaVisBuffer` seam), [M29C](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/ARCHITECTURE.md) (`KTDC ANIM`, `48 B` `SkeletalVertex` with `8 B` UV1/Morph slot headroom, 4-wide SIMD SoA pose math), [M30](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) (Master Rollout baselines), and [M32](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) (`WindField` optional secondary motion drag).
- **Scheduling & Handoffs:** Executes in **Era 6** alongside [`M36 Material System 2.0`](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) and [`M37 Open-World Lighting, Atmosphere & Color Pipeline 2.0`](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md), upgrading KiteEngine's character fidelity, procedural IK, locomotion quality, and motion matching atop M29C's optimized binary/SIMD pipeline under strict `<= 64`-DWORD Root Signatures and zero `Engine/Animation` RHI/Physics coupling.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 6 Resolved Character Animation Gaps

Building atop M29C's fast compressed foundation, **Milestone 38** closes the 6 AAA character animation feature gaps while obeying [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json):

1. **GPU Morph Targets / BlendShapes & Facial Curve Pipeline (`C38-01`–`C38-03`):**
   - [`SkeletalMesh.hpp`](../../../Engine/Animation/include/Kite/SkeletalMesh.hpp#L15-L19) currently locks out blend shapes via `SkeletalDeformationSupport::UnsupportedMorphTargets`.
   - *Resolution:* Import morph targets cleanly in [`GltfSkeletalImporter.cpp`](../../../Engine/Animation/src/GltfSkeletalImporter.cpp) and [`FbxSkeletalImporter.cpp`](../../../Engine/Animation/src/FbxSkeletalImporter.cpp), cook sparse quantized `MorphTargetDelta` chunks into `.skelgeom` / `KTDC` `SKLG` ([`SkeletalGeometryCooker.hpp`](../../../Engine/Cooker/include/Kite/SkeletalGeometryCooker.hpp)), bind curve-driven target weights automatically from [`AnimationClip.hpp`](../../../Engine/Animation/include/Kite/AnimationClip.hpp) `AnimationFloatCurve` channels inside `CompiledControllerProgram` VM, and evaluate GPU sparse delta accumulation prior to skinning across both Forward+ (`space6` within `<= 64` DWORDs) and M29 `ComputeSkinningArena` (`VisBufferSkeletalSkin.hlsl`). Enables facial expressions, lip-sync, corrective joint shapes, and character customization.

2. **Full-Body Procedural IK: Look-At / Aim, Hand/Arm Two-Bone & Multi-Bone FABRIK/CCD (`C38-04`, `C38-05`):**
   - [`AnimationIK.hpp`](../../../Engine/Animation/include/Kite/AnimationIK.hpp) currently supports only analytical Two-Bone Foot IK.
   - *Resolution:* Extend pure-CPU `AnimationIKSolver` with modular post-pose operators executed in parallel on `enkiTS`:
     - **Look-At / Aim Offset IK:** distributed weighted yaw/pitch clamped cleanly across spine/neck/head chains with target-switch damping.
     - **Two-Bone Arm / Hand IK:** analytical wrist placement with pole-vector orientation for two-handed weapons, ledges, doors, and world props (driven cleanly by socket/ECS target coordinates).
     - **Multi-Bone FABRIK / CCD Solver:** damped constraint solver for tails, spines, tentacles, and creature necks.

3. **Secondary Motion — Pure-CPU Spring / Jiggle Bones (`C38-06`):**
   - Cloth, hair, belts, scarves, and pouches currently require heavy rigid-body chains if physics-driven.
   - *Resolution:* Add `SpringBoneChainComponent` / compiled pose op solving spring-damper pendulums with cone/capsule angular limits in pure CPU (`Engine/Animation`) post-IK without allocating Jolt bodies, sampling M32 [`Scene` Wind](../../../Engine/Scene/include/Kite/SceneAnimationSystem.hpp) field vectors optionally at zero physics cost.

4. **Dual Quaternion Skinning (`DQS`) & Hybrid LBS/DQS Blend (`C38-07`):**
   - [`SkinningCommon.hlsli`](../../../Engine/Resources/Shaders/SkinningCommon.hlsli) currently evaluates Linear Blend Skinning (`LBS`) only, risking volume collapse ("candy-wrapper" pinching) under steep twists at shoulders, forearms, and wrists.
   - *Resolution:* Support optional **Dual Quaternion Skinning (`DQS`)** and per-mesh/per-material `SkinningMode::{LBS, DualQuaternion, HybridLBSDQS}` packing rigid 3×4 or dual-quaternion rows cleanly into [`RHISkinningPalettePool`](../../../Engine/RHI/include/Kite/RHI/RHISkinningPalettePool.hpp) (`space6`, preserving `48 B/joint` upload efficiency and D3D12 `<= 64` DWORDs across Forward+ and M29 `ComputeDeformedArenaVisBuffer`).

5. **Locomotion Warping (Stride & Orientation Warping + Foot Locking, `C38-08`, `C38-09`):**
   - Transitions between idle, walk, sprint, sharp turns, and uneven terrain can exhibit foot skating even with Root Motion and Foot IK.
   - *Resolution:* Add `LocomotionWarpingSolver` adjusting leg stride length, hip height, and lower-body yaw orientation dynamically against actual ground velocity from `CharacterControllerComponent` / M31 `DetourCrowd`, paired with plantar **Foot Locking** anchors released smoothly by foot-phase curves.

6. **Runtime Retargeting, Pose Search Motion Matching & `AssetLinter` `A001`–`A004` (`C38-10`–`C38-12`):**
   - [`AnimationRetargeter.hpp`](../../../Engine/Animation/include/Kite/AnimationRetargeter.hpp) currently supports offline clip baking only, and transition-heavy State Machines scale quadratically for complex realistic locomotion.
   - *Resolution:* Add **`RuntimeRetargetSolver` (`RuntimeRetargetPoseOp`)** enabling heterogeneous characters sharing a canonical [`AnimationRetargetProfileDefinition`](../../../Engine/Animation/include/Kite/AnimationDefinition.hpp) to drive one shared Animator controller live at runtime without duplicating baked clips. Add **`PoseSearchDatabase` & `CompiledPoseOpKind::MotionMatch`** querying compressed `KTDC ANIM` tracks via lightweight trajectory + bone-velocity cost metrics and switching seamlessly via M19 **Inertialization**. Upgrade [`AnimationStudioPanel.hpp`](../../../Engine/UI/include/Kite/AnimationStudioPanel.hpp) with Morph sliders, IK/Spring visual gizmos, Runtime Retarget preview, and Pose Search debugger, plus Cooker [`AssetLinter`](../../../Engine/Cooker/include/Kite/AssetLinter.hpp) rules **`A001`–`A004`**.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 38 additions strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` allowances):

| Layer | Module(s) | Owns in M38 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | `MemoryTelemetryRegistry` `MorphDeltaBuffers` / `PoseSearchDatabase` domains; `SectionedBinaryContainer` sections (`MRPH`, `POSE`). | `RHI`, `Renderer`, `Animation`, `Scene` |
| **Level 1** | `RHI` (`Kite::RHI`) | Sparse `MorphDeltaBuffer` SRVs (`t1, space6` / compute arena binding within `<= 64` DWORDs) and [`RHISkinningPalettePool`](../../../Engine/RHI/include/Kite/RHI/RHISkinningPalettePool.hpp) DQS mode flags (`u_SkinFlags`). | `Scene`, `Asset`, `Animation`, `SceneRendering` |
| **Level 2** | `Animation`, `Renderer` (`OBJECT`) | **`Animation`:** Morph target mesh metadata & importers, Look-At/Hand/FABRIK IK, Spring/Jiggle bone solver, `LocomotionWarpingSolver`, `RuntimeRetargetPoseOp`, `PoseSearchDatabase` + Motion Matching VM node. **`Renderer`:** Render packet fields for active Morph Weights & `SkinningMode` (`<= 64` DWORDs). | `RHI`, `Scene`, `SceneRendering`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | Procedural IK target components (`LookAtIKComponent`, `HandIKComponent`, `SpringBoneComponent`, `LocomotionWarpingComponent`), `SceneAnimationSystem` parallel execution + optional M32 `WindField` drag input. | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering` (`Engine/SceneRendering`) | Morph target delta accumulation + `DQS` evaluation in [`SkinningCommon.hlsli`](../../../Engine/Resources/Shaders/SkinningCommon.hlsli), [`ForwardPBR.hlsl`](../../../Engine/Resources/Shaders/ForwardPBR.hlsl), and M29 `VisBufferSkeletalSkin.hlsl` (`ComputeDeformedArenaVisBuffer`). | `<imgui.h>`, `Editor` |
| **Level 5** | `Cooker`, `UI`, `Editor`, `Runtime`, `Tests` | `SkeletalGeometryCooker` sparse `MRPH` + `SKLG` packing, `PoseSearchDatabase` cooker, `AssetLinter` `A001`–`A004`, `AnimationStudioPanel` Morph/IK/Spring/Retarget/PoseSearch UI, Strict VFS `KiteRuntime` & `KiteM38*` suites. | Direct bypass of `AssetSerializer` / `RenderService` |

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

    subgraph Bridges ["GPU Upload & Curve Weights (space6 <= 64 DWORDs)"]
        Spring --> Palette["space6 48B Joint Palette (LBS / Dual Quaternion)"]
        VM --> Curves["Active MorphTarget Weights (from FloatCurves)"]
    end

    subgraph GPUDeform ["Dual-Path GPU Deformation (D3D12 & Vulkan)"]
        SKLG["M29C 48B SkeletalVertex + Sparse Morph Deltas"] --> Deform["Morph Accum + LBS/DQS in Forward+ & M29 ComputeSkinningArena"]
        Palette --> Deform
        Curves --> Deform
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.4`)

### 4.1 Sparse Morph Targets (`MRPH`) & M29 Compute Integration (`M38-A0`..`A1`)
- **Sparse Delta Encoding:** Only vertices with non-zero `(deltaPos, deltaNormal, deltaTangent)` are stored per morph target inside `.skelgeom`/`SKLG` `MRPH` chunks (avoiding `N_morphs × N_verts` zero padding), referenced by `RHIMorphTargetBuffer`.
- **Single Kernel Evaluation:** Active morph weights (`<= 16–32` concurrent top-weighted targets per mesh draw) accumulate into vertex position/normal/tangent prior to skinning: in a pre-pass compute dispatch when running M29 `ComputeDeformedArenaVisBuffer`, or via vertex pulling (`t1, space6`) in Forward+ skinned passes, keeping Root Signatures `<= 64` DWORDs.

### 4.2 Full-Body IK, Spring Bones & Locomotion Warping Order (`M38-B1`..`C2`)
- **Deterministic Post-Eval Order:** Pose evaluation strictly runs: `PoseVM (incl. MotionMatch & RuntimeRetarget)` → `LocomotionWarping + FootLock` → `FootIK` → `LookAt / AimIK` → `Hand / FABRIK IK` → `Spring / Jiggle Bones` → `WriteBackPose & ComputeGlobal/SkinningMatrices`.
- **`DQS` Tangent Precision:** When `SkinningMode == DualQuaternion`, antipodal quaternion hemisphere consistency (`dot(q0, q_i) < 0` flip) guarantees smooth joint bending without twisting collapse, and normal/tangent orthogonalization uses Gram-Schmidt preservation in `SkinningCommon.hlsli`.

### 4.3 Runtime Retargeting & Pose Search Motion Matching (`M38-D1`..`D2`)
- **Zero-Duplicate Runtime Retargeting:** Uses M19's `AnimationRetargetProfileDefinition` chain roles (`Root`, `Spine`, `Head`, `ArmLeft/Right`, `LegLeft/Right`) precompiled into an `O(BoneCount)` index/rotation mapping table inside `CompiledControllerProgram` so non-authored skeleton variations run any controller live.
- **Motion Matching (`PoseSearchDatabase`):** Precomputes compact feature vectors per frame (`Root Trajectory 0.3s/0.6s/1.0s` + `Foot/Pelvis Positions & Velocities`) offline in `Engine/Cooker` (`KTDC POSE`) from tagged clip sets; at runtime searches K-D / linear chunk candidates within `< 0.1 ms` per character and feeds **Inertialization** transitions natively.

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
