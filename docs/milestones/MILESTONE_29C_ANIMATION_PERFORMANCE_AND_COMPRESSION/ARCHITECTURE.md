# Milestone 29C — Animation Performance, Compression & Modularity Architecture

- **Status:** Proposed (`Phase 58C.0`–`58C.2` — `3` Release Waves / `6` Batches `M29C-A0`..`M29C-C2` / `12` Atomic Checkpoints `M29C-A0.1`..`M29C-C2.2`, covering `10` Canonical Requirements `C29C-01`..`C29C-10`).
- **Baseline:** Post-M19 (Pose Graph Bytecode VM & `space6` `48 B` affine skinning palettes), M22 (`enkiTS` actor parallel evaluation, URO & Ancestor-Closed Bone LOD), M25 (god-file decomposition discipline), M26/M27 (`meshoptimizer` skeletal LODs, Jolt Ragdoll, Foot IK), and [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) (`ComputeDeformedArenaVisBuffer` skeletal Nanite seam).
- **Scheduling & Parallelism:** Executes strictly after **M29** and **in parallel with [M29B (Render Architecture Hardening, Concurrency & Transient VRAM)](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md), [M29D (Physics Performance, Concurrency & Open-World Scale)](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md), and [M29E (VFX Performance, Concurrency & GPU Compute Hardening)](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/ARCHITECTURE.md)** (`M29 → (M29B || M29C || M29D || M29E) → M30`), remaining file-disjoint across `Engine/Animation`, `Engine/Scene/src/SceneAnimationSystem.cpp`, `Engine/Cooker` (`ANIM`/`SKLG`), and `RHISkinnedMesh` / `SkinningCommon`. Locks final binary `KTDC ANIM` clip compression and `48 B` `SkeletalVertex` layouts ahead of [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) crowd benchmarks (`128`–`500` actors) and feeds clean high-throughput primitives directly into Era 6 [`M38 Character Animation & Deformation 2.0`](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 5 Resolved Animation Performance Bottlenecks

KiteEngine's M19/M22 animation core already enforces pure-CPU ECS separation, zero steady-state VM allocations, URO, and Bone LOD. **Milestone 29C** resolves the remaining structural maintenance, binary memory/VRAM, and CPU vector-math bottlenecks ahead of M30 Shipping qualification:

1. **Mechanical Decomposition & Scene Hot-Path Cleanup (`C29C-01`, `C29C-02`):**
   - [`CompiledControllerProgram.cpp`](../../../Engine/Animation/src/CompiledControllerProgram.cpp) currently spans `3,246` lines coupling controller compilation, 2-pass bytecode VM execution, inertialization, action slots, event emission, and snapshots. Meanwhile `ExtractObjectFromJointMatrix` ([`SceneAnimationSystem.cpp`](../../../Engine/Scene/src/SceneAnimationSystem.cpp#L149)) resolves `BoneSocketComponent::BoneName` via string lookup each tick (and allocates/recomputes bind pose on static `SkeletalMeshComponent` fallbacks), and Two-Bone Foot IK ([`SceneAnimationSystem.cpp`](../../../Engine/Scene/src/SceneAnimationSystem.cpp#L819-L900)) executes sequentially on the Scene thread.
   - *Resolution:* Split `CompiledControllerProgram.cpp` cleanly into `<= 1,000`-line translation units (`CompiledControllerProgramInternal.hpp`, `ControllerCompiler`, `PoseVMExecutor`, `PoseInertializer`, `ActionLayerRuntime`). Cache `CachedBoneIndex`, rig signature hash, skeleton pointer, and static bind-pose fallback matrix inside [`BoneSocketComponent`](../../../Engine/Scene/include/Kite/AnimationComponents.hpp#L413-L446) (rebuilding only on skeleton/bone change). Dispatch Foot IK terrain traces and analytical solves in parallel over `enkiTS` worker threads via a 3-phase read-only `PhysicsScene` query batch.

2. **Quantized Binary Animation Clip Compression (`KTDC` `ANIM`, `C29C-03`, `C29C-04`):**
   - [`AnimationClip.hpp`](../../../Engine/Animation/include/Kite/AnimationClip.hpp#L55-L60) currently stores `Keyframe<T>` structs carrying `TimeStamp` + `Value` + `InTangent` (`16 B`) + `OutTangent` (`16 B`) (`48–52 B/keyframe`) even on linear/constant tracks, and [`AnimationAssetCodec.cpp`](../../../Engine/Animation/src/AnimationAssetCodec.cpp) stores text-backed runtime representations.
   - *Resolution:* Introduce a cooked sectioned binary container **`KTDC` `ANIM`** (atop [`SectionedBinaryContainer.hpp`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp)): pack rotations using **Smallest-Three `48-bit` normalized quaternions** (`15` bits × 3 components + `2`-bit dropped index + `1`-bit sign), range-quantized **`16-bit` fixed-point** translation and scale tracks per clip/track bounds, **constant-track deduplication**, keyframe decimation within configurable tolerance (`<= 0.5 mm` position, `<= 0.05°` rotation), and omission of tangents on non-`CubicSpline` tracks—cutting runtime clip RAM and `KTPK` v2 footprint by **`6×–10×`** while keeping `.kiteasset` text authoring completely lossless in Editor.

3. **`SkeletalVertex` Compression (`96 B` → `48 B` End-to-End, `C29C-05`, `C29C-06`):**
   - [`SkeletalMesh.hpp`](../../../Engine/Animation/include/Kite/SkeletalMesh.hpp#L30-L43) and [`RHIVertexLayout.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIVertexLayout.hpp#L32-L41) currently define a `96-byte` `SkeletalVertex` / `RHISkinnedVertex3D` using full `float3`/`float4` normals, tangents, colors, weights, and `uint32x4` joint indices, doubling VRAM and memory bandwidth on skinned meshes.
   - *Resolution:* Compact `SkeletalVertex` (and GPU `RHI::RHISkinnedVertex3D`) strictly to **`48 bytes`**:
     - `Position` (`float3`, `12 B`, offset `0`)
     - `NormalOct` (`int16_t[2]` `RG16_SNORM` octahedral unit normal, `4 B`, offset `12`)
     - `TangentOct` (`int16_t[2]` `RG16_SNORM` octahedral unit tangent with zero-singularity signed handedness encoded in `TangentOct[1]`, `4 B`, offset `16`)
     - `TexCoord` (`uint16_t[2]` IEEE-754 `fp16` `RG16_SFLOAT`, `4 B`, offset `20`; importers warn if `|uv| > 4.0`)
     - `Color` (`uint8_t[4]` `RGBA8_UNORM`, `4 B`, offset `24`)
     - `JointIndices` (`uint16_t[4]` `RGBA16_UINT`, `8 B`, offset `28` — supports up to `65,535` joints, exceeding `kMaxSupportedJointsPerActor = 1,024`)
     - `JointWeights` (`uint8_t[4]` `RGBA8_UNORM` largest-remainder sum-to-255 quantized, `4 B`, offset `36`)
     - `TexCoord1` (`uint16_t[2]` `half2`, `4 B`, offset `40`, M38 UV1 headroom)
     - `MorphVertexIndexOrAux` (`uint32_t`, `4 B`, offset `44`, M38 morph vertex index headroom; `static_assert(sizeof(SkeletalVertex) == 48)`)
   - Retain unpacked float `SkeletalVertexUnpacked` + `Pack`/`Unpack` helpers in Level-0 `VertexPacking.hpp` for importers, `ComputeTangents()`, and `SkeletalMeshLODBuilder` (`meshoptimizer`), and propagate cleanly through `.skelgeom` v4 / `KTDC` `SKLG` `BASE` v4 / `LODS` v2 ([`SkeletalGeometryCodec.cpp`](../../../Engine/Animation/src/SkeletalGeometryCodec.cpp), [`SkeletalGeometryCooker.hpp`](../../../Engine/Cooker/include/Kite/SkeletalGeometryCooker.hpp), with automatic v3 read-time upgrade), [`ParticleMeshSampler`](../../../Engine/VFX/src/ParticleMeshSampler.cpp), [`RenderContracts.cpp`](../../../Engine/Renderer/src/RenderContracts.cpp), [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp), [`RHISkinnedMesh`](../../../Engine/RHI/include/Kite/RHI/RHISkinnedMesh.hpp), [`SkinningCommon.hlsli`](../../../Engine/Resources/Shaders/SkinningCommon.hlsli), all Forward+/Shadow/Velocity/ObjectID/MaterialGraph skinned shaders (`ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `Velocity.hlsl`, `CascadedShadowDepth.hlsl`, `ObjectID.hlsl`), and M29 `VisBufferSkeletalSkin.hlsl` (**`50%` VRAM & skinning bandwidth savings**).

4. **4-Wide SIMD SoA Pose Evaluation (`SSE2` + Isolated `AVX2` + Scalar Fallback, `C29C-07`, `C29C-08`):**
   - [`AnimationPose.cpp`](../../../Engine/Animation/src/AnimationPose.cpp#L22-L27) currently transforms each bone using scalar `glm::translate * glm::mat4_cast * glm::scale` matrix multiplications.
   - *Resolution:* Refactor pose buffers (`AnimationPoseSoA` view/workspace in `PoseEvalScratch`) and [`AnimationPose.cpp`](../../../Engine/Animation/src/AnimationPose.cpp) to store 32-byte aligned `PosX/Y/Z`, `RotX/Y/Z/W`, and `ScaleX/Y/Z` SoA lanes (padded to multiples of 8) and evaluate **clip sampling, crossfade/additive blending, inertialization decay, and `Global * InvBind` 3×4 packing** in **4-wide/8-wide SIMD** (`SSE2` baseline + runtime CPUID dispatch to an isolated `/arch:AVX2` TU with verified `< 1e-5` scalar fallback), paired with **direct SIMD per-bone TRS→Global FK** (eliminating `glm::translate * glm::mat4_cast * glm::scale` temporaries), achieving **`3×–5×` CPU speedup** across `128–500` active actors.

5. **Crowd Telemetry & M30 Shipping Readiness (`C29C-09`, `C29C-10`):**
   - Report compressed clip pool (`"AnimationClips"`) and packed skeletal mesh residency cleanly into M24 [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) (`AnimationClips`, `RHI_Buffers`), validate `AssetLinter` / codec backward migration from `.skelgeom` v3 → v4, and deliver repeatable `128`- and `500`-actor crowd stress suites directly into **M30**.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 29C additions strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` allowances):

| Layer | Module(s) | Owns in M29C | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | [`SectionedBinaryContainer.hpp`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp) `KTDC` `ANIM` alignment, Level-0 [`VertexPacking.hpp`](../../../Engine/Core/include/Kite/VertexPacking.hpp), SIMD alignment allocators/helpers, [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) `"AnimationClips"` domain. | `RHI`, `Renderer`, `Animation`, `Scene` |
| **Level 1** | `RHI` (`Kite::RHI`) | [`RHISkinnedMesh`](../../../Engine/RHI/include/Kite/RHI/RHISkinnedMesh.hpp) / [`RHIVertexLayout.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIVertexLayout.hpp) `48-byte` vertex input/SRV layout & unpack validation on D3D12 DXIL and Vulkan SPIR-V. | `Scene`, `Asset`, `Animation`, `SceneRendering` |
| **Level 2** | `Animation`, `Renderer` (`OBJECT`) | **Pure-CPU `Engine/Animation`:** modular `<= 1,000`-line VM TUs, `KTDC` `ANIM` quantized runtime clip decoder/encoder, `48 B` `SkeletalVertex` + `SkeletalVertexUnpacked` + `.skelgeom` v4 `SkeletalGeometryCodec`, SIMD SoA pose math (`SSE2` + isolated `/arch:AVX2` TU + scalar fallback), parallel-ready [`AnimationIKSolver`](../../../Engine/Animation/include/Kite/AnimationIK.hpp). | `RHI`, `Scene`, `SceneRendering`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | Cached `BoneSocketComponent` bone index/bind-pose + skeleton generation invalidation and 3-phase `enkiTS`-parallel Foot IK orchestration in [`SceneAnimationSystem.cpp`](../../../Engine/Scene/src/SceneAnimationSystem.cpp). | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering`, `VFX` | [`SkinningCommon.hlsli`](../../../Engine/Resources/Shaders/SkinningCommon.hlsli) `48 B` vertex decode parity across Forward+, Shadow, Velocity, ObjectID, MaterialGraph, and M29 `VisBufferSkeletalSkin.hlsl` (`<= 64` DWORDs); [`ParticleMeshSampler`](../../../Engine/VFX/src/ParticleMeshSampler.cpp) `.skelgeom` v3/v4 + `KTDC SKLG` support. | `<imgui.h>`, `Editor`, `Animation` private internals |
| **Level 5** | `Cooker`, `Editor`, `Runtime`, `Tests` | `SkeletalGeometryCooker` `SKLG` v4 (`BASE` v4 / `LODS` v2) `48 B` vertex packer, `AnimationClipCooker` (`KTDC` `ANIM` quantization emitted at clip `virtPath` in `KTPK` v2), v3→v4 migration diagnostics, `KiteM29C*` CPU/GPU & `500`-actor crowd suites, `verify_runtime_export.py` `5/5`. | Direct bypass of `AssetSerializer` / Cooker VFS |

---

## 3. Data-Flow Architecture

```mermaid
flowchart LR
    subgraph Cooker ["Offline Cooking (Engine/Cooker + M21 KTPK v2)"]
        ClipRaw["Authoring .kiteasset Clips (Lossless)"] -->|"Smallest-Three 48b Quat + 16b Pos/Scale"| ANIM["KTDC ANIM Binary (6x-10x Smaller)"]
        MeshRaw["glTF / FBX Import"] -->|"Quantize Octahedral N/T + half2 UV + u16x4 Joints"| SKLG["KTDC SKLG v4 / .skelgeom v4 (48 B Vertex)"]
    end

    subgraph CPUAnim ["Pure-CPU Runtime (Engine/Animation + Engine/Scene)"]
        ANIM -->|"Zero-Copy Track Decode"| SIMD["4-Wide SIMD SoA Pose VM + FK (3x-5x CPU Speedup)"]
        SIMD -->|"enkiTS Batched"| FootIK["Parallel Two-Bone Foot IK"]
        SIMD -->|"CachedBoneIndex"| Socket["BoneSocket Sync"]
        SIMD --> Palette["space6 3x4 Affine Palette Pool (48 B/Joint)"]
    end

    subgraph GPU ["GPU Skinning (50% Vertex Bandwidth)"]
        SKLG --> VS["Forward+ & M29 VisBufferSkeletalSkin.hlsl (48 B Unpack)"]
        Palette --> VS
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.4`) & Explicit Non-Goals

### 4.1 `KTDC` `ANIM` Quantized Clip Format (`M29C-B1`)
- **Encoding Contract:** Each `KTDC ANIM` container stores immutable clip header (`Duration`, `ChannelCount`, `CurveCount`, `EventCount`), track bitmasks classifying each bone track as `Constant`, `Linear`, or `CubicSpline`, track min/scale quantization ranges, packed `uint48` smallest-three quaternion keyframes, `uint16[3]` translation/scale keyframes, and uniform/clustered key-time tables for `O(1)` cursor step evaluation.
- **Error Bound & Parity:** Compression verifies max bone reconstruction drift against double/float unquantized keyframes (`<= 0.5 mm` translation, `<= 0.05°` rotation); Root Motion locomotion bones encode optional higher-precision `24/32-bit` translation rails when `RootMotionMode != None`.

### 4.2 `48-Byte` `SkeletalVertex` & `.skelgeom` v4 Contract (`M29C-B2`)
- **Byte-Locked Struct:** `static_assert(sizeof(SkeletalVertex) == 48)` enforced at compile time matching `RHI::RHISkinnedVertex3D` in [`RHIVertexLayout.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIVertexLayout.hpp). Normal encodes via `RG16_SNORM` octahedral `int16_t[2]` (`4 B`); Tangent encodes via `RG16_SNORM` octahedral `int16_t[2]` (`4 B`) storing zero-singularity signed bitangent handedness in `TangentOct[1]` (`y < 0 ? -1 : 1`, `oct.y = abs(y) * 2 - 1`), decoded symmetrically in CPU `VertexPacking.hpp` and shader [`SkinningCommon.hlsli`](../../../Engine/Resources/Shaders/SkinningCommon.hlsli).
- **Reserved Headroom for M38:** Bytes `40..47` carry `uint16_t TexCoord1[2]` (`half2`) + `uint32_t MorphVertexIndexOrAux` (default `0`), ensuring **M38 GPU Morph Targets** require zero additional vertex stride bloat when introduced in Era 6.

### 4.3 4-Wide SIMD SoA Pose Math & Cached Socket/Parallel IK (`M29C-A0`, `M29C-C1`)
- **SIMD Execution:** `PoseEvalScratch` maintains 32-byte aligned SoA pose registers (`PosX/Y/Z`, `RotX/Y/Z/W`, `ScaleX/Y/Z`) padded to multiples of `8` joints (`Padding = Identity`). Sampling, Blend, Additive, Inertialize, and `Global * InvBind` 3×4 packing dispatch vectorized intrinsics (`SSE2` mandatory baseline on x64, runtime CPUID dispatch to an isolated `/arch:AVX2` TU if supported, `< 1e-5` scalar fallback retained for differential checks), while hierarchical FK uses direct SIMD per-bone TRS→`mat4` + SSE2 4×4 matrix multiply (zero `glm::translate * glm::mat4_cast * glm::scale` temporaries).
- **Socket Cache & 3-Phase Parallel Foot IK:** `BoneSocketComponent` caches `(CachedBoneIndex, CachedRigSignatureHash, CachedSkeletonPtr, CachedBindPoseObjectFromJoint)` invalidated deterministically on rig/bone swap; Foot IK runs 3 phases (Main-thread `CollectHierarchyBodies` + `entityWorld` snapshot → `enkiTS` parallel read-only `PhysicsScene` traces & `AnimationIKSolver::SolveFootIK` → deterministic sorted commit).

### 4.4 Explicit Non-Goals (Deferred Cleanly to M38)
- **No New Character Deformation / Gameplay Features in M29C:** GPU Morph Targets / BlendShapes, Look-At / Hand / FABRIK IK, Spring/Jiggle Bones, Dual Quaternion Skinning (`DQS`), Stride/Orientation Warping, Foot Locking, Runtime Retargeting, and Pose Search Motion Matching are **explicitly excluded** from M29C and owned by [`M38 Character Animation & Deformation 2.0`](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md).

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Host CPU lacks AVX2 instructions | Runtime dispatcher selects `SSE2` / scalar `AnimationPose` kernels automatically with `< 1e-5` numerical parity. |
| Legacy `.skelgeom` v3 asset encountered without v4 recook | Codec / `AssetLinter` emits actionable structured upgrade diagnostic (`SKLG v3 -> v4` via `KiteCooker`) or converts cleanly in Editor ingest. |
| Lossy track decimation exceeds `<= 0.5 mm` / `<= 0.05°` on micro-rig or RootMotion bone | Cooker switches that track automatically to lossless `fp16`/`fp32` residual encoding while keeping rest of clip quantized. |
| `PhysicsScene` absent during headless animation-only tick | Parallel Foot IK gracefully skips terrain raycasts (`FootIKRuntimeState::Reset`) and preserves unmodified animated pose. |
