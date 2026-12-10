# KiteEngine Physics Architecture & Usage Guide

> **Status:** Active Baseline (Post-M47 / Jolt Physics 5.2)
> **Scope:** ECS Physics authoring in KiteEditor, YAML component serialization, Jolt simulation lifecycle, `ScriptableEntity` gameplay APIs, layers, materials, scale presets, and shape cooking.
> **Audience:** Human developers/designers and AI agents working in KiteEngine (read Section 1 and Section 2 first to minimize codebase scanning).

---

## 1. AI Fast Path (Non-Negotiable Invariants)

If you are an AI agent modifying physics components, authoring scenes/prefabs, or writing gameplay physics code, follow these rules verbatim before searching source headers:

1. **Both `RigidBody3D` and a collider are required for Jolt body creation.** Adding `RigidBody3D` without any collider produces no rigid body in `ScenePhysicsBridge::CreateBodyForEntity` (only scene deserialization in `SceneSerializer.cpp` synthesizes a fallback `CollisionShape3D`). Adding `CollisionShape3D` or `CompoundCollider3D` without a `RigidBody3D` on the entity or an ancestor also produces no physics body.
2. **Imported meshes and dragged `.kiteasset` meshes have NO physics and are NOT Prefabs.** `KiteCooker import` and dragging a Mesh `.kiteasset` into the viewport/hierarchy create a plain entity with `TransformComponent` + mesh/material rendering components (`MeshInstance3D` / `MaterialComponent`) — no `RigidBody3D`, no `CollisionShape3D`, and no `PrefabInstanceComponent`. Adding components turns an entity into a customized scene entity, **not** a `.kiteasset` Prefab until saved via **Save as Prefab...**.
3. **`Mesh` and `Plane` shapes are Static-only.** In `ScenePhysicsBridge.cpp`:
   - `CollisionShapeType::Plane` forces `Static` motion (`MotionType = BodyMotionType::Static`).
   - `CollisionShapeType::Mesh` **rejects** `Dynamic` and `Kinematic` bodies, tears down any existing body, and logs an error. Use `ConvexHull`, `Box`/`Sphere`/`Capsule`/`Cylinder`/`Cone` (optionally with `AutoFitToMesh = true`), `CompoundCollider3D`, or descendant child colliders for movable props (rocks, crates, debris, weapons).
4. **Always add a static floor body.** A `Plane` or terrain mesh only catches falling `Dynamic` objects if it also has `RigidBody3D (MotionType = Static)` + `CollisionShape3D`.
5. **Hierarchy vs. Compound Collider rule:** A `RigidBody3D` collects colliders from itself (`CompoundCollider3D` or `CollisionShape3D`) plus descendant child entities that do **not** have their own `RigidBody3D`. Traversal stops at any child entity that defines its own `RigidBody3D` (separate rigid bodies linked by joints or hierarchy must each own their own `RigidBody3D`).
6. **`CharacterControllerComponent` is mutually exclusive with Jolt rigid-body creation on the same entity.** `ScenePhysicsBridge::CreateBodyForEntity` explicitly skips entities carrying `CharacterControllerComponent` (characters run through `CharacterController` / `JPH::CharacterVirtual` instead).
7. **Runtime ECS structural mutations require `SceneCommandBuffer` or explicit bridge calls.** `Entity::AddComponent` queues pending rebuild/creation lists on `Scene` (`m_PendingPhysicsEntities`, `m_PendingPhysicsRebuildEntities`, `m_PendingJointEntities`) that are flushed **only** inside `Scene::OnCommandsApplied()`. Inside C++ gameplay/runtime scripts, mutate via `GetCommandBuffer().EmplaceOrReplace<T>(...)` / `Remove<T>(...)`, or call `ScenePhysicsBridge::CreateBodyForEntity` / `RebuildBodyForEntity` explicitly on the owner thread.
8. **Current feature boundaries:** `Plugins/Vehicle` is a placeholder (`JPH::VehicleConstraint` and `JPH::SoftBody` are not integrated yet). Prefab Studio's collider inspector exposes 6 shape types (`Box`, `Sphere`, `Cylinder`, `Cone`, `Plane`, `Mesh`), whereas Entity Inspector exposes all 8 (`Box`, `Sphere`, `Capsule`, `Cylinder`, `Cone`, `Plane`, `ConvexHull`, `Mesh`).
9. **Always verify interactively in KiteEditor:** Toggle `Physics Wireframe` (`F1`) to inspect collision shapes vs. visual meshes, and test simulation with Play/Pause/Stop (`F5` / `F6` / `F7`, which restores bodies on Stop via `RestoreBodies`).

---

## 2. Module Topology & Authoritative Source Index

Use this index to jump directly to exact implementation files instead of running broad repo searches.

### Build Options (`CMakeLists.txt`)

| Option | Default | Scope |
| :--- | :--- | :--- |
| `KITE_PHYSICS_DOUBLE_PRECISION` | `OFF` | Compiles Jolt/physics queries for double-precision world coordinates (`RayCastHitD`, `MoveKinematicD`) |
| `KITE_PHYSICS_DETERMINISTIC` | `ON` | Enables cross-platform/run deterministic physics stepping |
| `KITE_PHYSICS_ENABLE_DEBUG_TOOLS` | `ON` when Editor or Tests (`OFF` otherwise) | Enables `Engine/PhysicsDebug` wireframe debug rendering (`F1` in Editor) |

### Module & File Lookup Table

| Layer / Role | File Path | Key Symbols / Responsibility |
| :--- | :--- | :--- |
| **Jolt Backend Core** | [`Engine/Physics/CMakeLists.txt`](../../Engine/Physics/CMakeLists.txt) | `KitePhysics` (`Kite::Physics`, 14 source files linking `Kite::Core` + `Jolt`) |
| **Handles & Flags** | [`Engine/Physics/include/Kite/PhysicsHandles.hpp`](../../Engine/Physics/include/Kite/PhysicsHandles.hpp) | `PhysicsBodyHandle`, `PhysicsShapeHandle`, `PhysicsConstraintHandle`, `CollisionDetectionMode`, `PhysicsCombineMode`, `PhysicsDOFFlags` |
| **BroadPhase & Layers** | [`Engine/Physics/include/Kite/PhysicsLayers.hpp`](../../Engine/Physics/include/Kite/PhysicsLayers.hpp) | `BroadPhaseCategory`, `BroadPhaseLayers`, `Layers::Make` (`128` `ObjectLayer`s), `LayerCollisionMatrix` (`32x32` bitmask) |
| **Materials & Tags** | [`Engine/Physics/include/Kite/PhysicsMaterial.hpp`](../../Engine/Physics/include/Kite/PhysicsMaterial.hpp) | `PhysicsMaterial`, combine rules, `SurfaceTagRegistry` (`"Default"` -> ID `0`) |
| **Shape Descriptors & Cache** | [`Engine/Physics/include/Kite/PhysicsShapeCache.hpp`](../../Engine/Physics/include/Kite/PhysicsShapeCache.hpp) | `PhysicsShapeKind` (`Box=0..HeightField=8`), `ShapeDesc`, `PhysicsShapeCacheStats` (`MaxCachedShapes = 4096`) |
| **Physics World API** | [`Engine/Physics/include/Kite/PhysicsScene.hpp`](../../Engine/Physics/include/Kite/PhysicsScene.hpp) | `PhysicsScene`, `PhysicsSettings`, `BodyDesc`, `BodyPropertiesDesc`, `CompoundSubShapeDesc`, queries, constraints, telemetry |
| **Physics World Internals** | [`docs/milestones/MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md`](../milestones/MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md) | `PhysicsSceneCore.cpp`, `PhysicsShapes.cpp`, `PhysicsBodyState.cpp`, `PhysicsStaticWorldShapes.cpp`, `PhysicsConstraints.cpp`, `PhysicsQueries.cpp`, `PhysicsDebugDraw.cpp`, `PhysicsContactCollector`, `ApplyWindForcesBatch` |
| **Character Backend** | [`Engine/Physics/include/Kite/CharacterController.hpp`](../../Engine/Physics/include/Kite/CharacterController.hpp) | `CharacterController` (`JPH::CharacterVirtual`), `CharacterControllerSettings`, `CharacterGroundState` |
| **Scale Budgets** | [`Engine/Core/include/Kite/PhysicsScalePreset.hpp`](../../Engine/Core/include/Kite/PhysicsScalePreset.hpp) | `PhysicsWorldScalePreset` (`Standard`, `Large`, `OpenWorld`, `Custom`) |
| **Project Config** | [`Engine/Project/include/Kite/Project.hpp`](../../Engine/Project/include/Kite/Project.hpp) | `ProjectPhysicsSettings`, `ProjectConfig` (32 named physics layers) |
| **ECS Core Components** | [`Engine/Scene/include/Kite/PhysicsComponents.hpp`](../../Engine/Scene/include/Kite/PhysicsComponents.hpp) | `CollisionShape3D`, `CollisionShapeType`, `RigidBody3D`, `BodyMotionType`, `CompoundCollider3D`, `CompoundSubShapeEntry` |
| **ECS Joint Components** | [`Engine/Scene/include/Kite/JointComponents.hpp`](../../Engine/Scene/include/Kite/JointComponents.hpp) | `JointCommonSettings`, `FixedJoint3D`, `HingeJoint3D`, `SliderJoint3D`, `DistanceJoint3D`, `ConeTwistJoint3D`, `SixDOFJoint3D` |
| **ECS Ragdoll Component** | [`Engine/Scene/include/Kite/RagdollComponent.hpp`](../../Engine/Scene/include/Kite/RagdollComponent.hpp) | `RagdollComponent`, `RagdollMode`, `RagdollBoneBinding` |
| **ECS Character Component** | [`Engine/Scene/include/Kite/AnimationComponents.hpp`](../../Engine/Scene/include/Kite/AnimationComponents.hpp) | `CharacterControllerComponent` |
| **ECS Impact Audio** | [`Engine/Scene/include/Kite/AudioComponents.hpp`](../../Engine/Scene/include/Kite/AudioComponents.hpp) | `PhysicsImpactAudioComponent`, `PhysicsImpactAudioRule` |
| **ECS-Jolt Bridge** | [`Engine/Scene/src/ScenePhysicsBridge.cpp`](../../Engine/Scene/src/ScenePhysicsBridge.cpp) | `ScenePhysicsBridge` (body lifecycle, transform sync, kinematic stepping, contact dispatch, wind) |
| **Scene Tick & Queue** | [`Engine/Scene/src/Scene.cpp`](../../Engine/Scene/src/Scene.cpp) | `ExecuteFixedControlsPhase`, `ExecutePhysicsPhase`, `ExecutePostStepSyncPhase`, `AfterComponentAdd`, `OnCommandsApplied` |
| **Deferred ECS Mutations** | [`Engine/SceneData/include/Kite/SceneCommandBuffer.hpp`](../../Engine/SceneData/include/Kite/SceneCommandBuffer.hpp) | `SceneCommandBuffer` (`EmplaceOrReplace`, `Remove`) |
| **Scene Queries & Scripting** | [`Engine/Scene/include/Kite/ScenePhysicsQueries.hpp`](../../Engine/Scene/include/Kite/ScenePhysicsQueries.hpp) & [`ScriptableEntity.hpp`](../../Engine/Scene/include/Kite/ScriptableEntity.hpp) | `ScenePhysicsQueries`, `ScriptableEntity` physics helpers, `OnCollision*`/`OnTrigger*`, `CollisionInfo`, `CollisionDetail` |
| **Mesh Bounds Auto-Fit** | [`Engine/Scene/src/MeshResourceResolver.cpp`](../../Engine/Scene/src/MeshResourceResolver.cpp) | `ResolveMeshSourceCPU`, `FitColliderToBounds`, `FitColliderToEntityMeshBounds` |
| **YAML Serialization** | [`Engine/Scene/src/SceneComponentCodecs.cpp`](../../Engine/Scene/src/SceneComponentCodecs.cpp) & [`SceneSerializer.cpp`](../../Engine/Scene/src/SceneSerializer.cpp) | Component YAML codecs and load-time collider fallback synthesis |
| **Shape Cooking** | [`Engine/Cooker/src/PhysicsShapeCooker.cpp`](../../Engine/Cooker/src/PhysicsShapeCooker.cpp) | `PhysicsShapeCooker::ComputePhysicsShapeProductKey`, `CookShapeBinary` (`KTDC PHYS`) |
| **Editor Inspectors & Menu** | [`Editor/UI/src/CustomComponentInspectors_PhysicsAudio.cpp`](../../Editor/UI/src/CustomComponentInspectors_PhysicsAudio.cpp) | Physics/Joint Inspectors (`SceneHierarchyPanel.cpp`, `PrefabStudioPanel.cpp`, `EditorAssetSpawnHelper.cpp`, `EditorMenuBar.cpp`) |

---

## 3. Core ECS Components & Authoring Rules

### Why `RigidBody3D` and `CollisionShape3D` Are Separate

KiteEngine mirrors Godot (`RigidBody3D` + `CollisionShape3D`) and Unreal/Unity separation between simulation dynamics and collision geometry:
- **`RigidBody3D`** defines **how an object moves and simulates** (`MotionType`, `Mass`, damping, gravity factor, linear/angular velocity caps, DOFs, CCD, wind drag, debris/sleep behavior).
- **`CollisionShape3D` / `CompoundCollider3D`** defines **the physical geometry and surface contact properties** (`ShapeType`, dimensions/hull/mesh, offset/rotation, `Friction`, `Restitution`, `Density`, `SurfaceTag`, `IsTrigger`, `AutoFitToMesh`).

Keeping them decoupled allows one `RigidBody3D` to own zero geometry on itself while aggregating one `CollisionShape3D`, a `CompoundCollider3D`, or multiple child entities carrying `CollisionShape3D` / `CompoundCollider3D` components (creating multi-part rigid bodies without creating separate Jolt actors per shape).

### Collision Shape Types (`CollisionShapeType`)

Defined in [`Engine/Scene/include/Kite/PhysicsComponents.hpp`](../../Engine/Scene/include/Kite/PhysicsComponents.hpp):

| Enum Value | Int | Primary Sizing Fields | Allowed `MotionType` | Typical Use Case |
| :--- | :---: | :--- | :--- | :--- |
| `Box` | `0` | `HalfExtent` (default `{0.5, 0.5, 0.5}`) | `Static`, `Kinematic`, `Dynamic` | Crates, walls, simple blocks, fast props |
| `Sphere` | `1` | `Radius` (default `0.5`) | `Static`, `Kinematic`, `Dynamic` | Balls, boulders, explosions/overlap spheres |
| `Capsule` | `2` | `Radius` (`0.5`), `HalfHeight` (`0.5`), `CapsuleAxis` (`0=X, 1=Y, 2=Z`) | `Static`, `Kinematic`, `Dynamic` | Character pawns, limbs, pillars, rounded canisters |
| `Cylinder` | `3` | `Radius` (`0.5`), `HalfHeight` (`0.5`) | `Static`, `Kinematic`, `Dynamic` | Barrels, wheels, columns, coins |
| `Cone` | `4` | `Radius` (`0.5`), `HalfHeight` (`0.5`) | `Static`, `Kinematic`, `Dynamic` | Traffic cones, spires, projectiles |
| `Plane` | `5` | `HalfExtent` / static infinite-style plane | **`Static` only** (forced by bridge) | Ground planes (`builtin://plane`) |
| `ConvexHull` | `6` | Resolved mesh / `CookedShapePath` | `Static`, `Kinematic`, `Dynamic` | **Irregular movable props** (rocks, debris, tools, furniture) |
| `Mesh` | `7` | Exact triangle mesh (`CookedShapePath` / mesh asset) | **`Static` only** (`Dynamic`/`Kinematic` rejected!) | Static terrain, cliffs, buildings, concave caves |

> **Note:** `PhysicsShapeKind` in `PhysicsShapeCache.hpp` adds `HeightField = 8` at the backend level for terrain/plugin heightfields; it is not part of `CollisionShapeType` (`0..7`).

#### Quick Decision Guide for Picking a Collider

- **Does the object move/fall/get pushed (`Dynamic` or `Kinematic`)?**
  - **Simple prop:** Use `Box`, `Sphere`, `Capsule`, `Cylinder`, or `Cone`. Enable `AutoFitToMesh = true` (or click the auto-fit action in Editor) to match its mesh bounding box via `FitColliderToEntityMeshBounds`.
  - **Irregular single mesh (e.g., a rock):** Use `ConvexHull` (wraps outer silhouette tightly as a convex hull and supports `Dynamic` simulation). If `ConvexHull` is too expensive or misses concave alcoves, build an approximation with `CompoundCollider3D` or child `CollisionShape3D` entities.
  - **Never use `Mesh` (`TriangleMesh`) on a `Dynamic` or `Kinematic` body.** `ScenePhysicsBridge` rejects it and tears the body down.
- **Is the object completely stationary architecture (`Static`)?**
  - Use `Mesh` for concave caves, buildings, ramps, or static terrain props, or primitives/compound shapes whenever analytical bounds suffice.

### `CollisionShape3D` Reference

Legacy aliases: YAML `"CollisionShape"`, C++ typedef `BodyShapeType`.

| Field | Default | Meaning |
| :--- | :--- | :--- |
| `ShapeType` | `Box` | Shape kind (`Box`..`Mesh`) |
| `HalfExtent` | `{0.5f, 0.5f, 0.5f}` | Half-extents along local X/Y/Z for `Box` (and plane sizing) |
| `Radius` | `0.5f` | Radius for `Sphere`, `Capsule`, `Cylinder`, `Cone` |
| `HalfHeight` | `0.5f` | Half cylinder/cone/capsule core height |
| `CapsuleAxis` | `1` | `0 = X`, `1 = Y`, `2 = Z` |
| `Offset` | `{0, 0, 0}` | Local position offset relative to entity `TransformComponent` |
| `Rotation` | `{1, 0, 0, 0}` | Local rotation quaternion (`w, x, y, z`) |
| `Friction` | `0.5f` | Surface friction coefficient |
| `Restitution` | `0.0f` | Bounciness (`0.0` = no bounce) |
| `Density` | `1000.0f` | Density used when `RigidBody3D::AutoMassFromDensity` is enabled |
| `FrictionCombine` | `Average` | `PhysicsCombineMode`: `Average`, `Min`, `Max`, `Multiply` |
| `RestitutionCombine` | `Max` | `PhysicsCombineMode`: `Average`, `Min`, `Max`, `Multiply` |
| `SurfaceTag` | `"Default"` | Semantic surface name resolved by `SurfaceTagRegistry` (`"Default"` -> ID `0`) |
| `PhysicsMaterialPath` | `""` | Asset path to `.kitephysicsmat` / material asset |
| `PhysicsMaterialAsset` | `{0}` | `AssetHandle` for assigned physics material |
| `CookedShapePath` | `""` | Path to cooked binary shape cache (`KTDC PHYS`) |
| `IsTrigger` | `false` | Turns this collider into a sensor (fires `OnTrigger*` instead of physical collision impulse; static sensors map to `STATIC_SENSOR` broadphase) |
| `AutoFitToMesh` | `false` | Fits collider bounds automatically from the entity's visual mesh via `MeshResourceResolver` |

### `RigidBody3D` Reference

Legacy C++ alias: `RigidBodyComponent`.

| Field | Default | Meaning |
| :--- | :--- | :--- |
| `RuntimeBodyID` | invalid | Transient runtime Jolt body handle (`PhysicsBodyHandle`, not authored) |
| `MotionType` | `Dynamic` | `Static (0)`, `Kinematic (1)`, or `Dynamic (2)` |
| `IsDynamic` | `true` | Legacy mirror / toggle synchronized with `MotionType` |
| `CollisionDetection` | `Discrete` | `Discrete` or `LinearCast` (CCD for fast-moving projectiles/objects) |
| `AllowedDOFs` | `DOF_All` (`0x3F`) | `PhysicsDOFFlags` bitmask (`DOF_None`, `DOF_TranslationX/Y/Z`, `DOF_RotationX/Y/Z`, `DOF_All`) to lock translation or tilt axes |
| `Mass` | `1.0f` | Mass in kg (recomputed from shape volume × `Density` only when `MotionType == Dynamic` and `AutoMassFromDensity == true`) |
| `AutoMassFromDensity` | `false` | Compute `Mass` from collider volume and `CollisionShape3D::Density` (`Dynamic` bodies only) |
| `CenterOfMassOffset` | `{0, 0, 0}` | Local center-of-mass shift (e.g. lowering CoM stabilizes vehicles/boats/props) |
| `LinearDamping` | `0.05f` | Linear drag damping |
| `AngularDamping` | `0.05f` | Rotational drag damping |
| `GravityFactor` | `1.0f` | Multiplier on `ProjectPhysicsSettings::Gravity` (`0.0` = floating, negative = inverted) |
| `MaxLinearVelocity` | `500.0f` | Speed clamp (m/s) |
| `MaxAngularVelocity` | `0.25f * pi * 60.0f` | Angular speed clamp (rad/s) |
| `AllowSleeping` | `true` | Put idle bodies to sleep to save CPU |
| `IsDebris` | `false` | Routes body to `DEBRIS` BroadPhase layer (collides with `NON_MOVING` + `MOVING`, skips `DEBRIS` & `STATIC_SENSOR`) |
| `WindDragCoefficient` | `0.0f` | Enables batch atmospheric wind forces via `ApplyWindForces` / `ApplyWindForcesBatch` |

### `CompoundCollider3D` Reference

Use `CompoundCollider3D` when a single entity needs multiple primitive/hull shapes without creating child entities:
- `SubShapes` (`std::vector<CompoundSubShapeEntry>`): each entry contains all geometry/material/offset/rotation/trigger fields of `CollisionShape3D` (except `AutoFitToMesh`) plus `SubShapeTag` (`std::string`).
- **Codec Limit:** YAML serialization (`SceneComponentCodecs.cpp`) supports up to `256` sub-shapes per `CompoundCollider3D`.
- `AllowRuntimeShapeMutation` (`bool`, default `false`): opt-in flag when sub-shapes are modified dynamically at runtime.

### Deserialization Fallback Behavior (`SceneSerializer.cpp`)

If an entity loaded from a `.kitescene` file has `RigidBody3D` + `TransformComponent` but **no** `CollisionShape3D`, `CompoundCollider3D`, or descendant collider, `SceneSerializer` automatically adds a fallback `CollisionShape3D`:
- `builtin://plane` -> `Plane`
- mesh hint containing `sphere` -> `Sphere`
- mesh hint containing `cylinder` -> `Cylinder`
- mesh hint containing `cone` -> `Cone`
- otherwise -> `Box` sized using `tc.Scale * 0.5f`

Do not rely on this legacy fallback when authoring new scenes/prefabs; always author explicit colliders.

---

## 4. Advanced Gameplay Physics Components

### `CharacterControllerComponent`

Defined in [`Engine/Scene/include/Kite/AnimationComponents.hpp`](../../Engine/Scene/include/Kite/AnimationComponents.hpp), backed by `CharacterController` (`JPH::CharacterVirtual` wrapper) in [`Engine/Physics/include/Kite/CharacterController.hpp`](../../Engine/Physics/include/Kite/CharacterController.hpp):
- **Key component defaults:** `WalkSpeed = 3.5`, `RunSpeed = 7.0`, `JumpSpeed = 6.0`, `TurnSmoothing = 12.0`, `OrientRotationToMovement = true`, `ConsumeRootMotion = true`.
- **`CharacterControllerSettings` defaults:** `Radius = 0.35`, `HalfHeight = 0.65`, `Mass = 75`, `Gravity = {0, -19.62, 0}`, plus `CoyoteTimeSeconds`, `JumpBufferSeconds`, `MaxAirJumps`, and `CharacterGroundState`.
- **Integration:** Works with `PlayerControllerComponent`, `PawnControlInputComponent`, and `NavAgentComponent`.
- **Important:** Do **not** combine `CharacterControllerComponent` with expecting a standard `RigidBody3D` Jolt actor on the same entity — `ScenePhysicsBridge::CreateBodyForEntity` skips entities that have `CharacterControllerComponent`.

### Physics Joints (`JointComponents.hpp`)

All 6 joints belong to Inspector Category `"Physics Joints"` and inherit `JointCommonSettings`:
- **Common settings:** `ConnectedEntityUUID` (`{0}` connects to the world static anchor), `LocalAnchorA`, `LocalAnchorB`, `AutoConfigureConnectedAnchor`, `CollideConnected`, `BreakForce`, `BreakTorque`.
- **Available joint types:**
  1. `FixedJoint3D` — locks two bodies (or body + world) rigidly together until break thresholds are exceeded.
  2. `HingeJoint3D` — single-axis rotation (doors, wheels, levers).
  3. `SliderJoint3D` — single-axis linear slide (pistons, elevators, drawers).
  4. `DistanceJoint3D` — min/max/spring distance constraint (ropes, chains, suspension links).
  5. `ConeTwistJoint3D` — angular cone/twist limits (doll/ragdoll sockets, hanging lamps).
  6. `SixDOFJoint3D` — per-axis `SixDOFAxisMotion` + `JointMotorMode` motors across all 6 DOFs.

### `RagdollComponent`

Defined in [`Engine/Scene/include/Kite/RagdollComponent.hpp`](../../Engine/Scene/include/Kite/RagdollComponent.hpp):
- `Mode` (`RagdollMode`): `Disabled`, `KinematicHitboxes`, `FullRagdoll`, `ActiveRagdoll`.
- **Key fields:** `AssetPath` / `RagdollAsset`, `AutoGenerateFromSkeleton`, `Stabilize`, `DisableCharacterControllerInFullRagdoll`, `RagdollBoneBinding` list, motor tuning (`MotorStiffness = 12`, `MotorDamping = 0.85`, `MaxMotorTorque = 1500`).
- During `FullRagdoll` / `ActiveRagdoll` steps, `Scene.cpp` simulates physics first and executes `WriteBackRagdollPoses` in `ExecutePostStepSyncPhase`.

### `PhysicsImpactAudioComponent`

Defined in [`Engine/Scene/include/Kite/AudioComponents.hpp`](../../Engine/Scene/include/Kite/AudioComponents.hpp):
- Evaluates `PhysicsImpactAudioRule` entries automatically inside `ScenePhysicsBridge::DispatchContactEvents` on **non-trigger** `Enter` and `Stay` contacts using `RelativeImpactSpeed`, `NormalImpulse`, and `OtherSurfaceTag`.

---

## 5. Workflows: KiteEditor, Prefabs & YAML Serialization

### Workflow A: Adding Physics in KiteEditor

1. **Ensure you have a static floor/ground:**
   - Select your ground plane/floor entity -> **Add Component** -> **`RigidBody3D`** (`MotionType = Static`) + **`CollisionShape3D`** (`ShapeType = Plane` or `Box` matching the floor scale).
2. **Option 1 — Spawn a ready-made primitive (`SceneHierarchyPanel`):**
   - Use **Physics Templates** in the Scene Hierarchy context/create menu:
     - `Dynamic Box (Falling)`
     - `Dynamic Sphere (Falling)`
3. **Option 2 — Add physics to an imported `.kiteasset` mesh (e.g. a rock):**
   - Dragging a `.kiteasset` Mesh into the viewport creates an entity **without** physics and **without** a Prefab link (`EditorAssetSpawnHelper.cpp`).
   - Select the entity -> Inspector -> **Add Component** -> **`RigidBody3D`** (`MotionType = Dynamic` if movable, `Static` if fixed scenery).
   - **Add Component** -> **`CollisionShape3D`**:
     - Choose `ConvexHull` for an irregular falling/movable rock (or `Sphere`/`Box` + enable `AutoFitToMesh` / trigger bounds fitting in Inspector for lowest CPU cost).
     - Choose `Mesh` **only** if `RigidBody3D::MotionType == Static`.
4. **Save as a reusable Prefab (optional):**
   - Right-click the configured entity in Scene Hierarchy -> **Save as Prefab...** to persist the `RigidBody3D` + `CollisionShape3D` + mesh + materials into a reusable Prefab asset.
   - *Limitation to know:* In `PrefabStudioPanel.cpp`, the collider dropdown currently exposes 6 shape types (`Box`, `Sphere`, `Cylinder`, `Cone`, `Plane`, `Mesh`). To author `Capsule` or `ConvexHull`, configure the entity in the regular Scene Entity Inspector first or author it in YAML before saving/editing.
5. **Verify visually before committing:**
   - Press **`F1`** (or toggle `Physics Wireframe` in the top menu bar) to confirm the wireframe collider aligns tightly with the mesh.
   - Press **`F5`** (Play) to verify collisions, settling, and sleep behavior, **`F6`** to Pause, and **`F7`** to Stop (which calls `RestoreBodies` to reset runtime physics transforms cleanly).

### Workflow B: `.kitescene` & Prefab YAML Property Keys (`SceneComponentCodecs.cpp`)

Use these exact verified key names when inspecting, diffing, or generating `.kitescene` / Prefab YAML entries:

- **`CollisionShape3D`** *(legacy component name `CollisionShape` also supported on read)*:
  - Geometry: `ShapeType`, `HalfExtent`, `Radius`, `HalfHeight`, `CapsuleAxis`, `Offset`, `Rotation`
  - Material & Contact: `Friction`, `Restitution`, `Density`, `FrictionCombine`, `RestitutionCombine`, `SurfaceTag`, `PhysicsMaterialPath`, `PhysicsMaterialAsset`
  - Flags & Caching: `CookedShapePath`, `IsTrigger`, `AutoFitToMesh`
- **`RigidBody3D`** *(legacy C++ `RigidBodyComponent`)*:
  - Motion & Solver: `MotionType`, `IsDynamic`, `CollisionDetection`, `AllowedDOFs`
  - Mass & Dynamics: `Mass`, `AutoMassFromDensity`, `CenterOfMassOffset`, `LinearDamping`, `AngularDamping`, `GravityFactor`, `MaxLinearVelocity`, `MaxAngularVelocity`
  - Flags & Environment: `AllowSleeping`, `IsDebris`, `WindDragCoefficient`
- **`CompoundCollider3D`**:
  - Top-level: `AllowRuntimeShapeMutation`, `SubShapeCount` *(0–256)*
  - Per sub-shape index `<i>` (`0 .. SubShapeCount - 1`):
    `SubShape_<i>_ShapeType`, `SubShape_<i>_HalfExtent`, `SubShape_<i>_Radius`, `SubShape_<i>_HalfHeight`, `SubShape_<i>_CapsuleAxis`, `SubShape_<i>_Offset`, `SubShape_<i>_Rotation`, `SubShape_<i>_Friction`, `SubShape_<i>_Restitution`, `SubShape_<i>_Density`, `SubShape_<i>_FrictionCombine`, `SubShape_<i>_RestitutionCombine`, `SubShape_<i>_SurfaceTag`, `SubShape_<i>_PhysicsMaterialPath`, `SubShape_<i>_PhysicsMaterialAsset`, `SubShape_<i>_CookedShapePath`, `SubShape_<i>_IsTrigger`, `SubShape_<i>_SubShapeTag`

---

## 6. C++ Runtime, Simulation Lifecycle & Gameplay API

### Fixed-Step Order (`Scene::ExecuteFixedTickInternal`)

Each physics fixed step executes in three ordered phases inside `Engine/Scene/src/Scene.cpp`:

1. **`ExecuteFixedControlsPhase`**
   - `ScenePhysicsBridge::SyncKinematicBodies`: drives `Kinematic` bodies via `MoveKinematicD`, or performs a clean teleport if single-step displacement exceeds `sqrt(25) = 5 m`.
   - `CharacterControllerComponent::Update` (`JPH::CharacterVirtual` movement/grounding).
   - `Ragdoll` control & motor updates.
   - `ScenePhysicsBridge::ApplyWindForces` (`ApplyWindForcesBatch` for bodies with `WindDragCoefficient > 0`).
   - `SyncJointsBeforeStep`.
2. **`ExecutePhysicsPhase`**
   - `PhysicsScene::Step`: flushes `MarkBroadPhaseDirty()` at most once immediately before `m_PhysicsSystem.Update()`.
3. **`ExecutePostStepSyncPhase`**
   - `ScenePhysicsBridge::SynchronizeTransforms`: writes simulated Jolt poses back to `TransformComponent`.
   - `WriteBackRagdollPoses` and `Character::OnPostStepSync`.
   - `ScenePhysicsBridge::DispatchContactEvents`: zero-alloc drain of `PhysicsContactCollector` -> dispatches `OnCollision*`, `OnTrigger*`, and `PhysicsImpactAudioComponent`.
   - `EvaluateBreakageAndSync` (handles joint break forces/torques).

### Adding/Modifying Physics Components at Runtime in C++

Do **not** expect raw `Entity::AddComponent<RigidBody3D>()` outside command-buffer synchronization to create a Jolt body mid-frame:
- `AfterComponentAdd` appends the entity to `m_PendingPhysicsEntities` / `m_PendingPhysicsRebuildEntities` / `m_PendingJointEntities`, which are processed in `Scene::OnCommandsApplied()`.
- **Recommended pattern in `ScriptableEntity` / gameplay systems:** queue structural edits through `GetCommandBuffer().EmplaceOrReplace<T>(...)` / `GetCommandBuffer().Remove<T>(...)`.
- **Direct engine/tool pattern:** if mutating outside `SceneCommandBuffer` on the scene owner thread, explicitly call `ScenePhysicsBridge::CreateBodyForEntity(...)`, `RebuildBodyForEntity(...)`, or `SyncBodyProperties(...)`.
- **Moving bodies cleanly:**
  - `Dynamic`: use forces/impulses/velocities (`AddForce*`, `AddTorque`, `Add*Impulse*`, `*Velocity` helpers on `ScriptableEntity`), not direct `TransformComponent` writes.
  - `Kinematic`: update target `TransformComponent` so `SyncKinematicBodies` computes `MoveKinematicD`, or call `TeleportEntity` for instantaneous warps.

### `ScriptableEntity` Physics Helpers & Callbacks

Defined in [`Engine/Scene/include/Kite/ScriptableEntity.hpp`](../../Engine/Scene/include/Kite/ScriptableEntity.hpp) and [`ScenePhysicsQueries.hpp`](../../Engine/Scene/include/Kite/ScenePhysicsQueries.hpp):

- **Body dynamics helpers:** `AddForce*`, `AddTorque`, `Add*Impulse*`, velocity getters/setters (`*Velocity` family), and teleportation.
- **Scene Queries:** `Raycast*`, shape sweeps (`*Cast` family), `Overlap*`, `CollidePoint`, `ClosestPoint`, returning `SceneHitResult` / `SceneOverlapResult` and configurable via `SceneQueryFilter` (`SceneQueryTriggerMode`, `SceneMotionTypeMask`, layer masks).
- **Contact Callbacks:** Override `OnCollision*` and `OnTrigger*` (`Enter`, `Stay`, `Exit`), receiving `CollisionInfo` and inspecting contact manifold/impulse/surface metadata via `GetActiveCollisionDetail()` (`CollisionDetail`).

---

## 7. Layers, Materials, Scale Presets & Shape Cooking

### BroadPhase Categories & Collision Matrix (`PhysicsLayers.hpp`)

KiteEngine maps **32 game layers** × **4 BroadPhase categories** into **128 `ObjectLayer`s** (`Layers::Make`):

| BroadPhase Layer | Index | Category | Collides With |
| :--- | :---: | :--- | :--- |
| `NON_MOVING` | `0` | `NonMoving` | `MOVING`, `DEBRIS` (Static vs. Static never collides) |
| `MOVING` | `1` | `Moving` | `NON_MOVING`, `MOVING`, `STATIC_SENSOR`, `DEBRIS` |
| `STATIC_SENSOR` | `2` | `StaticSensor` | **`MOVING` only** |
| `DEBRIS` | `3` | `Debris` | `NON_MOVING` and `MOVING` (skips `DEBRIS` & `STATIC_SENSOR`) |

Custom per-game-layer filtering uses the `32x32` bitmask `LayerCollisionMatrix` configured in `ProjectConfig` / `ProjectPhysicsSettings`.

### `PhysicsMaterial` Combine Rules (`PhysicsMaterial.hpp`)

When two colliders touch, effective friction and restitution select the combine mode by precedence:

$$\text{Max} > \text{Multiply} > \text{Min} > \text{Average}$$

Semantic material names resolve through `SurfaceTagRegistry` (`"Default"` hashes/maps to ID `0` via FNV-1a).

### Project Physics Defaults & World Scale Presets (`Project.hpp` & `PhysicsScalePreset.hpp`)

Default `ProjectPhysicsSettings`:
- `Gravity`: `{0, -9.81, 0}`
- `FixedTimestep`: `1/60` s (clamped to `[1/240, 1/15]`)
- `MaxFixedSubsteps`: `4`
- `CollisionSteps`: `1`
- `NumVelocitySteps`: `10`, `NumPositionSteps`: `2`
- `BounceVelocityThreshold`: `1.0`, `PenetrationSlop`: `0.02`
- `AllowSleepingByDefault`: `true`, `DeterministicSimulation`: `true`

Available `PhysicsWorldScalePreset` capacity budgets:

| Preset | Max Bodies | Max Body Pairs | Max Constraints | Temp Allocator |
| :--- | :---: | :---: | :---: | :---: |
| `Standard` | `10,240` | `65,536` | `20,480` | `32 MB` |
| `Large` | `32,768` | `131,072` | `40,960` | `64 MB` |
| `OpenWorld` | `65,536` | `262,144` | `65,536` | `96 MB` |
| `Custom` | Project-configured | Project-configured | Project-configured | Project-configured |

### Shape Cooking & Caching

- **`PhysicsShapeCooker` ([`Engine/Cooker/src/PhysicsShapeCooker.cpp`](../../Engine/Cooker/src/PhysicsShapeCooker.cpp)):** pre-cooks `Mesh` and `ConvexHull` payloads into `KTDC PHYS` binary products (`ComputePhysicsShapeProductKey`, `CookShapeBinary`) referenced via `CookedShapePath`.
- **`PhysicsShapeCache` ([`Engine/Physics/include/Kite/PhysicsShapeCache.hpp`](../../Engine/Physics/include/Kite/PhysicsShapeCache.hpp)):** deduplicates runtime Jolt shapes up to `MaxCachedShapes = 4096`.
