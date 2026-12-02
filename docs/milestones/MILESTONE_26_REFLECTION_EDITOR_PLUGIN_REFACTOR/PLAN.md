# Milestone 26 — Component Property Reflection, Editor/UI Decomposition & Data-Oriented `PluginServices` Plan

**Status:** Proposed — execution starts only at the explicitly released wave, batch, or checkpoint range.

**Execution Structure:** **3 Release Waves / 6 Batches (`M26-A0`..`M26-C2`) / 14 Atomic Checkpoints (`M26-A0.1` → `M26-C2.2`)** across Phases `55.0`–`55.3`, covering all **9 canonical requirements (`C26-01`..`C26-09`)**.

**Baseline:** Post-[Milestone 25](../MILESTONE_25_VISUAL_DIAGNOSTICS/PLAN.md) codebase (`100%` RHI-native D3D12/Vulkan, `OBJECT` -> `Kite::Engine` dual-mode build, `IDxcIncludeHandler` shader VFS, `EngineSubsystemRegistry`, `ProfilerSession` + `MemoryTelemetryRegistry`). Primary refactoring targets: [`ComponentCodec.hpp`](../../../Engine/SceneData/include/Kite/ComponentCodec.hpp), [`SceneComponentCodecs.cpp`](../../../Engine/Scene/src/SceneComponentCodecs.cpp) (`3,374` lines), [`PrefabComposer.cpp`](../../../Engine/Scene/src/PrefabComposer.cpp) (`1,939` lines), [`EntityInspector.cpp`](../../../Engine/UI/src/EntityInspector.cpp) (`4,299` lines), [`EditorLayer.cpp`](../../../Editor/src/EditorLayer.cpp) (`6,771` lines), [`AnimationStudioPanel.cpp`](../../../Engine/UI/src/AnimationStudioPanel.cpp) (`6,807` lines), [`VFXEditorPanel.cpp`](../../../Engine/UI/src/VFXEditorPanel.cpp) (`3,108` lines), [`MaterialGraphStudioPanel.cpp`](../../../Engine/UI/src/MaterialGraphStudioPanel.cpp) (`2,532` lines), [`CaptureCoordinator.cpp`](../../../Engine/SceneRendering/src/Passes/CaptureCoordinator.cpp) (`3,191` lines), [`PluginServices.cpp`](../../../Engine/PluginServices/src/PluginServices.cpp), and [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp) / [`RuntimeHost.cpp`](../../../Engine/PluginSDK/src/RuntimeHost.cpp).

**Scheduling & Handoffs:** Executes **right after M25** and **ahead of M28 Nanite, M24 Advanced Scene Rendering, M29 Virtual Shadow Maps, [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), [M31 Navigation](../MILESTONE_31_NAVIGATION/PLAN.md), and [M32 Wind](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md)** so subsequent features and `Plugins/AI` / `Plugins/Weather` build atop single-source reflection, modular Editor/UI units, and zero-allocation Batch C-ABI plugins.

**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).

**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary & Release Waves

1. **Wave 0 (`M26-A0`–`M26-A1`, Phase `55.0`, 5 Checkpoints) — Static Component Property Reflection & Codec/Prefab Unification (`C26-01`..`C26-03`):** Introduce `PropertyReflection.hpp` (`TypeDescriptor`, `PropertyMeta`, `ReflectionRegistry`) in Level-0 `Engine/SceneData` atop `ComponentPropertyTree`, implement `ReflectedComponentCodec<T>` in `Engine/Scene`, migrate core ECS and Physics component codecs (`SceneComponentCodecs.cpp` `3,374` lines -> declarative descriptors) and `PrefabComposer.cpp` property-path diffs, and verify full round-trip parity in `KiteReflectionAndSerializationTests`.
2. **Wave 1 (`M26-B1`–`M26-B2`, Phase `55.1`, 5 Checkpoints) — Reflected Inspector & Editor/Studio/Capture Decomposition (`C26-04`..`C26-06`):** Build `ReflectedPropertyDrawer` + `ComponentInspectorRegistry` (`EntityInspector.cpp` `4,299` -> `< 1,000` lines + custom drawers), decompose `EditorLayer.cpp` (`6,771` -> `< 1,200` lines + `Editor/src/Services/*`), decompose `AnimationStudioPanel.cpp` (`6,807`), `VFXEditorPanel.cpp` (`3,108`), `MaterialGraphStudioPanel.cpp` (`2,532`), and `CaptureCoordinator.cpp` (`3,191`) cleanly with zero behavioral regressions.
3. **Wave 2 (`M26-C1`–`M26-C2`, Phases `55.2`–`55.3`, 4 Checkpoints) — Data-Oriented `PluginServices` & Batch C-ABI (`C26-07`..`C26-09`):** Replace per-entity `std::map` + per-phase `Snapshot()`/`std::sort` in `PluginServices.cpp` with contiguous dense type buckets + dirty-flagged cached execution order (**0 allocs / 0 sorts per steady-state phase**), extend `PluginSDK.hpp` / `RuntimeHost.cpp` with `UpdateBatch`, `BatchGetTransforms`, `BatchSetTransforms`, and `SubmitDebugLines`, migrate `Plugins/{Spline,Terrain,Vehicle}`, validate via M25 `ProfilerSession` in `KitePluginBatchTests`, and archive `docs/reviews/M26_CLOSURE_REPORT.md`.

### Non-Goals (Explicit Scope Guardrails)

* **No C++ RTTI / Compiler Reflection Hacks:** Use explicit, macro/builder-free or minimal declarative POD `TypeDescriptor` tables compatible with `KITE_API` and Shipping builds; do not enable `/GR` bloat across `KiteEngine.dll`.
* **No `.kitescene` / `.kiteasset` Format Break:** Existing authored scenes, prefabs, and physics assets must deserialize identically via `ReflectedComponentCodec<T>`.
* **No C-ABI Break for Existing Plugins:** `UpdateBatch` and batch endpoints remain backwards-compatible additions on `PluginSDK.hpp` (`StructSize`-checked), with automatic fallback to single-instance `Update`.

---

## 2. Release Waves & Atomic Checkpoint Schedule

### Wave 0 — Static Component Property Reflection & Serialization (`M26-A0.1`..`M26-A1.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M26-A0.1** | `C26-01` | `Engine/SceneData/{CMakeLists.txt,include/Kite/PropertyReflection.hpp,src/PropertyReflection.cpp}` | Define Level-0 `TypeDescriptor`, `PropertyMeta`, `PropertyType`, `PropertyFlags` (`Serialized`, `Editable`, `PrefabOverridable`, `EntityRef`, `AssetRef`, `ReadOnly`, range/step/enum/tooltip), and `ReflectionRegistry` (`KITE_API` accessors) integrated with `EngineSubsystemRegistry`. |
| **M26-A0.2** | `C26-01`, `C26-02` | `Engine/Scene/{include/Kite/ReflectedComponentCodec.hpp,src/ReflectedComponentCodec.cpp}` | Implement generic `ReflectedComponentCodec<T> : public IComponentCodec` auto-generating `HasComponent`, `CopyComponent` (`UUIDMap` entity-ref remap), `RemoveComponent`, `WritePropertyTree`, `ReadPropertyTree`, `WriteYamlSection`, and `ReadYamlLines` with `PostDeserializeClampFn` & `LegacyAliases`. |
| **M26-A0.3** | `C26-02` | `Engine/Scene/src/SceneComponentCodecs.cpp` | Migrate core ECS components (`Tag`, `Transform`, `Camera`, `Light`, `Mesh`, `Audio`, `SimulationPolicy`, `EntityState`, `Layer`, `GameplayTag`, `PrefabInstance`, `UI`, `Animation`, `VFX`) to declarative `TypeDescriptor` + `ReflectedComponentCodec<T>`. |
| **M26-A0.4** | `C26-02`, `C26-03` | `Engine/Scene/src/{SceneComponentCodecs.cpp,PrefabComposer.cpp,SceneTransactionHistory.cpp}` | Migrate Physics components (`RigidBody3D`, `Collider`, `Joint`, `CharacterController`, `Ragdoll`) and unify `PrefabComposer.cpp` (`1,939` lines) property-path diff/override resolution atop `TypeDescriptor`. |
| **M26-A1.1** | `C26-01`..`C26-03` | `Tests/CMakeLists.txt`, `Tests/src/Test_PropertyReflection.cpp` | Add `KiteReflectionAndSerializationTests` (linking solely `Kite::Engine`) verifying YAML / `ComponentPropertyTree` round-trip, legacy aliases, bounds clamping, `UUIDMap` remap, Prefab overrides, and Undo/Redo parity. |

### Wave 1 — Reflected Inspector & Modular Editor/Studio/Capture Decomposition (`M26-B1.1`..`M26-B2.3`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M26-B1.1** | `C26-04` | `Engine/UI/{CMakeLists.txt,include/Kite/ReflectedPropertyDrawer.hpp,src/ReflectedPropertyDrawer.cpp,src/EntityInspector.cpp}` | Implement `ReflectedPropertyDrawer` + `ComponentInspectorRegistry` (auto widgets + enum combos + Entity/Asset pickers + undo grouping + Prefab Override badges); shrink `EntityInspector.cpp` (`4,299` -> `< 1,000` lines shell + focused custom drawers). |
| **M26-B1.2** | `C26-05` | `Editor/CMakeLists.txt`, `Editor/src/{EditorLayer.hpp,EditorLayer.cpp}`, `Editor/src/Services/*` | Extract `EditorSession`, `ViewportController`, `PlayModeController`, `SelectionService`, `EditorMenuBar`, and `EditorShortcuts` into `Editor/src/Services/`; shrink `EditorLayer.cpp` (`6,771` -> `< 1,200` lines). |
| **M26-B2.1** | `C26-06` | `Engine/UI/{CMakeLists.txt,include/Kite/AnimationStudio*,src/AnimationStudio*}` | Decompose `AnimationStudioPanel.cpp` (`6,807` lines) into `AnimationStudioState`, `AnimationRigView`, `AnimationClipTimeline`, `AnimationControllerGraphView`, `AnimationRetargetView`. |
| **M26-B2.2** | `C26-06` | `Engine/UI/src/{VFXEditorPanel*,MaterialGraphStudioPanel*}`, `Engine/SceneRendering/src/Passes/CaptureCoordinator*` | Decompose `VFXEditorPanel.cpp` (`3,108` lines) & `MaterialGraphStudioPanel.cpp` (`2,532` lines) into State/Viewport/Graph/Inspector units, and split `CaptureCoordinator.cpp` (`3,191` lines) by capture domain. |
| **M26-B2.3** | `C26-04`..`C26-06` | `Tests/`, `scripts/check_architecture.py` | Build & verify `KiteEditor`, `KiteCooker`, `KiteReflectionAndSerializationTests`, and `check_architecture.py` (0 violations) in Debug & Release. |

### Wave 2 — Data-Oriented `PluginServices`, Batch C-ABI & Closure (`M26-C1.1`..`M26-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M26-C1.1** | `C26-07` | `Engine/PluginServices/src/PluginServices.cpp` | Replace per-entity `std::map<std::string, std::shared_ptr<Payload>>` and per-phase `Snapshot()`/`std::sort` with dense contiguous storage per `NativeType` + dirty-flagged cached execution order (0 heap allocs & 0 sorts per steady-state phase). |
| **M26-C1.2** | `C26-08` | `Engine/PluginSDK/{include/Kite/PluginSDK.hpp,src/RuntimeHost.cpp}`, `Engine/PluginServices/src/PluginServices.cpp` | Add `StructSize`-checked Batch C-ABI endpoints (`ComponentType::UpdateBatch`, `RuntimeServices::BatchGetTransforms`, `BatchSetTransforms`, `SubmitDebugLines`) with seamless fallback for legacy single-instance plugins. |
| **M26-C2.1** | `C26-08`, `C26-09` | `Plugins/Spline/*`, `Plugins/Terrain/*`, `Plugins/Vehicle/*` | Migrate native plugins (`Spline`, `Terrain`, `Vehicle`) to `UpdateBatch` / `BatchGetTransforms` / `SubmitDebugLines` and validate zero steady-state phase allocations via M25 `ProfilerSession` & `MemoryTelemetryRegistry`. |
| **M26-C2.2** | `C26-07`..`C26-09` | `Tests/CMakeLists.txt`, `Tests/src/Test_PluginBatchPerformance.cpp`, `docs/reviews/` | Add `KitePluginBatchTests` (`PluginBatchPerformanceTests`), run full Debug & Release gates (`ArchitectureBoundaryChecks`, `KiteReflectionAndSerializationTests`, `KitePluginBatchTests`, `verify_runtime_export.py`), and archive `docs/reviews/M26_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C26-01`..`C26-09`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C26-01` | Level-0 `PropertyReflection.hpp` (`TypeDescriptor`, `PropertyMeta`, `ReflectionRegistry`) atop `ComponentPropertyTree` | `M26-A0.1`, `M26-A0.2`, `M26-A1.1` | §4.1 | `ReflectionAndSerializationTests`, `ArchitectureBoundaryChecks` | Pending |
| `C26-02` | `ReflectedComponentCodec<T>` + migration of core ECS & Physics component codecs in `SceneComponentCodecs.cpp` | `M26-A0.2`..`M26-A0.4`, `M26-A1.1` | §4.1 | `ReflectionAndSerializationTests` | Pending |
| `C26-03` | Reflection-driven `PrefabComposer` property-path diff/override & `SceneTransactionHistory` parity | `M26-A0.4`, `M26-A1.1` | §4.1 | `ReflectionAndSerializationTests` | Pending |
| `C26-04` | `ReflectedPropertyDrawer` + `ComponentInspectorRegistry` shrinking `EntityInspector.cpp` (`4,299` -> `< 1,000` lines) | `M26-B1.1`, `M26-B2.3` | §4.2 | `KiteEditor` build, `ArchitectureBoundaryChecks` | Pending |
| `C26-05` | Decompose `EditorLayer.cpp` (`6,771` -> `< 1,200` lines) into cohesive `Editor/src/Services/*` subsystems | `M26-B1.2`, `M26-B2.3` | §4.2 | `KiteEditor` build, `ArchitectureBoundaryChecks` | Pending |
| `C26-06` | Decompose `AnimationStudioPanel` (`6,807`), `VFXEditorPanel` (`3,108`), `MaterialGraphStudioPanel` (`2,532`), `CaptureCoordinator` (`3,191`) | `M26-B2.1`..`M26-B2.3` | §4.2 | `KiteEditor` build, `ArchitectureBoundaryChecks` | Pending |
| `C26-07` | Dense type-bucketed `PluginServices` storage + dirty-flagged cached update order (0 allocs / 0 sorts per phase) | `M26-C1.1`, `M26-C2.2` | §4.3 | `PluginBatchPerformanceTests` | Pending |
| `C26-08` | Batch C-ABI endpoints (`UpdateBatch`, `BatchGetTransforms`, `BatchSetTransforms`, `SubmitDebugLines`) with legacy fallback | `M26-C1.2`, `M26-C2.1`, `M26-C2.2` | §4.3 | `PluginBatchPerformanceTests`, `verify_runtime_export.py` | Pending |
| `C26-09` | Migrate `Spline`, `Terrain`, `Vehicle` onto Batch C-ABI and verify steady-state scale & Shipping parity | `M26-C2.1`, `M26-C2.2` | §4.3 | `PluginBatchPerformanceTests`, `verify_runtime_export.py` | Pending |

---

## 4. Dedicated Test Suites & Watchdog Commands

```powershell
# 1. Build M26 Test Targets & Editor (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteEditor KiteReflectionAndSerializationTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteEditor KiteReflectionAndSerializationTests KitePluginBatchTests

# 2. Architecture Boundary Check (must pass with 0 violations)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .

# 3. CTest Execution (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"

# 4. Shipping Runtime Export Gate (verifies static monolithic KiteRuntime.exe + plugins)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m26-export-verify --configuration Release
```
