# Milestone 25 — Component Property Reflection, Editor/UI Decomposition & Data-Oriented `PluginServices` Plan

**Status:** Proposed — execution starts only at the explicitly released wave, batch, or checkpoint range.

**Execution Structure:** **3 Release Waves / 6 Batches (`M25-A0`..`M25-C2`) / 15 Atomic Checkpoints (`M25-A0.1` → `M25-C2.2`)** across Phases `54.0`–`54.3`, covering all **9 canonical requirements (`C25-01`..`C25-09`)**.

**Baseline:** Post-[Milestone 24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/PLAN.md) codebase (`100%` RHI-native D3D12/Vulkan, `OBJECT` -> `Kite::Engine` dual-mode build, `IDxcIncludeHandler` shader VFS, `EngineSubsystemRegistry`, `ProfilerSession` + `MemoryTelemetryRegistry`, unified `ViewportDebugDrawSettings`). Primary refactoring targets (verified line counts at post-M24 HEAD):
- Level 0: [`ComponentCodec.hpp`](../../../Engine/SceneData/include/Kite/ComponentCodec.hpp) (`141` lines), [`SceneComponentCodec.hpp`](../../../Engine/SceneData/include/Kite/SceneComponentCodec.hpp) (`185` lines), [`ComponentCodec.cpp`](../../../Engine/SceneData/src/ComponentCodec.cpp) (`1,064` lines).
- Level 3: [`SceneComponentCodecs.cpp`](../../../Engine/Scene/src/SceneComponentCodecs.cpp) (`3,524` lines), [`PrefabComposer.cpp`](../../../Engine/Scene/src/PrefabComposer.cpp) (`2,120` lines), [`SceneTransactionHistory.cpp`](../../../Engine/Scene/src/SceneTransactionHistory.cpp) (`854` lines).
- Level 4: [`CaptureCoordinator.cpp`](../../../Engine/SceneRendering/src/Passes/CaptureCoordinator.cpp) (`3,817` lines).
- Level 5: [`EntityInspector.cpp`](../../../Engine/UI/src/EntityInspector.cpp) (`4,538` lines), [`EditorLayer.cpp`](../../../Editor/src/EditorLayer.cpp) (`6,805` lines) & [`EditorLayer.hpp`](../../../Editor/src/EditorLayer.hpp) (`528` lines), [`AnimationStudioPanel.cpp`](../../../Engine/UI/src/AnimationStudioPanel.cpp) (`6,756` lines), [`VFXEditorPanel.cpp`](../../../Engine/UI/src/VFXEditorPanel.cpp) (`3,006` lines), [`MaterialGraphStudioPanel.cpp`](../../../Engine/UI/src/MaterialGraphStudioPanel.cpp) (`2,488` lines), [`PluginServices.cpp`](../../../Engine/PluginServices/src/PluginServices.cpp) (`916` lines), and [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp) (`212` lines) / [`RuntimeHost.cpp`](../../../Engine/PluginSDK/src/RuntimeHost.cpp) (`49` lines).

**Scheduling & Handoffs:** Executes **right after M24** and **ahead of M26 Nanite, M28 Advanced Scene Rendering, M29 Virtual Shadow Maps, [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), [M31 Navigation](../MILESTONE_31_NAVIGATION/PLAN.md), and [M32 Wind](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md)** so subsequent features and `Plugins/AI` / `Plugins/Weather` build atop single-source reflection, modular Editor/UI units, and zero-allocation Batch C-ABI plugins.

**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).

**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary & Release Waves

1. **Wave 0 (`M25-A0`–`M25-A1`, Phase `54.0`, 5 Checkpoints) — Static Component Property Reflection & Codec/Prefab Unification (`C25-01`..`C25-03`):** Introduce `PropertyReflection.hpp` (`TypeDescriptor`, `PropertyMeta`, `KITE_API ReflectionRegistry`) and `ReflectedComponentCodec<T>` in **Level-0 `Engine/SceneData`** atop `ComponentPropertyTree`; migrate Level-0 builtin codecs (`ComponentCodec.cpp` `1,064` lines) and Level-3 ECS/Physics codecs (`SceneComponentCodecs.cpp` `3,524` lines) along the Tier 1/2/3 matrix; unify `PrefabComposer::IsEntityRefProperty()` (`PrefabComposer.cpp` `2,120` lines) onto `PropertyFlags::EntityRef`; and verify golden round-trip parity across `Samples/` and synthetic tests in `KiteReflectionAndSerializationTests`.
2. **Wave 1 (`M25-B1`–`M25-B2`, Phase `54.1`, 6 Checkpoints) — Reflected Inspector & Pure-Mechanical Editor/Studio/Capture Decomposition (`C25-04`..`C25-06`):** Build `InspectorDrawContext` + `ReflectedPropertyDrawer` + `ComponentInspectorRegistry` (`EntityInspector.cpp` `4,538` -> `< 1,000` lines + Tier-3 custom drawers and reflection-driven Add/Reset menus); execute pure-mechanical splits (`<= 1,200` lines/TU, zero mixed behavioral edits) across `EditorLayer.cpp` (`6,805` -> `< 1,200` lines + `Editor/src/Services/*`), `AnimationStudioPanel.cpp` (`6,756`), `VFXEditorPanel.cpp` (`3,006`), `MaterialGraphStudioPanel.cpp` (`2,488`), and 3-domain `CaptureCoordinator.cpp` (`3,817`: Prefilter / DynamicProbes / Planar); and pass Debug & Release builds plus D3D12/Vulkan headless `KiteEditor` smoke gates.
3. **Wave 2 (`M25-C1`–`M25-C2`, Phases `54.2`–`54.3`, 4 Checkpoints) — Data-Oriented SoA `PluginServices` & `StructSize`-Tiered Batch C-ABI (`C25-07`..`C25-09`):** Replace per-entity `std::map` + per-phase `Snapshot()`/`std::sort` and $O(N \log N)$ `Destroy(Entity)` in `PluginServices.cpp` (`916` lines) with SoA contiguous dense type buckets + dirty-flagged cached bucket order (**0 allocs / 0 sorts per steady-state phase**, $O(k)$ destroy); extend `PluginSDK.hpp` / `RuntimeHost.cpp` with `StructSize`-tiered `UpdateBatch`, `BatchGetTransforms`, `BatchSetTransforms`, `BatchGetLinearVelocities`, and M24-aligned `SubmitDebugLines` (`DepthTest` + `Channel` + owner-hoisted `CodeLease`); migrate `Plugins/{Spline,Terrain,Vehicle}` with reusable scratch buffers; verify via M24 `ProfilerSession` / `MemoryTelemetryRegistry` in `KitePluginBatchTests`, full CTest, and 5-case `verify_runtime_export.py`; and archive `docs/reviews/M25_CLOSURE_REPORT.md`.

### Non-Goals & Architectural Guardrails

* **No C++ RTTI / Compiler Reflection Hacks:** Use explicit POD `TypeDescriptor` tables compatible with `KITE_API` and Shipping builds; do not enable `/GR` bloat across `KiteEngine.dll`.
* **No Header-Inline Singletons Across `KiteEngine.dll`:** `ReflectionRegistry::Get()` MUST be `KITE_API` exported from `.cpp` and wired into `EngineSubsystemRegistry`.
* **No `.kitescene` / `.kiteasset` Format Break:** Existing authored scenes, prefabs, and physics assets must deserialize identically via `ReflectedComponentCodec<T>` (`YamlKey` + `LegacyYamlKeys` + `PostReadFn`/`PostDeserializeClampFn`).
* **Pure Mechanical Split Discipline in Wave 1:** Structural TU decomposition commits (`EditorLayer`, Studio Panels, `CaptureCoordinator`) must NOT mix behavioral changes or alter `RenderService.hpp` contracts.
* **No C-ABI Break for Legacy Plugins & Non-Reentrant Mutation Invariant:** Keep `SDK::Version = 1` with `kComponentTypeV1Size` / `kRuntimeServicesV1Size` `StructSize`-tiered compatibility, and preserve the `State->CallbackDepth != 0` non-reentrant mutation guard in `Update` / `UpdateBatch`.

---

## 2. Release Waves & Atomic Checkpoint Schedule

### Wave 0 — Static Component Property Reflection & Serialization (`M25-A0.1`..`M25-A1.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-A0.1** | `C25-01` | `Engine/SceneData/{CMakeLists.txt,include/Kite/PropertyReflection.hpp,src/PropertyReflection.cpp}` | Define Level-0 `TypeDescriptor`, `PropertyMeta` (`Name`, `YamlKey`, `LegacyYamlKeys`, `VisibleIf`/`ReadOnlyIf`, range/step/enum/bitmask/tooltip, custom hooks), full `PropertyType` (covering all 13 `PropertyValueKind` + `Bitmask`/`Color*`/`Enum`/`UUID`), `PropertyFlags`, and out-of-line `KITE_API ReflectionRegistry` integrated with `EngineSubsystemRegistry`. |
| **M25-A0.2** | `C25-01`, `C25-02` | `Engine/SceneData/{include/Kite/ReflectedComponentCodec.hpp,src/ReflectedComponentCodec.cpp,src/ComponentCodec.cpp}` | Implement Level-0 `ReflectedComponentCodec<T> : public IComponentCodec` (`HasComponent`, `CopyComponent` with `UUIDMap` remap, `RemoveComponent`, `WritePropertyTree`, `ReadPropertyTree`, `WriteYamlSection`, `ReadYamlLines`, `PostReadFn`, `PostCopyFn`, `PostDeserializeClampFn`) and migrate Level-0 builtin codecs (`Tag`, `Transform`, `EntityState`, `SimulationPolicy`, `Layer`, `GameplayTag`, `PrefabInstance`) in `ComponentCodec.cpp`. |
| **M25-A0.3** | `C25-02` | `Engine/Scene/src/SceneComponentCodecs.cpp` | Migrate Level-3 core rendering, camera, audio, UI, animation, and VFX components (`3,524`-line file) to declarative `TypeDescriptor` + `ReflectedComponentCodec<T>` per Tier 1/2/3 classification (preserving `MeshResourceResolver` & Tier-3 custom hooks). |
| **M25-A0.4** | `C25-02`, `C25-03` | `Engine/Scene/src/{SceneComponentCodecs.cpp,PrefabComposer.cpp,SceneTransactionHistory.cpp}` | Migrate Physics components (`RigidBody3D`, `CollisionShape3D`, `Joint*`, `CharacterController`, `Ragdoll`, `CompoundCollider3D`, `PhysicsImpactAudio`) and replace hardcoded `PrefabComposer::IsEntityRefProperty()` (`2,120` lines) with `ReflectionRegistry` `EntityRef` lookup (preserving `ScriptStackComponent` dynamic slot rule) + verify `SceneTransactionHistory` parity. |
| **M25-A1.1** | `C25-01`..`C25-03` | `Tests/CMakeLists.txt`, `Tests/src/Test_PropertyReflection.cpp` | Add `KiteReflectionAndSerializationTests` (CTest `ReflectionAndSerializationTests`, linking `Kite::Engine` with `kite_stage_runtime_dlls` + `/FS`) verifying 0-diff YAML/`ComponentPropertyTree` round-trip across synthetic all-type fixtures + real `Samples/` assets, `LegacyYamlKeys`, clamping, `UUIDMap` remap, Prefab overrides, Undo/Redo, and single `ReflectionRegistry` DLL identity. |

### Wave 1 — Reflected Inspector & Pure-Mechanical Editor/Studio/Capture Decomposition (`M25-B1.1`..`M25-B2.4`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-B1.1** | `C25-04` | `Engine/UI/{CMakeLists.txt,include/Kite/ReflectedPropertyDrawer.hpp,src/ReflectedPropertyDrawer.cpp,src/EntityInspector.cpp}` | Implement `InspectorDrawContext` (single per-entity-per-frame cached `PrefabInstanceComponent*` delta), `ReflectedPropertyDrawer` (auto widgets, `VisibleIf`/`ReadOnlyIf`, enum/bitmask, Entity/Asset pickers, Undo coalescing, Prefab Override badges/revert, reflection-driven Add/Reset Component), and `ComponentInspectorRegistry` (Tier-3 custom drawers); shrink `EntityInspector.cpp` (`4,538` -> `< 1,000` lines). |
| **M25-B1.2** | `C25-05` | `Editor/CMakeLists.txt`, `Editor/src/{EditorLayer.hpp,EditorLayer.cpp}`, `Editor/src/Services/*` | Pure-mechanical split of `EditorLayer.cpp` (`6,805` -> `< 1,200` lines) extracting `EditorSession`, `ViewportController`, `PlayModeController`, `SelectionService`, `EditorMenuBar`, and `EditorShortcuts` into `Editor/src/Services/` (`<= 1,200` lines/TU). |
| **M25-B2.1** | `C25-06` | `Engine/UI/{CMakeLists.txt,include/Kite/AnimationStudio*,src/AnimationStudio*}` | Pure-mechanical split of `AnimationStudioPanel.cpp` (`6,756` lines) into `AnimationStudioState`, `AnimationRigView`, `AnimationClipTimeline`, `AnimationControllerGraphView`, `AnimationRetargetView` (`<= 1,200` lines/TU). |
| **M25-B2.2** | `C25-06` | `Engine/UI/{CMakeLists.txt,src/VFXEditorPanel*,src/MaterialGraphStudioPanel*}` | Pure-mechanical split of `VFXEditorPanel.cpp` (`3,006` lines) & `MaterialGraphStudioPanel.cpp` (`2,488` lines) into State / Viewport / NodeGraph / Inspector TUs (`<= 1,200` lines/TU). |
| **M25-B2.3** | `C25-06` | `Engine/SceneRendering/{CMakeLists.txt,src/Passes/CaptureCoordinator*}` | Pure-mechanical 3-domain split of `CaptureCoordinator.cpp` (`3,817` lines) into `CaptureCoordinator_Prefilter.cpp`, `CaptureCoordinator_DynamicProbes.cpp`, and `CaptureCoordinator_Planar.cpp` (`<= 1,200` lines/TU; `RenderService.hpp` untouched). |
| **M25-B2.4** | `C25-04`..`C25-06` | `Tests/`, `scripts/check_architecture.py` | Build & verify `KiteEditor`, `KiteCooker`, `KiteReflectionAndSerializationTests`, `check_architecture.py` (0 violations) in Debug & Release, plus Release `KiteEditor.exe` D3D12 & Vulkan headless smoke gates (`--verify-startup`, `--verify-profiler-panel`, `--verify-debug-draw`). |

### Wave 2 — Data-Oriented SoA `PluginServices`, Batch C-ABI & Closure (`M25-C1.1`..`M25-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M25-C1.1** | `C25-07` | `Engine/PluginServices/src/PluginServices.cpp` | Replace `NativeComponents` `std::map<std::string, std::shared_ptr<Payload>>` and per-phase `Snapshot()`/`std::sort` with **SoA dense type buckets** (`Instances[]`, `Entities[]`, `Handles[]`, `ActiveCount` prefix for `Started`, $O(1)$ swap-and-pop), dirty-flagged `(Owner, TypeId)` bucket order (**0 heap allocs / 0 sorts per steady-state phase**), and $O(k)$ `PluginScene::Destroy(Entity)` (preserving `CallbackDepth != 0` guard). |
| **M25-C1.2** | `C25-08` | `Engine/PluginSDK/{include/Kite/PluginSDK.hpp,src/RuntimeHost.cpp}`, `Engine/PluginServices/src/PluginServices.cpp` | Add `StructSize`-tiered Batch C-ABI endpoints (`kComponentTypeV1Size`, `kRuntimeServicesV1Size`, `ComponentType::UpdateBatch`, `RuntimeServices::BatchGetTransforms`, `BatchSetTransforms`, `BatchGetLinearVelocities`, and `SubmitDebugLines` with POD `DebugLineDesc{From, To, Color, DepthTest}` + `channel`), hoist `CodeLease` per owner bucket, and keep v1 `Update` fallback on SoA buckets. |
| **M25-C2.1** | `C25-08`, `C25-09` | `Plugins/Spline/*`, `Plugins/Terrain/*`, `Plugins/Vehicle/*` | Migrate native plugins (`Spline`, `Terrain`, `Vehicle`) onto `UpdateBatch`, `BatchGetTransforms`, `BatchGetLinearVelocities`, and `SubmitDebugLines` using reusable scratch buffers, validating **0 steady-state phase allocations** in both Host and Plugins via M24 `ProfilerSession` & `MemoryTelemetryRegistry`. |
| **M25-C2.2** | `C25-07`..`C25-09` | `Tests/CMakeLists.txt`, `Tests/src/Test_PluginBatchPerformance.cpp`, `docs/reviews/` | Add `KitePluginBatchTests` (CTest `PluginBatchPerformanceTests`, linking `Kite::Engine`, `Kite::PluginServices`, `Kite::RuntimeHost` + `kite_stage_runtime_dlls` + `/FS`) verifying `>= 3.0x` Release speedup at `N=5,000`, `0` allocs/`0` sorts, $O(k)$ `Destroy`, and `kComponentTypeV1Size` legacy fallback; run **full CTest** (Debug & Release), D3D12/Vulkan smoke, and 5-case `verify_runtime_export.py`; archive `docs/reviews/M25_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C25-01`..`C25-09`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C25-01` | Level-0 `PropertyReflection.hpp` (`TypeDescriptor`, `PropertyMeta`, `KITE_API ReflectionRegistry`) atop `ComponentPropertyTree` | `M25-A0.1`, `M25-A0.2`, `M25-A1.1` | §4.1 | `ReflectionAndSerializationTests`, `ArchitectureBoundaryChecks` | Verified |
| `C25-02` | Level-0 `ReflectedComponentCodec<T>` + Tier 1/2/3 migration of L0 `ComponentCodec.cpp` & L3 `SceneComponentCodecs.cpp` | `M25-A0.2`..`M25-A0.4`, `M25-A1.1` | §4.1 | `ReflectionAndSerializationTests` | Verified |
| `C25-03` | Reflection-driven `PrefabComposer::IsEntityRefProperty()` (`EntityRef` lookup) & `SceneTransactionHistory` parity | `M25-A0.4`, `M25-A1.1` | §4.1 | `ReflectionAndSerializationTests` | Verified |
| `C25-04` | `InspectorDrawContext` + `ReflectedPropertyDrawer` + `ComponentInspectorRegistry` shrinking `EntityInspector.cpp` (`4,538` -> `< 1,000` lines) | `M25-B1.1`, `M25-B2.4` | §4.2 | `KiteEditor` build & smoke, `ArchitectureBoundaryChecks` | Verified |
| `C25-05` | Pure-mechanical decomposition of `EditorLayer.cpp` (`6,805` -> `< 1,200` lines) into `Editor/src/Services/*` | `M25-B1.2`, `M25-B2.4` | §4.2 | `KiteEditor` build & smoke, `ArchitectureBoundaryChecks` | Verified |
| `C25-06` | Pure-mechanical decomposition (`<= 1,200` lines/TU) of `AnimationStudioPanel` (`6,756`), `VFXEditorPanel` (`3,006`), `MaterialGraphStudioPanel` (`2,488`), `CaptureCoordinator` (`3,817`) | `M25-B2.1`..`M25-B2.4` | §4.2 | `KiteEditor` build & smoke, `ArchitectureBoundaryChecks` | Verified |
| `C25-07` | SoA dense type-bucketed `PluginServices` + dirty-flagged cached bucket order (`0` allocs / `0` sorts, $O(k)$ `Destroy`) | `M25-C1.1`, `M25-C2.2` | §4.3 | `PluginBatchPerformanceTests` | Verified |
| `C25-08` | `StructSize`-tiered Batch C-ABI (`UpdateBatch`, `BatchGetTransforms`, `BatchSetTransforms`, `BatchGetLinearVelocities`, `SubmitDebugLines`) + `kComponentTypeV1Size` fallback | `M25-C1.2`, `M25-C2.1`, `M25-C2.2` | §4.3 | `PluginBatchPerformanceTests`, `verify_runtime_export.py` | Verified |
| `C25-09` | Migrate `Spline`, `Terrain`, `Vehicle` onto Batch C-ABI (`0` steady-state allocs, `>= 3.0x` at `N=5,000`, Shipping parity) | `M25-C2.1`, `M25-C2.2` | §4.3 | `PluginBatchPerformanceTests`, `verify_runtime_export.py` | Verified |

---

## 4. Dedicated Test Suites & Watchdog Commands

```powershell
# 1. Build M25 Test Targets, Cooker & Editor (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteEditor KiteCooker KiteReflectionAndSerializationTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteEditor KiteCooker KiteReflectionAndSerializationTests KitePluginBatchTests

# 2. Architecture Boundary Check (must pass with 0 violations)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .

# 3. Targeted M25 CTest Inner-Loop (Debug & Release)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"

# 4. Full CTest Regression Gate (protects M24 HostBoundary, RenderDiagnostics, ProfilerCore + all M25 suites)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure

# 5. Release KiteEditor Headless RHI Smoke Gates (D3D12 & Vulkan — Wave 1 & Wave 2 exit)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Editor/Release/KiteEditor.exe --verify-startup --rhi=dx12
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Editor/Release/KiteEditor.exe --verify-startup --rhi=vulkan
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Editor/Release/KiteEditor.exe --verify-profiler-panel --rhi=dx12
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Editor/Release/KiteEditor.exe --verify-profiler-panel --rhi=vulkan
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Editor/Release/KiteEditor.exe --verify-debug-draw --rhi=dx12
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Editor/Release/KiteEditor.exe --verify-debug-draw --rhi=vulkan

# 6. Full 5-Case Shipping Runtime Export Gate (empty, vehicle, spline, terrain, project)
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m25-export-verify --configuration Release
```
