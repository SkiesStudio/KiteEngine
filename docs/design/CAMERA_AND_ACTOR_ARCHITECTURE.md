# Core System Architecture: Camera, Actor Framework & Script Purity

> **Document Type:** Standing Technical Specification & Target Architecture
>
> **Target Milestone:** [Milestone 17 — Core Systems Overhaul](../milestones/MILESTONE_17_CORE_SYSTEMS/PLAN.md) (`Phase 46`, Worktree `AxleEngine-m17-core`)
>
> **Status:** Proposed (documentation specification only; does not activate implementation without an explicit user-authorized release).
>
> **Related Milestones & Docs:** [Root Roadmap](../../ROADMAP.md) · [M17 Architecture](../milestones/MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md) · [Scene & ECS Guide](../guides/SCENE_AND_ECS.md) · [Native Scripting Guide](../guides/SCRIPTING.md) · [M18 Canvas2D](../milestones/MILESTONE_18_CANVAS2D/PLAN.md) · [M19 Animation](../milestones/MILESTONE_19_ANIMATION/PLAN.md) · [M21 Cooker & Prefab Variants](../milestones/MILESTONE_21_COOKER/PLAN.md) · [M22 Simulation Scale](../milestones/MILESTONE_22_SIMULATION_SCALE/PLAN.md) · [Historical Script/Canvas Draft](../archive/design/deferred/SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md)

---

## 1. Architectural Strategy & Rationale

AxleEngine is built around a **Hybrid EnTT ECS + Native C++ Scripting** foundation (`SceneData`, `Entity`, `TransformComponent`, `HierarchyComponent`, `ParallelECS`, and `SceneCommandBuffer`) with strict CMake and include layering enforced by [`scripts/check_architecture.py`](../../scripts/check_architecture.py) and [`scripts/architecture_rules.json`](../../scripts/architecture_rules.json).

Rather than cloning one commercial engine verbatim, this specification adopts a cohesive **hybrid model tailored to AxleEngine's layered ECS architecture**:

| Layer | Adopted Paradigm | Why It Fits AxleEngine |
| --- | --- | --- |
| **Actor & Gameplay Data** | **Unity ECS / `GameObject`-like `Entity` + Component model** | Preserves `entt::entity` and `SceneData` as the single entity primitive without introducing a parallel OOP `AActor`/`UObject` hierarchy that would fragment `TransformComponent`, `ParallelECS::ForEach`, and `M22` simulation scaling. |
| **Hierarchy & Prefab Composition** | **Godot Sub-Scene Tree (`HierarchyComponent` + `.axle` Prefab)** | Extends existing `HierarchyComponent` (`InheritTransform`, `InheritScale`) and upgrades `AssemblyComponent` + `AssemblySerializer` (`.axle`) directly into `PrefabInstanceComponent` so composite actors (`Player -> Mesh, Collider, SpringArm -> Camera`) compose naturally as lightweight child entities. |
| **Camera Rig, Blending & Editor UX** | **UE5 Camera Boom + Unity Cinemachine Brain + UE5 Viewport UX** | Separates lens/output settings (`CameraComponent`), physical rig mechanics (`SpringArmComponent`, `CameraFollowComponent`, `CameraShakeComponent`), runtime transition & multi-view resolution (`CameraDirector`), and UE5-style Slate Editor tooling (Frustum Gizmo, dedicated PiP Preview, child-aware Pilot Camera, `F` Focus, `Alt+Orbit`, `MMB` Pan). |

---

## 2. Current Source Baseline vs. Target Gaps

Direct inspection of `Engine/`, `Editor/`, `Runtime/`, `Tests/`, and `scripts/architecture_rules.json` establishes the exact starting baseline and concrete pitfalls M17 must resolve:

1. **Actor, Simulation & Physics Baseline:**
   - `Axle::Entity` wraps `entt::entity` with epoch safety; `SceneData::CreateEntity` attaches `IDComponent`, `TagComponent`, `TransformComponent`, and `HierarchyComponent`.
   - `SimulationDriver::AdvanceFrame` ([`SimulationDriver.cpp`](../../Engine/Scene/src/SimulationDriver.cpp#L43-L73)) executes `SimulationPhase` ([`ScenePhase.hpp`](../../Engine/Scene/include/Axle/ScenePhase.hpp#L7-L15)) in the order: `FrameScripts` (`OnUpdate`) -> `0..N` fixed ticks (`FixedControls -> Physics -> PostStepSync -> AnimationVFX`) -> `LatePresentation` (`OnLateUpdate`, audio, presentation).
   - `SceneScriptBridge` executes callbacks inside `SceneData::IterationScope`, which rejects direct structural mutations (`Entity::AddComponent`/`RemoveComponent` throw `std::logic_error`), requiring `SceneCommandBuffer`.
   - **Gaps & Pitfalls:**
     - No `EntityStateComponent` for hierarchical activation/visibility; local `Enabled`/`Visible`/`Active` flags are scattered across lights, probes, skeletal meshes, particles, audio, and canvases.
     - `PhysicsLayers.hpp` defines only 2 Jolt object layers (`NON_MOVING`, `MOVING`); there is no 32-layer mask mapping or `PhysicsScene::SphereCast`.
     - `CollisionShape3D::IsTrigger` is serialized ([`SceneSerializer.cpp`](../../Engine/Scene/src/SceneSerializer.cpp#L220)), yet `ScenePhysicsBridge::CreateBodyForEntity` never sets `mIsSensor = true` on Jolt bodies.
     - `ScenePhysicsBridge::FindEntityByBodyID` performs an O(N) scan over `RigidBody3D` and misses `CharacterControllerComponent` (`JPH::CharacterVirtual`, which uses `JPH::CharacterContactListener` rather than `PhysicsSystem::ContactListener`).
     - Calling Jolt `DeactivateBody()` only puts a body to sleep (it still collides and wakes on impact); disabling an entity requires removing its body from the simulation broadphase without losing authored settings.
     - `InputContext` ([`Input.hpp`](../../Engine/Platform/include/Axle/Input.hpp#L9-L23)) lacks `GetMouseDeltaFn`, `IsMouseButtonJustReleasedFn`, and any `InputActionMap` bridge across the static-library/DLL boundary.
     - `AssemblyComponent` ([`Components.hpp`](../../Engine/Scene/include/Axle/Components.hpp#L1259-L1267)) stores only `AssetPath`/`AssemblyUUID`/`IsUnpacked` with no per-node prefab identity anchor for `M21-00` (`M21-A0`).
2. **Scripting, Hot-Reload & Static/DLL Boundary Baseline:**
   - **ImGui Leakage:** `ScriptableEntity::OnImGuiRender()` ([`ScriptableEntity.hpp`](../../Engine/Scene/include/Axle/ScriptableEntity.hpp#L45)), `Scene::OnImGuiRender()` ([`Scene.cpp`](../../Engine/Scene/src/Scene.cpp#L405-L414)), [`EditorLayer.cpp`](../../Editor/src/EditorLayer.cpp#L3499-L3502), and `Axle_SetImGuiContext` couple gameplay scripts to Dear ImGui; `Editor/CMakeLists.txt` links `AxleScripts` against `ThirdParty/imgui` and `Axle::UI`; `scripts/architecture_rules.json` does not forbid `"imgui.h"` in `Scene`/`UI2D`/`Runtime`; and `check_architecture.py` maps `AxleScripts` to `"Editor"`.
   - **Dead `<Axle/Vehicle.hpp>` Fixtures:** `Tests/Fixtures/Assets/scripts/RacingHUD.hpp`, `CarController.hpp`, and `VehicleChaseCamera.hpp` import retired `<Axle/Vehicle.hpp>` and are suppressed by an `EXCLUDE REGEX` workaround in `Tests/CMakeLists.txt`.
   - **Reflection UB, Copy Hazards & Persistence Loss:** `ScriptFieldRegistry::CalculateOffset` invokes UB on unconstructed `char[]`; `NativeScriptComponent` holds a single raw `ScriptableEntity* Instance`; `Bind()` allocates temporary instances; `SceneSerializer.cpp` (`L236-241`) and `AssemblySerializer.cpp` (`L202-207`) discard all 6 field maps; `Scene::Copy` copies `m_UIDataContext` verbatim including live action lambdas; and `RuntimeComponentCodec.cpp` must be migrated alongside `NativeScriptComponent` across ~15 product/test files.
   - **Build Pipeline Mismatches:** `AxleScripts` is coupled to `Editor/CMakeLists.txt` (`Editor/src/Scripts/`); `ScriptCompiler` hardcodes `"Release"` and `"build"`; `RuntimeBuild.cpp` (`L220`, `L358`) hardcodes `"Scripts"`; `EditorLayer::OpenScriptsDirectory` (`L797`) hardcodes `assets/scripts`; `ContentBrowserPanel::CreateNewScript`/`CreateNewClass` calls `AssetManager::GetOrCreateMetadata` on C++ source files (which fails once scripts live outside `AssetDirectory`); `AxleRuntimeScripts` links only `Axle::SceneData Axle::Platform` while reaching into `Engine/Scene/include`; and shipping static builds in `Runtime/CMakeLists.txt` risk MSVC `/OPT:REF` stripping unreferenced static script registrars.
3. **Canvas2D & UI Baseline:**
   - `UICanvasImGuiRenderer` duplicates GPU `Canvas2D` and hardcodes 16-tick redline RPM tachometer strokes ([`UICanvasImGuiRenderer.cpp`](../../Engine/UI/src/UICanvasImGuiRenderer.cpp#L116-L142)) across **three** Editor call sites: Play overlay, Edit/2D overlay (`RectTransformGizmo`), and `UICanvasDesignerPanel` preview ([`UICanvasDesignerPanel.cpp`](../../Engine/UI/src/UICanvasDesignerPanel.cpp#L243)).
   - `UICanvasDesignerPanel.hpp` (`L48-55`) still carries 8 dead Vehicle mock fields; `UIPalettePanel.cpp` (`L80`) contains racing copy; `EditorLayer.cpp` (`L3448`) injects fake `Engine.FPS = 60`; `RuntimeLayer.cpp` hardcodes `SetupPauseMenu()` and `KeyCode::Escape -> m_IsPaused`.
   - **Real Bugs Blocking Unified GPU Canvas2D:**
     - `CanvasRenderer::Submit` ([`CanvasRenderer.cpp`](../../Engine/Renderer/src/CanvasRenderer.cpp#L117-L118,L135)) transitions `target` from `RHIResourceLayout::Undefined` to `ColorAttachment` while specifying `LoadOp::LOAD` (Vulkan 1.3 validation error / undefined content loss), rejects offscreen targets on OpenGL (`L150`), and recreates GPU vertex/index buffers every frame (`L87-88`).
     - `UIDocument::ProcessInput` ([`UIDocument.cpp`](../../Engine/UI/src/UI2D/UIDocument.cpp#L164-L187)) checks only `btn->Visible` without checking ancestor visibility (hidden panels would intercept clicks once `if (m_IsPaused)` is removed) and invokes action callbacks inline while iterating `m_NodeArena`.
     - `UIDocument::UpdateLayout` / `Canvas2D` draws from `(0, 0)` without the letterbox origin used by `UICanvasImGuiRenderer` and `UIPalettePanel::ScreenToCanvas`.
4. **Camera & Multi-View Rendering Baseline:**
   - `CameraComponent` has only 4 fields (`FOV`, `NearClip`, `FarClip`, `Primary`).
   - `PerspectiveCamera::SetWorldTransform` ([`PerspectiveCamera.cpp`](../../Engine/Renderer/src/PerspectiveCamera.cpp#L76-L91)) preserves roll inside `m_ViewMatrix` only accidentally via raw `glm::inverse(transform)`—which **breaks lighting/shadows if the camera or parent has non-unit scale**—and drops roll from `m_Rotation`.
   - `SceneExtraction::ExtractInternal` defaults to `16.0f / 9.0f` when `CameraOverride` is absent.
   - `ViewRequest` ([`ViewRequest.hpp`](../../Engine/Renderer/include/Axle/ViewRequest.hpp#L16-L48)) has no `ViewportRect`, `ViewClearMode`, `CullingMask`, `IsGameplayView`, or `ViewInstanceKey`.
   - `RenderService.cpp` (`L451-452`) requires `request.Width/Height == colorTarget` extent; `RHISceneRenderer` owns only a fixed `m_SecondaryViewContexts[4]` array (`AssetPreview`, `VFXPreview`, `AssemblyPreview`, `Thumbnail`) and `m_TransientGenerationByView[4]`.
   - No `.axlert` / runtime render-target consumer registry exists yet; `SceneRenderSettings` supports `Exposure`, `ToneMappingMode`, `BloomIntensity`, `BloomTint`, `Gamma`, `WhitePoint` (no Vignette/ColorTint shader pass).
   - `PerspectiveCameraController` currently binds `MMB` to rotation (same as `RMB`) and Editor has no Scene Undo/Redo stack yet.

**Zero-Backward-Compatibility Mandate:** M17 deletes obsolete APIs (`OnImGuiRender`, `Axle_SetImGuiContext`, `NativeScriptComponent`, `AssemblyComponent`, `UICanvasImGuiRenderer`, `<Axle/Vehicle.hpp>` fixture scripts, hardcoded `SetupPauseMenu`) cleanly rather than keeping compatibility bridges.

---

## 3. Dependency Boundaries & Module Ownership (`architecture_rules.json`)

All extensions strictly match the 6 enforced levels in [`scripts/architecture_rules.json`](../../scripts/architecture_rules.json#L38-L75):

```mermaid
flowchart TB
    L0["Level 0 — Foundation: Core (Curves/Math/UUID/Jobs) + SceneData (Pure CPU:<br/>EntityState, Layer, GameplayTag, PrefabInstance, PawnControlInput, SceneCommandBuffer)"]
    L1["Level 1 — Hardware Services: Platform (Input + InputActionMap DLL Bridge),<br/>RHI (Device/Targets), Audio (Listener/Sources), Physics (Jolt 64-Layer, SphereCast, ContactCollector)"]
    L2["Level 2 — Resources & Visuals: Asset, Project (ScriptDir/Layers/Inputs),<br/>Renderer (PerspectiveCamera, ViewRequest, RuntimeRenderTargetRegistry, CanvasRenderer),<br/>UI2D (Canvas2D, UIDocument, UIDataContext, UICanvasMapping), Animation, VFX, Plugin*"]
    L3["Level 3 — Scene & Simulation: Scene (ScriptStack/ABI v5, ScriptCompiler, HotReload,<br/>Physics/Character/Audio Bridges, SpringArm, CameraDirector, SceneExtraction, RenderService)"]
    L4["Level 4 — Plugins: Spline, Terrain, Vehicle, PluginServices (via PluginSDK)"]
    L5["Level 5 — Applications: UI (ImGui Editor Panels ONLY), Editor (Pilot/PiP/Frustum), Runtime (Zero-ImGui)"]

    L1 --> L0
    L2 --> L1
    L2 --> L0
    L3 --> L2
    L3 --> L1
    L3 --> L0
    L4 --> L3
    L5 --> L4
    L5 --> L3
```

**Critical Boundary Invariants:**
- **`SceneData` (`Level 0`) stays Graphics-free, Physics-free, Platform-free, and ImGui-free:** Only pure CPU structs (`EntityStateComponent`, `LayerComponent`, `GameplayTagComponent`, `PrefabInstanceComponent`, `PawnControlInputComponent`, `SceneCommandBuffer`) live in `Engine/SceneData`.
- **Permanent Zero-ImGui Enforcement:** `scripts/architecture_rules.json` forbids `"imgui.h"` in `Scene`, `UI2D`, and `Runtime`, and `scripts/check_architecture.py` enforces a dedicated ImGui-free link policy for `AxleScripts` and `AxleTestScripts` (no longer inheriting `Editor`'s `Axle::UI` allowance).
- **`Scene` (`Level 3`) never links `Project` (`Level 2`):** `ScriptCompiler` accepts explicit `ScriptsDirectory`, `BuildDirectory`, `EngineSourceDirectory`, and `BuildConfig` in `CompileRequest` supplied by `EditorLayer`.
- **Single Simulation Authority & Static/DLL Safety:** Both Editor Play Mode and `AxleRuntime` execute through `SimulationDriver`. Every global input/action query reachable from `AxleScripts.dll` crosses an explicit function-pointer table (`InputContext`) rather than static globals duplicated across static-library boundaries.
- **No Unsound Mutations:** Structural edits inside `OnUpdate`, `OnFixedUpdate`, `OnLateUpdate`, `OnCollision*`, or `OnTrigger*` enqueue into `SceneCommandBuffer` and flush at defined owner-thread phase boundaries.

---

## 4. Part I — Actor, Scripting & Canvas2D Framework

### 4.1. Entity Activation, Visibility & Lifecycle State (`EntityStateComponent`)

`EntityStateComponent` lives in `Engine/SceneData` and is attached by default in `SceneData::CreateEntity` / `CreateEntityWithUUID` (copied via `ComponentCodecRegistry` and propagated automatically on `SceneData::SetParent`, `SetEntityEnabled`, and `SetEntityVisible`):

- **Fields:**
  - `bool EnabledSelf = true` — Local runtime participation toggle.
  - `bool EnabledInHierarchy = true` — Cached hierarchical state (`Parent.EnabledInHierarchy && EnabledSelf`).
  - `bool VisibleSelf = true` — Local visual participation toggle.
  - `bool VisibleInHierarchy = true` — Cached hierarchical visibility (`Parent.VisibleInHierarchy && VisibleSelf`).
  - `bool HiddenInGame = false` — Renders in Editor Edit/Eject views (helpers, triggers, reference geometry) while excluded in Play Mode and `AxleRuntime`.
  - `bool EditorOnly = false` — Excluded during shipping `.axlepak` cooking (`M21`) and ignored at Runtime startup.
- **Combination Rules with Component-Local Flags:**
  - `EffectiveVisible = State.VisibleInHierarchy && Component.Visible/Enabled && !(IsGameplayView && State.HiddenInGame)`
  - `EffectiveEnabled = State.EnabledInHierarchy && Component.Enabled/Active`
- **Complete Subsystem Synchronization Contract:**
  - **`SceneExtraction` & `RHIObjectPicker`:** Apply `EffectiveVisible` across **all** extracted domains (Meshes, SkeletalMeshes, Directional/Point/Spot/Rect Lights, ReflectionProbes, PlanarReflections, VolumetricFog, DDGIProbeGrid, Skybox, ParticleEmitters, CharacterVFX) and skip non-visible entities in `RHIObjectPicker`.
  - **`ScenePhysicsBridge` (Jolt `RemoveBody`/`AddBody`, NOT `DeactivateBody`):** Transitioning `EnabledInHierarchy` to `false` removes the body from the Jolt broadphase via `PhysicsScene::SetBodyInSimulation(bodyID, false)` (`BodyInterface::RemoveBody`) so it stops colliding, stops blocking raycasts/SpringArm sweeps, and never wakes on impact while keeping its authored shape/settings intact. Transitioning back to `true` re-adds it via `AddBody(bodyID, EActivation::Activate)` synced to the entity's current world transform. Any active collision/trigger pairs involving the disabled body emit `OnCollisionExit`/`OnTriggerExit` cleanly.
  - **`SceneCharacterBridge`:** Skips disabled `CharacterControllerComponent`, `AnimatorComponent`, `ParticleEmitterComponent`, and `CharacterVFXComponent`; removes/re-adds `CharacterVirtual` inner body on `EnabledInHierarchy` flips.
  - **`SceneAudioBridge`:** Skips disabled `AudioListenerComponent` and `AudioSourceComponent`; pauses active `AudioSource` playback when `EnabledInHierarchy` becomes `false` and resumes (or triggers `PlayOnAwake` if never started) when re-enabled.
  - **`SceneScriptBridge`:** `OnCreate()` runs **once per runtime lifetime** on the first frame the entity and slot are `EnabledInHierarchy && Slot.Enabled` — **including entities and prefab instances spawned dynamically after `OnRuntimeStart()`** (via `SceneCommandBuffer` flush or runtime `CreateEntity`/`InstantiateAssembly`), never assuming all scripts exist at startup; `OnEnable()` / `OnDisable()` fire on every active-state transition; `OnDestroy()` runs once on entity destruction, runtime stop, or hot-reload teardown (only if `OnCreate()` ran).
  - **`UICanvasComponent` & `Scene::UpdateExtensions`:** Skip entities with `!EffectiveVisible` for Canvas rendering/input and skip `!EnabledInHierarchy` in extension updates where supported.

### 4.2. Identity, 32-Layer Bitmasks & Multi-Tags (`LayerComponent` & `GameplayTagComponent`)

- **`TagComponent`:** Remains the canonical human-readable Outliner/Inspector display name.
- **`LayerComponent` (`Engine/SceneData`):**
  - `uint8_t LayerIndex = 0` (`0..31`; default names in `ProjectConfig::LayerNames`: `0: Default`, `1: Player`, `2: Environment`, `3: Trigger`, `4: Water`, `5: UI3D`, `6: IgnoreRaycast`, `7..31: UserLayer`).
  - Helper `uint32_t GetLayerBit() const { return 1u << (LayerIndex & 31u); }`.
  - **Jolt Physics Mapping (`Engine/Physics/PhysicsLayers.hpp`):** Expand from 2 to **64 `JPH::ObjectLayer` values** encoding `(isMoving ? 32 : 0) | (layerIndex & 31)` mapped onto the 2 `BroadPhaseLayer`s (`NON_MOVING`, `MOVING`). Pair filtering consults a symmetric 32×32 `LayerCollisionMatrix` (`std::array<uint32_t, 32>`, default `0xFFFFFFFFu`, configurable in `ProjectConfig`). `PhysicsScene::CastRay` and `PhysicsScene::SphereCast` accept `uint32_t layerMask = 0xFFFFFFFFu` plus optional `bool ignoreTriggers = true` and `BodyID ignoreBody = {}`.
  - Also consumed by `CameraComponent::CullingMask`, `SpringArmComponent::CollisionMask`, and picking filters.
- **`GameplayTagComponent` (`Engine/SceneData`):**
  - Stores a sorted, deduplicated `std::vector<std::string>` (`"Player"`, `"Interactable"`, `"Enemy.Boss"`).
  - `SceneData` / `Entity` query helpers: `FindEntitiesByGameplayTag(tag)`, `FindEntitiesInLayer(mask)`, `Entity::HasGameplayTag(tag)`, `AddGameplayTag(tag)`, `RemoveGameplayTag(tag)`.

### 4.3. Zero-UB Reflection, Copy-Safe `ScriptStackComponent`, Persistence & Isolated Project `Scripts/` Pipeline

1. **UB-Free Typed Field Reflection (`ScriptFieldAccessor`):**
   - Replace `ScriptFieldRegistry::CalculateOffset` (`char[]` UB) with C++20 pointer-to-member `ReadFn`/`WriteFn` thunks operating on typed `ScriptFieldValue` (`std::variant<float, int32_t, bool, glm::vec3, std::string, UUID>`) plus static `DefaultValue` captured once at registration—eliminating temporary `Factory()` heap allocations during `Bind()`.
2. **Copy-Safe `ScriptStackComponent` & Deterministic Execution (Replaces `NativeScriptComponent`):**
   - Delete `NativeScriptComponent` cleanly across Engine, `RuntimeComponentCodec.cpp`, Editor, Runtime (`VerifySimulationContract`), and Tests.
   - `ScriptStackComponent` owns `std::vector<ScriptSlot>`, where each `ScriptSlot` contains:
     - `UUID SlotID` (stable across save/reload/hot-reload)
     - `std::string ScriptName`
     - `bool Enabled = true`
     - `int32_t ExecutionOrder = 0`
     - Typed field override maps (`Float`, `Int`, `Bool`, `Vec3`, `String`, `EntityRef`)
     - Move-only RAII `ScriptRuntimeHandle` storing `(ScriptableEntity* Instance, void(*Destroyer)(ScriptableEntity*), uint64_t ModuleGeneration, bool Created, bool Active)`. Copying `ScriptStackComponent` (via `RuntimeComponentCodec` / `Scene::Copy` / `DuplicateEntity`) copies authored slot data cleanly with an empty `ScriptRuntimeHandle`.
   - **Deterministic Ordering & Late-Spawn Initialization:** Scripts execute deterministically sorted by `(ExecutionOrder, EntityUUID, SlotID)`. Any `ScriptSlot` spawned or added dynamically while `Scene::IsRuntimeActive()` is true is initialized (`OnCreate()` -> `OnEnable()`) on the next `SceneScriptBridge` simulation boundary before its first `OnUpdate`/`OnFixedUpdate`.
   - **Core `ScriptableEntity` Ergonomics & Deferred Prefab Spawning:** Expose clean gameplay accessors directly on `ScriptableEntity` (`GetScene()`, `GetCommandBuffer()`, `GetPhysicsScene()`, `GetScript<T>()`, `TryGetScript<T>()`, `DestroySelf()`, `FindEntityByUUID/Tag/GameplayTag`) and add `SceneCommandBuffer::InstantiatePrefab(assetPath, spawnPos, spawnRot, onCreated)` so scripts running inside `SceneData::IterationScope` can spawn prefabs (with automatic Jolt physics body creation and late-spawn `OnCreate`/`OnEnable`) and destroy entities safely without direct structural mutation errors.
3. **Full Persistence & EntityRef UUID Remapping:**
   - Serialize/deserialize `SlotID`, `ScriptName`, `Enabled`, `ExecutionOrder`, and all 6 field maps in both `SceneSerializer` and `AssemblySerializer`.
   - Remap `EntityRef` UUIDs during `AssemblySerializer::Deserialize`, `Scene::DuplicateEntity`, and `Scene::Copy` (via `ComponentCopyContext::EntityMap`).
   - Preserve `(EntityUUID, SlotID)` field state across hot-reload (`OnPreScriptReload` syncs live fields back to slot maps before teardown).
4. **Hot-Reload Teardown Barrier (Zero Dangling DLL Code Pointers):**
   - Before `FreeLibrary(m_ModuleHandle)`:
     1. Join all `JobSystem` tasks and verify `CanMutate()` on every registered `Scene`.
     2. For every registered `Scene`: sync live fields, call `OnDisable()` (if active) and `OnDestroy()`, destroy every `ScriptRuntimeHandle` using its DLL destroyer, unregister every dynamic script UI action (`UIDataContext::ClearDynamicOwnerActions` / `UnregisterActionsByOwner`), and clear `SceneCommandBuffer`.
     3. Clear dynamic entries in `ScriptRegistry` (including `ScriptFieldAccessor` thunks).
     4. Call `Axle_ShutdownScripts()` and `FreeLibrary`.
   - `Scene::Copy` calls `UIDataContext::CopyValuesOnly()` and **never** copies `m_Actions` lambdas between scenes.
5. **Isolated Per-Project `Scripts/` Pipeline & Shipping Parity:**
   - Add `ProjectConfig::ScriptDirectory = "Scripts"` (validated within project root, persisted in `.axleproj`).
   - **Editor Build (`ScriptCompiler`):** Decouple project scripts from `Editor/CMakeLists.txt` and Engine's `build/` tree. `EditorLayer` passes `ScriptsDirectory`, `BuildDirectory` (`<ProjectRoot>/Intermediate/Scripts`), `EngineSourceDirectory`, `CMakeExecutable`, and host `BuildConfig` (from `RuntimeBuildConfig.hpp`) in `CompileRequest`. `ScriptCompiler` generates a minimal isolated project `CMakeLists.txt` + `AutoScripts.inc` scanning `<ProjectRoot>/<ScriptDirectory>/**/*.{hpp,cpp}` on every `Compile (F9)`, compiling `<ProjectRoot>/Intermediate/Scripts/bin/<Config>/AxleScripts.dll` linked strictly against the ImGui-free Gameplay SDK (`Core`, `Platform`, `SceneData`, `Scene`, `Physics`, `Audio`, `UI2D`, `Renderer`).
   - **Shipping Static Build (`RuntimeBuild.cpp` & `Runtime/CMakeLists.txt`):** Read `config.ScriptDirectory` instead of hardcoded `"Scripts"`; generate explicit script registration calls inside `InitializeCompiledScripts()` so MSVC `/OPT:REF` never strips static script registrars; align or retire the mismatched `AxleRuntimeScripts` target so Editor DLL and Shipping Static expose the exact same Gameplay SDK.
   - **Project Switch Isolation (`ScriptHotReloadManager`):** Switching or creating a project in Editor (`Open Project` / `New Project`) executes the full pre-`FreeLibrary` teardown barrier for the outgoing project's DLL, rebinds `m_SourceDllPath` strictly to `<NewProjectRoot>/Intermediate/Scripts/bin/<Config>/AxleScripts.dll` (removing legacy global `build/Editor/.../AxleScripts.dll` fallback for project workspaces), and enters a clean uncompiled state if the new project has not been built yet—never silently loading another project's DLL.
   - **Editor Ergonomics Cleanup:** Route `ContentBrowserPanel::CreateNewScript`/`CreateNewClass` and `EditorLayer::OpenScriptsDirectory` to `<ProjectRoot>/<ScriptDirectory>`, stop calling `AssetManager::GetOrCreateMetadata` on C++ script files (preserving `GetOrCreateMetadata` for native assets inside `assets/`), and resolve dropped `.hpp` script class names via registered `ScriptRegistry` metadata / header `AXLE_REGISTER_SCRIPT(...)` parsing instead of `p.stem()`.

### 4.4. Physics Contact/Trigger Queue, DLL-Bridged Input Actions, Possession & Prefab Identity

1. **Thread-Safe Physics Contact & Trigger Dispatch (`SimulationPhase::PostStepSync`):**
   - Wire `CollisionShape3D::IsTrigger` into `Box/Sphere/Cylinder/Cone/PlaneBodyProps::IsSensor` -> `JPH::BodyCreationSettings::mIsSensor`.
   - Store `entt::entity` (and epoch/UUID lookup) in Jolt `Body::SetUserData` + an O(1) `BodyID -> entt::entity` table covering both `RigidBody3D` and `CharacterControllerComponent` inner bodies.
   - `PhysicsContactCollector` implements `JPH::ContactListener` (for rigid/static/sensor bodies) and receives events from `CharacterController`'s `JPH::CharacterContactListener` (for `JPH::CharacterVirtual`), pushing lightweight POD contact records into a mutex/lock-free queue without ever locking `BodyInterface` on Jolt worker threads.
   - During `SimulationPhase::PostStepSync` on the main thread, `ScenePhysicsBridge` drains the queue, reconciles the active pair table (including synthetic `Exit` events for bodies removed/disabled/destroyed mid-contact), sorts events deterministically by `(EntityUUID_A, EntityUUID_B, EventType)`, and dispatches to every active script slot:
     - `OnCollisionEnter(const CollisionInfo&)` / `OnCollisionStay(...)` / `OnCollisionExit(...)` (`OtherEntity`, `ContactPoint`, `Normal`, `Impulse`)
     - `OnTriggerEnter(Entity other)` / `OnTriggerStay(Entity other)` / `OnTriggerExit(Entity other)`
   - Structural mutations enqueued into `SceneCommandBuffer` during `PostStepSync` flush immediately at the end of `PostStepSync` (before `AnimationVFX`).
2. **DLL-Bridged Gameplay Input Actions (`InputActionMap`) & Cursor Lock Safety:**
   - Extend `Engine/Platform` `InputContext` ([`Input.hpp`](../../Engine/Platform/include/Axle/Input.hpp#L9-L23)) and `SimulationInputSnapshot` ([`SimulationInput.hpp`](../../Engine/Scene/include/Axle/SimulationInput.hpp#L11-L46)) with:
     - `GetMouseDeltaFn` (frame/tick accumulated delta honoring `CursorMode::Locked`; **suppresses/resets delta on the transition frame** when entering or leaving `CursorMode::Locked` to eliminate GLFW Windows first-frame cursor-warp spikes)
     - `IsMouseButtonJustReleasedFn`
     - `InputActionMap` query callbacks (`IsActionPressedFn`, `IsActionJustPressedFn`, `IsActionJustReleasedFn`, `GetAxis1DFn`, `GetAxis2DFn`) bridged across `Axle_SetInputContext` so `AxleScripts.dll` and Host share a single authoritative state (designed with an extensible binding union ready for future post-M17 Gamepad sources).
   - Named Actions (`"Jump"`, `"Fire"`, `"Interact"`) and 1D/2D Axes (`"Move"`, `"Look"`) with keyboard/mouse bindings and deadzones, persisted additively in `.axleproj` (`InputBindings:`).
   - **Focus Arbitration & Cursor Recovery:** Gameplay actions are suppressed automatically whenever either Canvas2D UI consumes pointer/keyboard focus (`M17-03` / `M18`) OR (in Editor Play Mode) the Scene Viewport does not have focus / ImGui owns text input. In Editor Play Mode, pressing Eject (`F2`), stopping Play, or losing viewport focus automatically restores `CursorMode::Normal` and clears pending mouse deltas.
3. **Controller / Possession Contract (`PlayerControllerComponent` + `PawnControlInputComponent`):**
   - Pure-data `PawnControlInputComponent` in `Engine/SceneData` holds `glm::vec2 MoveAxis`, `glm::vec2 LookDelta`, `glm::vec3 ControlEulerDeg`, `bool JumpRequested`, `bool SprintHeld`, and `uint32_t ActionMask`.
   - `PlayerControllerComponent` (`UUID PossessedPawnUUID`, `bool AutoPossessOnStart`, `int32_t PlayerIndex`) resolves its target pawn dynamically via `Possess(Entity)` / `Unpossess()`, writes `PawnControlInputComponent` during `SimulationPhase::FixedControls`, and notifies `CameraDirector` of the possessed pawn's preferred camera/target.
   - `CharacterControllerComponent`, user scripts, and optional plugins (such as `Plugins/Vehicle` via `PluginSDK`) read `PawnControlInputComponent` cleanly without any `Scene -> Plugin` dependency.
4. **Prefab Identity Anchor (`PrefabInstanceComponent`, Replacing `AssemblyComponent`):**
   - Replace `AssemblyComponent` cleanly with `PrefabInstanceComponent` in `Engine/SceneData`:
     - `std::string SourceAssetPath`
     - `UUID SourceUUID` (embedded UUID of the `.axle` prefab asset)
     - `UUID InstanceNodeUUID` (stable node identity inside the source prefab)
     - `bool IsRoot = false`
   - Populated on every entity spawned by `AssemblySerializer::Deserialize`, preserved across `Scene::Copy` and `DuplicateEntity`, and ready for `M21-00` (`M21-A0`) nested prefab variant overrides, revert-to-base, and scene authoring Undo/Redo.
5. **Owner-Scoped Gameplay Event Seam (`SceneEventBus`):**
   - Lightweight typed event bus owned by `Scene` (pure POD/value payload structs in `Engine/SceneData`), with subscriptions keyed by owner `SlotID` (auto-unregistered on `OnDestroy` and pre-`FreeLibrary` reload, never copied across `Scene::Copy`).
   - Enables `M19` Animation notify markers and `M20` VFX triggers to deliver deterministic gameplay events into `ScriptStackComponent` without breaking `AXLE_SCRIPT_ABI_VERSION = 5`.

### 4.5. ScriptableEntity Purity & Unified GPU Canvas2D Bridge

- **Total ImGui & Legacy Vehicle Fixture Purge (`M17-A1`):**
  - Delete `ScriptableEntity::OnImGuiRender()`, `Scene::OnImGuiRender()`, Editor Play ImGui script dispatch, `Axle_SetImGuiContext`, and `ScriptHotReloadManager::SyncImGuiContext`.
  - Bump `AXLE_SCRIPT_ABI_VERSION` (`4 -> 5`); update `Test_ProjectScriptBoundary` to assert `Axle_SetImGuiContext` is absent and no Dear ImGui symbols are imported/exported.
  - Delete retired `<Axle/Vehicle.hpp>` fixture scripts (`RacingHUD.hpp`, `CarController.hpp`, `VehicleChaseCamera.hpp`), drop the `EXCLUDE REGEX` workaround in `Tests/CMakeLists.txt`, and migrate affected legacy test fixtures onto plugin-agnostic fixtures (leaving `Plugins/Vehicle/` completely untouched).
- **Unified GPU `Canvas2D` Across Editor Play, Editor Edit/2D, Designer Preview & Runtime (`M17-A2`):**
  - Delete `UICanvasImGuiRenderer` and migrate **all three** Editor call sites (`EditorLayer` Play overlay, `EditorLayer` Edit/2D overlay with `RectTransformGizmo`, and `UICanvasDesignerPanel` Live Preview via an offscreen `RHITexture` / GL `Framebuffer` target) onto `Canvas2D` / `CanvasRenderer`.
  - Extract shared `UICanvasMapping` into `Engine/UI/include/Axle/UI/` so `Canvas2D`, `UIDocument::ProcessInput`, `RectTransformGizmo`, and `UICanvasDesignerPanel` share one identical letterbox/DPI coordinate transform.
  - Fix `CanvasRenderer::Submit` on **D3D12/Vulkan** (explicit `initialLayout` matching the scene target's post-render `ShaderResource` state instead of `Undefined` with `LoadOp::LOAD`, plus reusable per-frame vertex/index buffers) and on **OpenGL 4.5** (accept `Framebuffer*` target for Viewport & Designer preview FBOs).
  - Remove the 8 dead Vehicle mock fields in `UICanvasDesignerPanel.hpp` and add an **Auto-Detected Binding Inspector** populating live controls from `UIDocument::GetBindings()`.
  - Remove racing copy from `UIPalettePanel.cpp`; add opt-in generic gauge styling (`ShowTicks = false`, `TickCount = 16`, `ThresholdValue = 1.0f`, `ThresholdColor`) on `UIRadialGaugeNode` + `Canvas2D` HLSL/GLSL shaders.
  - Remove fake `Engine.FPS = 60` in `EditorLayer.cpp`, remove hardcoded `SetupPauseMenu()` and hardcoded `KeyCode::Escape -> m_IsPaused` in `RuntimeLayer.cpp`, and remove `UIDocument::CheckAndHotReload()` polling inside shipping `RuntimeLayer::RenderUI()`.
  - **Scene Runtime Control Contract (`SceneRuntimeControl`):** Expose a clean, deferred host-handled request queue on `Scene` (and forwarded helpers on `ScriptableEntity`) so gameplay scripts and Canvas2D UI actions work identically in Editor Play Mode and Shipping `AxleRuntime`:
    - `RequestPause(bool paused)` / `IsPaused()` — drives `SimulationDriver::SetPaused(...)` cleanly at frame boundary.
    - `SetTimeScale(float scale)` / `GetTimeScale()` — drives `SimulationClock::SetSpeed(...)` (clamped `>= 0.0f`) for slow-motion / hit-stop.
    - `RequestQuit()` — closes the application in `AxleRuntime`; cleanly stops Play Mode and returns to Edit Mode in `AxleEditor` (never closing the Editor window).
    - `RequestSceneLoad(std::string_view scenePathOrUUID)` — deferred single-scene transition/reload drained at end-of-frame outside `SimulationDriver::AdvanceFrame` (never tearing down `Scene` mid-script).
- **Two-Way Gameplay Script <-> Canvas2D UI Bridge:**
  - Fix `UIDocument::ProcessInput` to check full ancestor visibility (`IsEffectivelyVisible()`) and defer action invocation until after hit-test iteration completes; run `ProcessInput` in both Editor Play Mode and unpaused `AxleRuntime`, returning pointer/keyboard consumption state to `InputActionMap`.
  - Add owner-scoped `UIDataContext::RegisterAction(UUID owner, std::string_view actionName, std::function<void()> cb)` and `UnregisterActionsByOwner(UUID owner)`.
  - Provide `ScriptableEntity::SetUI(key, value)` (writing to `Scene::GetUIDataContext()` without heap allocations for scalar types) and `ScriptableEntity::RegisterUIAction(actionName, handler)` (scoped to the slot's `SlotID` and automatically unregistered on `OnDestroy()` and pre-reload).
  - Replace the legacy un-namespaced per-frame `NativeScriptComponent` field dump in `EditorLayer`/`RuntimeLayer` with explicit `SetUI()` publishing (plus optional opt-in `ScriptName.FieldName` reflection keys so multi-script entities never collide).
- **Boundary with `M18 Canvas2D`:** M17 closes the clean GPU rendering path, coordinate unification, safe hit-testing, and scene-scoped script bridge; `M18` immediately builds visual Canvas authoring transactions, drag/drop handles, undo/redo, responsive layout/scroll/keyboard nav, and font/image packaging cleanly atop M17.

---

## 5. Part II — Complete 3-Layer Camera System

### 5.1. Runtime Frame & Rendering Dataflow (Aligned with `SimulationDriver`)

```mermaid
flowchart LR
    FS["1. SimulationPhase::FrameScripts<br/>CmdBuffer Flush -> ScriptStack::OnUpdate"] --> FC["2. SimulationPhase::FixedControls (0..N ticks)<br/>CmdBuffer Flush -> InputActionMap -> PlayerController<br/>-> ScriptStack::OnFixedUpdate -> CharacterController"]
    FC --> PH["3. SimulationPhase::Physics<br/>Jolt Step + Contact/Character Contact Collector"]
    PH --> PS["4. SimulationPhase::PostStepSync<br/>Body Sync -> World Transforms -> Deterministic<br/>OnCollision*/OnTrigger* -> CmdBuffer Flush"]
    PS --> AV["5. SimulationPhase::AnimationVFX<br/>Animator & Particles (EnabledInHierarchy)"]
    AV --> LP["6. SimulationPhase::LatePresentation<br/>ScriptStack::OnLateUpdate -> SpringArm SphereCast<br/>-> CameraFollow -> CameraShake -> World Transforms"]
    LP --> CD["7. CameraDirector::Evaluate<br/>Priority Sort + Slerp/FOV/Matrix Blend + CameraCut"]
    CD --> RN["RenderService::RenderView<br/>Main + Secondary ViewportRect / RuntimeRenderTarget"]
    CD --> AU["SceneAudioBridge<br/>Active Camera Fallback Pose"]
```

### 5.2. Layer 1 — `CameraComponent`, Precision Math & Multi-View Renderer Plumbing

Replace the 4-field `CameraComponent` ([`Components.hpp`](../../Engine/Scene/include/Axle/Components.hpp#L1157-L1166)) with a complete camera schema:

| Field | Type & Default | Responsibility |
| --- | --- | --- |
| `Projection` | `CameraProjectionType::Perspective` (`Perspective` / `Orthographic`) | Reuses `PerspectiveCamera`'s existing projection enum (`SetPerspective` vs `SetOrthographic`). |
| `FOV` | `float = 45.0f` | Vertical field of view in degrees (Perspective mode). |
| `OrthoSize` | `float = 10.0f` | Vertical world-space span matching `PerspectiveCamera::SetOrthographic`. |
| `NearClip` / `FarClip` | `0.1f` / `1000.0f` | Frustum near/far planes with validated finite bounds. |
| `AspectMode` | `CameraAspectMode::MatchViewport` / `FixedAspect` (`float FixedAspectRatio = 16.0f / 9.0f`) | Replaces hardcoded `16:9` fallbacks in `SceneExtraction`. |
| `Primary` / `Priority` | `bool Primary = false`, `int32_t Priority = 0` | Resolves active main camera among `EnabledInHierarchy` cameras (`Primary` acts as tie-breaker / baseline boost; deterministic final tie-break by `IDComponent::ID`). |
| `CullingMask` | `uint32_t = 0xFFFFFFFFu` | Filters extracted meshes, lights, skins, and particles against `LayerComponent::GetLayerBit()`. |
| `ViewportRect` | `glm::vec4 = { 0.0f, 0.0f, 1.0f, 1.0f }` | Normalized screen sub-rect (`x, y, w, h`) for split-screen or overlay cameras. |
| `ClearMode` | `ViewClearMode::ClearColorAndDepth` (`ClearColorAndDepth`, `ClearDepthOnly`, `DontClear`) | Controls how stacked/overlay cameras compose over earlier views. |
| `TargetTextureId` | `std::string` (optional `.axlert` / logical RT key) | Directs rendering to a managed offscreen target registered in `RuntimeRenderTargetRegistry` (width/height/format authored or defaulted). |
| `BlendTime` / `BlendCurve` | `float = 0.0f`, `CameraBlendCurve::SmoothStep` | Default transition duration when this camera becomes active via `CameraDirector`. |
| `OverridePostProcess` | `bool = false` + `CameraPostProcessOverrides` | Overrides **existing** `SceneRenderSettings` fields (`Exposure`, `ToneMappingMode`, `EnableBloom`, `BloomIntensity`, `BloomTint`, `Gamma`, `WhitePoint`) atop Project/Scene settings. |

**Required Renderer & Math Plumbing (`M17-D1a`):**
- **Scale-Safe, Roll-Preserving `PerspectiveCamera::SetWorldTransform`:** Orthonormalize the local basis `(Right, Up, -Forward)` to strip any entity/parent scale before building `m_ViewMatrix`, store `glm::quat m_Orientation`, and extract full `(Pitch, Yaw, Roll)` in `Y * X * Z` order so `GetRotation()` and `SetWorldTransform()` round-trip faithfully.
- **`SceneExtractionOptions`:** Add `float FallbackAspectRatio`, `uint32_t CullingMask = 0xFFFFFFFFu`, and `bool IsGameplayView = false`.
- **Multi-View `ViewRequest` & `RenderService` / `RHISceneRenderer` / OpenGL Support:**
  - Extend `RenderViewKind` with `CameraPiP` and `SecondaryCamera` (so PiP never collides with `AssetPreviewPanel` or `MaterialGraphStudioPanel`).
  - Add `ViewportRect`, `ClearMode`, `CullingMask`, `IsGameplayView`, and `ViewInstanceKey` to `ViewRequest`.
  - Allow `RenderService` + `RHISceneRenderer` + OpenGL `SceneRenderer` to render sub-rects (`ViewportRect` -> pixel viewport/scissor + `LoadOp::LOAD` when `ClearMode != ClearColorAndDepth`) and allocate isolated `ViewContext` / `RHIViewTargets` per `ViewInstanceKey` (or disable temporal history on secondary/PiP views so they never corrupt Main view TAA/SSR/Froxel history).
- **`RuntimeRenderTargetRegistry`:** Device-epoch-safe registry mapping `TargetTextureId` -> managed offscreen target (`RHITexture` color + depth on D3D12/Vulkan; `Framebuffer` color texture on OpenGL) with explicit descriptor metadata (fixed resolution default `512×512` or viewport-relative scale, color format `RGBA8`/`RGBA16F`), automatic reclamation/reallocation on `DeviceEpoch` reset, scene unload, or zero-owner retirement, and wired into both `MaterialTextureCache` (3D displays/mirrors) and `CanvasRenderer` / `UIImageNode` (2D minimaps/HUD feeds).
  - **Strict Pass Ordering & Cycle Guard:** All enabled cameras rendering to a `TargetTextureId` execute **before** the Main camera and `Canvas2D` overlay pass so 3D screens and 2D minimaps sample same-frame finalized textures (with valid `ShaderResource` layout on Vulkan, zero `Undefined`-layout reads). A camera rendering to `TargetTextureId` automatically skips sampling that same RT during its own pass.

### 5.3. Layer 2 — Camera Rig & `CameraDirector` Blend Manager (`M17-D1b`)

1. **`SpringArmComponent` (Engine-Native Camera Boom):**
   - Attached to a pivot entity (`TransformComponent`), driving its child socket offset before final world-transform propagation.
   - **Parameters:** `TargetLength` (`3.5f`), `SocketOffset` (`glm::vec3`), `TargetOffset` (`glm::vec3`), `ProbeRadius` (`0.2f`), `DoCollisionTest` (`true`), `CollisionMask` (`uint32_t = 0xFFFFFFFFu`), `UseControlRotation` (`true`), `EnablePositionLag`, `PositionLagSpeed`, `EnableRotationLag`, `RotationLagSpeed`.
   - **Evaluation (`SimulationPhase::LatePresentation`):** Uses `PhysicsScene::SphereCast(pivotWorld, desiredTipWorld, ProbeRadius, CollisionMask, ignoreTriggers=true, ignoreOwnerBody)` to compute runtime `EffectiveLength` without mutating authored `TargetLength`. Handles `dt == 0` (Paused/Eject) safely without division by zero or `NaN`.
2. **`CameraFollowComponent` & `CameraShakeComponent`:**
   - Lightweight target tracking (`FollowTarget` UUID, damping speeds, optional `LookAtTarget` UUID with deadzone; UUIDs remapped on `Copy`/`DuplicateEntity`/`AssemblySerializer`) and additive trauma-driven camera shake (`Trauma`, `DecayRate`, `MaxAngleDeg`, `MaxOffsetMeters`) applied post-rig without triggering TAA `CameraCut`.
3. **`CameraDirector` (Per-Scene Active Camera & Blend State):**
   - Evaluates all `EnabledInHierarchy` `CameraComponent` entities targeting the main view (empty `TargetTextureId`, default full or primary `ViewportRect`).
   - **Priority & Transition:** When the active winning camera changes `FromCam -> ToCam`:
     - If `BlendDuration <= 0.0f` (or first frame): snaps immediately and raises `ViewRequest::CameraCut = true` so TAA / SSR / DDGI temporal history resets cleanly.
     - If `BlendDuration > 0.0f`: evaluates `CameraBlendCurve` (`Linear`, `SmoothStep`, `CubicEaseInOut`) interpolating world position, `glm::slerp` orientation, `FOV`, and `OrthoSize`, submitting `ViewRequest::CameraCut = false`. When blending **Perspective ↔ Orthographic**, interpolates `ProjectionMatrix` and `ProjectionMatrixZO` directly via `SetCustomProjection` (with optional instant-cut toggle) so transitions never pop.
   - **Multi-View Dispatch & Host Cutover:** Collects secondary enabled cameras owning a `TargetTextureId` (rendered **first**, before Main) and custom `ViewportRect` overlays (rendered **after** Main in ascending `(Priority, EntityUUID)` order), dispatching ordered `ViewRequest` passes through `RenderService`. Both **`RuntimeLayer::OnUpdate`** and **`EditorLayer` Play Mode** migrate off manual `Scene::GetPrimaryCameraEntity()` setup onto `CameraDirector` so Editor Play and Shipping Runtime resolve identical cameras, blends, post-process overrides, and secondary views.
   - **Audio Sync:** `SceneAudioBridge` uses the active `CameraDirector` blended pose as the `AudioListener` fallback whenever no enabled `AudioListenerComponent` overrides it.

### 5.4. Layer 3 — UE5-Style Editor Camera Authoring UX (`M17-D2`)

```mermaid
stateDiagram-v2
    [*] --> EditFreeFly: Scene Opened (Edit Mode)
    EditFreeFly --> PilotCamera: Click "Pilot Camera" on Selected Camera
    PilotCamera --> EditFreeFly: Eject Pilot (Writes World->Local pose to Entity Transform)
    EditFreeFly --> EditPiP: Select Camera Entity in Outliner
    EditPiP --> EditFreeFly: Deselect Camera Entity
    EditFreeFly --> PlayGameCam: Enter Play Mode [F5]
    PlayGameCam --> PlayEjectedFly: Eject Free-Fly [F2]
    PlayEjectedFly --> PlayGameCam: Re-possess Game View [F2]
    PlayGameCam --> EditFreeFly: Stop Play [Esc / Stop]
```

Integrate directly into [`EditorLayer`](../../Editor/src/EditorLayer.cpp) and [`PerspectiveCameraController`](../../Engine/Renderer/include/Axle/PerspectiveCameraController.hpp):

1. **Camera Frustum Wireframe & Viewport Icon:**
   - Emit crisp wireframe frustum bounds (Perspective pyramid or Orthographic box reflecting `FOV` / `OrthoSize`, `NearClip` preview scale, and resolved aspect) via `ViewRequest::ExtraDebugLines` plus a billboarded vector Camera icon for all scene cameras except the currently active/piloted camera.
   - Highlight selected camera frustum in `EditorTheme::AccentBlue` (Primary) or muted slate (Secondary).
2. **Picture-in-Picture (PiP) Camera Preview Inset:**
   - When an entity with `CameraComponent` is selected in Edit Mode (and not piloted), render a collapsible bottom-right PiP preview card in the `Scene` Viewport via `RenderService::RenderView` using dedicated **`RenderViewKind::CameraPiP`** and a PiP-owned `RHIViewTargets` / GL `Framebuffer` (zero interference with `AssetPreviewPanel` or Main temporal history).
3. **Child-Aware Pilot Selected Camera ("Look Through Camera"):**
   - Toggle button in Inspector header (`CameraComponent`) and Scene Viewport HUD (`Pilot <Name>` banner + Eject button).
   - While piloting, WASD/QE + RMB navigation updates the piloted entity's `TransformComponent` using **parent-local conversion** (`localMat = glm::inverse(parentWorld) * desiredWorld` whenever `Parent != entt::null`) and marks the scene dirty for Save. *(Note: Scene-level Undo/Redo is scheduled in `M21-00` / `M21-A0` alongside Prefab Variants and remains outside M17 scope.)*
4. **Viewport Navigation Ergonomics (`PerspectiveCameraController`):**
   - **Frame Selected (`F`):** Computes world-space bounds of the selected entity subtree and smoothly frames camera distance along the current view direction (respecting `ImGuizmo` and text-input capture).
   - **`Alt + LMB` Orbit:** Smoothly orbits editor camera around the selected entity pivot (or last focus point).
   - **`MMB` Pan:** Separates middle-mouse drag into viewport panning (fixing current MMB-as-look duplication with RMB).
   - **RMB + Mouse-Wheel Fly Speed:** Adjusts `m_TranslationSpeed` (`0.5`..`100.0 m/s`) and displays the live speed readout in the top-right Viewport HUD pill.

---

## 6. Verification & Compatibility Contract

Any implementation of this specification must satisfy:
- **Permanent Architecture Enforcement:** `python scripts/check_architecture.py` passes with `"imgui.h"` forbidden in `Scene`, `UI2D`, and `Runtime`, and `AxleScripts`/`AxleTestScripts` forbidden from linking `Axle::UI`.
- **Serialization, Codec & Clone Fidelity:** `.axlescene` and `.axle` round-trips, `RuntimeComponentCodec`, `Scene::Copy` (Play/Stop clone without action-lambda leakage), and `DuplicateEntity` remap `FollowTarget`, `LookAtTarget`, `PossessedPawnUUID`, `PrefabInstanceComponent`, and per-slot `ScriptSlot` `EntityRef` fields without dangling UUIDs.
- **Hot-Reload & DLL Boundary Safety:** Repeated compile + reload cycles preserve `(EntityUUID, SlotID)` fields, execute zero dangling thunks/callbacks after `FreeLibrary`, and deliver identical `InputActionMap` queries across `AxleScripts.dll` and static shipping `AxleRuntime`.
- **Multi-Backend Render & Capture Parity:** Unified GPU `Canvas2D` (Play, Edit/2D, Designer Preview, Runtime), `CameraDirector` blends, `ViewportRect`, `RuntimeRenderTargetRegistry` consumers, PiP (`CameraPiP`), and Frustum gizmos run cleanly on **Direct3D 12**, **Vulkan 1.3 (0 validation errors)**, and **OpenGL 4.5** compatibility paths.
- **Test Coverage:** Deterministic CPU unit/persistence/ABI/physics-event/camera tests + native GPU view parity & Editor `--capture-plan` visual captures executed under the mandatory 120s inactivity watchdog (`scripts/run_with_watchdog.py`).
