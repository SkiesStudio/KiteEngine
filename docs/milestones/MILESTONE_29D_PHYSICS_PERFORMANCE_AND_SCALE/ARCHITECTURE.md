# Milestone 29D — Physics Performance, Concurrency & Open-World Scale Hardening Architecture

- **Status:** Proposed (`Phase 58D.0`–`58D.1` — `2` Release Waves / `4` Batches `M29D-A0`..`M29D-B2` / `8` Atomic Checkpoints `M29D-A0.1`..`M29D-B2.2`, covering `8` Canonical Requirements `C29D-01`..`C29D-08`).
- **Baseline:** Post-M22 (dirty transforms, simulation dormancy, sparse spatial grid), [M24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md) (`TrackedTempAllocator` & [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp)), [M25](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md) (mechanical god-file decomposition discipline), M27 (single-source [`ScenePhysicsBridge`](../../../Engine/Scene/include/Kite/ScenePhysicsBridge.hpp), `PhysicsHandles.hpp`, `KTDC` `PHYS` cooking, ECS Joints, `JPH::Ragdoll`, `RVec3`/`StateRecorder` determinism), and [M32](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) (`ApplyWindForces` relative aerodynamic drag).
- **Scheduling & Parallelism:** Zero dependency on **M28** or **M29**, and `100%` file-disjoint from [M29B (Render Architecture Hardening, Concurrency & Transient VRAM)](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md), [M29C (Animation Performance, Compression & Modularity)](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/ARCHITECTURE.md), and [M29E (VFX Performance, Concurrency & GPU Compute Hardening)](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/ARCHITECTURE.md) (`Engine/Physics/*`, [`Engine/Project/include/Kite/Project.hpp`](../../../Engine/Project/include/Kite/Project.hpp), [`Engine/Scene/src/ScenePhysicsBridge.cpp`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp), [`CMakeLists.txt`](../../../CMakeLists.txt), and physics regression targets). Executes **in parallel with `M29B || M29C || M29E`** (or earlier alongside **M28**/**M29**) directly ahead of [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) (`(M29B || M29C || M29D || M29E) → M30`), adding **zero calendar delay** to M30 while supplying hardened open-world physics throughput and `DOUBLE_PRECISION` verification cleanly to [M33](../MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md), [M34](../MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/ARCHITECTURE.md), and [M35](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 5 Resolved Physics Performance Bottlenecks

KiteEngine's M27 physics integration provides a strong multi-threaded foundation atop Jolt Physics (`JobSystemEnkiTS`, `TrackedTempAllocator`, `PhysicsShapeCache`, `KTDC` `PHYS` cooking, and deterministic `StateRecorder` state restoration). Direct source auditing uncovered **5 concrete hot-path, scaling, and maintenance bottlenecks** resolved cleanly by **Milestone 29D** ahead of M30 release qualification and open-world Era 5 workloads:

1. **Mechanical `PhysicsScene.cpp` Decomposition (`C29D-01`):**
   - [`PhysicsScene.cpp`](../../../Engine/Physics/src/PhysicsScene.cpp) currently spans `3,744` lines mixing `TrackedTempAllocator`, `PhysicsScene` lifecycle and `Step()` / `SaveState()` / `RestoreState()`, shape builders and compound/cache wiring, 6 constraint builders, spatial queries (`CastRay`, `SphereCast`, `Overlap*`), and debug rendering in one monolithic translation unit (`881`-line header [`PhysicsScene.hpp`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp)).
   - *Resolution:* Pure-mechanical decomposition into `<= 1,000`-line translation units (`PhysicsSceneCore.cpp`, `PhysicsShapes.cpp`, `PhysicsConstraints.cpp`, `PhysicsQueries.cpp`, `PhysicsDebugDraw.cpp`) compiled in [`Engine/Physics/CMakeLists.txt`](../../../Engine/Physics/CMakeLists.txt), preserving public symbols and zero behavioral drift.

2. **Lock-Free Per-Worker `PhysicsContactCollector` (`C29D-02`):**
   - [`PhysicsContactCollector.hpp`](../../../Engine/Physics/include/Kite/PhysicsContactCollector.hpp) protects contact/trigger recording under a single shared `std::mutex m_Mutex` across Jolt narrow-phase workers: `RecordJoltContact` ([L644](../../../Engine/Physics/include/Kite/PhysicsContactCollector.hpp#L644)), `OnContactRemoved` ([L193](../../../Engine/Physics/include/Kite/PhysicsContactCollector.hpp#L193)), `RecordSubShapeTriggerContact` ([L558](../../../Engine/Physics/include/Kite/PhysicsContactCollector.hpp#L558)), and `PushCharacterContact` ([L218](../../../Engine/Physics/include/Kite/PhysicsContactCollector.hpp#L218)). Under dense collisions, destruction cascades, or crowd overlapping sensors, worker threads serialize on one lock inside `PhysicsSystem::Update()`.
   - *Resolution:* Replace the global callback mutex during simulation with **lock-free per-worker / thread-local `ThreadBuffer` queues** (registered once on first worker touch into an atomic intrusive/lock-free registry cleared safely at `DrainAndReconcile()`), merging all per-thread pending events, removals, and bounded debug contact samples deterministically on the owner thread after `Step()`.

3. **Coalesced `MarkBroadPhaseDirty()` Flushing (`<= 1×/Tick`, `C29D-03`):**
   - [`ScenePhysicsBridge.cpp`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp) triggers immediate full-tree `physicsScene->OptimizeBroadPhase()` on individual entity rebuilds and property syncs ([L889](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L889), [L961](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L961), [L974](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L974), [L990](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L990), [L996](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L996), [L1053](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L1053)), alongside [`PrefabComposer.cpp`](../../../Engine/Scene/src/PrefabComposer.cpp#L1867) and [`SceneTransactionHistory.cpp`](../../../Engine/Scene/src/SceneTransactionHistory.cpp#L937). Spawning prefab batches, streaming M34 world chunks, or activating M35 foliage collision pools rebuilds Jolt's broad-phase quadtree repeatedly within a single tick.
   - *Resolution:* Introduce `PhysicsScene::MarkBroadPhaseDirty()` and a private `FlushBroadPhaseIfDirty()` invoked automatically **at most once per simulation step** inside [`PhysicsScene::Step()`](../../../Engine/Physics/src/PhysicsScene.cpp#L256) prior to `m_PhysicsSystem.Update()` (plus keeping explicit `OptimizeBroadPhase()` for post-load initialization / `RestoreState()` / standalone queries, clearing the dirty flag).

4. **Zero-Alloc `DispatchContactEvents` & Single-Lock `ApplyWindForcesBatch` (`C29D-04`):**
   - [`ScenePhysicsBridge::DispatchContactEvents()`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L1138-L1328) allocates fresh `rawEvents`, `dispatches`, `seenPairEvents` (`std::unordered_set`), and per-dispatch `slotIDs` vectors on the heap every physics step. Meanwhile, [`ScenePhysicsBridge::ApplyWindForces()`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L1330-L1375) issues **7 separate `BodyInterface` lock acquisitions per dynamic body** (`IsBodyAlive`, `IsBodyInSimulation`, `IsBodyDynamic`, `GetCenterOfMassPosition`, `GetLinearVelocity`, `IsActive`, `AddForce`).
   - *Resolution:* Move `rawEvents`, `dispatches`, `seenPairEvents`, and `slotIDs` into reusable `SceneData`/scene-scoped scratch storage (`0` steady-state heap allocations per tick) while tightening slot copy guards; replace per-body `BodyInterface` round-trips with `PhysicsScene::ApplyWindForcesBatch()` reading `CenterOfMassPosition`, `LinearVelocity`, active/motion state, and applying force inside **one `JPH::BodyLockWrite`** per body.

5. **4-Layer BroadPhase, Open-World Scale Presets & `KITE_PHYSICS_DOUBLE_PRECISION=ON` Gate (`C29D-05`..`C29D-08`):**
   - [`PhysicsLayers.hpp`](../../../Engine/Physics/include/Kite/PhysicsLayers.hpp#L29-L33) uses only `2` BroadPhase layers (`NON_MOVING`, `MOVING`), forcing stationary triggers/wind zones and transient debris into the primary static/dynamic trees, while [`PhysicsSettings`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp#L39-L53) defaults to `10,240` bodies / pairs / constraints and `10 MB` temp memory (diverging from [`ProjectPhysicsSettings`](../../../Engine/Project/include/Kite/Project.hpp#L61-L76)). Moreover, [`KITE_PHYSICS_DOUBLE_PRECISION`](../../../CMakeLists.txt#L19) defaults to `OFF` without an automated CI far-origin regression gate (`>= 10 km` from origin).
   - *Resolution:* Expand to **4 BroadPhase layers** (`NON_MOVING`, `MOVING`, `STATIC_SENSOR`, `DEBRIS`; `128` `ObjectLayer`s preserving all `32` game layers), add unified `PhysicsWorldScalePreset` (`Standard`, `Large`, `OpenWorld` up to `65,536` bodies / `131,072` pairs / `65,536` constraints / `32–64 MB` temp allocator) + M30 dense stress benchmarks, and qualify `KITE_PHYSICS_DOUBLE_PRECISION=ON` far-origin stability ahead of M34 open-world chunk streaming.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 29D additions strictly comply with [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` allowances):

| Layer | Module(s) | Owns in M29D | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | Scratch buffers/helpers used by `ScenePhysicsBridge`, [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) `PhysicsTempAllocator` reporting, `KITE_PHYSICS_DOUBLE_PRECISION` root CMake option ([`CMakeLists.txt`](../../../CMakeLists.txt)). | `Jolt/`, `RHI`, `Renderer`, `SceneRendering` |
| **Level 1** | `Physics` (`OBJECT`) | Modular `<= 1,000`-line `PhysicsScene*` TUs, lock-free thread-local [`PhysicsContactCollector.hpp`](../../../Engine/Physics/include/Kite/PhysicsContactCollector.hpp), `MarkBroadPhaseDirty()` + auto-flush in `Step()`, `ApplyWindForcesBatch()`, 4-layer [`PhysicsLayers.hpp`](../../../Engine/Physics/include/Kite/PhysicsLayers.hpp), `PhysicsWorldScalePreset` & [`PhysicsSettings`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp#L39-L53), `PhysicsMath.hpp` `JPH_DOUBLE_PRECISION` parity. | `Scene`, `SceneRendering`, `RHI`, `Editor` |
| **Level 2 / 3** | `Project`, `Scene` (`OBJECT`) | [`ProjectPhysicsSettings`](../../../Engine/Project/include/Kite/Project.hpp#L61-L76) scale preset alignment, [`RigidBody3D`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp#L79-L104) `IsDebris` flag, coalesced `MarkBroadPhaseDirty()` & zero-alloc `DispatchContactEvents()` / batched `ApplyWindForces()` in [`ScenePhysicsBridge.cpp`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp), [`PrefabComposer.cpp`](../../../Engine/Scene/src/PrefabComposer.cpp), and [`SceneTransactionHistory.cpp`](../../../Engine/Scene/src/SceneTransactionHistory.cpp). | Direct `JPH::` broadphase mutations outside `PhysicsScene` seam |
| **Level 5** | `Tests` | `KiteM29DPhysicsHotPathAndConcurrencyTests`, `KiteM29DPhysicsScaleBenchmarkTests` (`--stress` opt-in), `KiteM29DDoublePrecisionTests`, and strict runtime export + M30 handoff gates. | Hard-linking Editor UI in Physics runtime gates |

---

## 3. Data-Flow Architecture

```mermaid
flowchart LR
    subgraph SceneSync ["Pre-Step Scene Sync (Engine/Scene)"]
        Mut["Entity Spawns / Prefabs / Chunk Mounts"] -->|"MarkBroadPhaseDirty()"| DirtyFlag["BroadPhase Dirty Flag"]
        WindView["RigidBody3D Wind Drag Bodies"] -->|"Single BodyLockWrite Pass"| WindBatch["PhysicsScene::ApplyWindForcesBatch()"]
    end

    subgraph JoltWorkers ["Multi-Threaded Jolt Step (Engine/Physics + enkiTS)"]
        DirtyFlag -->|"Max 1x Flush before Update()"| BroadPhase["4-Layer BroadPhase: NonMoving / Moving / StaticSensor / Debris"]
        BroadPhase --> Narrow["enkiTS Worker Narrow-Phase Callbacks"]
        Narrow -->|"Lock-Free Push"| TL["Per-Worker Thread-Local Contact Buffers"]
        WindBatch --> BroadPhase
    end

    subgraph PostStep ["Owner-Thread Drain & Dispatch (0 Heap Allocs)"]
        TL -->|"Deterministic Merge + Sort"| Reconcile["PhysicsContactCollector::DrainAndReconcile()"]
        Reconcile -->|"Persistent Scratch Buffers"| Dispatch["ScenePhysicsBridge::DispatchContactEvents()"]
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.6`) & Explicit Non-Goals

### 4.1 Modular `PhysicsScene` Translation-Unit Layout (`M29D-A0.1`)
Split [`PhysicsScene.cpp`](../../../Engine/Physics/src/PhysicsScene.cpp) (`3,744` lines) purely mechanically into five cohesive `<= 1,000`-line files listed in [`Engine/Physics/CMakeLists.txt`](../../../Engine/Physics/CMakeLists.txt) via a private internal header `Engine/Physics/src/PhysicsSceneInternal.hpp`:
- `PhysicsSceneCore.cpp`: `TrackedTempAllocator`, `PhysicsScene` ctor/dtor, `Step()`, `MarkBroadPhaseDirty()`, `FlushBroadPhaseIfDirty()`, `OptimizeBroadPhase()`, `SaveState()`/`RestoreState()`, telemetry, `ApplyWindForcesBatch()`.
- `PhysicsShapes.cpp`: `CreateShape*`, `PhysicsShapeCache` / `KTDC PHYS` deserialization, `CreateBody`, `DestroyBody`, body property & kinematic setters.
- `PhysicsConstraints.cpp`: `ConstraintStorage` slot management + `CreateFixed`/`Hinge`/`Slider`/`Distance`/`SwingTwist`/`SixDOFConstraint` & joint breaking/driving.
- `PhysicsQueries.cpp`: `CastRay`, `SphereCast`, `OverlapSphere`/`OverlapBox`/`OverlapCapsule`, broad-phase & object-layer query filters.
- `PhysicsDebugDraw.cpp`: `RHIPhysicsDebugRenderer` adapters and buffered line/wireframe debug primitives.

### 4.2 Lock-Free Per-Worker `PhysicsContactCollector` (`M29D-A0.2`)
- **Thread Registration Contract:** Each worker thread touching `OnContactAdded`, `OnContactPersisted`, `OnContactRemoved`, `RecordSubShapeTriggerContact`, or `PushCharacterContact` acquires a thread-local `WorkerSlot*` owned by `PhysicsContactCollector` (reusing an atomic singly-linked registry `m_WorkerSlotsHead` created once per lifetime/collector). Zero mutexes are acquired inside narrow-phase callbacks.
- **Deterministic Owner-Thread Merge:** At `DrainAndReconcile()`, no Jolt worker jobs are running (`m_IsStepping == false`). The owner thread iterates registered worker slots, transfers their vectors into persistent `m_Drain*Scratch` containers (preserving buffer capacities across steps), sorts contacts/removals canonically by `(PairKey / CharPairKey, Type, IsTrigger)` prior to reconciliation, and runs M27's Enter/Stay/Exit state machine.
- **Invariant:** Running identical deterministic inputs under `1` worker vs `8+` workers produces bit-for-bit identical `outEvents` vectors in order and payload.

### 4.3 Coalesced BroadPhase, Zero-Alloc Event Dispatch & Batched Wind Forces (`M29D-A1.1`)
- **Coalesced BroadPhase (`C29D-03`):** `PhysicsScene::MarkBroadPhaseDirty()` sets `m_BroadPhaseDirty.store(true, std::memory_order_release)` in `O(1)`. Inside `PhysicsScene::Step()`, immediately before `m_PhysicsSystem.Update()`, if `m_BroadPhaseDirty.exchange(false, std::memory_order_acq_rel)` was `true`, call `m_PhysicsSystem.OptimizeBroadPhase()` **once**. Explicit `OptimizeBroadPhase()` calls reset `m_BroadPhaseDirty = false` directly when immediate query consistency is needed (e.g., `SceneSerializer` post-load).
- **Zero-Alloc `DispatchContactEvents` (`C29D-04`):** Replace stack-allocated `rawEvents`, `dispatches`, `seenPairEvents`, and per-entity `slotIDs` in [`ScenePhysicsBridge.cpp`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L1141-L1278) with reusable scene-owned scratch containers stored on `SceneData`'s physics runtime state (`clear()` without `shrink_to_fit()`), verifying `0` steady-state heap allocations across consecutive colliding ticks.
- **`ApplyWindForcesBatch` (`C29D-04`):** Add `PhysicsScene::ApplyWindForcesBatch(std::span<const WindForceBodyQuery> bodies, const WindSampleFn/Callback&)` (keeping [`Engine/Physics`](../../../Engine/Physics/CMakeLists.txt) zero-coupled to `Engine/Scene` or `WindField`) acquiring **one `JPH::BodyLockWrite`** per body inside `PhysicsScene`: check `IsAdded()` & `MotionType == Dynamic`, read `GetCenterOfMassPosition()` & `GetLinearVelocity()`, compute wind drag force via callback, check `IsActive() || forceMagSq >= 0.25f`, clamp to `1.0e5f N`, and apply `body.AddForce()` directly without re-locking `BodyInterface`.

### 4.4 4-Layer BroadPhase & Unified `PhysicsWorldScalePreset` (`M29D-B1.1`, `M29D-B1.2`)
- **4 BroadPhase Layers (`PhysicsLayers.hpp`):**
  - Keep **moving sensors** in `BroadPhaseLayers::MOVING` (`ObjectLayer` `32..63`) so kinematic/dynamic trigger volumes still detect static geometry when swept or moved.
  - Route **static non-moving triggers** (`IsTrigger && MotionType == Static`) to `BroadPhaseLayers::STATIC_SENSOR` (`ObjectLayer` `64..95`), colliding **only** with `MOVING` and never generating pairs against `NON_MOVING`, other `STATIC_SENSOR`s, or `DEBRIS`.
  - Route bodies flagged `RigidBody3D::IsDebris == true` (`MotionType == Dynamic`) to `BroadPhaseLayers::DEBRIS` (`ObjectLayer` `96..127`), colliding with `NON_MOVING` and optionally `MOVING`, while excluded from inter-debris N² pair floods unless enabled in collision matrix / preset.
- **`PhysicsWorldScalePreset` (`Standard`, `Large`, `OpenWorld`):** Align [`PhysicsSettings`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp#L39-L53) and [`ProjectPhysicsSettings`](../../../Engine/Project/include/Kite/Project.hpp#L61-L76) around an explicit `PhysicsWorldScalePreset`:
  - `Standard`: `10,240` bodies / `32,768` pairs / `10,240` contact constraints / `16 MB` temp allocator.
  - `Large`: `32,768` bodies / `65,536` pairs / `32,768` contact constraints / `32 MB` temp allocator.
  - `OpenWorld`: `65,536` bodies / `131,072` pairs / `65,536` contact constraints / `64 MB` temp allocator (targeting M34 streaming chunks + M35 proximity tree pools with zero `ManifoldCacheFull`/`BodyPairCacheFull` or `TempAllocator` malloc fallbacks).

### 4.5 `KITE_PHYSICS_DOUBLE_PRECISION=ON` Qualification Gate (`M29D-B2.1`)
- Verify the entire solution compiles cleanly with `-DKITE_PHYSICS_DOUBLE_PRECISION=ON` ([`CMakeLists.txt`](../../../CMakeLists.txt#L19)) across `PhysicsMath.hpp`, `ScenePhysicsBridge.cpp`, `CharacterController.cpp`, `PhysicsRagdoll.cpp`, `Plugins/Navigation`, and `Tests/`.
- Qualify `KiteM29DDoublePrecisionTests` at coordinates `(±12,000 m, 0 m, ±12,000 m)`: resting stacks stay stable (`< 1e-4 m` drift over `240` steps), raycasts and character grounding hit accurate `RVec3` positions, and `SaveState()`/`RestoreState()` preserve exact far-origin simulation replay.

### 4.6 Explicit Non-Goals (Clean Subsystem Boundaries)
- **`HeightFieldShape` (`PhysicsShapeKind::HeightField = 8`):** Remains owned by [**M33 Production World Authoring**](../MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md).
- **Water Buoyancy (`ApplyBuoyancyImpulse`) & Chunk Streaming Mounts:** Remain owned by [**M34 Advanced Open-World Authoring**](../MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/ARCHITECTURE.md) (which directly benefits from M29D's coalesced `MarkBroadPhaseDirty()`, 4-layer broad-phase, and qualified `KITE_PHYSICS_DOUBLE_PRECISION`).
- **`VehicleConstraint` & `SoftBody`:** [`Plugins/Vehicle/Runtime/src/VehiclePluginRuntime.cpp`](../../../Plugins/Vehicle/Runtime/src/VehiclePluginRuntime.cpp) currently acts as an ECS-driven vehicle placeholder; full Jolt `VehicleConstraint` (`WheeledVehicleController`/`TrackedVehicleController`) and `JPH::SoftBody` simulation remain deferred to a dedicated future gameplay/physics feature milestone if required by project scope.
