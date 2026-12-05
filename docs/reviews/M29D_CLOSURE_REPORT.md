# Milestone 29D Closure Report — Physics Performance, Concurrency & Open-World Scale Hardening

- **Branch:** `refactor/editor-ui`
- **Structure:** `2` Release Waves / `4` Batches (`M29D-A0`..`M29D-B2`) / `8` Atomic Checkpoints (`M29D-A0.1`..`M29D-B2.2`) across Phases `58D.0`–`58D.1`
- **Status:** **Completed & Verified** (`C29D-01`..`C29D-08`; interactive Editor GUI session inspection explicitly marked `NOT RUN`)
- **Specifications:** [`PLAN.md`](../milestones/MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md)

---

## 1. Checkpoint Commit Summary

| Checkpoint | Commit SHA | Summary |
|---|---|---|
| Spec Refinement | `94197b5b` | Refined M29D & M29E `PLAN.md` and `ARCHITECTURE.md` specifications against codebase audit. |
| `M29D-A0.1` | `48c3af81` | Split monolithic `PhysicsScene.cpp` (`4,131` lines) into `PhysicsSceneInternal.hpp` (`212` lines) and 7 modular translation units: `PhysicsSceneCore.cpp` (`393`), `PhysicsShapes.cpp` (`782`), `PhysicsBodyState.cpp` (`713`), `PhysicsStaticWorldShapes.cpp` (`396`), `PhysicsConstraints.cpp` (`670`), `PhysicsQueries.cpp` (`786`), `PhysicsDebugDraw.cpp` (`278`); deleted `PhysicsScene.cpp`. |
| `M29D-A0.2` | `464d0ced` | Refactored `PhysicsContactCollector.hpp` to `alignas(64)` per-collector `WorkerSlot` buffers indexed via lock-free fast-path `JobSystem::GetCurrentThreadIndex()` (`s_IsRunning` + epoch-cached `thread_local`), external mutex fallback slot, `PrepareForStep()`, and deterministic `DrainAndReconcile()` sorting. |
| `M29D-A1.1` | `7778c1ed` | Added `PhysicsScene::MarkBroadPhaseDirty()` / `FlushBroadPhaseIfDirty()` (`<= 1x/tick` before `Step()`), migrated call sites in `ScenePhysicsBridge.cpp`, `PrefabComposer.cpp`, `SceneTransactionHistory.cpp`, and `SceneHierarchyPanel.cpp`; moved `DispatchContactEvents()` scratch to Level-3 `registry.ctx()`; implemented single-lock `PhysicsScene::ApplyWindForcesBatch()` with batched `ActivateBodies()`. |
| `M29D-A1.2` | `4008da99` | Converted `PhysicsContactCollector` per-step deduplication scratch (`m_DrainStepJoltPairsScratch`, `m_DrainUniqueRemovalsScratch`) from node-allocating hash containers to reusable flat `std::vector`s and added `Tests/src/Test_M29DPhysicsHotPathAndConcurrency.cpp` (`KiteM29DPhysicsHotPathAndConcurrencyTests`). |
| `M29D-B1.1` | `54082bcb` | Expanded `PhysicsLayers.hpp` from 2 to 4 BroadPhase layers (`NON_MOVING`, `MOVING`, `STATIC_SENSOR`, `DEBRIS`; `128` `ObjectLayer`s), added `RigidBody3D::IsDebris` + reflection codec, preserved `STATIC_SENSOR`/`DEBRIS` across layer/motion setters, and added `QueryBroadPhaseLayerFilter` in `PhysicsQueries.cpp`. |
| `M29D-B1.2` | `20cd0eab` | Added Level-0 `Engine/Core/include/Kite/PhysicsScalePreset.hpp` (`Standard`, `Large`, `OpenWorld`), unified `PhysicsSettings` & `ProjectPhysicsSettings` (`ProjectSerializer.cpp`), and added `Tests/src/Test_M29DPhysicsScaleBenchmark.cpp` (`KiteM29DPhysicsScaleBenchmarkTests`). |
| `M29D-B2.1` | `15e12efe` | Added `glm::dvec3` far-origin overloads (`PhysicsScene::BodyDesc::PositionD`/`UseDoublePosition`, `GetBodyPositionD`, `SetBodyPositionAndRotationD`, `CastRayD`, `CharacterController` `dvec3` ctor & `GetPositionD`/`SetPositionD`), added `Tests/src/Test_M29DDoublePrecision.cpp`, and qualified isolated `build-dp/` (`-DKITE_PHYSICS_DOUBLE_PRECISION=ON`). |
| Cooker Prewarm Fix | `4a3edd5e` | Added missing `ForwardPBR.hlsl` `PSDepthOnlyMain` and `KITE_INDIRECT_ARENA_FORWARD` prewarm entries in `Engine/Cooker/src/ShaderPrewarmer.cpp` uncovered by `verify_runtime_export.py`. |

---

## 2. Canonical Requirement Traceability (`C29D-01`..`C29D-08`)

| Req ID | Verification Evidence | Result |
|---|---|---|
| `C29D-01` | All split `Engine/Physics/src/Physics*.cpp` translation units verified `<= 786` lines (`<= 1,000`-line ceiling) and `PhysicsScene.cpp` removed (`48c3af81`) | **PASS** |
| `C29D-02` | `KiteM29DPhysicsHotPathAndConcurrencyTests` (`TestSingleVsMultiWorkerContactDeterminism` 1-vs-N workers, `TestMultiPhysicsSceneCollectorIsolation`) | **PASS** |
| `C29D-03` | `KiteM29DPhysicsHotPathAndConcurrencyTests` (`TestDeferredBroadPhaseBatching`: 500 bodies -> `0` optimize calls pre-step, `1` on step 1, `0` on step 2) | **PASS** |
| `C29D-04` | `KiteM29DPhysicsHotPathAndConcurrencyTests` (`TestDispatchContactEventsZeroSteadyAlloc`: `0` Debug CRT allocs over 10 steady-state Stay steps; `TestApplyWindForcesBatchWakeAndForce`) | **PASS** |
| `C29D-05` | `KiteM29DPhysicsScaleBenchmarkTests` (`TestFourLayerBroadPhaseFilteringAndQueries`: debris-vs-debris skipped, `STATIC_SENSOR` skips non-moving/debris & skipped by `QueryTriggerMode::Ignore`) + `ReflectionAndSerializationTests` | **PASS** |
| `C29D-06` | `KiteM29DPhysicsScaleBenchmarkTests` (Lean CTest Debug & Release + `--stress` `OpenWorld` Release benchmark) | **PASS** |
| `C29D-07` | Isolated `build-dp/` (`-DKITE_PHYSICS_DOUBLE_PRECISION=ON`) `713/713` targets built (`KiteEditor` + M29D tests) & `KiteM29DDoublePrecisionTests` at `±12,000 m` | **PASS** |
| `C29D-08` | Debug & Release `9/9` CTest pass, `check_architecture.py` (`964` files, `0` violations), `verify_runtime_export.py` (`5/5` pass) | **PASS** |

---

## 3. Observed Metrics & Verification Runs

- **Debug & Release CTest Regression Suite (`build/`, `-j 8`):** `9/9` Passed in both Debug (`10.83 s` real) and Release (`9.54 s` real):
  - `ArchitectureBoundaryChecks`
  - `ReflectionAndSerializationTests`
  - `WindFieldUnitTests`
  - `TerrainPluginTests`
  - `SplinePluginTests`
  - `FoliagePhysicsAndInteractionTests`
  - `KiteM29DPhysicsHotPathAndConcurrencyTests`
  - `KiteM29DPhysicsScaleBenchmarkTests`
  - `KiteM29DDoublePrecisionTests`
- **OpenWorld Release `--stress` Scorecard (`build/Tests/Release/KiteM29DPhysicsScaleBenchmarkTests.exe --stress`):**
  - Workload: `2,000` active dynamic spheres + `10,000` static chunks + `200` static sensors + `200` dynamic debris + floor (`12,401` total bodies), `120` steps (`60 Hz`), `OpenWorld` preset (`65,536` max bodies / `262,144` pairs / `65,536` constraints / `96 MB` TempAllocator).
  - Step time: `avg = 0.788422 ms`, `p95 = 1.0347 ms` (`<= 8.0 ms` target).
  - Peak TempAllocator usage: `54.4278 MB` (`<= 96 MB`, `0` malloc fallbacks), Jolt update error flags: `0` (`ManifoldCacheFull = 0`, `BodyPairCacheFull = 0`, `ContactConstraintsFull = 0`).
- **Double-Precision Qualification (`build-dp/`, `-DKITE_PHYSICS_DOUBLE_PRECISION=ON`, Debug):**
  - Cleanly compiled `713/713` build steps including `KiteEditor.exe`, `KiteEngine.dll`, and all 3 `KiteM29D*` suites (`3/3` PASS in `0.86 s`).
  - `KiteM29DDoublePrecisionTests` at `±12,000 m`:
    - Dynamic box lateral drift after 60 steps: `2.08859e-06 m` (`< 1e-4 m`), step 59 -> 60 jitter: `0 m`, `finalY = 501.5`.
    - `CastRayD` hit error: `0 m` (`< 1e-4 m`).
    - `CharacterController::GetPositionD()` XZ error after 20 steps: `0 m` (`onGround = 1`).
- **Architecture Governance (`python scripts/check_architecture.py`):**
  - Scanned `964` files across `36` CMake targets -> `KITE_ARCH_CHECK PASS` (`0` violations).
- **Shipping Strict VFS Export (`python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --configuration Release`):**
  - `5/5` cases PASS (`empty`, `vehicle`, `spline`, `terrain`, `project` across packaged preflight, imports, D3D12, Vulkan, and detached native startup).
- **Interactive Editor GUI Visual Inspection:** `NOT RUN`.
