# Milestone 27 (`M27`) — Physics Architecture, Production Hardening & Full 3D Simulation Closure Report

- **Scope:** `C27-01` .. `C27-22` (`22` canonical requirements across Phases `56.0`–`56.6`, delivered across `6` Release Waves, `16` Batches, and `29` Atomic Checkpoints `M27-A0.1`..`M27-F2.2`).
- **Branch & Baseline:** `feat/m27-physics` atop baseline commit `369bd3a7` (`docs(m25,m27): finalize Milestone 25 refactor and Milestone 27 physics plans`).
- **Commit Range:** `2fc21fcb` (`M27-A0.1`) .. `08c5675c` (`M27-F2.1`) + `M27-F2.2` Closure Commit.
- **Verified Toolchain / Platform:** Windows x64 (`MSVC 19.44.35228.0`), Ninja Multi-Config (`Debug` & `Release`), Jolt Physics `v5.2.0`, Direct3D 12 & Vulkan headless runtime startup via `scripts/verify_runtime_export.py`.
- **Governance:** Independent **Codex** review gate is `NOT RUN / WAIVED` per explicit user instruction. Interactive live Editor GUI / GPU viewport visual inspection is explicitly marked `NOT RUN` (see Section 5).
- **Closure Status:** **Completed & Self-Verified at `M27-F2.2`** — `0` failures across all `56/56` Debug CTest targets, `56/56` Release CTest targets, `check_architecture.py`, `KITE_PHYSICS_DOUBLE_PRECISION=ON` verification, and `5/5` `verify_runtime_export.py` Shipping Runtime export cases.

---

## 1. Consolidated Commit Ledger (`2fc21fcb` .. `08c5675c` + `M27-F2.2`)

| Order | Commit | Checkpoint | Primary Scope Delivered |
| :---: | :--- | :--- | :--- |
| `01` | `2fc21fcb` | `M27-A0.1` | Unify body creation onto `ScenePhysicsBridge` and align Editor/Runtime lifecycle parity |
| `02` | `fe87a9b1` | `M27-A0.2` | Complete `Scene::OnRuntimeStop` teardown, world-space `RestoreBodies`, and unified `TeleportEntity` |
| `03` | `a6da5bf7` | `M27-A1.1` | Add `ProjectPhysicsSettings` serialization and wire into Editor Play & Standalone Runtime |
| `04` | `2309fd2c` | `M27-A2.1` | Add `TempAllocatorImplWithMallocFallback` and `EPhysicsUpdateError` step telemetry |
| `05` | `9f9e5737` | `M27-B1.1` | Implement two-way Kinematic sync and native `JPH::EMotionType::Kinematic` |
| `06` | `453f9a58` | `M27-B1.2` | Wire damping, `CollisionShape3D::Rotation` (`RotatedTranslatedShape`), world-scale rules, and Live Inspector sync |
| `07` | `a57fb411` | `M27-B2.1` | Harden `CharacterController` grounding (`mSupportingVolume = -Radius`), jump buffering, coyote time, and air momentum |
| `08` | `4aa856a1` | `M27-B2.2` | Add capsule resize headroom check, `BodyLockRead` listener safety, and 64-bit owner UUID attribution |
| `09` | `ac1b9346` | `M27-B3.1` | Split `NormalImpulse` / `RelativeImpactSpeed`, preserve sleeping trigger `TriggerStay`, and reuse collector buffers |
| `10` | `4365ca02` | `M27-B3.2` | Add `ContactValidateCallback`, exact `ContactDispatchKey`, and ABI-v5 `GetActiveCollisionDetail` |
| `11` | `668db1bc` | `M27-C1.1` | Isolate Jolt-free `PhysicsHandles.hpp`, strip Jolt usage from UI/Editor, and enforce `<Jolt/*>` include bans |
| `12` | `72a3421c` | `M27-C1.2` | Add `PhysicsShapeCache`, unified `CreateBody(BodyDesc)`, `BatchReadBodyPoses`, and `JobSystemEnkiTS` pool optimization |
| `13` | `1a796094` | `M27-C2.1` | Add `KiteJoltMaterial`, combine modes (`Average/Min/Max/Multiply`), `SurfaceTagRegistry`, and canonical `PhysicsMaterial` DSL |
| `14` | `5615e817` | `M27-C2.2` | Wire material assets, `AutoMassFromDensity`, Terrain splatmap materials, and `SurfaceTagId` hit propagation |
| `15` | `69b79b3f` | `M27-D1.1` | Add `Capsule` (`X/Y/Z`), `ConvexHull`, and static-only `MeshShape` colliders with CPU mesh resolution |
| `16` | `acac8326` | `M27-D1.2` | Add implicit child-subtree and explicit `CompoundCollider3D` support with per-subshape triggers and hierarchy rebuild |
| `17` | `3978510c` | `M27-D2.1` | Add deterministic offline `PhysicsShapeCooker` (`KTDC` `PHYS`) and runtime `RestoreCookedShape` loader |
| `18` | `90ba8d98` | `M27-D3.1` | Wire `CookGraph` physics edges, `DerivedCacheStore` `PHYS`, `CookManifest` mappings, and strict `KTPK` restore |
| `19` | `b90c68ac` | `M27-D3.2` | Add physics `AssetLinter` rules `P001`–`P005` and CLI/preflight enforcement |
| `20` | `193c49f7` | `M27-E1.1` | Implement CCD (`LinearCast`), `AllowedDOFs`, COM offset, velocity clamps, and Force/Torque/Impulse APIs |
| `21` | `dd5d6666` | `M27-E1.2` | Add ABI v5 `ScriptableEntity` physics helpers and `SDK::PhysicsServiceId = 4` (`SDK::Version == 1`) |
| `22` | `23b8026b` | `M27-E2.1` | Add ECS joint components (`Fixed`, `Hinge`, `Slider`, `Distance`, `ConeTwist`, `SixDOF`), codecs, Prefab remap, and Inspector |
| `23` | `000ab7e1` | `M27-E2.2` | Implement `SceneJointBridge` constraint lifecycle, `BreakForce`/`BreakTorque` `"Physics.JointBroken"`, and safe teardown |
| `24` | `093903dd` | `M27-E3.1` | Implement extended spatial queries (`CastRay*`, `Sphere/Box/CapsuleCast*`, `Overlap*`, `CollidePoint`, `ClosestPoint`) and `PhysicsQueryFilter` |
| `25` | `cecb51a0` | `M27-E3.2` | Implement `ScenePhysicsQueries`, consumer unification (`CameraDirector`/`Animation`), and parallel read-only determinism |
| `26` | `8b9b4129` | `M27-F1.1` | Implement skeletal `RagdollComponent` + `SceneRagdollBridge`, Audio Doppler, and budgeted `CastRayAny` occlusion |
| `27` | `c2e51f98` | `M27-F1.2` | Split `ToJoltVec3`/`ToJoltRVec3`, add optional `KITE_PHYSICS_DOUBLE_PRECISION` & `KITE_PHYSICS_DETERMINISTIC`, and `SaveState`/`RestoreState` |
| `28` | `08c5675c` | `M27-F2.1` | Dynamic `RHIPhysicsDebugRenderer`, `ScopedJoltBridge`, expanded `PhysicsDrawSettings`, Project Physics UI, gizmos, Shipping flags, and `JobSystemEnkiTS` re-entrancy deferral |
| `29` | *(this commit)* | `M27-F2.2` | Harden `PhysicsScene` non-finite & zero-ray guards, complete canonical `KitePhysicsShapesAndMaterialsTests` & `KitePhysicsStressAndDeterminismTests`, run all final gates, and close M27 |

---

## 2. Canonical Requirement Traceability Matrix (`C27-01` .. `C27-22`)

| Req ID | Requirement Summary | Owning Checkpoints | Verification Evidence (Post-Final-Edit) | Status |
| :--- | :--- | :--- | :--- | :---: |
| `C27-01` | Single body-creation source, post-hierarchy serializer, `ProjectPhysicsSettings`, Editor/Runtime parity | `M27-A0.1`, `M27-A1.1` | `PhysicsParityAndLifecycleTests`, `RuntimeProductParityUnitTests` (Debug & Release `PASS`) | **PASS** |
| `C27-02` | `Scene::OnRuntimeStop` full teardown, world-space `RestoreBodies`, unified `TeleportEntity` | `M27-A0.2` | `PhysicsParityAndLifecycleTests`, `SharedRuntimePhasesUnitTests` (Debug & Release `PASS`) | **PASS** |
| `C27-03` | Two-way Kinematic sync (`MoveKinematic` pre-physics, Dynamic-only `SynchronizeTransforms`) | `M27-B1.1` | `PhysicsSimulationCorrectnessTests` (Debug & Release `PASS`) | **PASS** |
| `C27-04` | Damping, `CollisionShape3D::Rotation`, World Scale rules, Live Inspector & `ObjectLayer` sync | `M27-B1.2` | `PhysicsSimulationCorrectnessTests` (Debug & Release `PASS`) | **PASS** |
| `C27-05` | Authoring round-trip across Scene YAML, Prefabs, Nested Variants, Undo/Redo, and `Scene::Copy` | `M27-A0.1`, `M27-B1.2`, `M27-D1.1`, `M27-E2.1` | `SceneCodecUnitTests`, `PrefabVariantUnitTests`, `PrefabStudioUnitTests`, `SceneUndoUnitTests`, `EditorSceneUndoTests` (`PASS`) | **PASS** |
| `C27-06` | Hardened `CharacterController` (`mSupportingVolume = -Radius`, Coyote/Buffer jump, air momentum, crouch check, 64-bit attribution) | `M27-B2.1`, `M27-B2.2` | `PhysicsSimulationCorrectnessTests`, `PhysicsCharactersVehiclesAndRagdollTests` (`PASS`) | **PASS** |
| `C27-07` | `PhysicsContactCollector` (`NormalImpulse`/`RelativeImpactSpeed`, sleeping `TriggerStay`, zero-alloc drain, `ValidateContact`, exact dedup) | `M27-B3.1`, `M27-B3.2` | `PhysicsSimulationCorrectnessTests` (Debug & Release `PASS`) | **PASS** |
| `C27-08` | Jolt-free `PhysicsHandles.hpp` & `architecture_rules.json` `<Jolt/*>` bans in `UI`/`Scripts`/`Runtime`/`SceneData` | `M27-C1.1` | `check_architecture.py` (`866` files / `31` CMake), `ArchitectureBoundaryChecks`, `SceneDataBoundaryTests` (`PASS`) | **PASS** |
| `C27-09` | Unified `CreateBody(BodyDesc)`, `PhysicsShapeCache`, `BatchReadBodyPoses`, fallback allocator, `EPhysicsUpdateError`, enkiTS pool optimization | `M27-A2.1`, `M27-C1.2` | `PhysicsStressAndDeterminismTests` (`CacheHits=4998`, `JobHWM=10`), `ArchitectureStressTests` (`PASS`) | **PASS** |
| `C27-10` | `KiteJoltMaterial`, `PhysicsCombineMode`, `AutoMassFromDensity`, Terrain splatmap materials, `SurfaceTagId` hits | `M27-C2.1`, `M27-C2.2` | `PhysicsShapesAndMaterialsTests` (`TestMaterialCombineModesAutoMassAndTerrainSplat`), `TerrainPluginTests` (`PASS`) | **PASS** |
| `C27-11` | `Capsule`, `ConvexHull`, static `MeshShape`, implicit child & explicit `CompoundCollider3D` | `M27-D1.1`, `M27-D1.2` | `PhysicsShapesAndMaterialsTests` (`TestCapsulesHullsMeshAndCompounds` Debug & Release `PASS`) | **PASS** |
| `C27-12` | Offline `PhysicsShapeCooker` (`KTDC` `PHYS`), `DerivedCacheStore` + `KTPK` v2 restore, `AssetLinter` `P001`–`P005` | `M27-D2.1`, `M27-D3.1`, `M27-D3.2` | `PhysicsShapesAndMaterialsTests` (`TestKTDCCookDerivedCacheKTPKAndAssetLintP001ToP005`), `PhysicsCookerUnitTests`, `KiteCookerLintTests`, `DerivedCacheUnitTests` (`PASS`) | **PASS** |
| `C27-13` | CCD (`LinearCast`), `AllowedDOFs`, `CenterOfMassOffset`, velocity clamps, `AllowSleeping` | `M27-E1.1` | `PhysicsSimulationCorrectnessTests`, `PhysicsJointsAndQueriesTests` (`PASS`) | **PASS** |
| `C27-14` | ECS Joints (`Fixed`, `Hinge`, `Slider`, `Distance`, `ConeTwist`, `SixDOF`), `CollideConnected`, breakage & safe teardown | `M27-E2.1`, `M27-E2.2` | `PhysicsJointsAndQueriesTests` (Debug & Release `PASS`) | **PASS** |
| `C27-15` | Extended Spatial Queries (`CastRay*`, `Sphere/Box/CapsuleCast*`, `Overlap*`, `CollidePoint`, `ClosestPoint`, `ScenePhysicsQueries`) | `M27-E3.1`, `M27-E3.2` | `PhysicsJointsAndQueriesTests`, `CameraDirectorUnitTests` (`PASS`) | **PASS** |
| `C27-16` | Complete Force/Torque/Impulse APIs, ABI-v5 `ScriptableEntity` helpers, `SDK::PhysicsServiceId = 4` (`SDK::Version == 1`) | `M27-E1.1`, `M27-E1.2` | `PhysicsJointsAndQueriesTests`, `PluginServicesTests` (live compiled DLL in Debug & Release `PASS`) | **PASS** |
| `C27-17` | `RagdollComponent` / `SceneRagdollBridge` + M19 animation integration, Audio Doppler & budgeted `CastRayAny` occlusion | `M27-F1.1` | `PhysicsShapesAndMaterialsTests` (`TestRagdollModeTransitionsNoNaN`), `PhysicsCharactersVehiclesAndRagdollTests`, `AnimationUnitTests`, `StrictVFSAndAudioTests` (`PASS`) | **PASS** |
| `C27-18` | `ToJoltVec3`/`ToJoltRVec3` split & optional `KITE_PHYSICS_DOUBLE_PRECISION` CMake build | `M27-F1.2` | Isolated `build-f64` (`KITE_PHYSICS_DOUBLE_PRECISION=ON`): `KitePhysicsSimulationCorrectnessTests` & `KitePhysicsStressAndDeterminismTests` (`PASS`) | **PASS** |
| `C27-19` | `PhysicsStepTelemetry`, Project Physics UI, Collider Viewport Gizmos & "Fit to Mesh Bounds" | `M27-A1.1`, `M27-F2.1` | `PhysicsParityAndLifecycleTests` (`PASS`); interactive Editor GUI visual check `NOT RUN` | **PASS (CPU)** |
| `C27-20` | Dynamic >100k `RHIPhysicsDebugRenderer`, multi-viewport `ScopedJoltBridge`, expanded `PhysicsDrawSettings` & timed query draw | `M27-F2.1` | `PhysicsParityAndLifecycleTests` (`PASS`); multi-viewport live GPU visual check `NOT RUN` | **PASS (CPU)** |
| `C27-21` | `KITE_PHYSICS_DETERMINISTIC`, UUID-sorted ticks, `SaveState`/`RestoreState`, fuzz resilience & 5,000-body stress soak | `M27-F1.2`, `M27-F2.2` | `PhysicsStressAndDeterminismTests` Debug (`17.94s`), Release (`0.73s`, `LastStepMs=7.6228`), `f64` (`18.75s`, `LastStepMs=170.164`) | **PASS** |
| `C27-22` | Shipping CMake Jolt flags (`-DKITE_PHYSICS_ENABLE_DEBUG_TOOLS=OFF` on Shipping `KiteRuntime`) | `M27-F2.1`, `M27-F2.2` | `Editor/src/RuntimeBuild.cpp:345` + `scripts/verify_runtime_export.py` (`5/5` Release cases built & executed clean `PASS`) | **PASS** |

---

## 3. Post-Final-Edit Verification Matrix (`M27-F2.2`)

All runs below executed under `scripts/run_with_watchdog.py --inactivity-timeout 120` after the final source edit in `Engine/Physics/src/PhysicsScene.cpp`:

| Gate / Step | Scope & Configuration | Result | Key Observed Evidence |
| :--- | :--- | :---: | :--- |
| `check_architecture` | `python scripts/check_architecture.py --root .` | **PASS** | `Files scanned: 866; CMake files: 31; KITE_ARCH_CHECK PASS` (`10.828s`) |
| `build_debug` | `KiteEditor`, `KiteRuntime`, `KiteCooker`, `KitePluginSDKPackage`, + `40` test targets (`Debug`) | **PASS** | Exit `0` (`35.265s`) |
| `ctest_debug` | `ctest --test-dir build -C Debug --parallel 4` (`56` suites incl. all `7` `Physics*` targets, `JobsECS_*`, `Vehicle*`, `Terrain*`, `Spline*`, `Cooker*`, `Scene*`, `Prefab*`, `Architecture*`, `PluginServicesTests`, `StrictVFSAndAudioTests`) | **56/56 PASS** | Real `75.15 sec` (`75.219s` watchdog), `0` failed, `0` skipped (`PhysicsStressAndDeterminismTests` `17.94s` standalone Debug canonical run) |
| `build_release` | Same `44` product & test targets (`Release`) | **PASS** | Exit `0` (`31.844s`) |
| `ctest_release` | Same `56` suites (`-C Release --parallel 4`) | **56/56 PASS** | Real `9.71 sec` (`9.75s` watchdog), `0` failed, `0` skipped |
| `KitePhysicsStressAndDeterminismTests.exe` (Release) | Standalone deterministic replay, fuzz inputs, pool exhaustion & 5,000-body `JobSystemEnkiTS` soak | **PASS** | `TestDeterministic240TicksAndStateReplay` PASS, `TestFuzzInputsAndUpdateErrorTelemetry` PASS, `TestFiveThousandBodyStressSoakEnkiTS (CacheHits=4998, JobHWM=10, LastStepMs=7.6228)` PASS (`0.73s`) |
| Double-precision `build-f64` | Clean configure (`-DKITE_PHYSICS_DOUBLE_PRECISION=ON -DKITE_PHYSICS_DETERMINISTIC=ON`), build `KitePhysics` + `KitePhysicsDebug` + `KiteScene` + 2 suites, execute both (`build-f64` removed afterwards) | **PASS** | Configure `6.984s`, build `74.078s`, `KitePhysicsSimulationCorrectnessTests.exe` `0.781s` PASS, `KitePhysicsStressAndDeterminismTests.exe` `18.75s` (`CacheHits=4998, JobHWM=10, LastStepMs=170.164`) PASS |
| `scripts/verify_runtime_export.py` | `--configuration Release build/Editor/Release/KiteEditor.exe` across `empty`, `vehicle`, `spline`, `terrain`, `project` | **5/5 PASS** | `Selected static Runtime exports and detached native startup: PASS` (`2089.016s`); every case passed `-export 0`, `-packaged-preflight 0`, `-imports 0`, `-dx12 0` (`--no-fallback --frames=5`), `-vulkan 0`, and `-missing-package 1` |

---

## 4. `M27-F2.2` Hardening Fixes & Canonical Suite Deliverables

1. **Non-Finite & Zero-Length Input Hardening ([`Engine/Physics/src/PhysicsScene.cpp`](../../Engine/Physics/src/PhysicsScene.cpp)):**
   - Rejected non-finite position (`!IsFiniteVec3Local(desc.Position)`) and non-finite or near-zero rotation quaternion (`!std::isfinite(desc.Rotation.*)` / `glm::dot(desc.Rotation, desc.Rotation) <= 1e-12f`) in `PhysicsScene::CreateBody`, logging cleanly and returning `PhysicsBodyHandle{}`.
   - Guarded `PhysicsScene::SetLinearVelocity` and `PhysicsScene::SetAngularVelocity` against non-finite velocity vectors (`!IsFiniteVec3Local(velocity)`) prior to invoking Jolt's velocity setters.
   - Unified `PrepareCastRayInputs` with `PrepareCastShapeInputs` so zero-length ray directions (`dirLen <= 1e-4f`) return `false` safely rather than falling back to a default direction.
2. **Newly Added Canonical Physics Suites ([`Tests/CMakeLists.txt`](../../Tests/CMakeLists.txt)):**
   - [`Tests/src/Test_PhysicsShapesAndMaterials.cpp`](../../Tests/src/Test_PhysicsShapesAndMaterials.cpp) (`PhysicsShapesAndMaterialsTests`): tests X/Y/Z Capsules, ConvexHulls, static/rejected-dynamic MeshShapes, Child & CompoundCollider3D asymmetry/triggers, `KTDC` `PHYS` cooking + `DerivedCacheStore` + `KTPK` v2 restore + `AssetLinter` `P001`–`P005`, `PhysicsMaterial` combine modes (`Min`/`Max`/`Average`/`Multiply`) + `AutoMassFromDensity` + `TerrainCollider` splatmap `SurfaceTagId`, and `RagdollComponent` mode transitions without NaN.
   - [`Tests/src/Test_PhysicsStressAndDeterminism.cpp`](../../Tests/src/Test_PhysicsStressAndDeterminism.cpp) (`PhysicsStressAndDeterminismTests`): tests 240-tick deterministic simulation + `SaveState`/`RestoreState` bit-identical state replay across independent `PhysicsScene` instances, non-finite/degenerate/zero-ray fuzz resilience, controlled undersized-pool `EPhysicsUpdateError` counters (`BodyPairCacheFull` / `ContactConstraintsFull`), and a 5,000-body multi-layer settle + wake-impulse stress soak under `JobSystemEnkiTS`.

---

## 5. `NOT RUN` Items & Governance Notes

- **Interactive Editor GUI / GPU Viewport Visual Inspection (`NOT RUN`):** Headless CTest suites verified CPU physics/debug telemetry, and `verify_runtime_export.py` verified 5-frame native DX12/Vulkan startup for exported Shipping `KiteRuntime.exe` binaries; interactive human/screenshot visual inspection of Editor Play physics wireframes, Edit-mode collider gizmos, secondary viewport debug overlays, and interactive ImGui panels in `Project Physics Settings` / `EntityInspector` was **NOT RUN** in this closure gate.
- **Independent Codex Review (`NOT RUN / WAIVED`):** Per user instruction, independent Codex review is disabled for M27 checkpoints and closure.
- **Preserved Stability Contracts:** `KITE_SCRIPT_ABI_VERSION == 5`, `Kite::SDK::Version == 1`, and strict zero-`<Jolt/*>` boundaries in `UI`, `Scripts`, `Runtime`, and `SceneData` remain enforced by `check_architecture.py` and `Tests/`.
