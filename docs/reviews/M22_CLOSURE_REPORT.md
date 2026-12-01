# Milestone 22 (`M22`) — Simulation Scale & Logic LOD Self-Review and Closure Report

- **Scope:** `C22-00` .. `C22-09.2` (`11` requirements across Phases `51.0`–`51.4`, delivered across `5` Waves, `8` Batches, and `18` Atomic Checkpoints `M22-A0.1`..`M22-E1.2`)
- **Baseline Predecessor:** Executed on `main` post-M21 (`63287583` / `ca689dc4`)
- **Commit Range:** `013c01dc` (M22 Architecture & 18-Checkpoint Plan refinement) -> `cdabbde3` (`M22-A0.1`) .. `9fa37624` (`M22-E1.1`, including hardening refactor `3b47cba6`) + this Closure Commit
- **Verified Hardware / Platforms:** `13th Gen Intel(R) Core(TM) i5-13400` (`16` logical hardware threads), `NVIDIA GeForce RTX 3070`, Windows; Direct3D 12 (`DXIL` SM 6.0), Vulkan 1.3 (`SPIR-V`), OpenGL `4.5` compatibility route
- **Review Policy & Governance:** Consolidated self-review and final Debug/Release verification completed locally per user directive to complete Milestone 22 through `M22-E1.2`; independent **Codex** acceptance review remains `NOT REQUESTED / PENDING` per [`WORKING_PROTOCOL.md`](../agents/WORKING_PROTOCOL.md).
- **Closure Status:** **Completed & Self-Reviewed at `9fa37624` + Closure Commit** — `0` open `MISSING` or `FAIL` items across `C22-00`..`C22-09.2`.
- **Companion Benchmark Scorecard:** [`M22_SCALE_SCORECARD.md`](M22_SCALE_SCORECARD.md)

---

## 1. Consolidated Commit Ledger (`013c01dc` .. `9fa37624`)

Twenty commits (plan refinement, 17 implementation/hardening/benchmark checkpoints, plus helper `149e1fe8`) form the Milestone 22 ledger prior to this closure commit:

| Order | Commit | Checkpoint / Track | Primary Scope Delivered |
| :---: | :--- | :--- | :--- |
| `01` | `013c01dc` | `M22-Plan` | Refine M22 architecture contracts and 5-Wave / 8-Batch / 18-Checkpoint execution schedule |
| `02` | `cdabbde3` | `M22-A0.1` | `O(1)` UUID (`SceneData`) and `BodyID` (`ScenePhysicsBridge`) lookup indexes + deduplicate `UpdateWorldTransforms` in post-step sync |
| `03` | `21563da6` | `M22-A0.2` | Indexed `(ExecutionOrder, EntityUUID, SlotID)` script dispatch tables + unified `Scene::ExecuteFixedTickInternal` |
| `04` | `88444fdb` | `M22-A1.1` | Monotonic `FixedTickContext`, `SimulationClock` discontinuity propagation, ABI-v5 `ScriptableEntity` helpers, root-motion `SourceTick == N - 1` guard & CPU baseline |
| `05` | `487f146c` | `M22-B1.1` | Dirty-tracked transform writes (`SetLocalTransform`, `MarkTransformDirty`, `HierarchyDirty`) + incremental `ParallelECS::UpdateWorldTransforms` |
| `06` | `ba9c9e62` | `M22-B1.2` | Scene-owned sparse 64 m 3D spatial grid (`SceneSpatialGrid`) + brute-force parity oracle |
| `07` | `8ae38f50` | `M22-B2.1` | Authored `SimulationPolicyComponent` in `SceneData` + Level-0 `SceneComponentCodec`, Prefab Variants, Undo/Redo & Cooker lint support |
| `08` | `a888e3f6` | `M22-B2.2` | Latched fixed-tick gameplay observers (`SceneSignificance`), `Full`/`Near`/`Far`/`Dormant` hysteresis tiers & protected-work overrides |
| `09` | `582f54a8` | `M22-B2.3` | Owner-safe ordered due-bucket `SceneScheduler` with deterministic budget, `MaxDeferralTicks`, reload purge & reentrancy queues |
| `10` | `149e1fe8` | `M22-B2.3` | Expose non-virtual `ScriptableEntity` scheduled-task registration & cancellation helpers (ABI v5) |
| `11` | `fb7ff637` | `M22-B2.4` | Representative opt-in AI pilot fixture proving `O(moving + relevant + due)` scaling across `N = 500 -> 5,000 -> 10,000` |
| `12` | `b54fbb97` | `M22-C1.1` | Non-mutating dormancy suspension (`EntityStateComponent` preserved, zero `OnDisable`/`OnEnable`), swept wake & coalesced tick-boundary wakes |
| `13` | `35383b90` | `M22-C1.2` | Split `PhysicsScene::IsBodyAlive` vs `IsBodyInSimulation`, add `JPH::BodyActivationListener` (`justDeactivatedBodies`), and sync active/just-slept bodies |
| `14` | `3b47cba6` | `M22-Refactor` | Harden due-bucket `std::map` scheduler, `O(Delta)` dormancy transitions, swept wake (`QuerySegmentRadius`), and physics sync ordering |
| `15` | `7dd35de8` | `M22-C1.3` | Opt-in `AllowPhysicsDetachment`, finite restore validation + `PendingPhysicsAttachRetry`, queued linear impulses, synthetic `Exit`/re-`Enter` contacts & 250-body wake fixture |
| `16` | `8ae0e188` | `M22-D1.1` | Sparse `SceneTransformHistory` (zero bytes on static props), slerp/delay-bracket extraction interpolation & discontinuity snaps |
| `17` | `5eecebbb` | `M22-D1.2` | Animation URO pose decimation (`SampleActiveCurvesOnly`) + shared `SceneAnimationSystem::GetOrSamplePresentationPose` pose/palette cache |
| `18` | `9506de96` | `M22-D1.3` | Ancestor-closed `BoneLODPlan` with nearest-retained-ancestor full-palette fallback (`Skeleton`, `AnimationClip`, `CompiledControllerProgram`, `AnimationPose`) + LOD history validation |
| `19` | `f6d6ac0d` | `M22-D2.1` | Registered `SDK::SimulationScaleServiceId = 3` read-only POD query API preserving `SDK::Version == 1` |
| `20` | `9fa37624` | `M22-E1.1` | Dormant animator suspension (`SceneAnimationSystem` / `Scene`), 4-scenario dense scorecard (`Test_M22ScaleScorecard.cpp`), determinism matrix & [`M22_SCALE_SCORECARD.md`](M22_SCALE_SCORECARD.md) |
| `21` | `8af35bd2` | `M22-E1.2` | Consolidated requirement traceability (`C22-00`..`C22-09.2`), Debug/Release matrix & M22 closure report |
| `22` | `3b6d3174` | `M22-E2.1` | `SceneScriptBridge` non-dormant incremental index (`0` steady-state full scans over dormant scripts), extended `SceneExtraction` presentation interpolation (Camera, Lights, Reflection Probes, Planar Reflectors, RectLights), ABI-v5 `ScriptableEntity::NotifyTransformDiscontinuity()` & `TeleportLocal()` |
| `23` | `M22-E2.2` (this commit) | `M22-E2.2` | Camera-driven presentation URO & Bone LOD (`AnimationPresentationCameraHint` from `CameraDirector` / `EditorLayer`, `AnimatorComponent::UseCameraPresentationLOD`), M22 codec & Entity Inspector exposure, plus Scorecard heap-alloc, `ActiveDivergence=0` contact parity, and 500-dormant-script zero-scan gates |

---

## 2. Requirement-to-Evidence Traceability Matrix (`C22-00` .. `C22-09.2`)

Every requirement in [`PLAN.md`](../milestones/MILESTONE_22_SIMULATION_SCALE/PLAN.md) (`11` checklist leaves across Phases `51.0`–`51.4`) is mapped to landed code and directly executed Debug & Release evidence:

| Req ID | Requirement Summary | Primary Commits | Key Code Entry Points | Verified Evidence & Suites | Status |
| :--- | :--- | :--- | :--- | :--- | :---: |
| `C22-00` | `O(1)` UUID / `BodyID` maps, remove duplicate transform updates, indexed Frame/Fixed/Late script tables, unified `ExecuteFixedTickInternal` | `cdabbde3`, `21563da6` | `Engine/SceneData/{include/Kite/SceneData.hpp,src/SceneData.cpp}`, `Engine/Scene/src/{ScenePhysicsBridge.cpp,SceneScriptBridge.cpp,Scene.cpp}` | `SceneDataUnitTests`, `SceneCodecUnitTests`, `ScriptLifecycleReviewTests`, `Opt0203ReviewRegressions`, `KiteTests` (Debug & Release) | **PASS** |
| `C22-01` | Public monotonic `FixedTickContext` (`TickIndex`, `FixedDt`, `SessionGeneration`, `DiscontinuityEpoch`), ABI-v5 helpers, clock continuity, root-motion `SourceTick == N - 1` guard | `88444fdb` | `Engine/Scene/include/Kite/{Scene.hpp,SimulationClock.hpp,SimulationDriver.hpp,ScriptableEntity.hpp}`, `Engine/Scene/src/SceneCharacterBridge.cpp` | `SharedRuntimePhasesUnitTests`, `SimulationClockUnitTests`, `RuntimeProductParityUnitTests`, `M22ScaleScorecardTests`, `M22_A1_1_CPU_BASELINE.md` | **PASS** |
| `C22-02` | Authored `SimulationPolicyComponent` + Level-0 codec/Prefab/Undo/Cooker; latched gameplay observers (never `CameraDirector`), `Full`/`Near`/`Far`/`Dormant` hysteresis & protected overrides | `8ae38f50`, `a888e3f6` | `Engine/SceneData/include/Kite/DataComponents.hpp`, `Engine/Scene/{include/Kite/SceneSignificance.hpp,src/SceneSignificance.cpp}` | `SceneCodecUnitTests`, `PrefabUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests`, `KiteCookerLintTests`, `SharedRuntimePhasesUnitTests` | **PASS** |
| `C22-03` | Deterministic staggered `SceneScheduler`, due buckets, UUID phase hash, work budget + `MaxDeferralTicks`, hot-reload/teardown purge, ABI-v5 script helpers & constant-active pilot | `582f54a8`, `149e1fe8`, `fb7ff637`, `3b47cba6` | `Engine/Scene/{include/Kite/SceneScheduler.hpp,src/SceneScheduler.cpp,include/Kite/ScriptableEntity.hpp,src/SceneScriptBridge.cpp}` | `SharedRuntimePhasesUnitTests`, `ScriptLifecycleReviewTests`, `M22ScaleScorecardTests` (`ScenarioA` `due=960` invariant across `N=500..10,000`) | **PASS** |
| `C22-04` | Tracked transform writes (`SetLocalTransform`, `MarkTransformDirty`, `HierarchyDirty`), incremental `ParallelECS::UpdateWorldTransforms` (`AuditPasses == 0`), sparse 64 m spatial grid | `487f146c`, `ba9c9e62` | `Engine/SceneData/include/Kite/{ParallelECS.hpp,SceneData.hpp}`, `Engine/Scene/{include/Kite/SceneSpatialGrid.hpp,src/SceneSpatialGrid.cpp}` | `SceneDataUnitTests`, `SceneMutationUnitTests`, `SceneDataBoundaryTests`, `SharedRuntimePhasesUnitTests`, `M22ScaleScorecardTests` (`audit=0`) | **PASS** |
| `C22-05` | Non-mutating dormancy composing with `EntityStateComponent`, swept wake (`QuerySegmentRadius`), coalesced wakes, VFX/Audio ownership stability, dormant animator skip | `b54fbb97`, `3b47cba6`, `9fa37624` | `Engine/Scene/src/{Scene.cpp,SceneSignificance.cpp,SceneScheduler.cpp,SceneAnimationSystem.cpp}` | `SharedRuntimePhasesUnitTests`, `M22ScaleScorecardTests` (`ScenarioA` `pose=240` `skip=99760` at `N=10,000`, `ScenarioD` `400` 1-tick wakes) | **PASS** |
| `C22-06` | Sparse `SceneTransformHistory` (zero bytes on static props), linear/slerp/delay-bracket extraction interpolation without ECS mutation, teleport/reparent/wake/dt snaps | `8ae0e188` | `Engine/Scene/{include/Kite/SceneInterpolation.hpp,src/SceneInterpolation.cpp,src/SceneExtraction.cpp}` | `SharedRuntimePhasesUnitTests`, `AnimationUnitTests` (extraction slerp + snap checks, Debug & Release) | **PASS** |
| `C22-07` | Jolt `IsBodyAlive` vs `IsBodyInSimulation`, `BodyActivationListener` active/just-slept sync, opt-in body detachment, pre-attach validation, queued impulses, synthetic `Exit`/`Enter` contacts | `35383b90`, `3b47cba6`, `7dd35de8` | `Engine/Physics/{include/Kite/PhysicsScene.hpp,src/PhysicsScene.cpp}`, `Engine/Scene/src/{ScenePhysicsBridge.cpp,Scene.cpp}` | `SharedRuntimePhasesUnitTests`, `M22ScaleScorecardTests` (`physSync=136 (sleep=8)` vs `42,500`; `ScenarioD` `400/400` wake `failed=0`), `KiteTests` | **PASS** |
| `C22-08` | Read-only `SDK::SimulationScaleService` (`Id = 3`) via `PluginHostApi::get_service` preserving `SDK::Version == 1`, stale/reload/inactive/thread/version error codes | `f6d6ac0d` | `Engine/PluginSDK/include/Kite/PluginSDK.hpp`, `Engine/PluginServices/src/PluginServices.cpp`, `Tests/src/PluginBuildFixture/Runtime/Runtime.cpp` | `PluginServicesTests`, `PluginUnitTests`, `StaticPluginLifetimeTests` (real compiled plugin DLL in Debug & Release) | **PASS** |
| `C22-09.1` | Animation URO pose decimation preserving M19 markers/root-motion/curves/sockets + shared `GetOrSamplePresentationPose` pose/palette cache across views & shadows | `5eecebbb` | `Engine/Animation/src/{CompiledControllerProgram.cpp,Animator.cpp}`, `Engine/Scene/src/{SceneAnimationSystem.cpp,SceneExtraction.cpp}` | `AnimationCoreTests`, `AnimationUnitTests`, `SharedRuntimePhasesUnitTests`, `M22ScaleScorecardTests` | **PASS** |
| `C22-09.2` | Ancestor-closed `BoneLODPlan` preserving root/IK/sockets + full-palette ancestor fallback (`compact prefix` gated for M23 remapped meshes) + LOD layout motion history check | `9506de96` | `Engine/Animation/src/{Skeleton.cpp,AnimationClip.cpp,AnimationPose.cpp,CompiledControllerProgram.cpp,Animator.cpp}`, `Engine/Scene/src/SceneAnimationSystem.cpp` | `AnimationCoreTests`, `AnimationUnitTests`, `KiteSkinnedRenderingTests` (`dx12`, `vulkan`, `gl` Debug & Release, `0` `[NRI Error]`) | **PASS** |

---

## 3. Static Invariants & Consolidated Release/Debug Verification Matrix

### 3.1 Static Boundaries, Pre-`M23-A0` One-Way Isolation & ABI Invariants
- **`python scripts/check_architecture.py`:** `KITE_ARCH_CHECK PASS` (`Files scanned: 804; CMake files: 29`).
- **Pre-`M23-A0` One-Way Isolation Audit (Read-Only `Select-String` across M22 simulation files in `Engine/Scene` and `Engine/SceneData`):**
  - Inspected `SceneSpatialGrid.*`, `SceneSignificance.*`, `SceneScheduler.*`, `SceneInterpolation.*`, `SceneAnimationSystem.*`, `ScenePhysicsBridge.*`, `SceneScriptBridge.*`, `SceneData.*`, `DataComponents.hpp`, `ParallelECS.*`, `SimulationDriver.*`, `SimulationClock.*`: **`IsolationMatches=0`** against `RenderService`, `RHISceneRenderer`, `SceneExtraction`, `RHIMeshRegistry`, `SceneRenderBridge`, and `RuntimeRenderTargetRegistry`.
- **ABI Continuity:**
  - `KITE_SCRIPT_ABI_VERSION = 5` ([`ScriptModule.hpp#L20`](../../Engine/Scene/include/Kite/ScriptModule.hpp#L20)).
  - `Kite::SDK::Version = 1` ([`PluginSDK.hpp#L12`](../../Engine/PluginSDK/include/Kite/PluginSDK.hpp#L12)).

### 3.2 Consolidated Post-Edit Verification Sweep (Watchdog-Guarded)

All commands below were executed cleanly **after** the final code commit (`9fa37624`) via `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`:

| Check / Suite | Release Result & Elapsed | Debug Result & Elapsed | Scope Covered |
| :--- | :--- | :--- | :--- |
| Full M22 Target Build (`28` targets incl. `KitePluginSDKPackage`, `KiteCooker`, `KiteRuntime`, `KiteEditor`, `KiteTests`, `KiteSkinnedRenderingTests`, `22` CTest bins) | **PASS** (`123.64s`) | **PASS** (`119.23s`) | Engine libs, Plugin SDK package, Tools, Editor, Runtime & Test suites |
| Targeted 24-Suite CTest Matrix (`ctest -R ... --output-on-failure`) | **24/24 PASS** (`12.08s`, wrapper `12.12s`) | **24/24 PASS** (`108.21s`, wrapper `108.25s`) | `ArchitectureBoundaryChecks`, `ArchitectureForbiddenEdgeFixture`, `SceneData*`, `Scene*UnitTests`, `SharedRuntimePhasesUnitTests`, `SimulationClockUnitTests`, `M22ScaleScorecardTests`, `RuntimeProductParityUnitTests`, `Script*`, `Opt0203ReviewRegressions`, `Prefab*`, `SceneUndoUnitTests`, `KiteCookerLintTests`, `Animation*`, `Plugin*`, `StaticPluginLifetimeTests`, `ActorGameplayUnitTests`, `CameraDirectorUnitTests` |
| `KiteTests.exe` | **PASS 100%** (`363.23s`) | **PASS 100%** (`380.02s`) | Legacy & core integrated engine regression suite |
| `KiteSkinnedRenderingTests.exe dx12` | **PASS** (`43.42s`, `0` `[NRI Error]`) | **PASS** (`44.09s`, `0` `[NRI Error]`) | D3D12 SM 6.0 skinning, Bone LOD palette fallback, shadows & picking |
| `KiteSkinnedRenderingTests.exe vulkan` | **PASS** (`64.78s`, `0` `[NRI Error]`) | **PASS** (`65.95s`, `0` `[NRI Error]`) | Vulkan 1.3 SPIR-V skinning, Bone LOD palette fallback, shadows & picking |
| `KiteSkinnedRenderingTests.exe gl` | **PASS** (`0.31s`, `GL_NO_ERROR`) | **PASS** (`0.34s`, `GL_NO_ERROR`) | OpenGL 4.5 compatibility (>128-joint clamp + deformed shadow parity) |
| Dense-Scene 4-Scenario Scorecard | See [`M22_SCALE_SCORECARD.md`](M22_SCALE_SCORECARD.md) (`1.84s`) | See [`M22_SCALE_SCORECARD.md`](M22_SCALE_SCORECARD.md) (`59.22s`) | `N=500 -> 10,000` **58.8x** Release tick p50 reduction (`7658.90 -> 130.30 µs`), `audit=0`, bit-identical Release/Debug determinism hashes |

---

## 4. M23/M26 Handoff & Explicit `NOT RUN` Scope

- **Downstream M23 Boundary (`M23-A0 / C23-00`):** M22 leaves `Engine/Scene` simulation modules clean of rendering includes (`IsolationMatches=0` across `Engine/Renderer` and `Engine/SceneData` against M22 simulation internals) so `M23-A0` (`Engine/SceneRendering` extraction) remains mechanical. Intentionally owned by M23+: real AABB volume bounds for `SceneSpatialGrid::QueryFrustum`, non-skinned `RenderMeshInstance::PrevWorldTransform` per-instance motion vectors, and compact prefix Bone LOD palette truncation (`ActiveBoneCount`) on explicitly remapped M23 skeletal LOD meshes.
- **`M22-E2` Hardening Verification:**
  - Compiled `KiteEditor`, `KiteRuntime`, `KiteSkinnedRenderingTests`, and `10` CTest test executables cleanly in **Release** (`10/10` CTest PASS in `3.96s`; `KiteSkinnedRenderingTests.exe` `dx12`/`vulkan`/`gl` PASS; `check_architecture.py` PASS) and **Debug** (`10/10` CTest PASS in `77.76s`).
  - Added Scorecard gates passed in Release and Debug (`ScenarioA` `N=500..10,000` constant `O(1)` allocs/tick `89.60/t` Release / `265.60/t` Debug; `ActiveDivergence = 0`, `DormantDetachExit = 1`, `WakeReEnter = 2`; `500` dormant scripts `scans = 0`, `bridgeAllocs = 0`).
- **Explicit `NOT RUN` Scope in This Closure Pass:**
  - Interactive manual GUI walkthrough of `KiteEditor.exe` viewport/inspector and standalone packaged `.kitepak` GUI playback (`verify_runtime_export.py` was not re-run in this M22 closure pass; build compilation of `KiteEditor`, `KiteRuntime`, and `KiteCooker` passed in Debug & Release).
  - Unrelated M15 lighting/material, M16 material graph, M18 Canvas Studio, M20 VFX Studio, and M21 cooker fault/cache CTest targets outside the 24-suite M22 matrix were not invoked individually beyond what `KiteTests.exe` covers.
  - Independent **Codex** acceptance review (`NOT REQUESTED / PENDING`; exchange file left untouched).
