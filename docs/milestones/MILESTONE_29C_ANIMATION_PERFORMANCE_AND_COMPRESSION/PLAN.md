# Milestone 29C — Animation Performance, Compression & Modularity Plan

- **Status:** **Completed & Verified** (`C29C-01`..`C29C-10`; [`M29C_CLOSURE_REPORT.md`](../../reviews/M29C_CLOSURE_REPORT.md)) — executed strictly after [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) and file-disjoint from [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md), [M29D](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/PLAN.md), and [M29E](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/PLAN.md) directly ahead of [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) (`M29 → (M29B || M29C || M29D || M29E) → M30`).
- **Execution Structure:** **3 Release Waves / 6 Batches (`M29C-A0`..`M29C-C2`) / 12 Atomic Checkpoints (`M29C-A0.1` → `M29C-C2.2`)** across Phases `58C.0`–`58C.2`, covering all **10 canonical requirements (`C29C-01`..`C29C-10`)**.
- **Baseline:** Post-M19 (Pose Graph VM & `space6` skinning), M22 (`enkiTS` actor ticks, URO, Bone LOD), M25 (file decomposition standards), M27 (Foot IK & Jolt Ragdoll), and [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) (`ComputeDeformedArenaVisBuffer` seam).
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Watchdog Governance:** Wrap every multi-second build, CTest, capture, benchmark, and soak command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & `-L cpu` tests, and keep `-L gpu` tests sequential (`-j 1`) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves, Non-Goals & Handoffs

1. **Wave 0 (`M29C-A0`–`A1`, Phase `58C.0`) — Animation Modularity, Cached Sockets & Parallel Foot IK:** Mechanically split [`CompiledControllerProgram.cpp`](../../../Engine/Animation/src/CompiledControllerProgram.cpp) (`3,246` lines) into `<= 1,000`-line TUs (`CompiledControllerProgramInternal.hpp`, `ControllerCompiler`, `PoseVMExecutor`, `PoseInertializer`, `ActionLayerRuntime`); eliminate per-tick `FindBoneIndex(std::string)` lookups and static bind-pose re-evaluation in `BoneSocketComponent`; and parallelize Two-Bone Foot IK across `enkiTS` worker threads using a 3-phase read-only `PhysicsScene` trace batch.
2. **Wave 1 (`M29C-B1`–`B2`, Phase `58C.1`) — `KTDC ANIM` Quantized Clip Compression & `48 B` `SkeletalVertex` Packing:** Implement quantized binary `KTDC ANIM` clip cooking & runtime evaluation (`Smallest-Three` 48-bit quaternions, 16-bit quantized translation/scale, constant-track elimination — `6×–10×` RAM/disk savings with `<= 0.5 mm`/`0.05°` fidelity) emitted into `Data.kitepak` at the clip's `virtPath` while keeping Editor authoring `.kiteasset` lossless; compact `SkeletalVertex` / `RHISkinnedVertex3D` from `96 B` to `48 B` across `.skelgeom` v4 / `SKLG` v4 (`LODS` v2), `ParticleMeshSampler`, `RenderContracts`, `SceneExtraction`, Forward+ `space6` (`ForwardPBR`, `MaterialSurface`, `Velocity`, `CascadedShadowDepth`, `ObjectID`), and M29 `VisBufferSkeletalSkin.hlsl` (`50%` VRAM & bandwidth savings).
3. **Wave 2 (`M29C-C1`–`C2`, Phase `58C.2`) — 4-Wide SIMD SoA Pose Math, Telemetry & Crowd Handoff:** Refactor `AnimationPose` & `PoseEvalScratch` to 4-wide SIMD (`SSE2`/`AVX2` isolated TU + scalar fallback) SoA evaluation across clip sampling, blending, inertialization, `Global * InvBind` 3×4 packing, and direct SIMD TRS→Global FK (`3×–5×` CPU speedup); publish `"AnimationClips"` & vertex savings to M24 `MemoryTelemetryRegistry`; execute `128`- and `500`-actor crowd regression on D3D12/Vulkan Debug & Release (`verify_runtime_export.py` `5/5`, `check_architecture.py` `0` violations); and archive `docs/reviews/M29C_CLOSURE_REPORT.md` feeding **M30** and Era 6 **M38**.

**Explicit Non-Goals:** Morph Targets/BlendShapes, Look-At/Hand/FABRIK IK, Spring/Jiggle Bones, Dual Quaternion Skinning (`DQS`), Stride/Orientation Warping, Foot Locking, Runtime Retargeting, and Motion Matching are explicitly owned by [Milestone 38 (Character Animation & Deformation 2.0)](../MILESTONE_38_ANIMATION_SYSTEM_2_0/PLAN.md).

**Cross-Milestone Handoffs:**
- Parallel-safe with [Milestone 29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md) (`~95%` file-disjoint after M29), [Milestone 29D](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/PLAN.md) (`100%` file-disjoint), and [Milestone 29E](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/PLAN.md) (`100%` file-disjoint).
- Locks cooked `KTDC ANIM`, `48 B` `SkeletalVertex` (including `8 B` UV1/Morph headroom), and SIMD crowd CPU baselines directly into [**M30 Performance Rollout**](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) and [**M38 Character Animation 2.0**](../MILESTONE_38_ANIMATION_SYSTEM_2_0/PLAN.md).

---

## 2. Atomic Checkpoint Schedule (`M29C-A0.1`..`M29C-C2.2`)

### Wave 0 — Modularity, Cached Sockets & Parallel Foot IK (`M29C-A0.1`..`M29C-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29C-A0.1** | `C29C-01` | `Engine/Animation/src/` (`CompiledControllerProgram.cpp` -> `CompiledControllerProgramInternal.hpp`, `ControllerCompiler.cpp`, `PoseVMExecutor.cpp`, `PoseInertializer.cpp`, `ActionLayerRuntime.cpp`), `Engine/Animation/CMakeLists.txt` | Mechanically decompose `CompiledControllerProgram.cpp` (`3,246` lines) into single-purpose `<= 1,000`-line translation units (`0` behavioral changes; all M19/M22 unit tests green). |
| **M29C-A0.2** | `C29C-02` | `Engine/Animation/` (`Skeleton.*`), `Engine/Scene/` (`AnimationComponents.hpp`, `SceneAnimationSystem.cpp`) | Cache `(CachedBoneIndex, CachedRigSignatureHash, CachedSkeletonPtr)` and static bind-pose `CachedBindPoseObjectFromJoint` on `BoneSocketComponent` invalidated on skeleton/bone change, eliminating per-tick `FindBoneIndex(std::string)` string lookups. |
| **M29C-A1.1** | `C29C-02` | `Engine/Animation/` (`AnimationIK.*`), `Engine/Scene/` (`SceneAnimationSystem.cpp`) | Parallelize Two-Bone Foot IK terrain traces & analytical solves across `enkiTS` workers via 3-phase execution (main-thread pre-collect -> parallel read-only traces & `SolveFootIK` -> deterministic sorted commit) matching serial output bit-for-bit. |
| **M29C-A1.2** | `C29C-01`, `C29C-02` | `Tests/` (`Test_M29CAnimationModularityAndIK.cpp`, `Tests/CMakeLists.txt`) | Add `KiteM29CAnimationModularityAndIKTests` proving serial-vs-parallel Foot IK exact parity, cached `BoneSocket` rig swap safety, and `0` regression on Ragdoll/RootMotion tests. |

### Wave 1 — `KTDC ANIM` Quantized Clip Compression & `48 B` `SkeletalVertex` (`M29C-B1.1`..`M29C-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29C-B1.1** | `C29C-03`, `C29C-04` | `Engine/Core/` (`SectionedBinaryContainer.hpp`, `MemoryTelemetry.hpp`), `Engine/Animation/` (`AnimationClip.hpp/.cpp`, new `QuantizedAnimationClip.*`) | Implement `KTDC ANIM` quantized track format (`Smallest-Three` 48-bit quaternions, 16-bit bounded translation/scale, constant-track elimination, linear-only tangent stripping) + zero-alloc runtime cursor decoder + `"AnimationClips"` telemetry. |
| **M29C-B1.2** | `C29C-03`, `C29C-04` | `Engine/Cooker/` (new `AnimationClipCooker.*`, `CookGraphBuilder.cpp`, `ProjectCooker.cpp`), `Engine/Animation/` (`AnimationResources.cpp`), `Runtime/` | Wire headless `KTDC ANIM` cooking into `KiteCooker` (emitted at clip `virtPath` in Strict VFS `KTPK` v2) & `LoadAnimationClipResource` while keeping `.kiteasset` text clips editable in Editor (`6×–10×` size reduction, `<= 0.5 mm`/`0.05°` error). |
| **M29C-B2.1** | `C29C-05`, `C29C-06` | `Engine/Core/` (`VertexPacking.hpp`), `Engine/Animation/` (`SkeletalMesh.*`, `SkeletalGeometryCodec.cpp`, `SkeletalMeshLODBuilder.cpp`, `SkeletalClusterBuilder.cpp`, Importers), `Engine/Cooker/` (`SkeletalGeometryCooker.*`), `Engine/RHI/` (`RHIVertexLayout.hpp`, `RHISkinnedMesh.*`), `Engine/Renderer/` (`RenderContracts.cpp`), `Engine/SceneRendering/` (`SceneExtraction.cpp`), `Engine/VFX/` (`ParticleMeshSampler.cpp`) | Compact `SkeletalVertex` & `RHISkinnedVertex3D` from `96 B` to `48 B` (`Octahedral SNORM16` N/T w/ zero-singularity handedness, `half2` UV, `UNORM8x4` Color/Weights, `uint16x4` Joints, `8 B` M38 `TexCoord1`/`MorphVertexIndexOrAux` headroom) with `SkeletalVertexUnpacked` authoring helpers + `.skelgeom` v4 / `SKLG` `BASE` v4 / `LODS` v2 parity & legacy v3 auto-upgrade. |
| **M29C-B2.2** | `C29C-05`, `C29C-06` | `Engine/Resources/Shaders/` (`SkinningCommon.hlsli`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `Velocity.hlsl`, `CascadedShadowDepth.hlsl`, `ObjectID.hlsl`, `VisBufferSkeletalSkin.hlsl`), `Tests/` (`Test_M29CCompressionAndVertex48B.cpp`) | Update all skinned Forward+, Shadow, Velocity, ObjectID, MaterialGraph, and M29 `VisBufferSkeletalSkin.hlsl` shaders to unpack `48 B` skeletal vertices (`<= 64` DWORDs); verify `KiteM29CCompressionAndVertex48BTests` on D3D12 & Vulkan (`PSNR >= 40 dB` vs uncompressed reference, `0` validation errors). |

### Wave 2 — 4-Wide SIMD SoA Pose Math & M30 Crowd Handoff (`M29C-C1.1`..`M29C-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29C-C1.1** | `C29C-07`, `C29C-08` | `Engine/Animation/` (`AnimationPose.*`, new `AnimationPoseSIMD.*`, `AnimationPoseSIMD_AVX2.cpp`, `CompiledControllerProgram.hpp`, `PoseVMExecutor.cpp`), `Engine/Animation/CMakeLists.txt` | Implement 32-byte aligned SoA `AnimationPoseSoA` registers + 4-wide/8-wide SIMD (`SSE2` + isolated `/arch:AVX2` TU + scalar fallback) sampling, blending, additive, inertialize, `Global * InvBind` 3×4 packing, and direct SIMD TRS→Global FK (`0` temporary `mat4` builds per bone). |
| **M29C-C1.2** | `C29C-07`..`C29C-09` | `Engine/Scene/` (`SceneAnimationSystem.cpp`), `Tests/` (`Test_M29CSIMDPoseAndCrowd.cpp`) | Verify differential SIMD-vs-scalar parity (`max diff < 1e-5`), measure `>= 3×` CPU pose speedup on `128` & `500` active actors with Bone LOD + URO + Parallel Foot IK active. |
| **M29C-C2.1** | `C29C-09` | `Tests/` (`KiteM29SkeletalNaniteTests`, `KiteM29DiagnosticsAndLintTests`, `KiteM29C*`), `scripts/verify_runtime_export.py`, `scripts/check_architecture.py` | Run full Debug & Release regression on D3D12 & Vulkan (Skeletal Forward+, VSM Skeletal Nanite, `KTPK` v2 `KTDC ANIM` + `SKLG` v4 Strict VFS export `5/5`, `check_architecture.py` `0` violations). |
| **M29C-C2.2** | `C29C-10` | `docs/reviews/M29C_CLOSURE_REPORT.md` | Archive `M29C_CLOSURE_REPORT.md` with measured Before/After clip RAM, vertex VRAM, and `128/500`-actor CPU timings feeding **M30 Performance Rollout** and Era 6 **M38**. |

---

## 3. Canonical Requirement Traceability Matrix (`C29C-01`..`C29C-10`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C29C-01` | Mechanical split of `CompiledControllerProgram.cpp` (`3,246` lines -> `<= 1,000`-line TUs) | `M29C-A0.1` | §1.1 | `KiteM29CAnimationModularityAndIKTests` | Verified (`b8e2d25c`) |
| `C29C-02` | Cached `BoneSocket` bone index/bind-pose lookup & 3-phase `enkiTS`-parallel Two-Bone Foot IK | `M29C-A0.2`, `M29C-A1.1`, `M29C-A1.2` | §1.1, §4.3 | `KiteM29CAnimationModularityAndIKTests` | Verified (`3071981f`, `88129e04`) |
| `C29C-03` | `KTDC ANIM` quantized clip container (`48-bit` quat, `16-bit` trans/scale, zero-tangent linear) | `M29C-B1.1`, `M29C-B1.2` | §1.2, §4.1 | `KiteM29CCompressionAndVertex48BTests` | Verified (`505883fb`, `22.54×`) |
| `C29C-04` | Headless `AnimationClipCooker` (`6×–10×` compression, `<= 0.5 mm`/`0.05°` error, lossless Editor assets, M24 `"AnimationClips"` telemetry) | `M29C-B1.2`, `M29C-C2.1` | §1.2, §4.1 | `KiteM29CCompressionAndVertex48BTests`, `verify_runtime_export.py` | Verified (`784d53fc`, `5/5` Export) |
| `C29C-05` | `48 B` `SkeletalVertex` / `RHISkinnedVertex3D` layout (`Octahedral N/T`, `half2` UV, `u16x4` joints, `u8x4` weights/color, `8 B` M38 headroom) | `M29C-B2.1` | §1.3, §4.2 | `KiteM29CCompressionAndVertex48BTests` | Verified (`38eca0cc`) |
| `C29C-06` | End-to-end `.skelgeom` v4 / `SKLG` v4 (`LODS` v2) + `SkinningCommon.hlsli` + all Forward+/Shadow/Velocity/ObjectID/MaterialGraph & M29 `VisBufferSkeletalSkin.hlsl` decode parity (`PSNR >= 40 dB`) | `M29C-B2.1`, `M29C-B2.2` | §1.3, §4.2 | `KiteM29CCompressionAndVertex48BTests`, `KiteM29SkeletalNaniteTests` | Verified (`c9873bc3`, `44.28 dB`) |
| `C29C-07` | 4-wide SIMD (`SSE2`/`AVX2` + scalar fallback) SoA pose sampling, blending, inertialization & direct TRS FK | `M29C-C1.1`, `M29C-C1.2` | §1.4, §4.3 | `KiteM29CSIMDPoseAndCrowdTests` | Verified (`a11e2108`, `< 2.8e-6`) |
| `C29C-08` | `>= 3×` CPU pose evaluation speedup verified at `128` & `500` active actors (`< 1e-5` differential drift) | `M29C-C1.2` | §1.4, §4.3 | `KiteM29CSIMDPoseAndCrowdTests` | Verified (`4f0cf550`, `7.67×–13.21×`) |
| `C29C-09` | D3D12/Vulkan Debug+Release parity, `check_architecture.py` (`0` violations) & Strict VFS export (`5/5`) | `M29C-C2.1` | §1.5, §2 | `ArchitectureBoundaryChecks`, `verify_runtime_export.py` | Verified (`0` viol, `5/5`) |
| `C29C-10` | Published `docs/reviews/M29C_CLOSURE_REPORT.md` & crowd/compression baseline handoff to M30 & M38 | `M29C-C2.2` | §1.5, §4.4 | `M29C_CLOSURE_REPORT.md` | Verified |

---

## 4. Verification & Acceptance Gates

1. **Zero Layer Violations:** `python scripts/check_architecture.py --root .` passes with **0 allowances**.
2. **Compression Fidelity & Footprint:** Cooked `KTDC ANIM` delivers `>= 6×` memory reduction vs uncompressed float keyframes with `<= 0.5 mm` / `<= 0.05°` pose error; `SkeletalVertex` is locked at `sizeof(SkeletalVertex) == 48`.
3. **SIMD Speedup & Visual Parity:** SIMD SoA pose evaluation matches scalar reference within `< 1e-5`, achieves `>= 3×` CPU speedup at `128` & `500` actors, and `48 B` GPU skinning passes D3D12/Vulkan `PSNR >= 40 dB` with `0` validation errors.
4. **Shipping Runtime Export:** `python scripts/verify_runtime_export.py` passes **5/5** Strict VFS checks loading cooked `KTDC ANIM` + `SKLG` v4 payloads.
