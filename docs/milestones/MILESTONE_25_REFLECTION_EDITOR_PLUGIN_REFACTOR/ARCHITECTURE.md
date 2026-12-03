# Milestone 25 — Component Property Reflection, Editor/UI Decomposition & Data-Oriented `PluginServices` Architecture

**Status:** Proposed (`Phase 54.0`–`54.3` — `3` Release Waves / `6` Batches `M25-A0`..`M25-C2` / `14` Atomic Checkpoints `M25-A0.1`..`M25-C2.2`, covering `9` Canonical Requirements `C25-01`..`C25-09`).

**Baseline:** Post-[Milestone 24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/PLAN.md) codebase (`100%` RHI-native D3D12/Vulkan, `OBJECT` -> `Kite::Engine` dual-mode build, `IDxcIncludeHandler` shader VFS, `EngineSubsystemRegistry` DAG, lock-free SPSC `ProfilerSession`, `MemoryTelemetryRegistry`, and `ProfilerPanel`). Key baseline hotspots targeted by M25:
- [`Engine/SceneData/include/Kite/ComponentCodec.hpp`](../../../Engine/SceneData/include/Kite/ComponentCodec.hpp) (`ComponentPropertyTree`, `IComponentCodec`, `PropertyComponentCodec`, `ComponentCodecRegistry`).
- [`Engine/Scene/src/SceneComponentCodecs.cpp`](../../../Engine/Scene/src/SceneComponentCodecs.cpp) (`3,374` lines of repetitive per-component YAML/PropertyTree/copy boilerplate).
- [`Engine/Scene/src/PrefabComposer.cpp`](../../../Engine/Scene/src/PrefabComposer.cpp) (`1,939` lines of property-path diff & prefab override logic).
- [`Engine/UI/src/EntityInspector.cpp`](../../../Engine/UI/src/EntityInspector.cpp) (`4,299` lines of hand-written ImGui field widgets duplicating component metadata).
- [`Editor/src/EditorLayer.cpp`](../../../Editor/src/EditorLayer.cpp) (`6,771` lines) & [`Editor/src/EditorLayer.hpp`](../../../Editor/src/EditorLayer.hpp) (`531` lines) mixing session management, viewport control, PIE lifecycle, selection, menu bar, and shortcuts in one monolithic class.
- Large studio/render files: [`Engine/UI/src/AnimationStudioPanel.cpp`](../../../Engine/UI/src/AnimationStudioPanel.cpp) (`6,807` lines), [`Engine/UI/src/VFXEditorPanel.cpp`](../../../Engine/UI/src/VFXEditorPanel.cpp) (`3,108` lines), [`Engine/UI/src/MaterialGraphStudioPanel.cpp`](../../../Engine/UI/src/MaterialGraphStudioPanel.cpp) (`2,532` lines), and [`Engine/SceneRendering/src/Passes/CaptureCoordinator.cpp`](../../../Engine/SceneRendering/src/Passes/CaptureCoordinator.cpp) (`3,191` lines).
- [`Engine/PluginServices/src/PluginServices.cpp`](../../../Engine/PluginServices/src/PluginServices.cpp) (`910` lines; per-entity `std::map<std::string, std::shared_ptr<Payload>>` + per-phase `Snapshot()` vector alloc + `std::sort`) and [`Engine/PluginSDK/include/Kite/PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp) / [`RuntimeHost.cpp`](../../../Engine/PluginSDK/src/RuntimeHost.cpp) (chatty per-entity C-ABI calls).

**Scheduling & Handoffs:** Executes **immediately after M24** and **ahead of M26 Nanite, M28 Advanced Scene Rendering, M29 Virtual Shadow Maps, [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), [M31 Navigation](../MILESTONE_31_NAVIGATION/PLAN.md), and [M32 Wind](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md)** so every future component (`DecalVolume`, `NavMeshVolume`, `WindZone`, etc.), Studio Panel, and `Plugins/AI` / `Plugins/Weather` module inherits single-source-of-truth reflection, modular Editor services, and zero-allocation Batch C-ABI plugins.
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Architectural Vision & Concrete Baseline Debt Resolved

M25 eliminates KiteEngine's remaining structural scalability debt across three cohesive fronts without breaking Shipping static builds, Script ABI v5, or opaque C-ABI plugin isolation:

1. **Single-Source-of-Truth Static Component Property Reflection (`C25-01`..`C25-03`):**
   - *Baseline debt:* Every new ECS component must be authored 4 times by hand: struct definition, YAML/PropertyTree/copy codec in `SceneComponentCodecs.cpp` (`3,374` lines), prefab diff/override rules in `PrefabComposer.cpp` (`1,939` lines), and ImGui drawing + undo snapshots in `EntityInspector.cpp` (`4,299` lines).
   - *M25 Wave 0 Resolution:* Layer a lightweight, zero-RTTI **Static Property Reflection** schema (`Engine/SceneData/include/Kite/PropertyReflection.hpp`: `TypeDescriptor`, `PropertyMeta`, `PropertyType`, `PropertyFlags`, `ReflectionRegistry`) directly atop `ComponentPropertyTree` (`ComponentCodec.hpp`). Introduce `ReflectedComponentCodec<T>` to auto-generate `HasComponent`, `CopyComponent` (with `UUIDMap` entity-ref remapping), `RemoveComponent`, `WritePropertyTree`, `ReadPropertyTree`, `WriteYamlSection`, and `ReadYamlLines`, preserving custom migration/validation hooks where needed.

2. **UI Reflection & Modular Decomposition of Editor/Studio God-Files (`C25-04`..`C25-06`):**
   - *Baseline debt:* `EditorLayer.cpp` (`6,771` lines), `AnimationStudioPanel.cpp` (`6,807` lines), `EntityInspector.cpp` (`4,299` lines), `CaptureCoordinator.cpp` (`3,191` lines), `VFXEditorPanel.cpp` (`3,108` lines), and `MaterialGraphStudioPanel.cpp` (`2,532` lines) inflate incremental link/compile cycles and couple unrelated concerns.
   - *M25 Wave 1 Resolution:*
     - Build `ReflectedPropertyDrawer` + `ComponentInspectorRegistry` (`Engine/UI`) consuming `TypeDescriptor` metadata (with undo/prefab-override badges baked in), reducing `EntityInspector.cpp` to `< 1,000` lines + focused custom drawers (Material, Script, Physics, Animation).
     - Split `EditorLayer` into single-responsibility services under `Editor/src/Services/` (`EditorSession`, `ViewportController`, `PlayModeController`, `SelectionService`, `EditorMenuBar`, `EditorShortcuts`), reducing `EditorLayer.cpp` to `< 1,200` lines.
     - Split `AnimationStudioPanel`, `VFXEditorPanel`, `MaterialGraphStudioPanel`, and `CaptureCoordinator` into clean State / Viewport / Graph-or-Timeline / Inspector translation units while preserving exact ImGui behavior.

3. **Data-Oriented `PluginServices` & Batch C-ABI (`C25-07`..`C25-09`):**
   - *Baseline debt:* [`PluginServices.cpp`](../../../Engine/PluginServices/src/PluginServices.cpp#L68-L328) stores `std::map<std::string, std::shared_ptr<Payload>>` per entity and calls `Snapshot()` + `std::sort` on every `ExtensionPhase` (`Frame`, `Fixed`, `Late`), causing per-frame heap allocations, atomic ref-count churn, and tree lookups; meanwhile plugins like `Spline` call `services->DebugLine(...)` and `GetTransform(...)` one entity/segment at a time.
   - *M25 Wave 2 Resolution:* Replace per-entity `std::map` + per-phase `Snapshot()` with dense contiguous arrays grouped by `NativeType` and a dirty-flagged cached execution order (**0 steady-state heap allocations and 0 sorts per phase**). Extend [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp) & [`RuntimeHost.cpp`](../../../Engine/PluginSDK/src/RuntimeHost.cpp) with backwards-compatible Batch C-ABI functions (`UpdateBatch`, `BatchGetTransforms`, `BatchSetTransforms`, `SubmitDebugLines`), preserving Godot GDExtension-style opaque C-ABI safety and Shipping static compilation.

---

## 2. Layered Module Ownership & Boundary Rules

| Layer | Module(s) | Owns in M25 | Must Exclude |
|---|---|---|---|
| **Level 0** | `SceneData` (`OBJECT`) | `PropertyReflection.hpp/.cpp` (`TypeDescriptor`, `PropertyMeta`, `PropertyType`, `PropertyFlags`, `ReflectionRegistry`) layered cleanly atop `ComponentPropertyTree` (`ComponentCodec.hpp`). | `Scene`, `Physics`, `UI`, `Editor`, `<imgui.h>`, `<Jolt/*>` |
| **Level 3** | `Scene` (`OBJECT`) | `ReflectedComponentCodec<T>`, declarative `TypeDescriptor` registrations in `SceneComponentCodecs.cpp`, reflection-driven `PrefabComposer.cpp` property-path diff/override helpers. | `UI`, `Editor`, `<imgui.h>`, `SceneRendering` |
| **Level 4** | `SceneRendering` (`OBJECT`) | Modular split of `Passes/CaptureCoordinator.cpp` (preserving `RenderService.hpp` purity and `check_architecture.py` compliance). | `UI`, `Editor`, `<imgui.h>` |
| **Level 5** | `PluginSDK`, `PluginServices`, `UI`, `Editor`, `Plugins/*` | **`PluginSDK` & `PluginServices`:** Dense type-bucketed plugin storage, dirty-flagged cached update order, Batch C-ABI endpoints (`UpdateBatch`, `BatchGetTransforms`, `BatchSetTransforms`, `SubmitDebugLines`). **`UI`:** `ReflectedPropertyDrawer`, `ComponentInspectorRegistry`, slim `EntityInspector.cpp`, decomposed Studio Panels. **`Editor`:** `Editor/src/Services/*` + slim `EditorLayer`. | Direct L0–L4 links (must link `Kite::Engine`), `<Jolt/*>` in `UI`/`Editor`/`PluginSDK`, STL/RTTI crossing C-ABI |

---

## 3. Architecture & Data-Flow Diagrams

### 3.1 Single-Source-of-Truth Component Property Reflection (`Wave 0`–`Wave 1`)

```mermaid
flowchart LR
    Comp["ECS Component Struct<br/>(Engine/SceneData or Engine/Scene)"] -->|"One Declarative Registration"| Desc["TypeDescriptor + PropertyMeta[]<br/>(SceneData::ReflectionRegistry)"]
    Desc -->|"ReflectedComponentCodec<T>"| YAML["Scene YAML / Binary PropertyTree<br/>(SceneSerializer & Cooker)"]
    Desc -->|"Property Path Diff / Patch"| Prefab["PrefabComposer & SceneTransactionHistory<br/>(Overrides & Undo/Redo)"]
    Desc -->|"ReflectedPropertyDrawer"| UI["EntityInspector<br/>(Auto Widgets + Range/Enum + Override Badges)"]
```

### 3.2 Data-Oriented `PluginServices` & Batch C-ABI (`Wave 2`)

```mermaid
flowchart TB
    subgraph PluginSceneStorage ["Level-5 PluginServices (Zero Per-Phase Allocations)"]
        Dense["Dense Type Buckets (Contiguous Payload[] per NativeType)<br/>+ Dirty-Flagged Cached Owner/Type Order"]
        Dirty["Entity Add / Remove / Order Change"] -->|"Sets m_OrderDirty = true"| Dense
    end

    Dense -->|"Single Call per Type Bucket"| BatchABI["KiteRuntimeHost C-ABI Batch Endpoints<br/>UpdateBatch(User, Instances[], Entities[], Phase, dt)<br/>BatchGetTransforms / BatchSetTransforms / SubmitDebugLines"]
    BatchABI -->|"Opaque POD Spans (Zero STL/RTTI)"| Plugins["Native Plugins<br/>(Spline, Terrain, Vehicle, Future M31 AI & M32 Weather)"]
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.3`)

### 4.1 `PropertyReflection.hpp`, `ReflectedComponentCodec<T>` & `PrefabComposer` (`C25-01`–`C25-03`)
- **Zero-RTTI POD Descriptor Model (`Engine/SceneData/include/Kite/PropertyReflection.hpp`):**
  - `enum class PropertyType : uint8_t { Bool, Int32, UInt32, UInt64, Float, Vec2, Vec3, Vec4, Quat, Color3, Color4, String, AssetUUID, EntityUUID, Enum, SubStruct };`
  - `enum class PropertyFlags : uint32_t { None = 0, Serialized = 1 << 0, Editable = 1 << 1, PrefabOverridable = 1 << 2, EntityRef = 1 << 3, AssetRef = 1 << 4, ReadOnly = 1 << 5, AngleDegrees = 1 << 6, Normalized = 1 << 7 };`
  - `struct PropertyMeta`: stores `Name`, `DisplayName`, `Type`, `Flags`, `OffsetBytes`, `SizeBytes`, `MinValue`, `MaxValue`, `Step`, optional `EnumNames` span, optional `AssetKindFilter`, `Category`, `Tooltip`, and type-erased `Get/Set` or `CustomTreeRead/Write` hooks for non-POD fields (`std::vector`, custom clamped setters).
  - `struct TypeDescriptor`: stores `TypeName`, `LegacyAliases`, `Properties`, optional `PostDeserializeClampFn`, and `CustomInspectorId`.
- **`ReflectedComponentCodec<T>` (`Engine/Scene/include/Kite/ReflectedComponentCodec.hpp`):**
  - Reads `TypeDescriptor` to implement `IComponentCodec`: serializes/deserializes YAML & `ComponentPropertyTree` identically to existing `.kitescene` / `.kiteasset` format, remaps `PropertyFlags::EntityRef` fields via `ComponentCopyContext::UUIDMap` during prefab instantiation/cloning, and runs `PostDeserializeClampFn` to preserve every existing numeric invariant.
  - Simplifies `PrefabComposer.cpp` override resolution to iterate `TypeDescriptor::Properties` rather than hand-coding per-component field switches.

### 4.2 Reflected Inspector & Modular Editor/Studio/Renderer Decomposition (`C25-04`–`C25-06`)
- **`ReflectedPropertyDrawer` & `ComponentInspectorRegistry` (`Engine/UI`):**
  - Draws standard `PropertyType` fields uniformly (`DragFloat*`, `SliderFloat` when bounded, `ColorEdit*`, `Combo` for enums, `Entity` picker for `EntityRef`, `Asset` picker for `AssetRef`), integrates `SceneTransactionHistory` undo grouping and Prefab Override bolding/revert menu once in one place.
  - Complex domain editors (`Material`, `ScriptStack`, `PhysicsJoint`/`Ragdoll`, `AnimationController`) register dedicated `ICustomComponentInspector` overrides on `ComponentInspectorRegistry`.
- **Decomposed `EditorLayer` (`Editor/src/Services/`):**
  - Extract `EditorSession` (project/scene open/save/dirty state, recent projects, build triggers), `ViewportController` (camera, gizmos, focus/orbit/pan, PiP, `ViewportDebugDrawSettings` bindings), `PlayModeController` (Play/Pause/Stop, `SimulationDriver`, `ScriptHotReloadManager` orchestration), `SelectionService`, `EditorMenuBar`, and `EditorShortcuts`.
  - Keep `EditorLayer` (`Editor/src/EditorLayer.{hpp,cpp}`) strictly as a slim coordinator (`< 1,200` lines) wiring ImGui docking, frame lifecycle, and service ticks.
- **Studio Panel & Renderer Splits:**
  - `AnimationStudioPanel` -> `AnimationStudioState`, `AnimationRigView`, `AnimationClipTimeline`, `AnimationControllerGraphView`, `AnimationRetargetView`.
  - `VFXEditorPanel` & `MaterialGraphStudioPanel` -> clean State / Viewport / NodeGraph / Inspector TUs.
  - `SceneRendering/src/Passes/CaptureCoordinator.cpp` -> split by capture domain (Environment/Cubemap, Planar Reflection, Thumbnail/Preview) without altering `RenderService.hpp` public contracts.

### 4.3 Data-Oriented `PluginServices` & Batch C-ABI (`C25-07`–`C25-09`)
- **Dense Storage & Cached Execution Order (`Engine/PluginServices/src/PluginServices.cpp`):**
  - Store active plugin component payloads in dense contiguous buckets keyed by `NativeType` (tracked via dense index map per `(Entity, TypeId)` with swap-and-pop removal) instead of per-entity `std::map<std::string, std::shared_ptr<Payload>>`.
  - Maintain a pre-sorted execution cache ordered by `(Owner, TypeId, Entity)` rebuilt **only** when `m_OrderDirty` is set (component attach/remove or plugin owner admit/rollback) — guaranteeing **zero `std::vector` allocations and zero `std::sort` calls during steady-state `Frame`/`Fixed`/`Late` phases**.
- **Backwards-Compatible Batch C-ABI (`Engine/PluginSDK/include/Kite/PluginSDK.hpp` & `RuntimeHost.cpp`):**
  - Bump `RuntimeServices` / `ComponentType` safely (checking `StructSize` per existing C-ABI versioning pattern):
    - `ComponentType::UpdateBatch(void* user, void* const* instances, const EntityRef* entities, uint32_t count, Phase phase, float dt)` — falls back to per-instance `Update` when null so un-migrated plugins continue working unchanged.
    - `RuntimeServices::BatchGetTransforms(user, owner, const EntityRef* entities, Transform* outTransforms, uint32_t count)` & `BatchSetTransforms(...)`.
    - `RuntimeServices::SubmitDebugLines(user, owner, uint64_t sceneId, const DebugLineDesc* lines, uint32_t count)` — replaces per-segment `DebugLine(...)` loops with a single host call + bulk vector append.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Legacy `.kitescene` / `.kiteasset` file contains renamed or legacy component fields | `TypeDescriptor::LegacyAliases` and `ReflectedComponentCodec<T>` read aliases cleanly and apply `PostDeserializeClampFn` to enforce valid finite bounds without data corruption. |
| Plugin only implements legacy single-instance `ComponentType::Update` (no `UpdateBatch`) | `PluginServices` checks `Hooks.UpdateBatch != nullptr`; if null, iterates the contiguous dense bucket calling `Hooks.Update` with zero `Snapshot()` allocations. |
| Plugin deletes/adds components during `UpdateBatch` or `Update` callback | Structural mutations queue or mark `m_OrderDirty = true` safely, preserving iterator stability and rebuilding the cached order outside the active loop. |
| `EntityRef` property points to missing or duplicated prefab entity | `ReflectedComponentCodec<T>` uses `UUIDMap` remap when present, preserving unresolved IDs safely without crashing. |
| Non-reflected custom UI drawer needed for complex component | `ComponentInspectorRegistry` checks registered `ICustomComponentInspector` before falling back to `ReflectedPropertyDrawer`. |
