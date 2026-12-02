# Milestone 27 — Physics Architecture, Production Hardening & Full 3D Simulation Plan

**Status:** Completed & Self-Verified (`M27-A0.1`..`M27-F2.2`; Codex review gate waived per user instruction; interactive Editor GPU/viewport visual inspection marked `NOT RUN` in [`M27_CLOSURE_REPORT.md`](../../reviews/M27_CLOSURE_REPORT.md)).  
**Execution Structure:** **6 Release Waves / 16 Batches (`M27-A0`..`M27-F2`) / 29 Atomic Checkpoints (`M27-A0.1` → `M27-F2.2`)** across Phases `56.0`–`56.6`, covering all **22 canonical requirements (`C27-01`..`C27-22`)**.  
**Baseline:** Post-M22/M23 `main` — Jolt Physics v5.2.0, EnTT ECS, unified enkiTS `JobSystem` with reserved `TASK_PRIORITY_HIGH` physics lane, M17 64-layer Jolt + `EntityStateComponent` + `SceneEventBus` + `KITE_SCRIPT_ABI_VERSION == 5`, M19 `SceneAnimationSystem` (`PreparePrePhysicsTargetPoses`, Foot IK, Root Motion), M20 VFX query budgets, M21 unified `SceneComponentCodec` + `KTDC` v3 `DerivedCacheStore` + `KTPK` v2 + `Engine/Cooker`, and M22 `BodyEntityIndex` + dormancy detachment + `SceneTransformHistory` + `SDK::Version == 1`.  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary, Scope & Cross-Milestone Handoffs

Milestone 27 turns KiteEngine's Physics stack into a **deterministic, header-isolated, production-complete 3D simulation system** without breaking `KITE_SCRIPT_ABI_VERSION == 5` or `SDK::Version == 1`:

1. **Wave 0 (`M27-A0`–`A2`, Phase `56.0`) — Single-Source Body Lifecycle & Runtime Parity:** Eliminate all 4 divergent body-creation paths, unify on `ScenePhysicsBridge`, add `ProjectPhysicsSettings`, fix Standalone Runtime vs. Editor Play parity, fix `Scene::OnRuntimeStop`, `RestoreBodies`, and `TeleportEntity`, and add `TempAllocatorImplWithMallocFallback` + `EPhysicsUpdateError` capture.
2. **Wave 1 (`M27-B1`–`B3`, Phase `56.1`) — Simulation Correctness & Contact Hardening:** Fix `Kinematic` two-way sync (`MoveKinematic` pre-physics, Dynamic-only post-step), wire `LinearDamping`/`AngularDamping`/`CollisionShape3D::Rotation`/consistent World Scale/Live Inspector sync, fix `CharacterController` (`mSupportingVolume = -Radius`, coyote/buffer jumping, air momentum, crouch headroom, thread-safe contact lock), and harden `PhysicsContactCollector` (`NormalImpulse` + `RelativeImpactSpeed`, sleeping sensor `TriggerStay`, zero heap churn).
3. **Wave 2 (`M27-C1`–`C2`, Phase `56.2`) — Header Isolation, Unified Body Factory & `PhysicsMaterial`:** Introduce Jolt-free `PhysicsHandles.hpp`, enforce `Jolt/` include bans in `UI`/`Scripts`/`Runtime`, replace duplicate `Create*` functions with `CreateBody(BodyDesc)` + `PhysicsShapeCache`, eliminate the 6x mutex-lock overhead in `SynchronizeTransforms`, reduce `JobSystemEnkiTS` pool lock contention, and connect `PhysicsMaterial` + combine modes + density auto-mass + `SurfaceTagId` across `CollisionShape3D` and `TerrainCollider`.
4. **Wave 3 (`M27-D1`–`D3`, Phase `56.3`) — Full 3D Shapes, Compounds & Cooker Pipeline:** Add `Capsule`, `ConvexHull`, `Mesh` (Static-only enforced), and hierarchical + explicit `Compound` colliders; add `PhysicsShapeCooker` (`KTDC` `PHYS` binary cache in `DerivedCacheStore` + `KTPK` v2) and `AssetLinter` physics checks (`P001`–`P005`).
5. **Wave 4 (`M27-E1`–`E3`, Phase `56.4`) — Joints, Spatial Queries, Force API & Plugin SDK:** Add CCD (`LinearCast`), `AllowedDOFs`, full Force/Torque/Impulse APIs (`PhysicsScene` + ABI-safe `ScriptableEntity` + `SDK::PhysicsServiceId = 4`), ECS Joints (`Fixed`, `Hinge`, `Slider`, `Distance`, `ConeTwist`, `SixDOF`) with `BreakForce`/`BreakTorque` `"Physics.JointBroken"` events, and full Spatial Queries (`CastRayAll/Any`, `Sphere/Box/CapsuleCast`, `Overlap*`, `CollidePoint`, `ClosestPoint`, `ScenePhysicsQueries`).
6. **Wave 5 (`M27-F1`–`F2`, Phases `56.5`–`56.6`) — Ragdoll, Determinism, Debug Tooling & Acceptance:** Add `PhysicsRagdollAsset` / `RagdollComponent` / `SceneRagdollBridge`, fix Audio Doppler/occlusion, add `RVec3` precision & `StateRecorder` determinism, upgrade `RHIPhysicsDebugRenderer` + Profiler + Viewport Gizmos + Shipping CMake Jolt flags, and close the 5-suite `KitePhysicsTests` gate in Debug & Release.

**Non-Goals:** Soft-body/cloth physics (`JPH::SoftBody`), destructible fracture geometry, and custom fluid/SPH solvers remain out of scope for M27.

---

## 2. Release Waves & Atomic Checkpoint Schedule

### Wave 0 — Single-Source Lifecycle, Project Settings & Allocator Safety (`M27-A0.1`..`M27-A2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M27-A0.1** | `C27-01` | `ScenePhysicsBridge.*`, `SceneSerializer.cpp`, `EntityInspector.cpp`, `SceneHierarchyPanel.cpp` | Consolidate all body creation onto `ScenePhysicsBridge::CreateBodyForEntity`; move `SceneSerializer` body creation after hierarchy/state resolution; eliminate duplicate `CreateBox/Sphere/...` branches; pass Editor-vs-Runtime parity unit test. |
| **M27-A0.2** | `C27-02` | `Scene.cpp`, `ScenePhysicsBridge.*`, `ScriptableEntity.cpp` | Fix `Scene::OnRuntimeStop` to tear down rigid bodies cleanly; fix `RestoreBodies` to use world transforms; unify `TeleportEntity` across `RigidBody3D`, `CharacterController`, `SceneTransformHistory`, and `ScriptableEntity::TeleportLocal`. |
| **M27-A1.1** | `C27-01`, `C27-19` | `Engine/Project`, `ProjectSerializer.cpp`, `EditorLayer.cpp`, `RuntimeLayer.cpp`, `RuntimeBuild.cpp` | Add `ProjectPhysicsSettings` to `ProjectConfig` (backward-safe `.kiteproj` v2 YAML), wire into Editor Play, Edit Physics, Standalone Runtime, and packaged project export; verify custom gravity/timestep parity. |
| **M27-A2.1** | `C27-09` | `PhysicsScene.hpp/.cpp` | Switch to `JPH::TempAllocatorImplWithMallocFallback`, capture `JPH::EPhysicsUpdateError` into `PhysicsStepTelemetry`, add throttled limit warnings, and verify controlled overflow test without crashes. |

### Wave 1 — Simulation Correctness, Kinematic Sync, Character & Contacts (`M27-B1.1`..`M27-B3.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M27-B1.1** | `C27-03` | `ScenePhysicsBridge.*`, `Scene.cpp`, `PhysicsScene.*` | Add pre-physics `SyncKinematicBodies` (`MoveKinematic` / teleport threshold); restrict `SynchronizeTransforms` strictly to `BodyMotionType::Dynamic`; create Kinematic bodies directly with `EMotionType::Kinematic`. |
| **M27-B1.2** | `C27-04` | `PhysicsComponents.hpp`, `SceneComponentCodecs.cpp`, `ScenePhysicsBridge.*`, `EntityInspector.cpp` | Wire `LinearDamping`, `AngularDamping`, `CollisionShape3D::Rotation` (via `RotatedTranslatedShape`), uniform world-scale policy, live Inspector `SyncBodyProperties`/`RebuildBodyForEntity`, and `ObjectLayer` sync on `MotionType` change. |
| **M27-B2.1** | `C27-06` | `CharacterController.hpp/.cpp` | Fix `mSupportingVolume = Plane(AxisY, -Radius)`, enable `mEnhancedInternalEdgeRemoval`, gate mid-air jumps with Coyote Time + Jump Buffer, preserve horizontal air momentum + platform velocity, add `AddImpulse`. |
| **M27-B2.2** | `C27-06` | `CharacterController.hpp/.cpp`, `SceneCharacterBridge.cpp` | Add `SetCapsuleDimensions` with headroom sweep check, replace `GetBodyLockInterfaceNoLock()` with `BodyLockRead`, replace colliding 16-bit synthetic IDs with 64-bit owner UUID attribution, remove per-tick stack `TempAllocatorMalloc`. |
| **M27-B3.1** | `C27-07` | `PhysicsContactCollector.hpp`, `PhysicsScene.cpp` | Split `Impulse` into `RelativeImpactSpeed` (m/s) + `NormalImpulse` (`EstimateCollisionResponse` N·s); preserve `TriggerStay` for sleeping bodies inside sensors; reuse scratch containers (zero per-tick heap allocations). |
| **M27-B3.2** | `C27-07` | `PhysicsContactCollector.hpp`, `ScenePhysicsBridge.cpp`, `ScriptableEntity.hpp/.cpp` | Add `ContactValidateCallback` hook (one-way platform / custom pair ignore); replace XOR dedup hash with exact `ContactDispatchKey`; add non-virtual `GetActiveCollisionDetail()` preserving `KITE_SCRIPT_ABI_VERSION == 5`. |

### Wave 2 — Header Isolation, Unified Body Factory & `PhysicsMaterial` (`M27-C1.1`..`M27-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M27-C1.1** | `C27-08` | `PhysicsHandles.hpp`, `PhysicsJoltInterop.hpp`, `PhysicsComponents.hpp`, `EntityInspector.cpp`, `scripts/architecture_rules.json` | Introduce Jolt-free `PhysicsBodyHandle`/`ShapeHandle`/`ConstraintHandle`; strip `<Jolt/*>` from `PhysicsComponents.hpp` and `Engine/UI`; ban `Jolt/` includes in `UI`/`Scripts`/`Runtime` via `check_architecture.py`. |
| **M27-C1.2** | `C27-09` | `PhysicsScene.hpp/.cpp`, `PhysicsShapeCache.*`, `ScenePhysicsBridge.cpp`, `JobSystemEnkiTS.*` | Unify `CreateBox/Sphere/...` into `CreateBody(BodyDesc)` + `PhysicsShapeCache`; replace 6x lock pose reads with `BatchReadBodyPoses` (`NoLock` owner-thread path); pre-warm `JobSystemEnkiTS` record pool & reduce mutex scans. |
| **M27-C2.1** | `C27-10` | `PhysicsMaterial.hpp`, `KiteJoltMaterial.*`, `Engine/Asset`, `PhysicsEngine.cpp` | Implement `KiteJoltMaterial : public JPH::PhysicsMaterial`, `SurfaceTagRegistry`, `.kiteasset` `AssetKind::PhysicsMaterial` support, and `PhysicsCombineMode` (`Average/Min/Max/Multiply`) resolution in `ContactListener`. |
| **M27-C2.2** | `C27-10` | `CollisionShape3D`, `ScenePhysicsBridge.cpp`, `TerrainCollider.cpp`, `EntityInspector.cpp`, `AssetInspector.cpp` | Bind `PhysicsMaterial` assets to `CollisionShape3D` & `TerrainCollider` (entity layer + splatmap `PhysicsMaterialList`), compute `AutoMassFromDensity`, propagate `SurfaceTagId` into `RayCastHit` & `CollisionDetail`. |

### Wave 3 — Full 3D Shapes, Compound Colliders & Asset Cooking (`M27-D1.1`..`M27-D3.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M27-D1.1** | `C27-11` | `PhysicsComponents.hpp`, `PhysicsScene.cpp`, `ScenePhysicsBridge.cpp`, `SceneComponentCodecs.cpp`, `EntityInspector.cpp` | Add `Capsule` (`X/Y/Z` axis), `ConvexHullShape`, and static-enforced `MeshShape` creation from `MeshSourceData` / `MeshResourceResolver`, with full codec round-trip and Inspector editing. |
| **M27-D1.2** | `C27-11` | `PhysicsComponents.hpp`, `ScenePhysicsBridge.cpp`, `Scene.cpp`, `SceneComponentCodecs.cpp` | Implement child-entity `CollisionShape3D` compound aggregation (`StaticCompoundShape` stopping at nested `RigidBody3D`) + explicit `CompoundCollider3D` (`Static`/`Mutable`) + hierarchy-change rebuilds. |
| **M27-D2.1** | `C27-12` | `Engine/Cooker` (`PhysicsShapeCooker.*`, `CMakeLists.txt`), `scripts/architecture_rules.json`, `PhysicsScene.cpp` | Add `PhysicsShapeCooker` emitting `KTDC` `PHYS` (`META` + `SHAP` via `JPH::Shape::SaveBinaryState`); allow `Cooker -> Kite::Physics` link; add runtime `sRestoreFromBinaryState` loader. |
| **M27-D3.1** | `C27-12` | `CookGraphBuilder.cpp`, `DerivedCacheStore.cpp`, `ProjectCooker.cpp`, `KTPK` packaging | Wire `.kitephys` dependency edges, `EditorOnly` collider pruning, `DerivedCacheStore` key provenance, `CookManifest` entries, and `KTPK` v2 packaging. |
| **M27-D3.2** | `C27-12` | `AssetLinter.cpp`, `Tests/` | Enforce `P001`–`P005` physics lint rules (Dynamic Mesh error, degenerate/non-finite dimensions, missing material, dangling joint UUID) in `KiteCooker` CLI & Editor export preflight. |

### Wave 4 — RigidBody Mechanics, Joints, Spatial Queries & Plugin SDK (`M27-E1.1`..`M27-E3.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M27-E1.1** | `C27-13`, `C27-16` | `PhysicsComponents.hpp`, `PhysicsScene.hpp/.cpp`, `ScriptableEntity.hpp/.cpp` | Add CCD (`EMotionQuality::LinearCast`), `AllowedDOFs` locking, `CenterOfMassOffset`, velocity clamps, full Force/Torque/Impulse APIs (`AddForce*`, `AddTorque`, `AddImpulse*`, `GetPointVelocity`), and non-virtual `ScriptableEntity` helpers. |
| **M27-E1.2** | `C27-16` | `PluginSDK.hpp`, `PluginServices.cpp`, `Tests/` | Add `SDK::PhysicsServiceId = 4` (`PhysicsService` POD table, preserving `SDK::Version == 1`) with owner/thread/scene/finite validation; verify via live compiled plugin DLL test. |
| **M27-E2.1** | `C27-14` | `JointComponents.hpp`, `SceneJointBridge.*`, `Scene.cpp`, `SceneComponentCodecs.cpp`, `EntityInspector.cpp` | Implement `FixedJoint3D`, `HingeJoint3D`, `SliderJoint3D`, `DistanceJoint3D`, `ConeTwistJoint3D`, `SixDOFJoint3D` with `GroupFilterTable` (`CollideConnected`), pre-destroy safety, and codec/Prefab/Undo support. |
| **M27-E2.2** | `C27-14` | `SceneJointBridge.cpp`, `ScenePhysicsBridge.cpp` | Add `BreakForce`/`BreakTorque` post-step lambda monitoring publishing `"Physics.JointBroken"` on `SceneEventBus`, and verify safe constraint teardown across destroy/dormancy/stop transitions. |
| **M27-E3.1** | `C27-15` | `PhysicsScene.hpp/.cpp` | Implement `PhysicsQueryFilter` (`LayerMask`, `TriggerMode`, `MotionMask`, `IgnoreBodies`, `HitBackFaces`), `CastRayAll`, `CastRayAny`, `SphereCastAll`, `BoxCast*`, `CapsuleCast*`, `OverlapSphere/Box/Capsule`, `CollidePoint`, `ClosestPoint`. |
| **M27-E3.2** | `C27-15` | `ScenePhysicsQueries.hpp/.cpp`, `ScriptableEntity.hpp/.cpp`, `CameraDirector.cpp`, `SceneAnimationSystem.cpp` | Add `ScenePhysicsQueries` returning `SceneHitResult` (`Entity` + `SurfaceTagId`), unify `CollectHierarchyBodies`, expose query helpers on `ScriptableEntity`, and verify parallel read-only batch queries. |

### Wave 5 — Ragdoll, Audio, Determinism, Debug UX & Final Closure (`M27-F1.1`..`M27-F2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M27-F1.1** | `C27-17` | `Engine/Asset`, `Engine/Physics` (`PhysicsRagdoll.*`), `Engine/Scene` (`RagdollComponent`, `SceneRagdollBridge.*`, `SceneAnimationSystem.cpp`), `SceneAudioBridge.cpp` | Implement `AssetKind::PhysicsRagdoll`, `RagdollComponent` (`Disabled`/`KinematicHitboxes`/`FullRagdoll`/`ActiveRagdoll`), M19 two-gate integration, `SceneAudioBridge` CharacterController Doppler, and budgeted `CastRayAny` Audio Occlusion. |
| **M27-F1.2** | `C27-18`, `C27-21` | `PhysicsMath.hpp`, `PhysicsScene.hpp/.cpp`, `Scene.cpp`, `CMakeLists.txt` | Separate `ToJoltVec3`/`ToJoltRVec3`, add optional `KITE_PHYSICS_DOUBLE_PRECISION` & `KITE_PHYSICS_DETERMINISTIC` CMake options, implement `SaveState`/`RestoreState` (`StateRecorderImpl`), and enforce UUID-sorted tick ordering. |
| **M27-F2.1** | `C27-19`, `C27-20`, `C27-22` | `PhysicsDebugRenderer.*`, `RHIPhysicsDebugRenderer.*`, `PhysicsDrawSettings.hpp`, `SceneRenderer.cpp`, `EntityInspector.cpp`, `Editor/`, `CMakeLists.txt` | Remove 100k vertex truncation in `RHIPhysicsDebugRenderer`; scope `DebugRenderer::sInstance`; expand `PhysicsDrawSettings` + timed debug query draw + Profiler UI + collider viewport gizmos + "Fit to Mesh Bounds" + Project Physics Panel + Shipping `KITE_PHYSICS_ENABLE_DEBUG_TOOLS` flags. |
| **M27-F2.2** | `C27-01`..`C27-22` | `Tests/CMakeLists.txt`, `Tests/src/Test_Physics*.cpp`, `docs/reviews/` | Deliver all 5 `KitePhysics*Tests` suites + existing regression gates in Debug & Release (`0` architecture errors, determinism/fuzz/5k-body stress pass) and publish closure review in `docs/reviews/M27_CLOSURE_REPORT.md`. |

---

## 3. Granular Phase Checklists (`Phase 56.0`–`56.6`)

### Phase 56.0 — Single-Source Lifecycle & Allocator Hardening (`Wave 0`)
- [x] **M27-A0.1 (`C27-01`) — Single Body-Creation Path & Editor/Runtime Parity:** *(Verified Debug + Release builds & 11/11 CTest including `PhysicsParityAndLifecycleTests` + `KITE_ARCH_CHECK PASS`.)*
  - Move body reconstruction in [`SceneSerializer::Deserialize`](../../../Engine/Scene/src/SceneSerializer.cpp) *after* hierarchy resolution, `PropagateEntityState()`, and `UpdateWorldTransforms()`, calling `ScenePhysicsBridge::CreateBodyForEntity` + `OptimizeBroadPhase()` exclusively.
  - Remove inline `CreateBox/Sphere/...` calls in [`EntityInspector.cpp`](../../../Engine/UI/src/EntityInspector.cpp) and [`SceneHierarchyPanel.cpp`](../../../Engine/UI/src/SceneHierarchyPanel.cpp); call `ScenePhysicsBridge::CreateBodyForEntity`.
  - **Acceptance:** Loading a `.kitescene` containing a Trigger, Layer 5 body, Kinematic body, non-unit `GravityFactor`, Disabled entity, and nested Child `RigidBody3D` yields identical `PhysicsScene` Jolt properties across Editor Play (`Scene::Copy -> OnRuntimeStart`) and Standalone Runtime (`SceneSerializer::Deserialize -> OnRuntimeStart`).
- [x] **M27-A0.2 (`C27-02`) — Teardown, World-Space Restore & Unified Teleport:** *(Verified Debug + Release builds & 13/13 CTest including `PhysicsParityAndLifecycleTests` & `SharedRuntimePhasesUnitTests` + `KITE_ARCH_CHECK PASS`.)*
  - Fix [`Scene::OnRuntimeStop`](../../../Engine/Scene/src/Scene.cpp) to tear down all `RigidBody3D` bodies on `ps ? ps : m_RuntimePhysicsScene` (zero leftover Jolt bodies).
  - Fix [`ScenePhysicsBridge::RestoreBodies`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp) to compute world TRS via `scene.RecomputeWorldTransform(entity)`.
  - Implement `ScenePhysicsBridge::TeleportEntity` and route [`ScriptableEntity::TeleportLocal`](../../../Engine/Scene/src/ScriptableEntity.cpp) through it so `TransformComponent`, `RigidBody3D`, `CharacterControllerComponent`, and `SceneTransformHistory` update atomically.
  - **Acceptance:** 50 consecutive `OnRuntimeStart -> OnRuntimeStop` cycles leave `GetNumBodies() == 0`; teleporting dynamic/character entities during fixed simulation shows zero rubber-banding on the following tick.
- [x] **M27-A1.1 (`C27-01`, `C27-19`) — Project-Level `ProjectPhysicsSettings`:** *(Verified Debug + Release builds & 11/11 CTest including `ProjectStartupTests`, `BuildWorkflowTests`, and `PhysicsParityAndLifecycleTests` + `KITE_ARCH_CHECK PASS`.)*
  - Add `ProjectPhysicsSettings` to [`Project.hpp`](../../../Engine/Project/include/Kite/Project.hpp), serialize/deserialize in [`ProjectSerializer.cpp`](../../../Engine/Project/src/ProjectSerializer.cpp) with finite/range clamping, preserve in [`RuntimeBuild.cpp`](../../../Editor/src/RuntimeBuild.cpp), and initialize `PhysicsScene` + `SimulationDriver` from it in both [`EditorLayer.cpp`](../../../Editor/src/EditorLayer.cpp) and [`RuntimeLayer.cpp`](../../../Runtime/src/RuntimeLayer.cpp).
  - **Acceptance:** Round-tripping `.kiteproj` preserves all `PhysicsSettings`; custom gravity `{0, -3.0f, 0}` and `120 Hz` fixed timestep take effect identically in Editor Play and Standalone Runtime.
- [x] **M27-A2.1 (`C27-09`) — Fallback Allocator & `EPhysicsUpdateError` Capture:** *(Verified Debug + Release builds & 8/8 CTest each including `PhysicsParityAndLifecycleTests` & `M22ScaleScorecardTests` + `KITE_ARCH_CHECK PASS`.)*
  - Replace `JPH::TempAllocatorImpl` with `JPH::TempAllocatorImplWithMallocFallback` in [`PhysicsScene.cpp`](../../../Engine/Physics/src/PhysicsScene.cpp).
  - Capture `JPH::EPhysicsUpdateError` returned by `m_PhysicsSystem.Update(...)` into `PhysicsStepTelemetry` and emit a throttled diagnostic log identifying the breached pool (`MaxBodyPairs`, `MaxContactConstraints`, `ManifoldCacheFull`, `TempAllocator`).
  - **Acceptance:** Forcing an undersized `PhysicsSettings{ MaxBodyPairs = 4 }` records non-zero `LastUpdateErrorFlags` without asserting or crashing.

### Phase 56.1 — Simulation Correctness, Kinematic Sync, Character & Contacts (`Wave 1`)
- [x] **M27-B1.1 (`C27-03`) — Two-Way Kinematic Sync:**
  - Add `ScenePhysicsBridge::SyncKinematicBodies(SceneData&, PhysicsScene*, float fixedDt)` called at the end of `Scene::ExecuteFixedControlsPhase` before `ExecutePhysicsPhase`, invoking `MoveKinematic` only when world pose changes (or `SetPositionAndRotation` past teleport threshold).
  - Restrict `ScenePhysicsBridge::SynchronizeTransforms` exclusively to `BodyMotionType::Dynamic`; create Kinematic bodies directly as `JPH::EMotionType::Kinematic`.
  - **Acceptance:** A scripted Kinematic elevator carries both a resting Dynamic crate and a `CharacterController` upward/laterally without penetration or transform overwrite.
- [x] **M27-B1.2 (`C27-04`) — Complete Authoring Parity & Live Inspector Sync:**
  - Wire `LinearDamping`, `AngularDamping`, and `CollisionShape3D::Rotation` (via `JPH::RotatedTranslatedShape` so body origin equals entity world origin).
  - Apply consistent World Scale rules per shape type and fix `Plane` scale to honor `HalfExtent` + world scale.
  - Add `ScenePhysicsBridge::SyncBodyProperties` and `RebuildBodyForEntity`; update [`EntityInspector.cpp`](../../../Engine/UI/src/EntityInspector.cpp) so changing `MotionType` updates `ObjectLayer` (`Layers::Make(motionType != Static, layer)`) and editing shape/material/damping/gravity updates live Editor debug wireframes immediately.
  - **Acceptance:** Switching a body `Static -> Dynamic` in Inspector collides properly with static floors; offset + rotated colliders rotate around entity pivot without drift; `LinearDamping` measurably slows moving bodies.
- [x] **M27-B2.1 (`C27-06`) — `CharacterController` Physics & Movement Fix:**
  - Set `mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -m_Settings.Radius)` and `mEnhancedInternalEdgeRemoval = true` in [`CharacterController.cpp`](../../../Engine/Physics/src/CharacterController.cpp).
  - Restrict `Jump()` to ground/Coyote Time (`0.10s`) / `MaxAirJumps` (`0` default) + Jump Buffer (`0.10s`); preserve horizontal momentum & ground-platform velocity on takeoff; blend airborne input via `AirControl`; expose `AddImpulse(vec3)`.
  - **Acceptance:** Lateral cylinder/wall contact at torso height never reports `OnGround`; `Jump()` mid-air returns/does nothing by default; stepping off a moving kinematic platform preserves horizontal inertia.
- [x] **M27-B2.2 (`C27-06`) — `CharacterController` Resize, Thread-Safety & Attribution:**
  - Implement `SetCapsuleDimensions(halfHeight, radius, checkHeadroom = true)` with upward overlap/cast check (`CanStandUp()`).
  - Switch `CharacterContactListenerImpl::OnContactAdded` to `JPH::BodyLockRead`, pass 64-bit owner UUID cleanly to `PhysicsContactCollector::PushCharacterContact` (eliminating 16-bit synthetic `BodyID` hash collisions), and remove per-tick stack `TempAllocatorMalloc`.
  - **Acceptance:** Two characters with `EnableInnerBody = false` and colliding low-16-bit UUIDs dispatch contact events to their exact distinct Entities without misattribution; standing under a low ceiling keeps crouch height.
- [x] **M27-B3.1 (`C27-07`) — Contact Collector Telemetry, Trigger Persistence & Zero-Alloc Drain:**
  - Provide both `RelativeImpactSpeed` (m/s) and `NormalImpulse` (N·s via `JPH::EstimateCollisionResponse`) on `PhysicsContactEvent`.
  - Maintain `OnTriggerStay` delivery for active sensor pairs even when the dynamic body goes to sleep inside the trigger.
  - Reuse member scratch containers in `PhysicsContactCollector::DrainAndReconcile`.
  - **Acceptance:** A dynamic box resting until sleep inside a trigger continues firing `OnTriggerStay` every tick and fires `OnTriggerExit` immediately when destroyed or disabled.
- [x] **M27-B3.2 (`C27-07`) — Contact Filtering Hook, Exact Dedup & ABI-Safe Detail:**
  - Add `ContactValidateCallback` (`ValidateContact`) to `PhysicsScene` / `PhysicsContactCollector`.
  - Replace 64-bit XOR `dedupHash` in `ScenePhysicsBridge::DispatchContactEvents` with exact struct key `ContactDispatchKey`.
  - Expose non-virtual `ScriptableEntity::GetActiveCollisionDetail()` keeping `KITE_SCRIPT_ABI_VERSION == 5` and `sizeof(CollisionInfo)` unchanged.
  - **Acceptance:** A one-way platform filter passes bodies moving upward and blocks bodies landing downward; `static_assert` verifies `KITE_SCRIPT_ABI_VERSION == 5` and vtable parity.

### Phase 56.2 — Header Isolation, Unified Factory & `PhysicsMaterial` (`Wave 2`)
- [x] **M27-C1.1 (`C27-08`) — Jolt-Free Public Handles & Boundary Enforcement:**
  - Create `Engine/Physics/include/Kite/PhysicsHandles.hpp` (zero Jolt/enkiTS/glm) and `Engine/Physics/include/Kite/PhysicsJoltInterop.hpp`.
  - Migrate [`PhysicsComponents.hpp`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp) to `PhysicsHandles.hpp`; remove all `JPH::` usage from `Engine/UI` (`EntityInspector.cpp`).
  - Update [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) to forbid `Jolt/` includes in `UI`, `Scripts`, and `Runtime`.
  - **Acceptance:** `python scripts/check_architecture.py` passes with `0` violations; `EntityInspector.cpp` and `RuntimeLayer.cpp` compile with zero `<Jolt/*>` transitive inclusion from `PhysicsComponents.hpp`.
- [x] **M27-C1.2 (`C27-09`) — Unified `CreateBody(BodyDesc)`, `PhysicsShapeCache`, `BatchReadBodyPoses` & Pool Optimization:**
  - Consolidate shape/body creation into `PhysicsScene::CreateBody(const BodyDesc&)` backed by `PhysicsShapeCache`.
  - Add `PhysicsScene::BatchReadBodyPoses` using `GetBodyInterfaceNoLock()` (asserting owner thread and `!m_IsStepping`) and use it in `ScenePhysicsBridge::SynchronizeTransforms`.
  - Pre-allocate `JobSystemEnkiTS` record pool and remove per-task linear drain scans.
  - **Acceptance:** 1,000 identical boxes share 1 cached `JPH::ShapeRefC` (`CacheHits == 999`); `SynchronizeTransforms` executes zero per-body `BodyLockRead` calls.
- [x] **M27-C2.1 (`C27-10`) — `KiteJoltMaterial`, Combine Modes & `SurfaceTagRegistry`:**
  - Implement `KiteJoltMaterial : public JPH::PhysicsMaterial`, `SurfaceTagRegistry`, canonical `.kiteasset` `AssetKind::PhysicsMaterial` parsing, and `ContactListener` combine-mode calculation (`Max > Multiply > Min > Average`).
  - **Acceptance:** Two colliding shapes with `FrictionCombine::Min` vs `Max` use exact expected combined friction/restitution during solver step.
- [x] **M27-C2.2 (`C27-10`) — Component, Terrain & Hit Surface Integration:**
  - Wire `PhysicsMaterialAsset` / `PhysicsMaterialPath` onto `CollisionShape3D` and [`TerrainCollider`](../../../Plugins/Terrain/Runtime/src/TerrainCollider.cpp) (passing entity layer + splatmap `PhysicsMaterialList`).
  - Implement `RigidBody3D::AutoMassFromDensity` using Jolt `GetMassProperties()`; surface `SurfaceTagId` on `RayCastHit`, `ShapeCastHit`, `SceneHitResult`, and `CollisionDetail`.
  - **Acceptance:** Terrain raycast across 2 splatmap layers returns distinct `SurfaceTagId`s; toggling `AutoMassFromDensity` updates body mass proportionally to volume × density.

### Phase 56.3 — Shapes, Compound Colliders & Cooker (`Wave 3`)
- [x] **M27-D1.1 (`C27-11`) — `Capsule`, `ConvexHull` & Static `Mesh` Colliders:**
  - Support `CollisionShapeType::Capsule` (X/Y/Z axis), `ConvexHull`, and `Mesh` (from `MeshSourceData` via `MeshResourceResolver` or `CookedShapePath`), rejecting Dynamic/Kinematic `Mesh` shapes cleanly.
  - Update `SceneComponentCodecs.cpp`, `PrefabComposer.cpp`, `SceneTransactionHistory.cpp`, and `EntityInspector.cpp`.
  - **Acceptance:** Static `Mesh` stops dynamic spheres accurately; Dynamic `ConvexHull` tumbles accurately; Dynamic `Mesh` logs error and fails safely.
- [x] **M27-D1.2 (`C27-11`) — Child & Explicit `CompoundCollider3D` Shapes:**
  - Aggregate child `CollisionShape3D` subtrees (stopping at child `RigidBody3D`) into `JPH::StaticCompoundShape`; support explicit `CompoundCollider3D` (`Static`/`Mutable`) with per-subshape offset, rotation, trigger flag, and material.
  - Trigger compound rebuild when children/shapes are added, removed, or reparented (`OnEntityHierarchyChanged`).
  - **Acceptance:** An L-shaped compound dynamic body tips over accurately based on asymmetric mass distribution and fires subshape-accurate `SurfaceTagId` hits.
- [x] **M27-D2.1 (`C27-12`) — Offline `PhysicsShapeCooker` (`KTDC` `PHYS`):**
  - Allow `Cooker -> Kite::Physics` in `Engine/Cooker/CMakeLists.txt` and `scripts/architecture_rules.json` (CPU-only, zero GPU/ImGui).
  - Cook static `Mesh` and dynamic `ConvexHull` shapes into `KTDC` `PHYS` (`META` + `SHAP` binary blobs via `JPH::Shape::SaveBinaryState`) and wire `PhysicsScene::RestoreCookedShape` (`sRestoreFromBinaryState`) at Runtime.
  - **Acceptance:** `PhysicsShapeCooker` produces deterministic `KTDC` `PHYS` payloads; corrupt/version-mismatched blobs fall back cleanly in Editor and fail safely in strict packaged mode.
- [x] **M27-D3.1 (`C27-12`) — `CookGraphBuilder`, `DerivedCacheStore` & `KTPK` v2 Physics Wiring:**
  - Track `CollisionShape3D` / `PhysicsMaterial` / `PhysicsRagdoll` asset edges in `CookGraphBuilder.cpp`, prune `EditorOnly` colliders, cache cooked shapes under SHA-256 `DerivedProductKey` in `DerivedCacheStore`, record `CookManifest` mappings, and pack `.kitephys` blobs into `KTPK` v2.
  - **Acceptance:** Packaged Runtime loads cooked `.kitephys` shapes directly from `Data.kitepak` without rebuilding BVH; incremental re-cook hits cache cleanly.
- [x] **M27-D3.2 (`C27-12`) — `AssetLinter` Physics Validation (`P001`–`P005`):**
  - Add rules `P001`–`P005` into [`AssetLinter.cpp`](../../../Engine/Cooker/src/AssetLinter.cpp) and verify `KiteCooker` JSON v1 diagnostics + exit codes and Editor preflight integration.
  - **Acceptance:** Invalid scene containing Dynamic `MeshShape` triggers `P001` Error and non-zero `KiteCooker` exit code.

### Phase 56.4 — Mechanics, Joints, Spatial Queries & Plugin SDK (`Wave 4`)
- [x] **M27-E1.1 (`C27-13`, `C27-16`) — CCD, `AllowedDOFs` & Full Force/Torque/Impulse APIs:**
  - Add `CollisionDetectionMode::LinearCast` (CCD), `AllowedDOFs` bitmask, `CenterOfMassOffset`, `MaxLinearVelocity`/`MaxAngularVelocity` to `BodyDesc` + `RigidBody3D` + codecs + Inspector.
  - Implement `AddForce*`, `AddTorque`, `AddLinearImpulse`, `AddImpulseAtPosition`, `AddAngularImpulse`, queued dormancy-safe variants, `GetPointVelocity`, and non-virtual `ScriptableEntity` helpers.
  - **Acceptance:** A high-speed small sphere (`200 m/s`) with `LinearCast` stops against a `0.05 m` thin wall instead of tunneling; `AllowedDOFs` locks Y/Z rotation cleanly.
- [x] **M27-E1.2 (`C27-16`) — Plugin SDK `SDK::PhysicsServiceId = 4`:**
  - Define `SDK::PhysicsService` POD table and `PhysicsStatus` in [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp) (`SDK::Version == 1` preserved); implement and register in [`PluginServices.cpp`](../../../Engine/PluginServices/src/PluginServices.cpp).
  - **Acceptance:** Real compiled plugin DLL exercises `AddImpulse`, `MoveKinematic`, `CastRay`, and `OverlapSphere` via `PhysicsService` with full thread/scene/stale validation.
- [x] **M27-E2.1 (`C27-14`) — ECS Joint Components & `SceneJointBridge`:**
  - Create `Engine/Scene/include/Kite/JointComponents.hpp` (`Fixed`, `Hinge`, `Slider`, `Distance`, `ConeTwist`, `SixDOF`), `SceneJointBridge`, Level-0/3 `SceneComponentCodec`, Undo/Redo, and Inspector panels.
  - Enforce `CollideConnected` via `GroupFilterTable`.
  - **Acceptance:** Door (`HingeJoint3D` with limits/motor), piston (`SliderJoint3D`), and spring (`DistanceJoint3D`) simulate stably across Editor Play, Runtime, Prefab Variants, and Scene Copy.
- [x] **M27-E2.2 (`C27-14`) — Joint Breakage & Safe Endpoint Teardown:**
  - Evaluate post-step constraint lambdas in `SceneJointBridge` and break + remove constraints exceeding `BreakForce` / `BreakTorque`, emitting `"Physics.JointBroken"` via `SceneEventBus`.
  - Ensure `SceneJointBridge` detaches constraints before entity destroy, disable, dormancy detachment, or `OnRuntimeStop`.
  - **Acceptance:** Excessive impulse breaks a `FixedJoint3D` and delivers `"Physics.JointBroken"` to subscribers; destroying either connected body mid-step never crashes Jolt.
- [x] **M27-E3.1 (`C27-15`) — Extended `PhysicsScene` Spatial Queries:**
  - Implement `PhysicsQueryFilter` + `CastRayAll`, `CastRayAny`, `SphereCastAll`, `BoxCast`, `BoxCastAll`, `CapsuleCast`, `CapsuleCastAll`, `OverlapSphere`, `OverlapBox`, `OverlapCapsule`, `CollidePoint`, `ClosestPoint`.
  - **Acceptance:** Each query accurately honors `LayerMask`, `QueryTriggerMode::Ignore/Include/TriggersOnly`, `MotionTypeMask`, and `IgnoreBodies`.
- [x] **M27-E3.2 (`C27-15`) — `ScenePhysicsQueries` & Consumer Unification:**
  - Implement `ScenePhysicsQueries` (`SceneHitResult` with `Entity` + `SurfaceTagId`, `CollectHierarchyBodies`), expose non-virtual query wrappers on `ScriptableEntity`, and deduplicate ignored-body collection in `CameraDirector.cpp` & `SceneAnimationSystem.cpp`.
  - **Acceptance:** Parallel read-only `JobSystem::ParallelFor` raycast batch across 1,000 rays matches single-threaded results deterministically.

### Phase 56.5 — Ragdoll, Audio, Double Precision & Determinism (`Wave 5`)
- [x] **M27-F1.1 (`C27-17`) — Skeletal Ragdoll (`JPH::Ragdoll`) & Audio Integration:**
  - Add `AssetKind::PhysicsRagdoll`, `RagdollComponent`, and `SceneRagdollBridge` supporting `KinematicHitboxes`, `FullRagdoll`, and `ActiveRagdoll` (wired into M19's `PreparePrePhysicsTargetPoses` & `PostStepSync`).
  - Fix [`SceneAudioBridge.cpp`](../../../Engine/Scene/src/SceneAudioBridge.cpp) Doppler for `CharacterControllerComponent` and add budgeted `CastRayAny` Audio Occlusion.
  - **Acceptance:** Animated character transitions cleanly between `KinematicHitboxes` (accurate limb raycasts), `ActiveRagdoll`, and `FullRagdoll` without `NaN` bone matrices or `Runtime` crashes; audio listener picks up character velocity.
- [x] **M27-F1.2 (`C27-18`, `C27-21`) — `RVec3` Precision & `StateRecorder` Determinism:**
  - Separate `ToJoltVec3` vs `ToJoltRVec3` in [`PhysicsMath.hpp`](../../../Engine/Physics/include/Kite/PhysicsMath.hpp), wire CMake options `KITE_PHYSICS_DOUBLE_PRECISION` and `KITE_PHYSICS_DETERMINISTIC`, add `PhysicsScene::SaveState`/`RestoreState`, and enforce UUID-sorted fixed-tick processing.
  - **Acceptance:** Two independent 240-tick simulation runs and a `SaveState(t=120) -> Step(120) -> RestoreState(t=120) -> Step(120)` sequence produce bit-identical body poses and velocities; optional `KITE_PHYSICS_DOUBLE_PRECISION=ON` build compiles cleanly.

### Phase 56.6 — Debug Visualization, Tooling, Shipping Hygiene & Final Acceptance (`Wave 5`)
- [x] **M27-F2.1 (`C27-19`, `C27-20`, `C27-22`) — Debug Rendering, Editor UX & Shipping Build Flags:**
  - Remove the silent 100k vertex drop in [`RHIPhysicsDebugRenderer.cpp`](../../../Engine/PhysicsDebug/src/RHIPhysicsDebugRenderer.cpp) via multi-chunk flushing / dynamic growth; eliminate global `JPH::DebugRenderer::sInstance` overwrite races across viewports.
  - Expand [`PhysicsDrawSettings.hpp`](../../../Engine/Core/include/Kite/PhysicsDrawSettings.hpp) + timed debug query visualization; add Viewport Collider Resize Gizmos, "Fit Collider to Mesh Bounds", Project Physics Settings UI, and Physics Profiler telemetry panel.
  - Add `KITE_PHYSICS_ENABLE_DEBUG_TOOLS` in root [`CMakeLists.txt`](../../../CMakeLists.txt) to disable Jolt `DEBUG_RENDERER`, `PROFILER`, and `ENABLE_OBJECT_STREAM` in Shipping (`KITE_BUILD_EDITOR=OFF KITE_BUILD_TESTS=OFF`).
  - **Acceptance:** Terrain wireframe > 100k vertices renders completely without clipping in `RHIPhysicsDebugRenderer`; Shipping configure compiles cleanly with `DEBUG_RENDERER` disabled.
- [x] **M27-F2.2 (`C27-01`..`C27-22`) — Dedicated `KitePhysics*Tests` Suites & Closure:** *(Verified Debug & Release 56/56 CTest including all 5 canonical `Physics*Tests` suites + `PhysicsCharactersVehiclesAndRagdollTests` + `PhysicsCookerUnitTests`, `check_architecture.py` PASS, `f64` determinism/soak PASS, and `verify_runtime_export.py` 5/5 PASS; closure archived in [`M27_CLOSURE_REPORT.md`](../../reviews/M27_CLOSURE_REPORT.md).)*
  - Add the 5 headless CPU test targets under `Tests/` (`Test_PhysicsParityAndLifecycle.cpp`, `Test_PhysicsSimulationCorrectness.cpp`, `Test_PhysicsShapesAndMaterials.cpp`, `Test_PhysicsJointsAndQueries.cpp`, `Test_PhysicsStressAndDeterminism.cpp`) and register in `Tests/CMakeLists.txt`.
  - Run all Debug & Release CTest gates + `check_architecture.py` + `verify_runtime_export.py` under watchdog; archive results in `docs/reviews/M27_CLOSURE_REPORT.md`.
  - **Acceptance:** 100% pass across all 5 physics suites (including 5,000-body stress soak and fuzz input tests) and all existing regression suites in both Debug and Release.

---

## 4. Canonical Requirement Traceability Matrix (`C27-01`..`C27-22`)

| Req ID | Requirement Summary | Owning Checkpoints | Architecture Section | Verification Suite | Status |
|---|---|---|---|---|---|
| `C27-01` | Single body-creation source (`ScenePhysicsBridge`), post-hierarchy `SceneSerializer`, `ProjectPhysicsSettings`, Editor/Runtime parity | `M27-A0.1`, `M27-A1.1` | §1.1, §4.2, §4.7 | `Test_PhysicsParityAndLifecycle` | Verified |
| `C27-02` | `Scene::OnRuntimeStop` full teardown, world-space `RestoreBodies`, unified `TeleportEntity` | `M27-A0.2` | §4.7 | `Test_PhysicsParityAndLifecycle` | Verified |
| `C27-03` | Two-way Kinematic sync (`MoveKinematic` pre-physics, Dynamic-only `SynchronizeTransforms`) | `M27-B1.1` | §3.1, §4.7 | `Test_PhysicsSimulationCorrectness` | Verified |
| `C27-04` | Damping, `CollisionShape3D::Rotation` (`RotatedTranslatedShape`), consistent World Scale, Live Inspector & `ObjectLayer` sync | `M27-B1.2` | §4.3, §4.7 | `Test_PhysicsSimulationCorrectness` | Verified |
| `C27-05` | Authoring round-trip across Scene YAML, Prefabs, Nested Variants, Undo/Redo, and `Scene::Copy` | `M27-A0.1`, `M27-B1.2`, `M27-D1.1`, `M27-E2.1` | §3.2 | `SceneCodecUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests` | Verified |
| `C27-06` | `CharacterController` (`mSupportingVolume = -Radius`, no mid-air jump, Coyote/Buffer, air momentum, crouch check, safe attribution) | `M27-B2.1`, `M27-B2.2` | §4.8 | `Test_PhysicsSimulationCorrectness` | Verified |
| `C27-07` | `PhysicsContactCollector` (`NormalImpulse` vs `RelativeImpactSpeed`, sleeping `TriggerStay`, zero-alloc drain, `ValidateContact`, exact dedup) | `M27-B3.1`, `M27-B3.2` | §4.9 | `Test_PhysicsSimulationCorrectness` | Verified |
| `C27-08` | Jolt-free `PhysicsHandles.hpp` & `architecture_rules.json` `Jolt/` include bans in `UI`/`Scripts`/`Runtime` | `M27-C1.1` | §2.1, §2.2, §4.1 | `ArchitectureBoundaryChecks` | Verified |
| `C27-09` | Unified `CreateBody(BodyDesc)`, `PhysicsShapeCache`, single-lock/NoLock `BatchReadBodyPoses`, `TempAllocatorImplWithMallocFallback`, `EPhysicsUpdateError`, enkiTS pool optimization | `M27-A2.1`, `M27-C1.2` | §4.3, §4.7, §4.14 | `Test_PhysicsStressAndDeterminism`, `ArchitectureStressTests` | Verified |
| `C27-10` | `KiteJoltMaterial`, `PhysicsCombineMode`, `AutoMassFromDensity`, `TerrainCollider` splatmap materials, `SurfaceTagId` propagation | `M27-C2.1`, `M27-C2.2` | §4.6 | `Test_PhysicsShapesAndMaterials`, `TerrainPluginTests` | Verified |
| `C27-11` | `Capsule`, `ConvexHull`, static `MeshShape`, child + explicit `CompoundCollider3D` | `M27-D1.1`, `M27-D1.2` | §4.3, §4.4 | `Test_PhysicsShapesAndMaterials` | Verified |
| `C27-12` | Offline `PhysicsShapeCooker` (`KTDC` `PHYS`), `DerivedCacheStore` + `KTPK` v2 restore, `AssetLinter` `P001`–`P005` | `M27-D2.1`, `M27-D3.1`, `M27-D3.2` | §4.5 | `Test_PhysicsShapesAndMaterials`, `KiteCookerLintTests` | Verified |
| `C27-13` | CCD (`LinearCast`), `AllowedDOFs`, `CenterOfMassOffset`, velocity clamps, `AllowSleeping` persistence | `M27-E1.1` | §4.3 | `Test_PhysicsSimulationCorrectness` | Verified |
| `C27-14` | ECS Joints (`Fixed`, `Hinge`, `Slider`, `Distance`, `ConeTwist`, `SixDOF`), `CollideConnected`, `BreakForce`/`BreakTorque`, pre-destroy safety | `M27-E2.1`, `M27-E2.2` | §4.10 | `Test_PhysicsJointsAndQueries` | Verified |
| `C27-15` | Full Spatial Queries (`CastRayAll/Any`, `Box/Capsule/SphereCast*`, `Overlap*`, `CollidePoint`, `ClosestPoint`, `ScenePhysicsQueries`, parallel batch queries) | `M27-E3.1`, `M27-E3.2` | §4.11 | `Test_PhysicsJointsAndQueries`, `CameraDirectorUnitTests` | Verified |
| `C27-16` | Complete Force/Torque/Impulse APIs, ABI v5 `ScriptableEntity` helpers, `SDK::PhysicsServiceId = 4` (`SDK::Version == 1`) | `M27-E1.1`, `M27-E1.2` | §2.3, §4.12 | `Test_PhysicsJointsAndQueries`, `PluginServicesTests` | Verified |
| `C27-17` | `JPH::Ragdoll` (`KinematicHitboxes`/`Full`/`Active`) + M19 two-gate integration, Audio Doppler & occlusion | `M27-F1.1` | §4.13 | `Test_PhysicsShapesAndMaterials`, `AnimationUnitTests` | Verified |
| `C27-18` | `ToJoltVec3`/`ToJoltRVec3` split & optional `KITE_PHYSICS_DOUBLE_PRECISION` CMake support | `M27-F1.2` | §4.13 | `Test_PhysicsStressAndDeterminism` | Verified |
| `C27-19` | `PhysicsStepTelemetry`, Project Physics UI, Collider Viewport Gizmos & "Fit to Mesh Bounds" | `M27-A1.1`, `M27-F2.1` | §4.2, §4.14 | `Test_PhysicsParityAndLifecycle` | Verified |
| `C27-20` | Chunked/dynamic `RHIPhysicsDebugRenderer` (>100k verts), multi-viewport `DebugRenderer::sInstance` safety, expanded `PhysicsDrawSettings` & timed query draw | `M27-F2.1` | §4.14 | `Test_PhysicsParityAndLifecycle` | Verified |
| `C27-21` | `KITE_PHYSICS_DETERMINISTIC`, UUID-sorted deterministic ticks, `SaveState`/`RestoreState`, fuzz resilience & 5,000-body stress soak | `M27-F1.2`, `M27-F2.2` | §4.13 | `Test_PhysicsStressAndDeterminism` | Verified |
| `C27-22` | Shipping CMake Jolt flags (`KITE_PHYSICS_ENABLE_DEBUG_TOOLS=OFF` when Shipping Runtime) | `M27-F2.1`, `M27-F2.2` | §4.14 | `verify_runtime_export.py` | Verified |

---

## 5. Verification Matrix, Watchdog Commands & AI Implementer Handoff Protocol

### 5.1 Dedicated `KitePhysics*Tests` Suites (Headless CPU, CTest-Registered)

All 5 suites below MUST be registered in `Tests/CMakeLists.txt` (both as individual executables `KitePhysics*Tests` and as CTest entries `Physics*Tests`) and run headlessly with zero GPU/window requirements in both `Debug` and `Release`:

1. **`PhysicsParityAndLifecycleTests` (`KitePhysicsParityAndLifecycleTests` / `Tests/src/Test_PhysicsParityAndLifecycle.cpp`):**
   - Author a canonical fixture `.kitescene` containing Trigger, Layer 5 collider, Kinematic platform, `GravityFactor = 0.25`, Disabled entity, and nested Child `RigidBody3D`; execute via both Editor Play (`Scene::Copy -> OnRuntimeStart`) and Standalone Runtime (`SceneSerializer::Deserialize -> OnRuntimeStart`) and assert identical Jolt body count, layers, motion types, sensors, world transforms, and UUIDs.
   - Verify 50x `OnRuntimeStart -> OnRuntimeStop` leak check, `RestoreBodies` on child entities, `TeleportEntity` continuity, `Undo/Redo`, `Prefab` override/revert, and `ProjectPhysicsSettings` round-trip.
2. **`PhysicsSimulationCorrectnessTests` (`KitePhysicsSimulationCorrectnessTests` / `Tests/src/Test_PhysicsSimulationCorrectness.cpp`):**
   - Verify `MoveKinematic` platform friction dragging dynamic crate + character; verify `Dynamic`-only `SynchronizeTransforms`; verify `LinearDamping`/`AngularDamping`; verify `CollisionShape3D::Rotation` pivot accuracy and world scale consistency.
   - Verify `Static <-> Dynamic` layer updates; verify CCD (`LinearCast`) stops high-velocity projectile against `0.05 m` thin wall; verify `AllowedDOFs` axis locking; verify `CharacterController` (`mSupportingVolume`, no mid-air jump, Coyote/Jump Buffer, air momentum, `SetCapsuleDimensions` headroom block, distinct attribution for disabled-inner-body characters).
   - Verify `PhysicsContactCollector` (`NormalImpulse` vs `RelativeImpactSpeed`, sleeping body `OnTriggerStay`, synthetic `Exit` on destroy, one-way platform `ValidateContact`).
3. **`PhysicsShapesAndMaterialsTests` (`KitePhysicsShapesAndMaterialsTests` / `Tests/src/Test_PhysicsShapesAndMaterials.cpp`):**
   - Verify `Capsule`, `ConvexHull`, static `MeshShape`, dynamic `MeshShape` rejection, child + explicit `CompoundCollider3D`.
   - Verify `KTDC` `PHYS` cook -> `DerivedCacheStore`/`KTPK` -> `sRestoreFromBinaryState` round-trip + corrupt-blob fallback + `AssetLinter` `P001`–`P005`.
   - Verify `PhysicsMaterial` combine modes (`Average/Min/Max/Multiply`), `AutoMassFromDensity`, `TerrainCollider` splatmap `SurfaceTagId`, and `RagdollComponent` (`KinematicHitboxes` / `FullRagdoll` / `ActiveRagdoll`) transitions without `NaN` bones.
4. **`PhysicsJointsAndQueriesTests` (`KitePhysicsJointsAndQueriesTests` / `Tests/src/Test_PhysicsJointsAndQueries.cpp`):**
   - Verify `Fixed`, `Hinge` (limits + motor), `Slider`, `Distance` (spring), `ConeTwist`, and `SixDOF` joints; verify `CollideConnected == false`; verify `BreakForce` / `BreakTorque` publishing `"Physics.JointBroken"` on `SceneEventBus`; verify safe teardown when connected entity is destroyed mid-step.
   - Verify `CastRayAll`, `CastRayAny`, `Box/Capsule/SphereCast*`, `Overlap*`, `CollidePoint`, `ClosestPoint`, `ScenePhysicsQueries` `IgnoreHierarchy`, parallel `JobSystem::ParallelFor` read-only query determinism, `ScriptableEntity` helpers (ABI v5 `static_assert`), and live `SDK::PhysicsServiceId = 4` plugin DLL calls.
5. **`PhysicsStressAndDeterminismTests` (`KitePhysicsStressAndDeterminismTests` / `Tests/src/Test_PhysicsStressAndDeterminism.cpp`):**
   - Verify 240-tick bit-identical simulation across dual runs and `SaveState(t=120) -> RestoreState(t=120) -> Step(120)` snapshot replay.
   - Fuzz inputs (`NaN`, `Inf`, negative mass/extent, zero-dt, degenerate mesh triangles, undersized `MaxBodyPairs`) and assert zero crashes plus proper `EPhysicsUpdateError` telemetry.
   - Run 5,000-body dynamic/sleeping/waking stress soak across `JobSystemEnkiTS` checking `TempAllocatorImplWithMallocFallback`, `PhysicsShapeCache` hit rate, and zero live-task leaks on shutdown.

### 5.2 Mandatory Watchdog Verification Commands (Debug & Release)

Run these commands after completing any released wave/checkpoint (adapting `-j` / `--preset` to the configured build directory; omit not-yet-created `KitePhysics*Tests` targets when verifying partial early waves if split per checkpoint):

```powershell
# 1. Configure & Build Debug + Release (with 120s inactivity watchdog)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KitePhysicsParityAndLifecycleTests KitePhysicsSimulationCorrectnessTests KitePhysicsShapesAndMaterialsTests KitePhysicsJointsAndQueriesTests KitePhysicsStressAndDeterminismTests KiteArchitectureStressTests KiteCookerLintTests KiteSceneCodecUnitTests KitePrefabUnitTests KitePrefabVariantUnitTests KiteSceneUndoUnitTests KiteSharedRuntimePhasesUnitTests KiteActorGameplayTests KiteCameraDirectorTests KiteAnimationCoreTests KiteAnimationUnitTests KiteVFXCoreTests KiteVFXUnitTests KiteM22ScaleScorecardTests KitePluginServicesTests KiteTerrainPluginTests KiteVehiclePhysicsTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KitePhysicsParityAndLifecycleTests KitePhysicsSimulationCorrectnessTests KitePhysicsShapesAndMaterialsTests KitePhysicsJointsAndQueriesTests KitePhysicsStressAndDeterminismTests KiteArchitectureStressTests KiteCookerLintTests KiteSceneCodecUnitTests KitePrefabUnitTests KitePrefabVariantUnitTests KiteSceneUndoUnitTests KiteSharedRuntimePhasesUnitTests KiteActorGameplayTests KiteCameraDirectorTests KiteAnimationCoreTests KiteAnimationUnitTests KiteVFXCoreTests KiteVFXUnitTests KiteM22ScaleScorecardTests KitePluginServicesTests KiteTerrainPluginTests KiteVehiclePhysicsTests

# 2. Architecture Boundary Check (must pass with 0 violations)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py

# 3. Physics + Core Regression Gates (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "Physics.*|ArchitectureBoundaryChecks|ArchitectureStressTests|KiteCookerLintTests|SceneCodecUnitTests|PrefabUnitTests|PrefabVariantUnitTests|SceneUndoUnitTests|SharedRuntimePhasesUnitTests|ActorGameplayUnitTests|CameraDirectorUnitTests|AnimationCoreTests|AnimationUnitTests|VFXCoreTests|VFXUnitTests|M22ScaleScorecardTests|PluginServicesTests|TerrainPluginTests|VehiclePhysicsTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "Physics.*|ArchitectureBoundaryChecks|ArchitectureStressTests|KiteCookerLintTests|SceneCodecUnitTests|PrefabUnitTests|PrefabVariantUnitTests|SceneUndoUnitTests|SharedRuntimePhasesUnitTests|ActorGameplayUnitTests|CameraDirectorUnitTests|AnimationCoreTests|AnimationUnitTests|VFXCoreTests|VFXUnitTests|M22ScaleScorecardTests|PluginServicesTests|TerrainPluginTests|VehiclePhysicsTests"

# 4. Shipping Runtime Export Gate (when Wave 3+ or Wave 5 touches Cooker / CMake flags)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py
```

### 5.3 AI Implementer Handoff Protocol

Any AI implementer assigned a Milestone 27 Wave, Batch, or Checkpoint MUST follow these rules strictly:

1. **Read Before Writing:** Read [`ARCHITECTURE.md`](ARCHITECTURE.md), this `PLAN.md`, [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md), and [`CODEX_GEMINI_EXCHANGE.json`](../../agents/CODEX_GEMINI_EXCHANGE.json) before modifying source files.
2. **Scope Discipline:** Implement **only** the explicitly released checkpoint(s)/wave. Do not pull forward later waves or alter unrelated in-progress work in the working tree.
3. **Preserve ABIs & Layering:** Maintain `KITE_SCRIPT_ABI_VERSION == 5` and `SDK::Version == 1` (`RuntimeServices`/`EditorServices` untouched). Never introduce `<Jolt/*>` into `UI`, `Scripts`, `Runtime`, or `SceneData`, and verify with `check_architecture.py`.
4. **Watchdog & Evidence Integrity:** Run every build, test, and soak through `scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` in both `Debug` and `Release`. Never mark a checkbox `- [x]` or report a test as passed unless actually compiled and observed passing after the final edit; report unavailable GPU/Editor visual runs honestly as `NOT RUN`.
5. **Coherent Commits & Handoff Notes:** Stage explicitly (`git add <files>` — never `git add -A`), commit coherently per batch/checkpoint, update checkboxes and brief evidence notes in this `PLAN.md`, and archive final wave verification in `docs/reviews/`.
