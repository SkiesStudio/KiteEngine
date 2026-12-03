# Milestone 25 — Component Property Reflection, Editor/UI Decomposition & Data-Oriented `PluginServices` Architecture

**Status:** Proposed (`Phase 54.0`–`54.3` — `3` Release Waves / `6` Batches `M25-A0`..`M25-C2` / `15` Atomic Checkpoints `M25-A0.1`..`M25-C2.2`, covering `9` Canonical Requirements `C25-01`..`C25-09`).

**Baseline:** Post-[Milestone 24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/PLAN.md) codebase (`100%` RHI-native D3D12/Vulkan, `OBJECT` -> `Kite::Engine` dual-mode build, `IDxcIncludeHandler` shader VFS, `EngineSubsystemRegistry` DAG, lock-free SPSC `ProfilerSession`, `MemoryTelemetryRegistry`, `ProfilerPanel`, and unified `ViewportDebugDrawSettings`). Verified baseline line counts at post-M24 HEAD:
- [`Engine/SceneData/include/Kite/ComponentCodec.hpp`](../../../Engine/SceneData/include/Kite/ComponentCodec.hpp) (`141` lines) & [`Engine/SceneData/src/ComponentCodec.cpp`](../../../Engine/SceneData/src/ComponentCodec.cpp) (`1,064` lines — Level-0 builtin codecs: `Tag`, `EntityState`, `SimulationPolicy`, `Layer`, `GameplayTag`, `Transform`, `PrefabInstance`).
- [`Engine/SceneData/include/Kite/SceneComponentCodec.hpp`](../../../Engine/SceneData/include/Kite/SceneComponentCodec.hpp) (`185` lines — `PropertyValueKind`, `ComponentPropertyTree`, `PropertyOverrideOp`, `SceneComponentCodec`).
- [`Engine/Scene/src/SceneComponentCodecs.cpp`](../../../Engine/Scene/src/SceneComponentCodecs.cpp) (`3,524` lines — ~36 runtime codecs with 25 custom YAML sections and repetitive `PropertyTree`/copy boilerplate).
- [`Engine/Scene/src/PrefabComposer.cpp`](../../../Engine/Scene/src/PrefabComposer.cpp) (`2,120` lines — already diffs via `ComponentPropertyTree` / `SceneComponentCodec::DiffComponentTree`, but hardcodes `IsEntityRefProperty()` across 10+ component types).
- [`Engine/Scene/src/SceneTransactionHistory.cpp`](../../../Engine/Scene/src/SceneTransactionHistory.cpp) (`854` lines).
- [`Engine/UI/src/EntityInspector.cpp`](../../../Engine/UI/src/EntityInspector.cpp) (`4,538` lines — hand-written `SceneHierarchyPanel` ImGui field widgets duplicating component metadata, prefab override UI, and undo coalescing).
- [`Editor/src/EditorLayer.cpp`](../../../Editor/src/EditorLayer.cpp) (`6,805` lines) & [`Editor/src/EditorLayer.hpp`](../../../Editor/src/EditorLayer.hpp) (`528` lines) mixing session management, viewport control, PIE lifecycle, selection, menu bar, and shortcuts in one monolithic class.
- Large studio/render files: [`Engine/UI/src/AnimationStudioPanel.cpp`](../../../Engine/UI/src/AnimationStudioPanel.cpp) (`6,756` lines), [`Engine/UI/src/VFXEditorPanel.cpp`](../../../Engine/UI/src/VFXEditorPanel.cpp) (`3,006` lines), [`Engine/UI/src/MaterialGraphStudioPanel.cpp`](../../../Engine/UI/src/MaterialGraphStudioPanel.cpp) (`2,488` lines), and [`Engine/SceneRendering/src/Passes/CaptureCoordinator.cpp`](../../../Engine/SceneRendering/src/Passes/CaptureCoordinator.cpp) (`3,817` lines).
- [`Engine/PluginServices/src/PluginServices.cpp`](../../../Engine/PluginServices/src/PluginServices.cpp) (`916` lines; per-entity `std::map<std::string, std::shared_ptr<Payload>>`, per-phase `Snapshot()` vector alloc + `std::sort`, `Snapshot()` inside `Destroy(Entity)`, and per-line `CodeLease` allocation in `DebugLine`) and [`Engine/PluginSDK/include/Kite/PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp) (`212` lines) / [`RuntimeHost.cpp`](../../../Engine/PluginSDK/src/RuntimeHost.cpp) (`49` lines — strict `StructSize` equality checks and chatty per-entity C-ABI calls).

**Scheduling & Handoffs:** Executes **immediately after M24** and **ahead of M26 Nanite, M28 Advanced Scene Rendering, M29 Virtual Shadow Maps, [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), [M31 Navigation](../MILESTONE_31_NAVIGATION/PLAN.md), and [M32 Wind](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md)** so every future component (`DecalVolume`, `NavMeshVolume`, `WindZone`, etc.), Studio Panel, and `Plugins/AI` / `Plugins/Weather` module inherits single-source-of-truth reflection, modular Editor services, and zero-allocation Batch C-ABI plugins.
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Architectural Vision & Concrete Baseline Debt Resolved

M25 eliminates KiteEngine's remaining structural scalability debt across three cohesive fronts without breaking Shipping static builds, Script ABI v5, `.kitescene`/`.kiteasset` persistence, or opaque C-ABI plugin isolation:

1. **Single-Source-of-Truth Static Component Property Reflection (`C25-01`..`C25-03`):**
   - *Baseline debt:* Every new ECS component must be authored 4 times by hand: struct definition, Level-0 [`ComponentCodec.cpp`](../../../Engine/SceneData/src/ComponentCodec.cpp) (`1,064` lines) or Level-3 [`SceneComponentCodecs.cpp`](../../../Engine/Scene/src/SceneComponentCodecs.cpp) (`3,524` lines) boilerplate, hardcoded entity-ref switches in [`PrefabComposer.cpp`](../../../Engine/Scene/src/PrefabComposer.cpp) (`2,120` lines), and ImGui drawing + undo/override boilerplate in [`EntityInspector.cpp`](../../../Engine/UI/src/EntityInspector.cpp) (`4,538` lines).
   - *M25 Wave 0 Resolution:* Place both `PropertyReflection.hpp/.cpp` (`TypeDescriptor`, `PropertyMeta`, `PropertyType`, `PropertyFlags`, `ReflectionRegistry`) and `ReflectedComponentCodec<T>` in **Level-0 `Engine/SceneData`** directly atop [`ComponentPropertyTree`](../../../Engine/SceneData/include/Kite/SceneComponentCodec.hpp) (`185` lines). Because `ReflectedComponentCodec<T>` lives at Level 0, both Level-0 builtin codecs and Level-3 runtime codecs share one unified template with zero upward dependencies. `PrefabComposer::IsEntityRefProperty()` shifts from hardcoded component switches to `ReflectionRegistry` `PropertyFlags::EntityRef` lookups.

2. **Reflected Inspector & Pure-Mechanical Decomposition of Editor/Studio/Renderer God-Files (`C25-04`..`C25-06`):**
   - *Baseline debt:* `EditorLayer.cpp` (`6,805` lines), `AnimationStudioPanel.cpp` (`6,756` lines), `EntityInspector.cpp` (`4,538` lines), `CaptureCoordinator.cpp` (`3,817` lines), `VFXEditorPanel.cpp` (`3,006` lines), and `MaterialGraphStudioPanel.cpp` (`2,488` lines) inflate incremental link/compile cycles and couple unrelated concerns.
   - *M25 Wave 1 Resolution:*
     - Build `ReflectedPropertyDrawer` + `ComponentInspectorRegistry` (`Engine/UI`) driven by an `InspectorDrawContext` (single per-entity-per-frame cached `PrefabInstanceComponent*` delta, coalesced Undo callbacks, Asset/Entity pickers, plus reflection-driven Add/Reset Component menus), shrinking `EntityInspector.cpp` (`4,538` -> `< 1,000` lines).
     - Perform **pure-mechanical splits** (strictly separating structural TU movement from behavioral edits, keeping every split TU `<= 1,200` lines) across `EditorLayer` (`Editor/src/Services/*`), `AnimationStudioPanel`, `VFXEditorPanel`, `MaterialGraphStudioPanel`, and `CaptureCoordinator` (split by its 3 actual domains: Prefilter Pipelines, Dynamic Reflection Probes, Planar Reflections).

3. **Data-Oriented SoA `PluginServices` & `StructSize`-Tiered Batch C-ABI (`C25-07`..`C25-09`):**
   - *Baseline debt:* [`PluginServices.cpp`](../../../Engine/PluginServices/src/PluginServices.cpp#L68-L328) stores `std::map<std::string, std::shared_ptr<Payload>>` per entity, calls `Snapshot()` + `std::sort` on every `ExtensionPhase` and even inside `Destroy(Entity)` ($O(N \log N)$ per entity destroy), and allocates per-line `CodeLease` + `std::string Channel` in `DebugLine`. Meanwhile [`RuntimeHost.cpp`](../../../Engine/PluginSDK/src/RuntimeHost.cpp#L34) and `RegisterType` enforce strict `StructSize == sizeof(...)` equality, and plugins like `Spline`, `Terrain`, and `Vehicle` invoke per-entity C-ABI calls inside tight loops.
   - *M25 Wave 2 Resolution:* Replace `NativeComponents` maps and `Snapshot()` with **SoA dense type buckets** (contiguous `Instances[]`, `Entities[]`, `Handles[]`, partitioned `[0, ActiveCount)` for `Started` elements, $O(1)$ swap-and-pop removal, $O(k)$ `Destroy(Entity)`), and a dirty-flagged cached `(Owner, TypeId)` bucket order (**0 heap allocs / 0 sorts per steady-state phase**). Extend [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp) & [`RuntimeHost.cpp`](../../../Engine/PluginSDK/src/RuntimeHost.cpp) with **`StructSize`-tiered** backwards-compatible Batch C-ABI endpoints (`UpdateBatch`, `BatchGetTransforms`, `BatchSetTransforms`, `BatchGetLinearVelocities`, `SubmitDebugLines` with `DepthTest` + `Channel`), hoisting `CodeLease` to per-owner debug buckets and migrating `Spline`, `Terrain`, and `Vehicle` using reusable scratch buffers.

---

## 2. Layered Module Ownership & Boundary Rules

| Layer | Module(s) | Owns in M25 | Must Exclude |
|---|---|---|---|
| **Level 0** | `SceneData` (`OBJECT`) | `PropertyReflection.hpp/.cpp` (`TypeDescriptor`, `PropertyMeta`, `PropertyType`, `PropertyFlags`, `KITE_API ReflectionRegistry::Get()` integrated with `EngineSubsystemRegistry`), `ReflectedComponentCodec.hpp/.cpp`, and Tier-1/Tier-2 descriptors for Level-0 builtin codecs in `ComponentCodec.cpp`. | `Scene`, `Physics`, `UI`, `Editor`, `<imgui.h>`, `<Jolt/*>`, header-inline singleton definitions |
| **Level 3** | `Scene` (`OBJECT`) | Declarative `TypeDescriptor` registrations and Tier-1/Tier-2/Tier-3 hooks in `SceneComponentCodecs.cpp`; reflection-driven `PrefabComposer::IsEntityRefProperty()` in `PrefabComposer.cpp`. | `UI`, `Editor`, `<imgui.h>`, `SceneRendering` |
| **Level 4** | `SceneRendering` (`OBJECT`) | 3-domain modular split of `Passes/CaptureCoordinator*.cpp` (Prefilter, DynamicProbes, Planar) preserving `RenderService.hpp` public contracts and `check_architecture.py` compliance. | `UI`, `Editor`, `<imgui.h>` |
| **Level 5** | `PluginSDK`, `PluginServices`, `UI`, `Editor`, `Plugins/*` | **`PluginSDK` & `PluginServices`:** SoA dense type-bucketed storage, dirty-flagged bucket order, $O(k)$ `Destroy(Entity)`, `StructSize`-tiered Batch C-ABI endpoints (`UpdateBatch`, `BatchGetTransforms`, `BatchSetTransforms`, `BatchGetLinearVelocities`, `SubmitDebugLines`), owner-scoped debug `CodeLease`. **`UI`:** `ReflectedPropertyDrawer`, `InspectorDrawContext`, `ComponentInspectorRegistry`, slim `EntityInspector.cpp`, decomposed Studio Panels (`<= 1,200` lines/TU). **`Editor`:** `Editor/src/Services/*` + slim `EditorLayer`. | Direct L0–L4 links (must link `Kite::Engine`), `<Jolt/*>` in `UI`/`Editor`/`PluginSDK`, STL/RTTI crossing C-ABI |

> [!IMPORTANT]
> **DLL-Boundary Singleton Rule (M24 Wave 1 Invariant):** `ReflectionRegistry::Get()` MUST be declared `KITE_API` and defined out-of-line in `Engine/SceneData/src/PropertyReflection.cpp` (never header-inline `static` inside `.hpp`), and registered with [`EngineSubsystemRegistry`](../../../Engine/Core/include/Kite/EngineSubsystem.hpp) so `KiteEngine.dll` (Editor/Tests) and monolithic static `KiteRuntime.exe` (Shipping) observe one unique registry instance.

---

## 3. Architecture & Data-Flow Diagrams

### 3.1 Single-Source-of-Truth Component Property Reflection (`Wave 0`–`Wave 1`)

```mermaid
flowchart LR
    Comp["ECS Component Struct<br/>(Engine/SceneData or Engine/Scene)"] -->|"One Declarative Registration"| Desc["TypeDescriptor + PropertyMeta[]<br/>(L0 SceneData::ReflectionRegistry)"]
    Desc -->|"L0 ReflectedComponentCodec<T>"| YAML["Scene YAML / Binary PropertyTree<br/>(SceneSerializer & Cooker)"]
    Desc -->|"PropertyFlags::EntityRef & Diff"| Prefab["PrefabComposer & SceneTransactionHistory<br/>(Overrides, Remap & Undo/Redo)"]
    Desc -->|"InspectorDrawContext + ReflectedPropertyDrawer"| UI["EntityInspector<br/>(Auto Widgets, Add/Reset, Override Badges)"]
```

### 3.2 Data-Oriented SoA `PluginServices` & Batch C-ABI (`Wave 2`)

```mermaid
flowchart TB
    subgraph PluginSceneStorage ["Level-5 PluginServices (Zero Steady-State Allocations & Sorts)"]
        SoA["SoA Dense Buckets per NativeType<br/>Instances[], Entities[], Handles[], ActiveCount prefix"]
        Dirty["Valid Out-of-Callback Add / Remove / Rollback"] -->|"Sets m_OrderDirty = true"| Order["Cached Sorted Bucket Order (Owner, TypeId)"]
        Order --> SoA
    end

    SoA -->|"Zero-Copy Span: Instances.data(), Entities.data()"| BatchABI["KiteRuntimeHost StructSize-Tiered Batch C-ABI<br/>UpdateBatch / BatchGetTransforms / BatchSetTransforms /<br/>BatchGetLinearVelocities / SubmitDebugLines"]
    BatchABI -->|"Opaque POD Spans + Reusable Scratch Buffers"| Plugins["Native Plugins<br/>(Spline, Terrain, Vehicle, Future M31 AI & M32 Weather)"]
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.3`)

### 4.1 `PropertyReflection`, Level-0 `ReflectedComponentCodec<T>`, Component Tiers & `PrefabComposer` (`C25-01`–`C25-03`)

- **Zero-RTTI POD Descriptor Model (`Engine/SceneData/include/Kite/PropertyReflection.hpp`):**
  - `enum class PropertyType : uint8_t`: covers 100% of [`PropertyValueKind`](../../../Engine/SceneData/include/Kite/SceneComponentCodec.hpp#L29-L43) plus semantic UI/serialization types:
    `Bool, Int32, Int64, UInt32, UInt64, Float, Double, Vec2, Vec3, Vec4, Quat, IVec3, Color3, Color4, String, StringList, AssetUUID, EntityUUID, Enum, Bitmask, SubStruct`.
  - `enum class PropertyFlags : uint32_t`:
    `None = 0, Serialized = 1 << 0, Editable = 1 << 1, PrefabOverridable = 1 << 2, EntityRef = 1 << 3, AssetRef = 1 << 4, ReadOnly = 1 << 5, AngleDegrees = 1 << 6, Normalized = 1 << 7, HiddenInInspector = 1 << 8`.
  - `struct PropertyMeta`:
    - `Name` (canonical `ComponentPropertyTree` key/path, e.g. `"Shadows.Bias"`), `DisplayName`, `YamlKey` (optional override when `.kitescene` YAML key differs from `Name`, e.g. `"ShadowBias"`; defaults to `Name`), `LegacyYamlKeys` (span of historical YAML aliases).
    - `Type`, `Flags`, `OffsetBytes`, `SizeBytes`, `MinValue`, `MaxValue`, `Step`, optional `EnumNames` / `BitmaskNames` spans, optional `AssetKindFilter`, `Category`, `Tooltip`.
    - Optional UI predicates: `VisibleIf` (`bool(*)(const void* componentPtr)`), `ReadOnlyIf` (`bool(*)(const void* componentPtr)`).
    - Optional type-erased `CustomGet` / `CustomSet` and `CustomTreeRead` / `CustomTreeWrite` hooks for non-POD or clamped fields.
  - `struct TypeDescriptor`:
    - `TypeName`, `DisplayName`, `Category`, `LegacyAliases`, `CanRemove`, `Tier` (`PureReflected` / `HookedReflected` / `CustomCodec`), `Properties`, `PostReadFn` (receives `ComponentReadContext&` for `Registry.patch<T>` or resource resolution), `PostCopyFn`, `PostDeserializeClampFn`, and `CustomInspectorId`.
- **Level-0 `ReflectedComponentCodec<T>` (`Engine/SceneData/include/Kite/ReflectedComponentCodec.hpp`):**
  - Implements `IComponentCodec` directly from `TypeDescriptor` at Level 0, auto-generating `HasComponent`, `CopyComponent` (with `UUIDMap` entity-ref remapping for `PropertyFlags::EntityRef`), `RemoveComponent`, `WritePropertyTree`, `ReadPropertyTree`, `WriteYamlSection` (respecting `YamlKey`), and `ReadYamlLines` (accepting `YamlKey` + `LegacyYamlKeys`), then invoking `PostReadFn` / `PostCopyFn` / `PostDeserializeClampFn`.
- **Explicit 3-Tier Component Migration Matrix:**
  - **Tier 1 — Pure Declarative `TypeDescriptor`:**
    - *Level 0 (`ComponentCodec.cpp`):* `TagComponent`, `TransformComponent`, `EntityStateComponent`, `SimulationPolicyComponent`, `LayerComponent`, `GameplayTagComponent`, `PrefabInstanceComponent`.
    - *Level 3 (`SceneComponentCodecs.cpp`):* `DirectionalLightComponent`, `PointLightComponent`, `SpotLightComponent`, `RectLightComponent`, `DecalVolumeComponent`, `ReflectionProbeComponent`, `PlanarReflectionComponent`, `VolumetricFogComponent`, `DDGIProbeGridComponent`, `SkyboxComponent`, `CameraComponent`, `SpringArmComponent`, `CameraFollowComponent`, `CameraShakeComponent`, `AudioListenerComponent`, `AudioSourceComponent`, `CharacterControllerComponent`, `BoneSocketComponent`, `FootIKComponent`, `FixedJoint3D`, `HingeJoint3D`, `SliderJoint3D`, `DistanceJoint3D`, `ConeTwistJoint3D`, `SixDOFJoint3D`, `PhysicsImpactAudioComponent`.
  - **Tier 2 — Declarative `TypeDescriptor` + Lifecycle / Resolution Hooks (`PostReadFn`, `PostCopyFn`, or Yaml Hook):**
    - `MeshInstance3D`, `SkeletalMeshComponent`, `RigidBody3D`, `CollisionShape3D`, `UICanvasComponent` (preserving `MeshResourceResolver`, physics body sync, `Registry.patch<T>`, and `SceneCodecUserContext` side-effects).
  - **Tier 3 — Metadata Descriptor + Custom Codec & Custom Inspector:**
    - `MaterialComponent`, `ScriptStackComponent`, `AnimatorComponent`, `VFXComponent`, `CharacterVFXComponent`, `CompoundCollider3D`, `RagdollComponent` (retain dedicated tree/YAML serializers and `ICustomComponentInspector` UI while exposing `TypeDescriptor` metadata for category/reset/entity-ref inspection).
- **`PrefabComposer.cpp` Integration (`C25-03`):**
  - [`PrefabComposer.cpp`](../../../Engine/Scene/src/PrefabComposer.cpp#L1082) already diffs via `ComponentPropertyTree` and `SceneComponentCodec::DiffComponentTree`. M25 specifically replaces the hardcoded component list in [`PrefabComposer::IsEntityRefProperty()`](../../../Engine/Scene/src/PrefabComposer.cpp#L784-L798) with `ReflectionRegistry::IsEntityRefProperty(componentName, propertyPath)` (preserving only the dynamic `ScriptStackComponent` `Slots[*].EntityFields.*` rule) and unifies `SyncTagAndTransformToComponents` / `SceneTransactionHistory` round-trips.

### 4.2 Reflected Inspector & Pure-Mechanical Decomposition (`C25-04`–`C25-06`)

- **`InspectorDrawContext`, `ReflectedPropertyDrawer` & `ComponentInspectorRegistry` (`Engine/UI`):**
  - `InspectorDrawContext` passes `Scene*`, `PhysicsScene*`, `Entity`, a **single per-entity-per-frame cached `const PrefabInstanceComponent* CachedLiveDelta`** (never recomputed per property), `BeginTransaction` / `CommitTransaction` / `CancelTransaction` callbacks (coalesced by `entity + component + property`), Asset/Entity picker callbacks, and `ComponentSearchFilter` into `ReflectedPropertyDrawer`.
  - `ReflectedPropertyDrawer` renders standard `PropertyType` fields uniformly (honoring `VisibleIf` / `ReadOnlyIf`, bounded sliders, `Enum` combos, `Bitmask` flag checklists, `EntityRef`/`AssetRef` pickers), draws Prefab Override bolding + accent bar + right-click **"Revert Property"** menu, and generates the **Add Component** popup (grouped by `TypeDescriptor::Category`) and **Reset Component** actions directly from `ReflectionRegistry`.
  - Complex Tier-3 domain editors (`MaterialComponent`, `ScriptStackComponent`, `CompoundCollider3D`/`RagdollComponent`, `AnimatorComponent`, `VFXComponent`) register `ICustomComponentInspector` overrides on `ComponentInspectorRegistry`, keeping `EntityInspector.cpp` under `< 1,000` lines.
- **Pure-Mechanical Split Discipline & TU Budget:**
  - Every god-file split (`EditorLayer`, `AnimationStudioPanel`, `VFXEditorPanel`, `MaterialGraphStudioPanel`, `CaptureCoordinator`) strictly separates structural TU decomposition from behavioral changes, with every resulting `.cpp` TU capped at `<= 1,200` lines.
  - **`EditorLayer` (`Editor/src/Services/`):** Extract `EditorSession` (project/scene open/save/dirty state, recent projects, build triggers), `ViewportController` (camera, gizmos, focus/orbit/pan, PiP, `ViewportDebugDrawSettings` bindings), `PlayModeController` (Play/Pause/Stop, `SimulationDriver`, `ScriptHotReloadManager` orchestration), `SelectionService`, `EditorMenuBar`, and `EditorShortcuts`, leaving `EditorLayer.cpp` at `< 1,200` lines.
  - **Studio Panels (`Engine/UI`):**
    - `AnimationStudioPanel` -> `AnimationStudioState`, `AnimationRigView`, `AnimationClipTimeline`, `AnimationControllerGraphView`, `AnimationRetargetView`.
    - `VFXEditorPanel` & `MaterialGraphStudioPanel` -> dedicated State / Viewport / NodeGraph / Inspector TUs.
  - **`CaptureCoordinator` 3-Domain Split (`Engine/SceneRendering/src/Passes/`, preserving `RenderService.hpp` identically):**
    1. `CaptureCoordinator_Prefilter.cpp` (init/shutdown, cubemap & octahedral prefilter shaders/pipelines, mip downsample, GPU timestamp slots).
    2. `CaptureCoordinator_DynamicProbes.cpp` (dynamic probe cache, VRAM budget/eviction, domain stamps, face capture & scheduling).
    3. `CaptureCoordinator_Planar.cpp` (planar domain stamps, scratch copy, planar capture & scheduling).

### 4.3 Data-Oriented SoA `PluginServices` & `StructSize`-Tiered Batch C-ABI (`C25-07`–`C25-09`)

- **SoA Dense Type Buckets & Cached Execution Order (`Engine/PluginServices/src/PluginServices.cpp`):**
  - Replace per-entity `std::map<std::string, std::shared_ptr<Payload>>` (`NativeComponents`) and per-phase `Snapshot()`/`std::sort` with **SoA dense type buckets** keyed by `NativeType`:
    - Each bucket maintains parallel contiguous arrays: `std::vector<void*> Instances`, `std::vector<SDK::EntityRef> Entities`, `std::vector<entt::entity> Handles`, partitioned prefix `size_t ActiveCount` (`[0, ActiveCount)` = `Started`, `[ActiveCount, size)` = unstarted), plus an `unordered_map<entt::entity, uint32_t>` slot map for $O(1)$ **swap-and-pop** removal.
    - Maintain a pre-sorted execution cache of buckets ordered by `(Owner, TypeId)` rebuilt **only** when `m_OrderDirty` is set (valid component attach/remove or owner admit/rollback) — guaranteeing **0 heap allocations, 0 `Snapshot()` copies, and 0 `std::sort` calls during steady-state `Frame`/`FixedControls`/`PostPhysics`/`Animation`/`Late` phases**.
    - `UpdateBatch` receives `bucket.Instances.data()` and `bucket.Entities.data()` directly (`count = ActiveCount`) with **zero intermediate copy**.
    - Refactor `PluginScene::Destroy(Entity)` away from `Snapshot()` to $O(k)$ direct removal across the entity's attached plugin type slots.
- **`StructSize`-Tiered Backwards-Compatible Batch C-ABI (`Engine/PluginSDK/include/Kite/PluginSDK.hpp` & `RuntimeHost.cpp`):**
  - Keep `SDK::Version = 1` and define explicit version-size constants:
    - `inline constexpr std::uint32_t kComponentTypeV1Size = offsetof(ComponentType, UpdateBatch);`
    - `inline constexpr std::uint32_t kRuntimeServicesV1Size = offsetof(RuntimeServices, BatchGetTransforms);`
  - Update `RegisterType` in `PluginServices.cpp` to accept `hooks->StructSize == kComponentTypeV1Size || hooks->StructSize == sizeof(ComponentType)` (reading `hooks->UpdateBatch` only when `StructSize >= sizeof(ComponentType)`), and keep `get_service` size-tiered (`<= sizeof(SDK::RuntimeServices)`).
  - Add POD Batch C-ABI endpoints:
    - `ComponentType::UpdateBatch(void* user, void* const* instances, const EntityRef* entities, uint32_t count, Phase phase, float dt)` — falls back seamlessly to per-instance `Update` over the contiguous SoA bucket when `UpdateBatch == nullptr` or `StructSize == kComponentTypeV1Size`.
    - `RuntimeServices::BatchGetTransforms(void* user, std::uint64_t owner, const EntityRef* entities, Transform* outTransforms, std::uint32_t count)`
    - `RuntimeServices::BatchSetTransforms(void* user, std::uint64_t owner, const EntityRef* entities, const Transform* transforms, std::uint32_t count)`
    - `RuntimeServices::BatchGetLinearVelocities(void* user, std::uint64_t owner, const EntityRef* entities, float* outVelocities3, std::uint32_t count)` (enabling fully batched `Plugins/Vehicle` telemetry in `FixedControls`).
    - `struct DebugLineDesc { float From[3]; float To[3]; float Color[4]; std::uint8_t DepthTest; std::uint8_t Reserved[3]; };` (with `static_assert(std::is_standard_layout_v<DebugLineDesc> && std::is_trivially_copyable_v<DebugLineDesc>)`) + `RuntimeServices::SubmitDebugLines(void* user, std::uint64_t owner, std::uint64_t sceneId, const char* channel, const DebugLineDesc* lines, std::uint32_t count)` aligned directly with M24 Wave 5 [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp) (`Channel` + `DepthTest`).
  - Hoist `std::shared_ptr<void> CodeLease` from per-line `ExtensionDebugLine` to a per-owner debug bucket (`OwnerDebugBucket`) inside `PluginScene`, eliminating per-line atomic ref-count churn and per-line `std::string Channel` heap allocations.
  - Native plugins (`Spline`, `Terrain`, `Vehicle`) maintain reusable member/static scratch buffers (`clear()` without `shrink_to_fit()`) so **both Host and Plugins achieve 0 steady-state heap allocations**.
- **Consistent Mutation Invariant:** Preserve the existing `State->CallbackDepth != 0` non-reentrant mutation guard (`SetComponent` / `RemoveComponent` return `false` during `Update` / `UpdateBatch`). Valid structural mutations outside callbacks mark `m_OrderDirty = true` safely.

---

## 5. Quantitative Exit Criteria & Verification Gates

| Wave | Gate Target | Quantitative Pass Criteria |
|---|---|---|
| **Wave 0 (`M25-A1.1`)** | `KiteReflectionAndSerializationTests` (links `Kite::Engine`) | **0 diffs** on PropertyTree & YAML round-trip across synthetic all-type fixtures + real `.kitescene`/`.kiteasset` files under `Samples/`; verified `LegacyYamlKeys` read parity, `PostDeserializeClampFn`, `UUIDMap` remap, `PrefabComposer::IsEntityRefProperty()` parity, `SceneTransactionHistory` Undo/Redo, and single `ReflectionRegistry` identity across `KiteEngine.dll`. |
| **Wave 1 (`M25-B2.4`)** | Decomposition & Runtime Smoke (`Debug` & `Release`) | `EntityInspector.cpp < 1,000` lines; `EditorLayer.cpp < 1,200` lines; every split TU `<= 1,200` lines; `check_architecture.py` `0` violations; Release `KiteEditor.exe` passes `--verify-startup`, `--verify-profiler-panel`, and `--verify-debug-draw` on **both `--rhi=dx12` and `--rhi=vulkan`**. |
| **Wave 2 (`M25-C2.2`)** | `KitePluginBatchTests` + Full Regression + Export | **0 heap allocations & 0 `std::sort` calls** per steady-state phase (verified via M24 `MemoryTelemetryRegistry` / allocation counter + `ProfilerSession` Chrome Trace/Summary JSON); **`>= 3.0x` Release speedup** at `N = 5,000` instances vs single-instance fallback; linear $O(k)$ `Destroy(Entity)`; `kComponentTypeV1Size` legacy mock plugin passes; **100% full `ctest` pass** (Debug & Release, protecting all M24 suites); **5/5 `verify_runtime_export.py` pass** (`empty`, `vehicle`, `spline`, `terrain`, `project` in Release). |

---

## 6. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Legacy `.kitescene` / `.kiteasset` uses old component name, flattened YAML key, or legacy field alias | `TypeDescriptor::LegacyAliases`, `PropertyMeta::YamlKey` / `LegacyYamlKeys`, and `ReflectedComponentCodec<T>` resolve legacy inputs cleanly and execute `PostReadFn` / `PostDeserializeClampFn` to guarantee finite valid invariants. |
| Plugin compiled against v1 `ComponentType` (`StructSize == kComponentTypeV1Size`, no `UpdateBatch`) or leaves `UpdateBatch == nullptr` | `RegisterType` accepts `kComponentTypeV1Size` and `sizeof(ComponentType)`; `PluginServices` iterates the contiguous SoA bucket (`[0, ActiveCount)`) via `Hooks.Update` with zero `Snapshot()` allocations. |
| Plugin attempts `SetComponent` or `RemoveComponent` re-entrantly inside `Update` / `UpdateBatch` | Existing `State->CallbackDepth != 0` guard rejects structural mutation cleanly (returns `false`) without invalidating SoA bucket iterators; valid external mutations set `m_OrderDirty = true`. |
| `EntityRef` property points to missing or duplicated prefab entity | `ReflectedComponentCodec<T>` uses `UUIDMap` remap when present, preserving unresolved IDs safely without crashing. |
| Tier-3 complex component requires custom serialization or custom UI drawer | `ComponentInspectorRegistry` dispatches registered `ICustomComponentInspector` before falling back to `ReflectedPropertyDrawer`; Tier-3 codecs retain custom `PropertyTree`/YAML callbacks while publishing `TypeDescriptor` metadata. |
