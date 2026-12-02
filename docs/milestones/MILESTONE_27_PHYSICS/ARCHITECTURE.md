# Milestone 27 — Physics Architecture, Production Hardening & Full 3D Simulation Architecture

**Status:** Proposed (`Phase 56.0`–`56.6` — `6` Release Waves / `16` Batches / `29` Atomic Checkpoints `M27-A0.1`..`M27-F2.2`, covering `22` Canonical Requirements `C27-01`..`C27-22`).  
**Baseline:** Post-M22/M23 `main` — Jolt Physics v5.2.0 (`ThirdParty/JoltPhysics`), EnTT ECS, unified `enkiTS` scheduler with reserved `TASK_PRIORITY_HIGH` physics lane (`JobSystem` / `JobSystemEnkiTS`), M17 64-layer Jolt + `EntityStateComponent` + owner-scoped `SceneEventBus` + `KITE_SCRIPT_ABI_VERSION == 5`, M19 two-gate `SceneAnimationSystem` (`PreparePrePhysicsTargetPoses` + `PrePhysics` Active Ragdoll seam + Foot IK), M20 VFX query budgets, M21 unified `SceneComponentCodec` + `SectionedBinaryContainer` (`KTDC` v3) + `DerivedCacheStore` + `KTPK` v2 + `Engine/Cooker`, and M22 `BodyEntityIndex` + dormancy detachment + `SceneTransformHistory` + `SDK::Version == 1`.  
**Handoffs:** Supplies clean collider extraction, cooked shapes, and `SurfaceTagId` data to [M30 Navigation](../MILESTONE_30_NAVIGATION/ARCHITECTURE.md), structured telemetry & multi-viewport debug draw to [M25 Visual Diagnostics](../MILESTONE_25_VISUAL_DIAGNOSTICS/ARCHITECTURE.md) & [M26 Performance Rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/ARCHITECTURE.md), and ABI-stable `SDK::PhysicsServiceId = 4` to `Plugins/Terrain`, `Plugins/Vehicle`, and gameplay plugins.  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Policy & Verified Baseline Defect Inventory

Milestone 27 transforms KiteEngine's Physics subsystem from an initial Jolt prototype into a **zero-divergence, header-isolated, production-grade 3D physics architecture**. All work follows a single-source-of-truth contract across Editor, Scene Serialization, Prefabs, Undo/Redo, Cooker, and Standalone Runtime—removing all legacy inline Jolt body-creation duplicates without keeping buggy compatibility shims.

### 1.1 Verified Baseline Defects (Source-Grounded Audit)

An autonomous implementer MUST understand and eliminate all **12 verified baseline defects**:

1. **Four Divergent Body-Creation Paths & Editor-Play vs. Standalone-Runtime Parity Bug (`C27-01`):**
   - [`ScenePhysicsBridge::CreateBodyForEntity`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L177-L310) populates `UserData` (`IDComponent::ID`), `LayerIndex`, `IsSensor` (`IsTrigger`), `StartInSimulation`, `GravityFactor`, `Kinematic`, and hierarchy-resolved world transforms.
   - However, three other call sites create Jolt bodies inline using legacy overloads:
     - [`SceneSerializer::Deserialize`](../../../Engine/Scene/src/SceneSerializer.cpp#L486-L563) omits `UserData`, `LayerIndex`, `IsTrigger`, `GravityFactor`, `StartInSimulation`, coerces `Kinematic` into `Static`, and runs *before* hierarchy resolution (`L565+`).
     - [`EntityInspector`](../../../Engine/UI/src/EntityInspector.cpp#L3963-L4006) omits `LayerIndex`, `IsTrigger`, `GravityFactor`, `Mass`, `UserData`, and sets `isDynamic = (ShapeType != Plane)` regardless of `RigidBody3D::MotionType`.
     - [`SceneHierarchyPanel`](../../../Engine/UI/src/SceneHierarchyPanel.cpp#L202-L279) uses raw `BoxBodyProps`/`SphereBodyProps` without `ScenePhysicsBridge` registration or `UserData`.
   - **Runtime Failure Mode:** [`RuntimeLayer::LoadProjectAndStartScene`](../../../Runtime/src/RuntimeLayer.cpp#L191-L279) calls `SceneSerializer::Deserialize(..., m_PhysicsScene.get())` first, populating stripped `RuntimeBodyID`s; when `Scene::OnRuntimeStart` later runs `CreateBodyForEntity`, the guard `if (!rb.RuntimeBodyID.IsInvalid() && physicsScene->IsBodyAlive(rb.RuntimeBodyID)) return;` short-circuits. Meanwhile, Editor Play (`EditorLayer`) clones via `Scene::Copy` (clearing `RuntimeBodyID`), causing **Triggers, Collision Layers, Kinematic bodies, GravityFactor, Child RigidBodies, and Contact UUID attribution to work in Editor Play but break in Standalone Runtime**.

2. **Kinematic `RigidBody3D` Sync Inversion (`C27-03`):**
   - No pre-physics ECS-to-Jolt `MoveKinematic` synchronization exists.
   - [`ScenePhysicsBridge::SynchronizeTransforms`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L81-L118) checks `body->MotionType != BodyMotionType::Static`, overwriting `Kinematic` ECS `TransformComponent` poses with stale Jolt transforms.
   - `CreateBodyForEntity` creates `Kinematic` bodies as `Dynamic` first and mutates them afterward via `SetMotionType`.

3. **Unwired Authoring Fields & Inconsistent Scale Semantics (`C27-04`):**
   - `RigidBody3D::LinearDamping` and `RigidBody3D::AngularDamping` ([`PhysicsComponents.hpp`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp#L70-L71)) are serialized and editable in UI but never passed to `JPH::BodyCreationSettings`.
   - `CollisionShape3D::Rotation` ([`PhysicsComponents.hpp`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp#L25)) is neither serialized, exposed in `EntityInspector`, nor applied to Jolt shapes.
   - `CollisionShapeType::Mesh` ([`PhysicsComponents.hpp`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp#L15)) has no `case` in `CreateBodyForEntity`, silently producing no body.
   - `CreateBodyForEntity` discards world scale for `Box`/`Sphere`/`Cylinder`/`Cone`, whereas `Plane` uses `tc.Scale.x * 0.5f` and ignores `shape.HalfExtent.x` edited in `EntityInspector`.

4. **Inspector Live-Sync Gaps & `ObjectLayer` Desync (`C27-04`):**
   - Changing `MotionType` in [`EntityInspector.cpp`](../../../Engine/UI/src/EntityInspector.cpp#L1112-L1122) calls `SetMotionType` without updating `ObjectLayer` (`Layers::Make(isMoving, layerIndex)`). Switching `Static -> Dynamic` leaves the body in `NON_MOVING`, so `ObjectLayerPairFilterImpl` blocks collisions with static geometry and the body falls through floors.
   - Editing `ShapeType`, dimensions, `Offset`, `IsTrigger`, `Mass`, damping, or `GravityFactor` does not sync/rebuild live `EditorPhysics` bodies.
   - `Engine/UI` calls `JPH::BodyLockWrite` and `JPH::BodyInterface` directly, breaking abstraction boundaries.

5. **`CharacterController` Simulation & Attribution Defects (`C27-06`):**
   - [`CharacterController::CreateJoltCharacter`](../../../Engine/Physics/src/CharacterController.cpp#L83) sets `mSupportingVolume = Plane(Vec3::sAxisY(), -(HalfHeight + Radius))` (waist height ~1.0 m) instead of `Plane(Vec3::sAxisY(), -Radius)` as specified by Jolt for capsules whose base rests at local `y = 0` (`ThirdParty/JoltPhysics/Samples/Tests/Character/CharacterVirtualTest.cpp`), causing lateral waist contacts against walls to falsely report `OnGround`.
   - [`CharacterController::Update`](../../../Engine/Physics/src/CharacterController.cpp#L121-L152) accepts `m_JumpRequested` inside the `else` (`InAir`/`OnSteepGround`) branch (allowing infinite mid-air jumps) and resets horizontal `newVelocity.x/z` to `0 + m_TargetHorizontalVelocity` when airborne (destroying platform momentum and knockback impulses).
   - `OnContactAdded` uses `GetBodyLockInterfaceNoLock()`, allocates synthetic 16-bit IDs `0x7FFF0000u | (UserData & 0xFFFFu)` prone to hash collisions, and `Update` constructs `JPH::TempAllocatorMalloc` on the stack per step fallback.

6. **Lifecycle Leaks & Broken Teleport (`C27-02`):**
   - [`Scene::OnRuntimeStop`](../../../Engine/Scene/src/Scene.cpp#L862-L879) ignores its `PhysicsScene*` parameter and never calls `TeardownEntityPhysics` (unlike `Scene::Clear()` at `L210`), leaking bodies across repeated start/stop cycles on a shared `PhysicsScene`.
   - [`ScenePhysicsBridge::RestoreBodies`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L121-L141) uses local `tc.Translation` / `tc.Rotation` instead of `RecomputeWorldTransform`, breaking child rigid bodies.
   - [`ScriptableEntity::TeleportLocal`](../../../Engine/Scene/src/ScriptableEntity.cpp#L50-L58) mutates `TransformComponent` and notifies transform history without moving Jolt `RigidBody3D` or `CharacterController`.

7. **`PhysicsContactCollector` Semantics & Allocations (`C27-07`):**
   - [`PhysicsContactCollector::RecordJoltContact`](../../../Engine/Physics/include/Kite/PhysicsContactCollector.hpp#L270-L271) stores relative normal velocity (`m/s`) in `Impulse` instead of estimated impulse (`N*s`).
   - Sleeping bodies inside a `Trigger` (`IsSensor`) stop receiving `OnContactPersisted` from Jolt, silencing `OnTriggerStay`.
   - `DrainAndReconcile` allocates temporary `unordered_map`/`unordered_set` containers every tick; `DispatchContactEvents` uses a 64-bit XOR hash (`L429-L432`) for pair deduplication.

8. **Transitive Jolt & enkiTS Header Leakage (`C27-08`):**
   - [`PhysicsComponents.hpp`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp#L3) includes [`PhysicsScene.hpp`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp), pulling `<Jolt/Physics/PhysicsSystem.h>` and `<TaskScheduler.h>` into `Scene`, `UI`, `Editor`, `Runtime`, and `Scripts`.

9. **Hot-Path Locking & Silent Step Errors (`C27-09`):**
   - `SynchronizeTransforms` calls `IsBodyValid` (`BodyLockRead`), `GetBodyPosition` (`IsBodyAlive` + `GetPosition`), and `GetBodyRotation` (`IsBodyAlive` + `GetRotation`) — **6 mutex locks per active body per tick**.
   - [`PhysicsScene::Step`](../../../Engine/Physics/src/PhysicsScene.cpp#L98) ignores `JPH::EPhysicsUpdateError` returned by `m_PhysicsSystem.Update(...)`; `m_TempAllocator` uses `TempAllocatorImpl` without malloc fallback; `JobSystemEnkiTS` locks `m_PoolMutex` twice per job.

10. **Orphaned `PhysicsMaterial` Asset (`C27-10`):**
    - [`PhysicsMaterial.hpp`](../../../Engine/Physics/include/Kite/PhysicsMaterial.hpp) is only referenced by `AssetInspector.cpp` and never binds to `CollisionShape3D`, `TerrainCollider`, Jolt `PhysicsMaterial`, density-based mass, combine modes, or `SurfaceTag`.

11. **Missing Core 3D Simulation Features (`C27-11`..`C27-18`):**
    - No `Capsule`, `ConvexHull`, `Mesh`, or `Compound` shapes; no cooked `KTDC` `PHYS` binary shapes; no CCD (`LinearCast`), `AllowedDOFs`, Force/Torque/Impulse APIs, ECS Joints/Constraints, `Overlap*` / `*CastAll` / `CastRayAny` queries, `SDK::PhysicsService`, or `JPH::Ragdoll`.

12. **Debug Renderer, Audio Doppler & Shipping Build Gaps (`C27-19`..`C27-22`):**
    - [`RHIPhysicsDebugRenderer`](../../../Engine/PhysicsDebug/src/RHIPhysicsDebugRenderer.cpp#L445-L447) silently drops vertices beyond `MAX_VERTICES_PER_BATCH = 100000`.
    - `PhysicsScene::DrawDebug` overwrites global `JPH::DebugRenderer::sInstance`.
    - [`CMakeLists.txt`](../../../CMakeLists.txt#L58-L63) keeps Jolt `DEBUG_RENDERER_IN_DEBUG_AND_RELEASE=ON` and `PROFILER_IN_DEBUG_AND_RELEASE=ON` in Shipping builds.
    - [`SceneAudioBridge`](../../../Engine/Scene/src/SceneAudioBridge.cpp#L78-L83) does not read `CharacterControllerComponent` velocity for Doppler.

---

## 2. Layered Module Ownership & ABI Contracts

All Milestone 27 changes obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and must pass `scripts/check_architecture.py` with **zero allowances**.

### 2.1 Module Ownership Table

| Layer | Module(s) | Owns in M27 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` | `Core`: `PhysicsDrawSettings`, `SectionedBinaryContainer` (`KTDC`), `JobSystem` reserved `TASK_PRIORITY_HIGH` lane. `SceneData`: remains physics-free (data only). | `<Jolt/*>`, `Physics`, `PhysicsDebug` |
| **Level 1** | `Physics` (`Kite::Physics`) | Links **only** `Kite::Core` + `Jolt`. Owns `PhysicsHandles.hpp` (Jolt-free POD handles), `PhysicsJoltInterop.hpp` (opt-in Jolt helpers for `Scene`/`Cooker`/`Terrain`/`Vehicle`), `PhysicsEngine`, `PhysicsScene`, `PhysicsShapeCache`, `PhysicsLayers`, `PhysicsMaterial` + `KiteJoltMaterial` + `SurfaceTagRegistry`, `PhysicsContactCollector`, `CharacterController`, `JobSystemEnkiTS`, `PhysicsMath`, `PhysicsRagdoll` runtime wrapper, `StateRecorder` determinism helpers. | `Scene`, `Asset`, `Renderer`, `RHI`, `Cooker`, `UI`, `Editor`, `ImGui` |
| **Level 2** | `Asset`, `Project`, `Animation`, `VFX`, `PluginSDK` | `Asset`: `.kiteasset` `AssetKind::PhysicsMaterial` + `AssetKind::PhysicsRagdoll`, `PhysicsMaterialAsset` / `PhysicsRagdollAsset` descriptors, dependency enumeration. `Project`: `ProjectPhysicsSettings` in `ProjectConfig` + `ProjectSerializer` (`SchemaVersion = 2` backward-safe). `PluginSDK`: pure-POD `SDK::PhysicsServiceId = 4` (`PhysicsService`, preserving `SDK::Version == 1`). | Direct `<Jolt/*>` includes in `PluginSDK` or `Project` |
| **Level 3** | `Scene`, `PhysicsDebug` | `Scene`: `PhysicsComponents.hpp` (Jolt-free via `PhysicsHandles.hpp`), `JointComponents.hpp`, `RagdollComponent`, `ScenePhysicsBridge`, `SceneJointBridge`, `SceneRagdollBridge`, `ScenePhysicsQueries`, `SceneCharacterBridge`, `SceneComponentCodec` + `SceneSerializer` + `PrefabComposer` + `SceneTransactionHistory` integration, ABI-safe `ScriptableEntity` helpers, `SceneAudioBridge` Doppler/occlusion. `PhysicsDebug`: chunked/dynamic `PhysicsDebugRenderer` & `RHIPhysicsDebugRenderer`, scoped `JPH::DebugRenderer` guard, query debug draw queue. | `<imgui.h>`, `Editor`, `Cooker`; `Physics` target must never depend on `PhysicsDebug` |
| **Level 4** | `PluginServices`, `Terrain`, `Vehicle`, `SceneRendering` | `PluginServices`: registers & implements `SDK::PhysicsServiceId = 4` with thread/scene/entity validation. `Terrain`: entity-layer + splatmap `PhysicsMaterialList` binding in `TerrainCollider`. `Vehicle`: uses `PhysicsJoltInterop.hpp` + unified `PhysicsScene` telemetry. `SceneRendering`: passes per-viewport debug draw without global `sInstance` races. | Direct ImGui inside `PluginServices` |
| **Level 5** | `Cooker`, `KiteCooker`, `UI`, `Editor`, `Runtime`, `Scripts` | `Cooker` (`Kite::Cooker` links `Kite::Physics` for pure-CPU Jolt `MeshShape`/`ConvexHullShape` cooking into `KTDC` `PHYS` + `AssetLinter` rules). `UI`: `EntityInspector`, `SceneHierarchyPanel`, `AssetInspector`, collider viewport gizmos, Project Physics Settings UI — **zero `<Jolt/*>` includes**. `Editor`: `RuntimeBuild.cpp` packaged `ProjectPhysicsSettings`, Physics Profiler UI. `Runtime`: parity startup, Shipping Jolt CMake flags. | **Forbidden includes (`architecture_rules.json`):** `Jolt/` must never appear in `UI`, `Scripts`, `Runtime`, or `Editor` (except explicit `PhysicsDebug` interface pass-throughs). |

### 2.2 Required `scripts/architecture_rules.json` Updates

1. Add `Kite::Physics` to `allowed_target_links["Cooker"]` (CPU-only shape cooking; zero GPU/GL/ImGui).
2. Add `forbidden_spellings` entry `"Jolt/"` covering modules `["UI", "Scripts", "Runtime"]` (and verify zero `Jolt/` includes remain in `Editor/src/`).
3. Enforce that `Physics` continues linking strictly `["Kite::Core", "Jolt"]`.

### 2.3 ABI Preservation Contracts

- **Scripting ABI (`KITE_SCRIPT_ABI_VERSION == 5`):** Keep [`ScriptModule.hpp`](../../../Engine/Scene/include/Kite/ScriptModule.hpp#L20), existing `ScriptableEntity` vtable slots ([`ScriptableEntity.hpp`](../../../Engine/Scene/include/Kite/ScriptableEntity.hpp#L187-L199)), and `struct CollisionInfo` layout binary-compatible. All new physics helpers on `ScriptableEntity` MUST be **non-virtual** methods, and joint break events dispatch via `SceneEventBus` (`EventName = "Physics.JointBroken"`).
- **Plugin SDK (`SDK::Version == 1`):** Preserve `RuntimeServices` and `EditorServices` structs unmodified; expose extended physics via `PluginHostApi::get_service(..., SDK::PhysicsServiceId, sizeof(SDK::PhysicsService))` using `static_assert(std::is_standard_layout_v<...> && std::is_trivially_copyable_v<...>)`.

---

## 3. Core Architecture & Data-Flow Diagrams

### 3.1 Fixed-Tick Physics & Simulation Pipeline

```mermaid
flowchart TB
    Driver["SimulationDriver::AdvanceFrame / ExecuteFixedTick"] --> FC["Phase 1: FixedControls (tick N)"]
    subgraph FC_Sub ["Pre-Physics Owner-Thread Prep"]
        Cmd["CommandBuffer::Execute + PendingPhysicsEntities"] --> Xf["UpdateWorldTransformsParallel + SpatialGrid + Significance"]
        Xf --> Dorm["Dormancy Attach / Detach (SyncEntityState)"]
        Dorm --> Scr["Scripts::OnFixedUpdate + CharacterController::Update"]
        Scr --> Kin["ScenePhysicsBridge::SyncKinematicBodies (MoveKinematic)"]
        Kin --> RagPre["SceneRagdollBridge::DrivePrePhysicsPoses (M19)"]
    end
    FC --> FC_Sub --> Step["Phase 2: PhysicsScene::Step(fixedDt)"]
    subgraph Step_Sub ["Jolt Update + enkiTS Reserved High Lane"]
        AppF["ApplyQueuedForcesAndImpulses"] --> JoltUpd["m_PhysicsSystem.Update(..., TempAllocatorWithFallback, JobSystemEnkiTS)"]
        JoltUpd --> Err["Record EPhysicsUpdateError + StepStats"]
    end
    Step --> Step_Sub --> Post["Phase 3: PostStepSync"]
    subgraph Post_Sub ["Single-Lock Sync + Contacts + Joints"]
        PoseSync["BatchReadBodyPoses (Dynamic ONLY, NoLock owner-thread)"] --> RagPost["SceneRagdollBridge::WriteBackDynamicBones"]
        RagPost --> JointChk["SceneJointBridge::EvaluateBreakLimits -> EventBus"]
        JointChk --> Contacts["PhysicsContactCollector::DrainAndReconcile -> UUID-Sorted Dispatch"]
        Contacts --> PostCmd["CommandBuffer::Execute"]
    end
    Post --> Post_Sub --> AnimVFX["Phase 4: AnimationVFX (FootIK, VFX Budget Queries, Audio Occlusion)"]
    AnimVFX --> Commit["Commit Tick -> SceneTransformHistory -> SceneExtraction"]
```

### 3.2 Single-Source Body Lifecycle & Derived Cooking Pipeline

```mermaid
flowchart LR
    SceneLoad["SceneSerializer::Deserialize (Post-Hierarchy)"] --> Bridge["ScenePhysicsBridge (Single Source of Truth)"]
    Prefab["PrefabComposer::Instantiate / Revert"] --> Bridge
    Undo["SceneTransactionHistory::ApplyEntry"] --> Bridge
    Inspector["EntityInspector / SceneHierarchyPanel"] --> Bridge
    RuntimeStart["Scene::OnRuntimeStart / AfterComponentAdd"] --> Bridge

    Bridge -->|"Property-only edit"| SyncProps["SyncBodyProperties (Friction, Restitution, Damping, Gravity, Sensor, Layer)"]
    Bridge -->|"Create / Structural edit"| ShapeResolve["ResolveWorldShape + Child/Compound Aggregation"]
    ShapeResolve -->|"Mesh / ConvexHull"| CookedLookup["PhysicsShapeCache -> KTDC PHYS Restore (KTPK / DerivedCache)"]
    CookedLookup -->|"Cache miss in Editor"| RuntimeBuild["Runtime Build + Shape Deduplication Cache"]
    CookedLookup -->|"Cache hit"| JoltCreate["PhysicsScene::CreateBody(BodyDesc)"]
    ShapeResolve -->|"Primitives / Compound"| JoltCreate
    RuntimeBuild --> JoltCreate
```

---

## 4. Detailed Subsystem Specifications

### 4.1 Jolt-Free Handles & Interop Separation (`C27-08`)

- **New header `Engine/Physics/include/Kite/PhysicsHandles.hpp` (to be created in `M27-C1.1`):** Must include ONLY `<cstdint>` / `<Kite/Types.hpp>` (zero Jolt, zero enkiTS, zero glm).
  ```cpp
  namespace Kite {
      struct PhysicsBodyHandle {
          uint32_t Raw = 0xFFFFFFFFu; // Matches JPH::BodyID::cInvalidBodyID bit representation
          constexpr bool IsValid() const noexcept { return Raw != 0xFFFFFFFFu; }
          constexpr bool operator==(const PhysicsBodyHandle&) const noexcept = default;
      };

      struct PhysicsShapeHandle {
          uint32_t Index = 0xFFFFFFFFu;
          uint32_t Generation = 0;
          constexpr bool IsValid() const noexcept { return Index != 0xFFFFFFFFu && Generation != 0; }
          constexpr bool operator==(const PhysicsShapeHandle&) const noexcept = default;
      };

      struct PhysicsConstraintHandle {
          uint32_t Index = 0xFFFFFFFFu;
          uint32_t Generation = 0;
          constexpr bool IsValid() const noexcept { return Index != 0xFFFFFFFFu && Generation != 0; }
          constexpr bool operator==(const PhysicsConstraintHandle&) const noexcept = default;
      };

      enum class CollisionDetectionMode : uint8_t {
          Discrete = 0,
          LinearCast = 1 // Continuous Collision Detection (CCD)
      };

      enum class PhysicsCombineMode : uint8_t {
          Average = 0,
          Min = 1,
          Max = 2,
          Multiply = 3
      };

      enum PhysicsDOFFlags : uint8_t {
          DOF_None = 0,
          DOF_TranslationX = 1u << 0,
          DOF_TranslationY = 1u << 1,
          DOF_TranslationZ = 1u << 2,
          DOF_RotationX    = 1u << 3,
          DOF_RotationY    = 1u << 4,
          DOF_RotationZ    = 1u << 5,
          DOF_All          = 0x3Fu
      };
  }
  ```
- **Bitwise hash specialization**: `std::hash<Kite::PhysicsBodyHandle>` hashes `Raw` so `BodyEntityIndex` (`ScenePhysicsBridge.cpp`) works identically with `PhysicsBodyHandle`.
- **Interop header `Engine/Physics/include/Kite/PhysicsJoltInterop.hpp` (to be created in `M27-C1.1`):** Converts `PhysicsBodyHandle <-> JPH::BodyID` via `JPH::BodyID(handle.Raw)` and `PhysicsBodyHandle{id.GetIndexAndSequenceNumber()}` with `static_assert(sizeof(PhysicsBodyHandle) == sizeof(JPH::BodyID))`. Also provides raw `JPH::PhysicsSystem&` / `JPH::Constraint*` accessors for `Plugins/Terrain`, `Plugins/Vehicle`, `Scene`, `Cooker`, and `PhysicsDebug`.
- **[`PhysicsComponents.hpp`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp):** Replace `#include <Kite/PhysicsScene.hpp>` with `#include <Kite/PhysicsHandles.hpp>`. Keep `using BodyID = PhysicsBodyHandle;` transition alias only inside `Engine/Scene` / `Engine/Physics` if needed for source compatibility in tests; update `RigidBody3D::RuntimeBodyID` to `PhysicsBodyHandle`.

### 4.2 Project Physics Settings (`.kiteproj` Schema) (`C27-01`, `C27-19`)

- Add `struct ProjectPhysicsSettings` to [`Engine/Project/include/Kite/Project.hpp`](../../../Engine/Project/include/Kite/Project.hpp):
  - `glm::vec3 Gravity{ 0.0f, -9.81f, 0.0f };`
  - `float FixedTimestep = 1.0f / 60.0f;` (clamped `[1/240, 1/15]`)
  - `u32 MaxFixedSubsteps = 4;` (clamped `[1, 16]`)
  - `i32 CollisionSteps = 1;` (clamped `[1, 4]`)
  - `u32 NumVelocitySteps = 10;` (clamped `[2, 64]`)
  - `u32 NumPositionSteps = 2;` (clamped `[1, 32]`)
  - `u32 MaxBodies = 10240;` (clamped `[256, 1048576]`)
  - `u32 MaxBodyPairs = 65536;` (clamped `[512, 1048576]`)
  - `u32 MaxContactConstraints = 20480;` (clamped `[512, 1048576]`)
  - `u32 TempAllocatorSizeMB = 16;` (clamped `[4, 256]`)
  - `float BounceVelocityThreshold = 1.0f;`
  - `float PenetrationSlop = 0.02f;`
  - `bool AllowSleepingByDefault = true;`
  - `bool DeterministicSimulation = false;`
- Serialize under `Project.PhysicsSettings:` in [`ProjectSerializer.cpp`](../../../Engine/Project/src/ProjectSerializer.cpp) (all fields optional on read with defaults so existing v2 `.kiteproj` files stay valid).
- Both [`EditorLayer.cpp`](../../../Editor/src/EditorLayer.cpp) and [`RuntimeLayer.cpp`](../../../Runtime/src/RuntimeLayer.cpp) MUST construct `PhysicsScene` and `SimulationDriver` using `ProjectConfig::PhysicsSettings` and `ProjectConfig::LayerCollisionMatrix`. [`RuntimeBuild.cpp`](../../../Editor/src/RuntimeBuild.cpp) already clones `ProjectConfig` via `ProjectSerializer`; ensure `PhysicsSettings` round-trips cleanly into packaged `.kiteproj`.

### 4.3 Unified Shape, Body Creation & `PhysicsShapeCache` (`C27-04`, `C27-09`, `C27-11`, `C27-13`)

- **Updated `CollisionShape3D` ([`PhysicsComponents.hpp`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp)):**
  - `CollisionShapeType`: `Box = 0, Sphere = 1, Capsule = 2, Cylinder = 3, Cone = 4, Plane = 5, ConvexHull = 6, Mesh = 7` (note: explicit enum integer values or string serialization via `SceneComponentCodec` — serialize by canonical string `"Box"`, `"Sphere"`, `"Capsule"`, `"Cylinder"`, `"Cone"`, `"Plane"`, `"ConvexHull"`, `"Mesh"` so enum order never breaks authored scenes).
  - Fields: `HalfExtent`, `Radius`, `HalfHeight`, `CapsuleAxis` (`0=X, 1=Y, 2=Z`, default `1`), `Offset`, `Rotation` (`glm::quat`), `Friction`, `Restitution`, `Density` (`1000.0f`), `FrictionCombine` (`PhysicsCombineMode`), `RestitutionCombine` (`PhysicsCombineMode`), `PhysicsMaterialPath` (`std::string`), `PhysicsMaterialAsset` (`UUID`), `CookedShapePath` (`std::string`), `IsTrigger` (`bool`), `AutoFitToMesh` (`bool`).
- **Updated `RigidBody3D`:**
  - `PhysicsBodyHandle RuntimeBodyID;`
  - `BodyMotionType MotionType = BodyMotionType::Dynamic;` (`Static`, `Kinematic`, `Dynamic`)
  - `CollisionDetectionMode CollisionDetection = CollisionDetectionMode::Discrete;`
  - `u8 AllowedDOFs = DOF_All;`
  - `float Mass = 1.0f;`
  - `bool AutoMassFromDensity = false;`
  - `glm::vec3 CenterOfMassOffset{ 0.0f };`
  - `float LinearDamping = 0.05f;`
  - `float AngularDamping = 0.05f;`
  - `float GravityFactor = 1.0f;`
  - `float MaxLinearVelocity = 500.0f;`
  - `float MaxAngularVelocity = 0.25f * 3.14159265f * 60.0f;`
  - `bool AllowSleeping = true;`
  - `bool EnhancedInternalEdgeRemoval = false;`
- **Shape Construction & Scale Policy (`ScenePhysicsBridge` + `PhysicsScene::CreateBody(const BodyDesc&)`):**
  - All primitive shape builders live in ONE internal factory inside `Engine/Physics/src/PhysicsScene.cpp` accepting `ShapeDesc` & `BodyDesc`. Legacy `CreateBox`/`CreateSphere`/`CreateCylinder`/`CreateCone`/`CreatePlane` remain as thin 5-line inline forwards to `CreateBody(BodyDesc)`.
  - **Local `Offset` & `Rotation`:** Wrap non-identity `(Offset, Rotation)` inside `JPH::RotatedTranslatedShapeSettings` so the Jolt Body origin **always equals the Entity world position & rotation**. `SynchronizeTransforms` no longer manually subtracts `rotation * shape->Offset`—eliminating pivot drift when rotating offset shapes!
  - **Explicit World Scale Policy:** Extract `absWorldScale = max(vec3(0.005f), abs(worldScale))` from `scene.RecomputeWorldTransform(entity)`:
    - `Box`: `HalfExtent * absWorldScale`
    - `Sphere`: `Radius * max(sx, sy, sz)`
    - `Capsule` / `Cylinder` / `Cone`: `HalfHeight` scaled by matching axis (`Y` default), `Radius` scaled by max of orthogonal axes
    - `Plane`: `HalfExtent.x * max(sx, sz)` (default fallback `100.0f` if non-finite)
    - `Mesh` / `ConvexHull`: wrap in `JPH::ScaledShapeSettings` if `absWorldScale != (1,1,1)` (with uniform-safe clamp and non-zero validation).
  - **Sanitization:** Clamp all radii/half-extents `>= 0.005f`, damping `>= 0.0f`, mass `>= 0.001f`, friction `>= 0.0f`, restitution `[0.0f, 1.0f]`; reject `NaN`/`Inf` transforms cleanly with diagnostic log.
  - **`Mesh` MotionType Enforcement:** `CollisionShapeType::Mesh` is strictly `BodyMotionType::Static`. If authored as Dynamic/Kinematic, `ScenePhysicsBridge` logs an explicit error diagnostic and refuses invalid Jolt Dynamic Mesh creation (`AssetLinter` flags this as a hard cook/preflight error).
- **`PhysicsShapeCache` (`Engine/Physics`):**
  - Thread-safe (owner-thread + refcounted `JPH::ShapeRefC`) deduplication map keyed by quantized `ShapeKey` (type, extents/dims, offset, rotation, material ID, or cooked asset SHA-256). Evicts entries whose `RefCount == 1` above configurable watermark (`MaxCachedShapes = 4096`), exposing `CacheHits` / `CacheMisses` / `EntryCount` telemetry.

### 4.4 Compound Colliders (`C27-11`)

- Support **both** composition patterns seamlessly:
  1. **Implicit Child Colliders:** When `ScenePhysicsBridge::CreateBodyForEntity` builds a `RigidBody3D` entity, it traverses descendants recursively, collecting every active child entity that has `CollisionShape3D` **and does NOT have its own `RigidBody3D`** (stopping recursion at nested `RigidBody3D` boundaries). Local transform relative to the root `RigidBody3D` is baked into `JPH::StaticCompoundShapeSettings::AddShape(localPos, localRot, subShape, childUserData)`.
  2. **Explicit `CompoundCollider3D` Component:** Vector of `SubShapeEntry` (same fields as `CollisionShape3D`, each with its own `Offset`, `Rotation`, `PhysicsMaterial`, `IsTrigger`, `SubShapeTag`). Uses `StaticCompoundShape` by default or `MutableCompoundShape` when `AllowRuntimeShapeMutation == true`.
- Rebuilding triggers automatically via `Scene::AfterComponentAdd` / `BeforeComponentRemove` / hierarchy changes (`Scene::OnEntityHierarchyChanged` notified to `ScenePhysicsBridge`).

### 4.5 Offline Physics Shape Cooking (`KTDC` `PHYS`) & Linting (`C27-12`)

- **New Cooker Files:** `Engine/Cooker/include/Kite/PhysicsShapeCooker.hpp` and `Engine/Cooker/src/PhysicsShapeCooker.cpp`.
- **Container Contract (`KTDC` Domain `"PHYS"`):**
  - Reuse M21 `SectionedBinaryContainer` ([`SectionedBinaryContainer.hpp`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp)).
  - Stored in `DerivedCacheStore` under `DerivedProductKey` = SHA-256 of `(MeshSourceHash, ShapeKind[Mesh|ConvexHull], Scale/HullTolerance, JoltPhysicsVersion + BinarySerializationSchema, MaterialSlotMapping)`.
  - Pack cooked `.kitephys` blobs alongside `.kitebin` in `KTPK` v2 and record mapping in `CookManifest`.
  - Sections:
    - `META` (`KTDC_SECTION_MANDATORY`, schema v1): `{ uint32_t MagicVersion; uint32_t JoltVersion; uint32_t ShapeKind; uint32_t TriangleOrVertexCount; float BoundsMin[3]; float BoundsMax[3]; uint32_t MaterialSlotCount; }`.
    - `SHAP` (`KTDC_SECTION_MANDATORY`, schema v1): raw bytes emitted by `JPH::Shape::SaveBinaryState(stream)` (little-endian Jolt shape stream).
- **Runtime Loading (`PhysicsScene::RestoreCookedShape`):**
  - Reads `.kitephys` via strict VFS (`FileSystem::ReadBinaryFile`), validates `KTDC` header CRC + `META.JoltVersion`, invokes `JPH::Shape::sRestoreFromBinaryState(stream)`.
  - On missing/corrupt optional cache in Editor/Dev: rebuilds from `MeshSourceData` and logs a warning; in Strict Packaged Runtime (`FileSystem::IsStrictPackageMode()`): logs structured error and fails gracefully without crashing.
- **[`AssetLinter`](../../../Engine/Cooker/include/Kite/AssetLinter.hpp) Rules (`P001`–`P005`):**
  - `P001` (Error): `CollisionShapeType::Mesh` paired with `Dynamic` or `Kinematic` `RigidBody3D`.
  - `P002` (Error): Non-finite (`NaN`/`Inf`) collider dimensions, mass `<= 0` on Dynamic body (without `AutoMassFromDensity`), or degenerate dimensions `< 0.005f`.
  - `P003` (Warning): Referenced `PhysicsMaterial` asset missing or invalid.
  - `P004` (Warning): `Joint` `ConnectedEntityUUID` points to missing entity or self-reference.
  - `P005` (Warning): `Mesh` source has zero valid non-degenerate triangles for physics cooking.

### 4.6 `PhysicsMaterial`, Combine Modes & `SurfaceTag` (`C27-10`)

- **Extend [`PhysicsMaterial`](../../../Engine/Physics/include/Kite/PhysicsMaterial.hpp):**
  - Add `std::string SurfaceTag = "Default";`
  - Add `PhysicsCombineMode FrictionCombine = PhysicsCombineMode::Average;`
  - Add `PhysicsCombineMode RestitutionCombine = PhysicsCombineMode::Max;`
  - Support canonical `.kiteasset` (`AssetKind::PhysicsMaterial`, already declared in [`AssetDSL.hpp`](../../../Engine/Asset/include/Kite/AssetDSL.hpp#L23)) alongside legacy `.physmat` parser.
- **`KiteJoltMaterial` (`Engine/Physics`):** Subclass `JPH::PhysicsMaterial` storing `UUID AssetID`, `uint32_t SurfaceTagId` (FNV-1a 32-bit hash of normalized `SurfaceTag`), `float Friction`, `float Restitution`, `float Density`, `PhysicsCombineMode FrictionCombine`, `PhysicsCombineMode RestitutionCombine`. Register `JPH_DECLARE_RTTI_VIRTUAL` / `sRegister()` in `PhysicsEngine::Init()`.
- **Combine Mode Resolution:** In `PhysicsContactCollector::OnContactAdded` and `OnContactPersisted`, extract `KiteJoltMaterial` from both subshapes via `inBody.GetShape()->GetMaterial(inSubShapeID)` and compute `ioSettings.mCombinedFriction` & `ioSettings.mCombinedRestitution` using deterministic priority `Max > Multiply > Min > Average` (matching PhysX/Unreal/Unity convention).
- **Density Auto-Mass:** When `BodyDesc::AutoMassFromDensity == true`, compute mass via Jolt's `Shape::GetMassProperties()` scaled by `KiteJoltMaterial::Density` (or shape `Density`).
- **`TerrainCollider` Integration ([`TerrainCollider.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainCollider.cpp)):** Accept `u8 layerIndex` and `std::span<const KiteJoltMaterial*>` splatmap materials so Terrain uses the entity's authored collision layer and per-cell `SurfaceTagId`!

### 4.7 Kinematic Sync, Single-Lock `SynchronizeTransforms`, Teleport & Lifecycle (`C27-01`, `C27-02`, `C27-03`, `C27-09`)

- **Pre-Physics `ScenePhysicsBridge::SyncKinematicBodies(SceneData&, PhysicsScene*, float fixedDt)`:**
  - Invoked at the end of `Scene::ExecuteFixedControlsPhase` (immediately before `ExecutePhysicsPhase`).
  - Queries entities with `RigidBody3D` (`MotionType == BodyMotionType::Kinematic`), active & non-dormant, valid `IsBodyInSimulation(bodyID)`.
  - Computes target world TRS from `scene.GetWorldTransform(entity)` (dirty subtrees already updated in `FixedControls`).
  - Compares `(targetPos, targetRot)` against current Jolt pose (`epsilon = 1e-6f`). Only calls `BodyInterface::MoveKinematic(bodyID, targetPos, targetRot, fixedDt)` when changed (or `SetPositionAndRotation` if displacement exceeds teleport threshold, e.g., `> 100 m` per tick).
- **Post-Physics `ScenePhysicsBridge::SynchronizeTransforms` (Dynamic-Only + Single-Lock):**
  - Filter strictly on `body->MotionType == BodyMotionType::Dynamic` (never overwrite `Kinematic` or `Static`).
  - Replace the 6-lock per-body calls with `PhysicsScene::BatchReadBodyPoses(std::span<const PhysicsBodyHandle>, std::span<BodyPoseResult>)`: checks `JobSystem::IsMainThread()` and `!m_IsStepping`, then uses `m_PhysicsSystem.GetBodyInterfaceNoLock()` to read `GetPositionAndRotation` in a single pass with zero mutex contention.
- **Unified `ScenePhysicsBridge::TeleportEntity(SceneData&, entt::entity, PhysicsScene*, const glm::vec3& worldPos, const glm::quat& worldRot, bool resetVelocity)`:**
  - Updates `TransformComponent`, calls `PhysicsScene::SetBodyPositionAndRotation(..., activate=true)`, optionally zeroes linear/angular velocity, moves `CharacterControllerComponent::RuntimeController` (with `NotifyCharacterTeleported`), and calls `scene.NotifyTransformDiscontinuity(entity)`. `ScriptableEntity::TeleportLocal` routes through this helper.
- **Clean Lifecycle (`Scene::OnRuntimeStop`, `ScenePhysicsBridge::RestoreBodies`, `EntityInspector`):**
  - `Scene::OnRuntimeStop(PhysicsScene* ps)` resolves `PhysicsScene* activePs = ps ? ps : m_RuntimePhysicsScene` and tears down all `RigidBody3D` bodies, clears `SceneJointBridge` constraints, tears down `SceneRagdollBridge` ragdolls, and clears `PhysicsContactCollector`.
  - `RestoreBodies` reads `scene.RecomputeWorldTransform(entity)` (world pose, not local `tc`).
  - `EntityInspector` routes every property edit, `MotionType` change, and collider add/remove through `ScenePhysicsBridge::SyncBodyProperties` / `RebuildBodyForEntity`.

### 4.8 `CharacterController` Contract (`C27-06`)

Update [`CharacterController.hpp`](../../../Engine/Physics/include/Kite/CharacterController.hpp) and [`CharacterController.cpp`](../../../Engine/Physics/src/CharacterController.cpp):
- **`mSupportingVolume` Fix:** `charSettings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -m_Settings.Radius);` (matches capsule whose bottom hemisphere touches `y = 0`).
- **Smooth Edge Handling:** Enable `charSettings.mEnhancedInternalEdgeRemoval = true` on `CharacterVirtualSettings`.
- **Jump & Grounding Rules:**
  - Add `CoyoteTimeSeconds` (`0.10f`), `JumpBufferSeconds` (`0.10f`), `u32 MaxAirJumps` (`0`), `float GroundAcceleration` (`40.0f`), `float GroundDeceleration` (`35.0f`), `float AirControl` (`0.35f`), `float AirDrag` (`0.05f`).
  - Track `m_TimeSinceGrounded`, `m_JumpBufferRemaining`, `m_AirJumpsUsed`.
  - Jump fires ONLY if `(IsOnGround() || m_TimeSinceGrounded <= m_Settings.CoyoteTimeSeconds || m_AirJumpsUsed < m_Settings.MaxAirJumps)`.
  - Leaving ground preserves horizontal linear velocity + moving platform velocity (`groundVelocity`), blended smoothly via `AirControl` instead of snapping to `0 + targetVel`.
  - Add `void AddImpulse(const glm::vec3& impulse)` accumulated on owner thread and applied before `ExtendedUpdate`.
- **Crouch / Capsule Resize:**
  - Add `bool SetCapsuleDimensions(float halfHeight, float radius, bool checkHeadroom = true)` that performs a Jolt shape-overlap / sweep test upward before growing capsule height, returning `false` cleanly if obstructed.
- **Thread-Safe Attribution:**
  - Inside `CharacterContactListenerImpl::OnContactAdded`, lock the other body via `JPH::BodyLockRead(m_Owner->m_Scene.GetSystem().GetBodyLockInterface(), inBodyID2)` (never `NoLock`) and extract `UserData`, `IsSensor`, and `SurfaceTagId`.
  - Pass `m_Settings.UserData` directly as a 64-bit `CharacterOwnerUUID` into `PhysicsContactCollector::PushCharacterContact` instead of fabricating colliding 16-bit synthetic `BodyID`s (`0x7FFF0000u | ...`).
  - Remove stack-allocated `JPH::TempAllocatorMalloc` fallback inside hot `Update()`; assert `m_Scene.GetTempAllocator() != nullptr`.

### 4.9 `PhysicsContactCollector` & Contact Filtering (`C27-07`)

Update [`PhysicsContactCollector.hpp`](../../../Engine/Physics/include/Kite/PhysicsContactCollector.hpp) and [`ScenePhysicsBridge.cpp`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp):
- **Accurate Telemetry in `PhysicsContactEvent`:**
  - Rename `Impulse` to `RelativeImpactSpeed` (`float`, m/s pre-solve relative normal velocity) AND compute true `NormalImpulse` (`float`, N·s) via `JPH::EstimateCollisionResponse(inBody1, inBody2, inManifold, ...)` inside `OnContactAdded`/`OnContactPersisted`.
  - Include `uint32_t SurfaceTagA`, `uint32_t SurfaceTagB`, `uint32_t SubShapeIndexA`, `uint32_t SubShapeIndexB`.
- **Trigger Persistence for Sleeping Bodies:**
  - In `DrainAndReconcile`, for every pair in `m_ActiveJoltPairs` with `IsTrigger == true` that did NOT appear in `stepJoltPairs` and did NOT receive a valid removal / body-removed signal: verify `system.WereBodiesInContact(BodyA, BodyB)` (or keep active while both bodies remain in simulation and overlapping); emit `PhysicsContactEventType::Stay` reliably even if the dynamic rigid body entered Jolt sleep inside the sensor zone.
- **Zero Per-Tick Heap Allocations & Exact Deduplication:**
  - Promote `stepJoltPairs`, `uniqueRemovals`, `removedBodies`, `joltEvents`, `joltRemovals`, `currentCharPairs` to reusable private scratch members cleared via `.clear()`.
  - Replace the 64-bit XOR `dedupHash` in `ScenePhysicsBridge::DispatchContactEvents` with an exact `ContactDispatchKey { uint64_t LowUUID; uint64_t HighUUID; uint8_t Type; uint8_t IsTrigger; }` struct comparator.
- **Custom Contact Validation Hook (`OnContactValidate`):**
  - Support user-registered `ContactValidateFn` (e.g., for one-way platforms or dynamic pair ignore) returning `JPH::ValidateResult` (`AcceptAllContactsForThisBodyPair` / `RejectAllContactsForThisBodyPair`).
- **ABI-Safe Collision Detail Accessor:** Keep `ScriptableEntity::OnCollisionEnter(const CollisionInfo&)` signature unchanged (`ABI v5`); expose a non-virtual helper `const CollisionDetail* GetActiveCollisionDetail() const` scoped to the active callback for scripts needing `NormalImpulse` and `SurfaceTagId`.

### 4.10 ECS Constraints / Joints (`JointComponents.hpp`, `SceneJointBridge`) (`C27-14`)

- **New Component Header `Engine/Scene/include/Kite/JointComponents.hpp` (Jolt-free):**
  - Base shared struct `JointCommonSettings`: `UUID ConnectedEntityUUID{ 0 }` (`0` = anchor to World), `glm::vec3 LocalAnchorA{ 0.0f }`, `glm::vec3 LocalAnchorB{ 0.0f }`, `bool AutoConfigureConnectedAnchor = true`, `bool CollideConnected = false`, `float BreakForce = 0.0f` (`<= 0` = unbreakable), `float BreakTorque = 0.0f`, `bool Broken = false` (runtime telemetry), `PhysicsConstraintHandle RuntimeHandle`.
  - Concrete ECS Components registered in Level-0/Level-3 `SceneComponentCodec`, `PrefabComposer`, `SceneTransactionHistory`, and `EntityInspector`:
    - `FixedJoint3D`
    - `HingeJoint3D` (`LocalAxisA`, `LocalAxisB`, `UseLimits`, `LimitsMinDeg`, `LimitsMaxDeg`, `MotorMode` [Off/Velocity/Position], `TargetVelocityDegPerSec`, `TargetAngleDeg`, `MaxMotorTorque`, `SpringFrequency`, `SpringDamping`)
    - `SliderJoint3D` (`LocalAxisA`, `UseLimits`, `LimitsMin`, `LimitsMax`, `MotorEnabled`, `TargetVelocity`, `MaxMotorForce`)
    - `DistanceJoint3D` (`MinDistance`, `MaxDistance`, `SpringFrequency`, `SpringDamping`)
    - `ConeTwistJoint3D` (`HalfConeAngleDeg`, `TwistMinDeg`, `TwistMaxDeg`)
    - `SixDOFJoint3D` (per-axis motion `Locked` / `Limited` / `Free` for 3 linear + 3 angular DOFs + limits + motors)
- **`SceneJointBridge` Lifecycle & Breakage Rules:**
  - Created after all `RigidBody3D` bodies exist in `Scene::OnRuntimeStart` (and via `OnCommandsApplied` when spawned dynamically).
  - If `CollideConnected == false`, pair bodies with `JPH::GroupFilterTable` (or sub-group filter) so connected bodies never explode due to internal collision.
  - **Pre-destroy safety:** Before destroying, disabling, or dormancy-detaching *either* endpoint entity, `SceneJointBridge` MUST remove the `JPH::Constraint` first (`RemoveConstraint` before `DestroyBody` / `RemoveBody`) to prevent Jolt dangling-body assertions.
  - **Breakage check in `PostStepSync`:** Read `TotalLambdaPosition` / `TotalLambdaRotation` on breakable constraints (`JPH::TwoBodyConstraint::GetTotalLambdaPosition()` scaled by `1/fixedDt`). When exceeded, disable & remove the constraint, mark `Broken = true`, and publish `SceneEvent{ "Physics.JointBroken", entityUUID, connectedUUID }` on `SceneEventBus`.

### 4.11 Comprehensive Spatial Queries & `ScenePhysicsQueries` (`C27-15`)

- **Extend `PhysicsScene` (`Engine/Physics`):**
  - Unified `PhysicsQueryFilter`: `u32 LayerMask = 0xFFFFFFFFu`, `enum class QueryTriggerMode : u8 { Ignore, Include, TriggersOnly }`, `u8 MotionTypeMask = 0x07` (bit 0 Static, 1 Kinematic, 2 Dynamic), `std::span<const PhysicsBodyHandle> IgnoreBodies`, `bool HitBackFaces = false`.
  - Extended `RayCastHit`: add `u32 SubShapeIndex = 0`, `u32 SurfaceTagId = 0`, `bool IsTrigger = false`.
  - Methods:
    - `CastRay` (closest), `CastRayAll(origin, dir, maxDist, vector<RayCastHit>& outHits, filter)` (distance-sorted), `CastRayAny(origin, dir, maxDist, filter)` (early-out bool for LOS / audio occlusion).
    - `SphereCast`, `BoxCast`, `CapsuleCast` (each with Closest + `All` variants).
    - `OverlapSphere`, `OverlapBox`, `OverlapCapsule` (output `std::vector<PhysicsOverlapHit>` with `BodyID`, `SubShapeIndex`, `SurfaceTagId`, `IsTrigger`).
    - `CollidePoint(point, outHits, filter)` and `ClosestPoint(point, maxDist, outHit, filter)`.
- **New Scene Layer API `ScenePhysicsQueries` (`Engine/Scene/include/Kite/ScenePhysicsQueries.hpp`):**
  - Resolves `PhysicsBodyHandle -> Entity` via `ScenePhysicsBridge::FindEntityByBodyID`, returning `SceneHitResult` (`Entity HitEntity`, `Position`, `Normal`, `Distance`, `Fraction`, `SurfaceTagId`, `IsTrigger`).
  - `CollectHierarchyBodies(SceneData&, Entity root, std::vector<PhysicsBodyHandle>& out)` deduplicating the ad-hoc `CollectActorIgnoredBodies` helpers in [`CameraDirector.cpp`](../../../Engine/Scene/src/CameraDirector.cpp#L96-L107) and [`SceneAnimationSystem.cpp`](../../../Engine/Scene/src/SceneAnimationSystem.cpp#L100-L115).
  - Non-virtual wrappers exposed directly on `ScriptableEntity` (`Raycast`, `RaycastAll`, `RaycastAny`, `SphereCast`, `BoxCast`, `CapsuleCast`, `OverlapSphere`, `OverlapBox`).
  - Thread-safety guarantee: read-only queries can run concurrently across `JobSystem::ParallelFor` outside `PhysicsScene::Step`, asserting `!m_IsStepping`.

### 4.12 Force/Torque/Impulse APIs & Plugin SDK `PhysicsService` (`C27-16`)

- **`PhysicsScene` Force & Motion APIs:** `AddForce`, `AddForceAtPosition`, `AddTorque`, `AddLinearImpulse`, `AddImpulseAtPosition`, `AddAngularImpulse`, `QueueForce` / `QueueTorque` / `QueueImpulseAtPosition` / `QueueAngularImpulse` (waking dormant bodies and deferred until `Step`), `MoveKinematic`, `GetPointVelocity(body, worldPoint)`.
- **Versioned Plugin SDK Service (`SDK::PhysicsServiceId = 4` in [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp)):**
  - Preserve `SDK::Version == 1`. Add POD `enum class PhysicsStatus : uint32_t { Ok = 0, InvalidArgument, UnsupportedVersion, WrongThread, InactiveScope, SceneMismatchOrReloaded, StaleEntity, NoBody }` and `struct PhysicsRayHitPOD` / `struct PhysicsService` (verified `trivially_copyable` & `standard_layout` via `static_assert`).
  - Expose: `AddForce`, `AddForceAtPosition`, `AddTorque`, `AddImpulse`, `AddImpulseAtPosition`, `AddAngularImpulse`, `MoveKinematic`, `GetLinearVelocity`, `SetLinearVelocity`, `GetAngularVelocity`, `SetAngularVelocity`, `CastRay`, `SphereCast`, `OverlapSphere`.
  - [`PluginServices.cpp`](../../../Engine/PluginServices/src/PluginServices.cpp) validates `owner`, `scene`, main-thread ownership, and finite floats (`std::isfinite`) before mutating Jolt.

### 4.13 Skeletal Ragdoll, Audio/VFX Integration, Precision & Determinism (`C27-17`, `C27-18`, `C27-21`)

- **Skeletal Ragdoll (`JPH::Ragdoll`):**
  - New asset kind `AssetKind::PhysicsRagdoll` (`.kiteasset`) mapping `Skeleton` joint names to capsule/box bodies, mass distribution, and swing-twist joint limits.
  - `RagdollComponent` (`RagdollMode`: `Disabled`, `KinematicHitboxes`, `FullRagdoll`, `ActiveRagdoll`; `MotorStiffness`, `MotorDamping`, `LayerIndex`, `PhysicsMaterial`).
  - `SceneRagdollBridge` integrates directly into M19's two-gate `SceneAnimationSystem`:
    - `KinematicHitboxes`: updates bone body kinematic targets from posed skeleton so `CastRay` detects accurate bone hits (returning bone index / hitbox metadata).
    - `ActiveRagdoll`: calls `JPH::Ragdoll::DriveToPoseUsingMotors` in `FixedControls` (`PreparePrePhysicsTargetPoses`).
    - `FullRagdoll`: disables `CharacterControllerComponent` collision push, writes Jolt ragdoll world bone transforms back to `AnimatorComponent` post-step pose buffer.
- **Audio & VFX Integration:**
  - Fix [`SceneAudioBridge.cpp`](../../../Engine/Scene/src/SceneAudioBridge.cpp#L78-L83) to read velocity from `CharacterControllerComponent` when `RigidBody3D` is absent.
  - Add budgeted Audio Occlusion (`CastRayAny` from `AudioSource` to active `AudioListener`, capped per tick via `MaxOcclusionQueriesPerTick`).
  - Add per-pair impact throttling (`PhysicsImpactAudioComponent` / helper) using `NormalImpulse` and `SurfaceTagId`.
- **Large World Precision & Determinism:**
  - Split [`PhysicsMath.hpp`](../../../Engine/Physics/include/Kite/PhysicsMath.hpp) into `ToJoltVec3(glm::vec3)` (directions/extents/velocities) vs `ToJoltRVec3(glm::dvec3)` / `ToJoltRVec3(glm::vec3)` and `ToGlmDVec3(JPH::RVec3)` so enabling CMake option `KITE_PHYSICS_DOUBLE_PRECISION` (`DOUBLE_PRECISION=ON` in Jolt) compiles cleanly with zero precision loss.
  - Add CMake option `KITE_PHYSICS_DETERMINISTIC` (`CROSS_PLATFORM_DETERMINISTIC=ON` in Jolt).
  - Enforce deterministic `UUID`-sorted entity iteration in `OnRuntimeStart`, `SyncKinematicBodies`, `CharacterController` updates, and `DispatchContactEvents`.
  - Expose `PhysicsScene::SaveState(std::vector<uint8_t>&)` and `PhysicsScene::RestoreState(std::span<const uint8_t>)` wrapping `JPH::StateRecorderImpl` for replay & rollback verification.

### 4.14 Allocator Safety, `JobSystemEnkiTS`, Debug Rendering, Editor Tooling & Shipping Hygiene (`C27-09`, `C27-19`, `C27-20`, `C27-22`)

- **Allocator & `Step` Error Telemetry:**
  - Replace `JPH::TempAllocatorImpl` with `JPH::TempAllocatorImplWithMallocFallback` (`PhysicsScene.cpp`).
  - Capture `JPH::EPhysicsUpdateError` on every `m_PhysicsSystem.Update(...)` call into `PhysicsStepTelemetry` (`UpdateErrorFlags`, `StepTimeMs`, `SyncTimeMs`, `TotalBodies`, `ActiveBodies`, `SleepingBodies`, `NumConstraints`, `ActiveContactPairs`, `TempAllocatorPeakBytes`, `ShapeCacheHits`, `ShapeCacheMisses`, `CookedShapeRestores`).
- **`JobSystemEnkiTS` Contention Reduction:**
  - Pre-allocate initial `PhysicsTaskRecord` pool (`std::min(MaxJobs, 512u)`) in `Init()` and replace per-task `m_PoolMutex` vector linear scans in `DrainPendingReclaim()` with O(1) index/free-stack operations and atomic completion flags.
- **Debug Rendering Upgrade (`Engine/PhysicsDebug` & `Engine/Core/include/Kite/PhysicsDrawSettings.hpp`):**
  - **Multi-chunk / dynamic growth in [`RHIPhysicsDebugRenderer`](../../../Engine/PhysicsDebug/src/RHIPhysicsDebugRenderer.cpp):** Remove the silent 100k vertex drop; either dynamically grow vertex staging or split draws across command chunks when exceeding `MAX_VERTICES_PER_BATCH`, matching OpenGL `PhysicsDebugRenderer` capacity handling.
  - **Eliminate global `JPH::DebugRenderer::sInstance` race:** Protect `DrawDebug` on owner thread and scope `sInstance` restoration via RAII guard (never leave dangling pointer after multi-viewport render passes).
  - **Expand `PhysicsDrawSettings`:** `DrawTriggers`, `DrawContacts`, `DrawContactNormals`, `DrawConstraints`, `DrawConstraintLimits`, `DrawSleepState` (color-coded Active/Sleeping/Kinematic/Static), `DrawCharacterGroundInfo` (draw `mSupportingVolume`, ground normal, step probe), `DrawQueries` (timed debug query buffer `DrawDebugRay`/`DrawDebugSphere`/`DrawDebugBox` with lifetime decay).
- **Editor UX (`Engine/UI` & `Editor`):**
  - Viewport Gizmos (`ImGuizmo` / custom viewport drag handles) for editing Box half-extents, Sphere radius, Capsule radius/height, and local `Offset`.
  - **"Fit Collider to Mesh Bounds"** action in `EntityInspector` computing local AABB / bounding sphere / capsule from `MeshInstance3D` or `SkeletalMeshComponent`.
  - **Project Settings → Physics Panel** (Edit Gravity, Timestep, Solver Iterations, Pools, 32×32 named `LayerCollisionMatrix` grid with search filter).
  - **Physics Profiler Section** surfacing live `PhysicsStepTelemetry` + warning banner whenever `UpdateErrorFlags != 0`.
- **Shipping CMake Hygiene ([`CMakeLists.txt`](../../../CMakeLists.txt)):**
  - Introduce `option(KITE_PHYSICS_ENABLE_DEBUG_TOOLS "Enable Jolt DebugRenderer and Profiler in Release builds" ON)`. When `KITE_BUILD_EDITOR=OFF` and `KITE_BUILD_TESTS=OFF` (Shipping Runtime profile) or when explicitly `OFF`, force Jolt's `DEBUG_RENDERER_IN_DEBUG_AND_RELEASE=OFF`, `PROFILER_IN_DEBUG_AND_RELEASE=OFF`, and `ENABLE_OBJECT_STREAM=OFF` (unless explicitly overridden) to eliminate runtime memory and CPU overhead.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Invalid/non-finite dimensions (`<= 0`, `NaN`, `Inf`) in component/script/SDK | Clamp dimensions to safe minimums (`0.005f`) or reject SDK/script call with `InvalidArgument` / `false`; never trigger Jolt `JPH_ASSERT` crashes. |
| `CollisionShapeType::Mesh` authored with `Dynamic` or `Kinematic` | Log explicit error diagnostic, refuse invalid Dynamic MeshShape creation, and fail `AssetLinter` (`P001`). |
| `TempAllocator` exceeds initial `TempAllocatorSizeMB` | `TempAllocatorImplWithMallocFallback` expands cleanly via heap fallback + logs throttled warning + increments telemetry flag. |
| `JPH::PhysicsSystem::Update` returns `EPhysicsUpdateError` | Record bitmask in `PhysicsStepTelemetry::LastUpdateErrorFlags` + emit throttled error log identifying exact limit (`MaxBodyPairs`, `MaxContactConstraints`, `ManifoldCacheFull`). |
| Corrupt or Jolt-version-mismatched `KTDC` `PHYS` blob | Editor/Dev: log warning and fall back to runtime shape construction from mesh source. Strict Packaged Runtime: log error and skip corrupt body cleanly. |
| Joint endpoint entity destroyed, disabled, or detached | `SceneJointBridge` tears down `JPH::Constraint` *before* `DestroyBody`/`RemoveBody` executes. |
| `CharacterController::SetCapsuleDimensions` blocked by ceiling | Upward sweep detects obstacle -> keeps crouched dimensions and returns `false` without clipping into geometry. |
| `RHIPhysicsDebugRenderer` line count > `MAX_VERTICES_PER_BATCH` | Flush full chunk or resize capacity cleanly; never silently truncate large Terrain/Mesh wireframes. |
