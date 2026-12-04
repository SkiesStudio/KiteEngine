# Milestone 29D — Physics Performance, Concurrency & Open-World Scale Hardening Plan

- **Status:** Proposed — zero dependency on [M28](../MILESTONE_28_SCENE_RENDERING/PLAN.md) or [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md); `100%` file-disjoint from [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md), [M29C](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/PLAN.md), and [M29E](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/PLAN.md), executing in parallel with `M29B || M29C || M29E` (or earlier alongside `M28`/`M29`) directly ahead of [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) (`(M29B || M29C || M29D || M29E) → M30`). Execution starts only when explicitly released.
- **Execution Structure:** **2 Release Waves / 4 Batches (`M29D-A0`..`M29D-B2`) / 8 Atomic Checkpoints (`M29D-A0.1` → `M29D-B2.2`)** across Phases `58D.0`–`58D.1`, covering all **8 canonical requirements (`C29D-01`..`C29D-08`)**.
- **Baseline:** Post-M22 (dirty transforms, simulation dormancy), [M24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/PLAN.md) (`TrackedTempAllocator` & `MemoryTelemetryRegistry`), [M25](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/PLAN.md) (file decomposition discipline), M27 (`ScenePhysicsBridge`, `PhysicsHandles.hpp`, `KTDC` `PHYS`, Joints, Ragdoll, `RVec3`/`StateRecorder` determinism), and [M32](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md) (`ApplyWindForces` relative aerodynamic drag).
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Watchdog Governance:** Wrap every multi-second build, CTest, benchmark, and export command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & pure-CPU (`-L cpu`) tests, keep `-L gpu` tests sequential (`-j 1`), and run lean default CTest assertions (using opt-in `--stress` CLI flags for heavy `OpenWorld` scale stress runs) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves, Explicit Non-Goals & Handoffs

1. **Wave 0 (`M29D-A0`–`A1`, Phase `58D.0`) — Modularity & Zero-Contention Hot Paths:** Mechanically split [`PhysicsScene.cpp`](../../../Engine/Physics/src/PhysicsScene.cpp) (`3,744` lines) into `<= 1,000`-line translation units (`PhysicsSceneCore.cpp`, `PhysicsShapes.cpp`, `PhysicsConstraints.cpp`, `PhysicsQueries.cpp`, `PhysicsDebugDraw.cpp`); replace the global `std::mutex m_Mutex` in [`PhysicsContactCollector.hpp`](../../../Engine/Physics/include/Kite/PhysicsContactCollector.hpp) with lock-free per-worker/thread-local buffers merged deterministically in `DrainAndReconcile()`; replace repeated immediate `OptimizeBroadPhase()` calls in [`ScenePhysicsBridge.cpp`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp), [`PrefabComposer.cpp`](../../../Engine/Scene/src/PrefabComposer.cpp), and [`SceneTransactionHistory.cpp`](../../../Engine/Scene/src/SceneTransactionHistory.cpp) with coalesced `MarkBroadPhaseDirty()` (`<= 1×/tick` before `PhysicsSystem::Update`); make `DispatchContactEvents()` zero-allocation in steady state; and replace 7 sequential `BodyInterface` locks per body in `ApplyWindForces()` with single-lock `PhysicsScene::ApplyWindForcesBatch()`.
2. **Wave 1 (`M29D-B1`–`B2`, Phase `58D.1`) — BroadPhase Layering, Open-World Scale & `DOUBLE_PRECISION` Gate:** Expand [`PhysicsLayers.hpp`](../../../Engine/Physics/include/Kite/PhysicsLayers.hpp) from `2` to `4` BroadPhase layers (`NON_MOVING`, `MOVING`, `STATIC_SENSOR`, `DEBRIS`; `128` `ObjectLayer`s preserving all `32` game layers); unify `PhysicsSettings` & `ProjectPhysicsSettings` under `PhysicsWorldScalePreset` (`Standard`, `Large`, `OpenWorld` up to `65,536` bodies / `131,072` pairs / `64 MB` temp allocator) with an opt-in `--stress` benchmark (`2,000` colliding dynamic bodies + `10,000` static chunks); qualify [`KITE_PHYSICS_DOUBLE_PRECISION=ON`](../../../CMakeLists.txt#L19) (`>= 10 km` far-origin stacking, raycasts, character grounding & `SaveState`/`RestoreState` determinism); and archive `docs/reviews/M29D_CLOSURE_REPORT.md` feeding **M30**, **M33**, **M34**, and **M35**.

**Explicit Non-Goals:** `HeightFieldShape` remains owned by [M33](../MILESTONE_33_TERRAIN_AND_SPLINE/PLAN.md); Water Buoyancy (`ApplyBuoyancyImpulse`) remains owned by [M34](../MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/PLAN.md); and Jolt `VehicleConstraint` ([`Plugins/Vehicle/Runtime/src/VehiclePluginRuntime.cpp`](../../../Plugins/Vehicle/Runtime/src/VehiclePluginRuntime.cpp)) + `JPH::SoftBody` remain deferred to a dedicated future gameplay/physics feature milestone if needed.

**Cross-Milestone Handoffs:**
- `100%` file-disjoint from [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md), [M29C](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/PLAN.md), and [M29E](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/PLAN.md), adding **0 calendar delay** to **M30**.
- Feeds deterministic lock-free physics concurrency, `OpenWorld` `PhysicsSettings` stress baselines, and verified `DOUBLE_PRECISION` readiness into [**M30 Performance Rollout**](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) and Era 5 [**M33**](../MILESTONE_33_TERRAIN_AND_SPLINE/PLAN.md)–[**M35**](../MILESTONE_35_FOLIAGE_AND_VEGETATION/PLAN.md).

---

## 2. Atomic Checkpoint Schedule (`M29D-A0.1`..`M29D-B2.2`)

### Wave 0 — Modularity & Zero-Contention Hot Paths (`M29D-A0.1`..`M29D-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29D-A0.1** | `C29D-01` | [`Engine/Physics/src/`](../../../Engine/Physics/CMakeLists.txt) (`PhysicsScene.cpp` -> `PhysicsSceneCore.cpp`, `PhysicsShapes.cpp`, `PhysicsConstraints.cpp`, `PhysicsQueries.cpp`, `PhysicsDebugDraw.cpp` + `PhysicsSceneInternal.hpp`), [`Engine/Physics/CMakeLists.txt`](../../../Engine/Physics/CMakeLists.txt) | Mechanically split `PhysicsScene.cpp` (`3,744` lines) into five `<= 1,000`-line translation units (`0` ABI or behavioral changes; all M27 physics CTests pass `-L cpu -j 8`). |
| **M29D-A0.2** | `C29D-02` | [`Engine/Physics/include/Kite/PhysicsContactCollector.hpp`](../../../Engine/Physics/include/Kite/PhysicsContactCollector.hpp) | Replace `std::mutex m_Mutex` in narrow-phase callbacks (`RecordJoltContact`, `OnContactRemoved`, `RecordSubShapeTriggerContact`, `PushCharacterContact`) with lock-free per-worker/thread-local `WorkerSlot` buffers merged deterministically in `DrainAndReconcile()`. |
| **M29D-A1.1** | `C29D-03`, `C29D-04` | [`Engine/Physics/include/Kite/PhysicsScene.hpp`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp), `Engine/Physics/src/PhysicsSceneCore.cpp`, [`Engine/Scene/src/ScenePhysicsBridge.cpp`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp), [`Engine/Scene/src/PrefabComposer.cpp`](../../../Engine/Scene/src/PrefabComposer.cpp), [`Engine/Scene/src/SceneTransactionHistory.cpp`](../../../Engine/Scene/src/SceneTransactionHistory.cpp) | Add `PhysicsScene::MarkBroadPhaseDirty()` + max-1×/tick auto-flush in `PhysicsScene::Step()`, migrating 6 immediate `OptimizeBroadPhase()` sites in `ScenePhysicsBridge.cpp` plus `PrefabComposer.cpp` and `SceneTransactionHistory.cpp`; convert `DispatchContactEvents()` to persistent zero-alloc scratch buffers; implement single-`BodyLockWrite` `PhysicsScene::ApplyWindForcesBatch()`. |
| **M29D-A1.2** | `C29D-01`..`C29D-04` | [`Tests/CMakeLists.txt`](../../../Tests/CMakeLists.txt), `Tests/src/Test_M29DPhysicsHotPathAndConcurrency.cpp` | Add `KiteM29DPhysicsHotPathAndConcurrencyTests` verifying `1`-worker vs `N`-worker bit-for-bit contact determinism, `<= 1` `OptimizeBroadPhase()` execution across `500`-entity batch spawn/property edits, `0` steady-state heap allocs in `DispatchContactEvents`, and exact numerical parity on `ApplyWindForcesBatch()`. |

### Wave 1 — BroadPhase Layering, Open-World Scale & `DOUBLE_PRECISION` Gate (`M29D-B1.1`..`M29D-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29D-B1.1** | `C29D-05` | [`Engine/Physics/include/Kite/PhysicsLayers.hpp`](../../../Engine/Physics/include/Kite/PhysicsLayers.hpp), [`Engine/Scene/include/Kite/PhysicsComponents.hpp`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp), [`Engine/Scene/src/ScenePhysicsBridge.cpp`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp) | Expand BroadPhase from `2` to `4` layers (`NON_MOVING`, `MOVING`, `STATIC_SENSOR`, `DEBRIS`; `128` `ObjectLayer`s); add `RigidBody3D::IsDebris` (serialized safely with M25 reflection) and automatic `STATIC_SENSOR` routing for static triggers, preserving M17/M27 moving-sensor parity. |
| **M29D-B1.2** | `C29D-06` | [`Engine/Physics/include/Kite/PhysicsScene.hpp`](../../../Engine/Physics/include/Kite/PhysicsScene.hpp), [`Engine/Project/include/Kite/Project.hpp`](../../../Engine/Project/include/Kite/Project.hpp), `Tests/src/Test_M29DPhysicsScaleBenchmark.cpp` | Add `PhysicsWorldScalePreset` (`Standard`, `Large`, `OpenWorld`) unifying `PhysicsSettings` & `ProjectPhysicsSettings`; add `KiteM29DPhysicsScaleBenchmarkTests` (lean CTest default; `--stress` runs `2,000` dynamic active colliding bodies + `10,000` static chunks verifying `0` `ManifoldCacheFull`/`BodyPairCacheFull`/`ContactConstraintsFull` flags and `MallocFallbackCount == 0`). |
| **M29D-B2.1** | `C29D-07` | [`CMakeLists.txt`](../../../CMakeLists.txt), [`Engine/Physics/include/Kite/PhysicsMath.hpp`](../../../Engine/Physics/include/Kite/PhysicsMath.hpp), `Tests/src/Test_M29DDoublePrecision.cpp` | Verify full clean build under `-DKITE_PHYSICS_DOUBLE_PRECISION=ON`; add `KiteM29DDoublePrecisionTests` exercising rigid-body stacking, raycasts, character grounding, and `SaveState()`/`RestoreState()` determinism at `(±12,000 m, 0 m, ±12,000 m)`. |
| **M29D-B2.2** | `C29D-08` | [`scripts/check_architecture.py`](../../../scripts/check_architecture.py), [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py), `docs/reviews/M29D_CLOSURE_REPORT.md` | Execute full Debug + Release physics & wind regression (`M27` + `M29D` + `M32` wind tests `-L cpu -j 8`), `check_architecture.py` (`0` violations), `verify_runtime_export.py` (`5/5`), and archive `M29D_CLOSURE_REPORT.md` with measured Before/After benchmarks feeding **M30**, **M33**, **M34**, and **M35**. |

---

## 3. Canonical Requirement Traceability Matrix (`C29D-01`..`C29D-08`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C29D-01` | Mechanical split of `PhysicsScene.cpp` (`3,744` lines -> 5 TUs `<= 1,000` lines each) | `M29D-A0.1`, `M29D-A1.2` | §1.1, §4.1 | `KiteM29DPhysicsHotPathAndConcurrencyTests` | Pending |
| `C29D-02` | Lock-free per-worker/thread-local `PhysicsContactCollector` with deterministic merge | `M29D-A0.2`, `M29D-A1.2` | §1.2, §4.2 | `KiteM29DPhysicsHotPathAndConcurrencyTests` | Pending |
| `C29D-03` | Coalesced `MarkBroadPhaseDirty()` flushed `<= 1×/tick` inside `PhysicsScene::Step()` | `M29D-A1.1`, `M29D-A1.2` | §1.3, §4.3 | `KiteM29DPhysicsHotPathAndConcurrencyTests` | Pending |
| `C29D-04` | Zero-alloc steady-state `DispatchContactEvents()` + single-lock `ApplyWindForcesBatch()` | `M29D-A1.1`, `M29D-A1.2` | §1.4, §4.3 | `KiteM29DPhysicsHotPathAndConcurrencyTests` | Pending |
| `C29D-05` | 4-layer BroadPhase (`NON_MOVING`, `MOVING`, `STATIC_SENSOR`, `DEBRIS`; `128` `ObjectLayer`s) | `M29D-B1.1` | §1.5, §4.4 | `KiteM29DPhysicsScaleBenchmarkTests` | Pending |
| `C29D-06` | `PhysicsWorldScalePreset` (`OpenWorld`: `65,536` bodies / `64 MB` temp) & `--stress` benchmark | `M29D-B1.2` | §1.5, §4.4 | `KiteM29DPhysicsScaleBenchmarkTests` | Pending |
| `C29D-07` | Clean `KITE_PHYSICS_DOUBLE_PRECISION=ON` build & `>= 10 km` far-origin stability/determinism gate | `M29D-B2.1` | §1.5, §4.5 | `KiteM29DDoublePrecisionTests` | Pending |
| `C29D-08` | Debug/Release parity, `check_architecture.py` (`0` violations), `verify_runtime_export.py` (`5/5`) & closure report | `M29D-B2.2` | §2, §4.6 | `ArchitectureBoundaryChecks`, `verify_runtime_export.py` | Pending |

---

## 4. Verification & Acceptance Gates

1. **Zero Layer Violations:** `python scripts/check_architecture.py --root .` passes with **0 allowances**.
2. **Thread Determinism & Zero-Alloc Dispatch:** Single-thread and `N`-thread `enkiTS` physics runs produce identical sorted contact outputs; `500`-entity batch spawn/sync flushes `OptimizeBroadPhase()` at most `1×` per step; steady-state `DispatchContactEvents()` performs `0` heap allocations; `ApplyWindForcesBatch()` matches serial wind impulses within `1e-5`.
3. **Open-World Scale & `DOUBLE_PRECISION` Parity:** `OpenWorld` `--stress` benchmark (`2,000` active colliding bodies + `10,000` static chunks) records `0` Jolt cache-full error flags and `0` `TempAllocator` malloc fallbacks; `-DKITE_PHYSICS_DOUBLE_PRECISION=ON` builds cleanly and passes `>= 10 km` far-origin collision, character, raycast, and `StateRecorder` tests.
4. **Pure-CPU Regressions & Shipping Export:** All M27, M29D, and M32 wind `-L cpu -j 8` CTest targets pass in Debug & Release, and `python scripts/verify_runtime_export.py` passes **5/5** Strict VFS checks.
