# Milestone 38 — Character Animation & Deformation 2.0 Plan

- **Status:** Proposed — scheduled in Era 6 alongside [M36 Material System 2.0](../MILESTONE_36_MATERIAL_SYSTEM_2_0/PLAN.md), [M37 Lighting & Atmosphere 2.0](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/PLAN.md), and [M39 Visual FX 2.0](../MILESTONE_39_VFX_SYSTEM_2_0/PLAN.md), building atop [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md), [M29C](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/PLAN.md), [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), [M32](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md), [M36B](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/PLAN.md), [M37B](../MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/PLAN.md), [M40](../MILESTONE_40_EDITOR_UI_ARCHITECTURE_AND_REDESIGN/PLAN.md), [M43](../MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/PLAN.md), and [M44 Nanite 2.0](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/PLAN.md); execution starts only when explicitly released.
- **Execution Structure:** **4 Release Waves / 8 Batches (`M38-A0`..`M38-D2`) / 16 Atomic Checkpoints (`M38-A0.1` → `M38-D2.2`)** across Phases `67.0`–`67.3`, covering all **12 canonical requirements (`C38-01`..`C38-12`)**.
- **Baseline:** Post-M19 (Pose Graph VM & Curves), M22 (URO & Bone LOD), M27 (Ragdoll & Foot IK), [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) (`ComputeDeformedArenaVisBuffer`), [M29C](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/PLAN.md) (`KTDC ANIM`, `48 B` `SkeletalVertex`, 4-wide/8-wide SIMD pose math), [M30](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), [M32](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md) (`WindField`), [M36B](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/PLAN.md) (Reversed-Z & `RenderFrameBlackboard`), [M37B](../MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/PLAN.md) (live `RenderWorker` & `8×8` tile-binned deferred shading), [M40](../MILESTONE_40_EDITOR_UI_ARCHITECTURE_AND_REDESIGN/PLAN.md) (`Editor/UI/` `KiteEditorUI`), [M43](../MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/PLAN.md) (LWC `glm::dvec3` `TranslationD`), and [M44](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/PLAN.md) (`Nanite 2.0`, Camera-Relative LWC, and `M44-C2.1`'s initial dense `VisBufferSkeletalSkin` morph seam).
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & `-L cpu` tests, and keep `-L gpu` tests sequential (`-j 1`) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves & Non-Goals

1. **Wave 0 (`M38-A0`–`A1`, Phase `67.0`) — GPU Morph Targets / BlendShapes & Facial Curve Pipeline:** Enable sparse morph target import (glTF/FBX), `KTDC SKLG` `MRPH` cooking (`0` vertex stride bloat atop M29C `48 B` `SkeletalVertex`), curve-driven `AnimationFloatCurve` weight evaluation inside `CompiledControllerProgram`, and unified sparse GPU delta evaluation (`deltaPos`/`deltaNormal`/`deltaTangent` + `PrevMorphWeights` TAA velocity) across all 6 `SkinningCommon.hlsli` shaders (`ForwardPBR`, `MaterialSurface`, `Velocity`, `CascadedShadowDepth`, `ObjectID`, `VisBufferSkeletalSkin`), `RHIObjectPicker`, and M29/M44 `ComputeSkinningArena` (`<= 64` DWORDs), reconciling and upgrading `M44-C2.1`'s initial dense `g_MorphData` seam without breaking `KiteM44NaniteFoliageAndSplineTests`.
2. **Wave 1 (`M38-B1`–`B2`, Phase `67.1`) — Full-Body Procedural IK & Secondary Spring/Jiggle Bones:** Implement **Look-At / Aim Offset IK** (weighted spine/neck/head angular clamps), **Two-Bone Arm / Hand IK** (pole vectors, two-handed grip & world prop placement), **Multi-Bone FABRIK / CCD** (tails/spines/creatures), and pure-CPU **Spring / Jiggle Bones** with angular cone/capsule limits and optional M32 `WindField` drag—converting post-M43 `glm::dvec3` LWC world targets/anchors into actor-local coordinates before float solving and decomposing `SceneAnimationSystem.cpp` (`1,369` lines) to `<= 1,000`-line TUs.
3. **Wave 2 (`M38-C1`–`C2`, Phase `67.2`) — Dual Quaternion Skinning (`DQS`) & Locomotion Warping:** Add opt-in **Dual Quaternion Skinning** + hybrid LBS/DQS mode in `SkinningCommon.hlsli` (all 6 consumers) and M29/M44 `VisBufferSkeletalSkin.hlsl` (`48 B/joint` DQS + scale/blend packing, `CSRefitClusters` scale extraction & `ComputeConservativeLocalBoundsFromPalette` DQS/morph AABB expansion) eliminating shoulder/wrist candy-wrapper collapse; implement **Stride & Orientation Warping + Foot Locking** (`LocomotionWarpingSolver` w/ `glm::dvec3` LWC foot-lock anchors) synced with Root Motion, `CharacterControllerComponent`, and M31 `DetourCrowd`.
4. **Wave 3 (`M38-D1`–`D2`, Phase `67.3`) — Runtime Retargeting, Motion Matching, Studio Tooling & `AssetLinter` `A001`–`A004`:** Implement live **`RuntimeRetargetPoseOp`**, offline **`PoseSearchDatabase` (`KTDC POSE`) + `CompiledPoseOpKind::MotionMatch`** with inertialized blending, Editor UI enhancements in `Editor/UI/` `AnimationStudioPanel`, Cooker rules **`A001`–`A004`**, full D3D12/Vulkan Debug & Release regression (`verify_runtime_export.py` `5/5`, `check_architecture.py` `0` violations), and `docs/reviews/M38_CLOSURE_REPORT.md`.

**Explicit Non-Goals:** Cloth simulation physics (`XPBD` torn cloth) and ML muscle deformers remain out of scope (Spring Bones handle light capes/hair/accessories cleanly without Jolt rigid-body overhead); `Engine/Animation` remains 100% RHI-free and Physics-free (`scripts/architecture_rules.json` `0` allowances).

---

## 2. Atomic Checkpoint Schedule (`M38-A0.1`..`M38-D2.2`)

### Wave 0 — GPU Morph Targets / BlendShapes & Facial Curve Pipeline (`M38-A0.1`..`M38-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M38-A0.1** | `C38-01` | `Engine/Animation/` (`SkeletalMesh.hpp/.cpp`, `GltfSkeletalImporter.cpp`, `FbxSkeletalImporter.cpp`, `SkeletalGeometryCodec.cpp`), `Engine/Cooker/` (`SkeletalGeometryCooker.*`) | Lift `UnsupportedMorphTargets` cap; import morph delta channels from glTF/FBX, pack sparse `MRPH` delta buffers into `.skelgeom` / `KTDC SKLG`, and validate round-trip fidelity. |
| **M38-A0.2** | `C38-02` | `Engine/Animation/` (`CompiledControllerProgram.hpp`, `PoseVMExecutor.cpp`), `Engine/Scene/` (`AnimationComponents.hpp`, `SceneAnimationSystem.cpp`), `Engine/Renderer/` (`RenderWorld.hpp`) | Bind clip `AnimationFloatCurve` channels automatically to named morph target indices + manual/scripted weight overrides (`MorphWeightOverrides`) inside `SkeletalMeshComponent` & render packets. |
| **M38-A1.1** | `C38-03` | `Engine/RHI/` (`RHISkinnedMesh.*`, `RHISkinningPalettePool.*`), `Engine/SceneRendering/` (`ComputeSkinningArena.*`, `RHIObjectPicker*`), `Engine/Cooker/` (`ShaderPrewarmer.cpp`), `Engine/Resources/Shaders/` (`SkinningCommon.hlsli`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `Velocity.hlsl`, `CascadedShadowDepth.hlsl`, `ObjectID.hlsl`, `VisBufferSkeletalSkin.hlsl`) | Bind sparse `MorphDeltaBuffer` (`t1, space6`, `0` extra Root DWORDs via existing `256 B` `RHISkinnedDrawConstants` slice) + GPU morph accumulation (`deltaPos`/`deltaNormal`/`deltaTangent` + `PrevMorphWeights`) prior to LBS across all 6 `SkinningCommon.hlsli` consumers & `RHIObjectPicker`, reconciling `M44-C2.1`'s dense `g_MorphData` seam inside `ComputeSkinningArena` (`VisBufferSkeletalSkin.hlsl`) on D3D12 & Vulkan. |
| **M38-A1.2** | `C38-01`..`C38-03` | `Tests/` (`Test_M38MorphTargets.cpp`, `Tests/CMakeLists.txt`) | Add `KiteM38MorphTargetsTests` verifying glTF/FBX morph import, sparse `MRPH` cooking, `AnimationFloatCurve` facial drive, weight cap clamping (`<= 32`), conservative morph-expanded bounds, and D3D12/Vulkan visual/Nanite parity (`0` validation errors; `KiteM44NaniteFoliageAndSplineTests` preserved). |

### Wave 1 — Full-Body Procedural IK & Secondary Spring/Jiggle Bones (`M38-B1.1`..`M38-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M38-B1.1** | `C38-04` | `Engine/Animation/` (`AnimationIK.hpp/.cpp`), `Engine/Scene/` (`AnimationComponents.hpp`, `SceneAnimationSystem*.cpp`) | Implement **Look-At / Aim Offset IK** (weighted spine/neck/head angular clamps & target smoothing) and **Two-Bone Arm / Hand IK** (pole vector & LWC `glm::dvec3` world target placement) parallelized on `enkiTS`; split `SceneAnimationSystem.cpp` (`<= 1,000` lines/TU). |
| **M38-B1.2** | `C38-05` | `Engine/Animation/` (`AnimationIK.hpp/.cpp`), `Engine/Scene/` (`AnimationComponents.hpp`, `SceneAnimationSystem*.cpp`) | Implement **Multi-Bone FABRIK / CCD** constraint chain solver for spines, tails, and creature necks integrated deterministically in post-eval IK order. |
| **M38-B2.1** | `C38-06` | `Engine/Animation/` (new `SpringBoneSolver.*`), `Engine/Scene/` (`AnimationComponents.hpp`, `SceneAnimationSystem*.cpp`, `SceneComponentCodecs.cpp`) | Implement pure-CPU **Spring / Jiggle Bone** damped pendulum solver with angular cone/capsule limits, LWC `glm::dvec3` teleport/velocity tracking, and optional M32 `WindField` aerodynamic drag (no Jolt bodies). |
| **M38-B2.2** | `C38-04`..`C38-06` | `Tests/` (`Test_M38ProceduralIKAndSprings.cpp`, `Tests/CMakeLists.txt`) | Add `KiteM38ProceduralIKAndSpringsTests` verifying Look-At angular limits, Hand IK pole convergence, FABRIK distance/angle invariants, Spring stability under LWC teleport/high-dt, and `SceneComponentCodecs` round-trips. |

### Wave 2 — Dual Quaternion Skinning (`DQS`) & Locomotion Warping (`M38-C1.1`..`M38-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M38-C1.1** | `C38-07` | `Engine/RHI/` (`RHISkinningPalettePool.*`), `Engine/Resources/Shaders/` (`SkinningCommon.hlsli`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `Velocity.hlsl`, `CascadedShadowDepth.hlsl`, `ObjectID.hlsl`, `VisBufferSkeletalSkin.hlsl`), `Engine/Scene/` (`AnimationComponents.hpp`) | Add opt-in `SkinningMode::{LBS, DualQuaternion, HybridLBSDQS}`, `48 B/joint` DQS + scale/blend packing, antipodal hemisphere flip, orthogonal tangent skinning, and `CSRefitClusters` DQS bone-scale extraction across all 6 `SkinningCommon.hlsli` shaders & M29/M44 `ComputeSkinningArena` (`<= 64` DWORDs). |
| **M38-C1.2** | `C38-08`, `C38-09` | `Engine/Animation/` (new `LocomotionWarping.*`), `Engine/Scene/` (`SceneAnimationSystem*.cpp`, `AnimationComponents.hpp`) | Implement **Stride & Orientation Warping + Foot Locking** (`LocomotionWarpingSolver` w/ `glm::dvec3` LWC plantar anchors) cooperating cleanly with Root Motion, `CharacterControllerComponent`, M31 `DetourCrowd`, and Foot IK. |
| **M38-C2.1** | `C38-07`..`C38-09` | `Engine/SceneRendering/` (`ComputeSkinningArena.*`), `Editor/UI/` (`CustomComponentInspectors*.cpp`) | Expose `SkinningMode` and `LocomotionWarpingComponent` Inspector settings; update `ComputeConservativeLocalBoundsFromPalette` for DQS + morph max-delta bounds, and verify TAA/MotionVector, VSM `PrevShadowCasterBounds`, and Nanite `TransientDeformedArena` parity. |
| **M38-C2.2** | `C38-07`..`C38-09` | `Tests/` (`Test_M38DQSAndLocomotionWarping.cpp`, `Tests/CMakeLists.txt`) | Add `KiteM38DQSAndLocomotionWarpingTests` verifying volume preservation under `180°` limb twist vs LBS (including non-uniform scale), zero foot-skate error margins across variable speed/turn curves, and D3D12/Vulkan Forward+/Nanite parity. |

### Wave 3 — Runtime Retargeting, Motion Matching, Tooling & `AssetLinter` `A001`–`A004` (`M38-D1.1`..`M38-D2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M38-D1.1** | `C38-10` | `Engine/Animation/` (`AnimationRetargeter.*`, `CompiledControllerProgram.hpp`, `ControllerCompiler.cpp`, `PoseVMExecutor.cpp`) | Implement `RuntimeRetargetPoseOp` precompiling `AnimationRetargetProfileDefinition` chains into zero-alloc runtime mapping tables across differently proportioned skeletons. |
| **M38-D1.2** | `C38-11` | `Engine/Animation/` (new `PoseSearchDatabase.*`, `PoseVMExecutor.cpp`), `Engine/Cooker/` (new `PoseSearchCooker.*`, `CookGraphBuilder.cpp`) | Implement `PoseSearchDatabase` (`KTDC POSE`) trajectory/pose feature cooking + `CompiledPoseOpKind::MotionMatch` runtime search (`< 0.1 ms`/actor) driving seamless Inertialization transitions. |
| **M38-D2.1** | `C38-12` | [`Editor/UI/include/Kite/AnimationStudioPanel.hpp`](../../../Editor/UI/include/Kite/AnimationStudioPanel.hpp), [`Editor/UI/src/AnimationRetargetView.cpp`](../../../Editor/UI/src/AnimationRetargetView.cpp), [`Engine/Cooker/src/AssetLinter.cpp`](../../../Engine/Cooker/src/AssetLinter.cpp) | Upgrade `AnimationStudioPanel` (`KiteEditorUI`) with Morph preview sliders, IK/Spring gizmos, Runtime Retarget preview & Pose Search debugger; add `AssetLinter` rules **`A001`–`A004`**. |
| **M38-D2.2** | `C38-01`..`C38-12` | `Tests/` (`Test_M38RuntimeRetargetAndMotionMatch.cpp`), `docs/reviews/M38_CLOSURE_REPORT.md` | Add `KiteM38RuntimeRetargetAndMotionMatchTests`; execute full D3D12/Vulkan Debug+Release regression + `500`-actor crowd check, `check_architecture.py` (`0` violations), `verify_runtime_export.py` (`5/5`), and archive `docs/reviews/M38_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C38-01`..`C38-12`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C38-01` | Sparse Morph Target (`MRPH`) import from glTF/FBX & `.skelgeom` / `SKLG` cooking (`0` base stride bloat) | `M38-A0.1`, `M38-A1.2` | §1.1, §4.1 | `KiteM38MorphTargetsTests` | Pending |
| `C38-02` | Automatic `AnimationFloatCurve` -> Morph Target weight binding + scripted/Inspector overrides | `M38-A0.2`, `M38-A1.2` | §1.1 | `KiteM38MorphTargetsTests` | Pending |
| `C38-03` | GPU Morph accumulation (`deltaPos`/`deltaNormal`/`deltaTangent` + `PrevMorphWeights`) across all 6 `SkinningCommon.hlsli` consumers (`space6`, `0` extra Root DWORDs) & unified M29/M44 `ComputeSkinningArena` (`VisBufferSkeletalSkin.hlsl`) | `M38-A1.1`, `M38-A1.2` | §1.1, §4.1 | `KiteM38MorphTargetsTests` | Pending |
| `C38-04` | Pure-CPU parallel Look-At / Aim Offset IK & Two-Bone Arm / Hand IK with pole constraints | `M38-B1.1`, `M38-B2.2` | §1.2, §4.2 | `KiteM38ProceduralIKAndSpringsTests` | Pending |
| `C38-05` | Multi-Bone FABRIK / CCD constraint chain solver integrated deterministically post-eval | `M38-B1.2`, `M38-B2.2` | §1.2, §4.2 | `KiteM38ProceduralIKAndSpringsTests` | Pending |
| `C38-06` | Pure-CPU Spring / Jiggle Bone damped secondary motion + angular limits + M32 `WindField` drag | `M38-B2.1`, `M38-B2.2` | §1.3, §4.2 | `KiteM38ProceduralIKAndSpringsTests` | Pending |
| `C38-07` | Opt-in Dual Quaternion Skinning (`DQS` + Hybrid LBS/DQS) with antipodal & tangent parity across Forward+/Nanite | `M38-C1.1`, `M38-C2.1`, `M38-C2.2` | §1.4, §4.2 | `KiteM38DQSAndLocomotionWarpingTests` | Pending |
| `C38-08` | Stride & Orientation Warping synchronized with Root Motion, `CharacterController` & M31 `DetourCrowd` | `M38-C1.2`, `M38-C2.2` | §1.5, §4.2 | `KiteM38DQSAndLocomotionWarpingTests` | Pending |
| `C38-09` | Plantar Foot Locking & curve-driven release minimizing foot skate on slopes & turns | `M38-C1.2`, `M38-C2.2` | §1.5 | `KiteM38DQSAndLocomotionWarpingTests` | Pending |
| `C38-10` | `RuntimeRetargetPoseOp` live heterogeneous rig execution sharing one Animator controller without offline clip bake | `M38-D1.1`, `M38-D2.2` | §1.6, §4.3 | `KiteM38RuntimeRetargetAndMotionMatchTests` | Pending |
| `C38-11` | `PoseSearchDatabase` (`KTDC POSE`) + `CompiledPoseOpKind::MotionMatch` (`< 0.1 ms`/actor) w/ Inertialization | `M38-D1.2`, `M38-D2.2` | §1.6, §4.3 | `KiteM38RuntimeRetargetAndMotionMatchTests` | Pending |
| `C38-12` | `AnimationStudioPanel` Morph/IK/Spring/Retarget/PoseSearch UI, `AssetLinter` `A001`–`A004` & Strict VFS `5/5` | `M38-D2.1`, `M38-D2.2` | §1.6, §4.4 | `KiteM38*`, `verify_runtime_export.py` | Pending |

---

## 4. Verification & Acceptance Gates

1. **Zero Layer Violations:** `python scripts/check_architecture.py --root .` passes with **0 allowances** (`Engine/Animation` keeps zero RHI/Physics linkage).
2. **D3D12 + Vulkan 1.3 Dual-Backend Parity:** `KiteM38MorphTargetsTests`, `KiteM38DQSAndLocomotionWarpingTests`, and M29 `ComputeDeformedArenaVisBuffer` suites pass in `Debug` (`0` validation errors) and `Release` (`<= 64`-DWORD Root Signatures, `PSNR >= 40 dB`).
3. **Cooker & Strict VFS Runtime:** `AssetLinter` `A001`–`A004` coverage verified via unit suites; `python scripts/verify_runtime_export.py` passes **5/5** Strict VFS checks loading cooked `KTDC SKLG/MRPH/ANIM/POSE` payloads.
