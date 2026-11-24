# Core System Architecture: Camera, Actor Framework & Script Purity

> **Document Type:** Standing Technical Specification & Target Design Proposal
>
> **Target Milestone:** [Milestone 17 — Core Systems Overhaul](../milestones/MILESTONE_17_CORE_SYSTEMS/PLAN.md) (`Phase 46`, Worktree `AxleEngine-m17-core`)
>
> **Status:** Proposed (documentation specification only; does not activate implementation without an explicit user-authorized release).
>
> **Related Milestones & Docs:** [Root Roadmap](../../ROADMAP.md) · [Scene & ECS Guide](../guides/SCENE_AND_ECS.md) · [Native Scripting Guide](../guides/SCRIPTING.md) · [M20 Canvas2D](../milestones/MILESTONE_20_CANVAS2D/PLAN.md) · [M23 Simulation Scale](../milestones/MILESTONE_23_SIMULATION_SCALE/PLAN.md) · [M24 Scene Tools](../milestones/MILESTONE_24_MATERIAL_GRAPH_TOOLING/PLAN.md) · [Historical Script/Canvas Draft](../archive/design/deferred/SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md)

---

## 1. Architectural Strategy & Rationale

AxleEngine is built around a **Hybrid EnTT ECS + Native C++ Scripting** foundation (`SceneData`, `Entity`, `TransformComponent`, `HierarchyComponent`, `ParallelECS`, and `SceneCommandBuffer`) with strict CMake layering between CPU scene data, Jolt Physics, NRI/RHI rendering, and dear ImGui / Canvas2D UI.

Rather than cloning one commercial engine verbatim, this specification adopts a cohesive **hybrid model tailored to AxleEngine's strengths**:

| Layer | Adopted Paradigm | Why It Fits AxleEngine |
| --- | --- | --- |
| **Actor & Gameplay Data** | **Unity ECS / `GameObject`-like `Entity` + Component model** | Preserves `entt::entity` and `SceneData` as the single entity primitive without introducing a parallel OOP `AActor`/`UObject` inheritance hierarchy that would fragment `TransformComponent`, `ParallelECS::ForEach`, and `M23` simulation scaling. |
| **Hierarchy & Prefab Composition** | **Godot Sub-Scene Tree (`HierarchyComponent` + `.axle` Prefab)** | Directly extends existing `HierarchyComponent` (`InheritTransform`, `InheritScale`) and `AssemblySerializer` (`.axle`) so composite actors (`Player -> Mesh, Collider, SpringArm -> Camera`) compose naturally as lightweight child entities. |
| **Camera Rig, Blending & Editor UX** | **UE5 Camera Boom + Unity Cinemachine Brain + UE5 Viewport UX** | Separates lens settings (`CameraComponent`), physical rig mechanics (`SpringArmComponent`, `CameraShakeComponent`), runtime transition interpolation (`CameraDirector`), and UE5-style Slate Editor tooling (Frustum Gizmo, PiP Preview, Pilot Camera, `F` Focus, `Alt+Orbit`). |

---

## 2. Current Baseline vs. Target Gaps

Inspection of the current baseline (`Engine/SceneData`, `Engine/Scene`, `Engine/Renderer`, `Editor`, `Runtime`) establishes the exact starting state:

1. **Actor / Entity Baseline:**
   - `Axle::Entity` wraps `entt::entity` with lifetime-epoch safety. Default entities own `IDComponent`, `TagComponent`, `TransformComponent`, and `HierarchyComponent`.
   - **Gaps:**
     - No per-entity `Enabled` / `ActiveInHierarchy` / `Visible` state to disable or hide an entity subtree cleanly without destroying it.
     - `TagComponent::Tag` serves as the Outliner display **Name**; there are no separate multi-tags or `LayerMask` bitmasks for physics/render/gameplay queries.
     - `NativeScriptComponent` stores a single `ScriptableEntity* Instance`, preventing attaching multiple modular behavior scripts to one entity.
     - Physics collisions/triggers do not dispatch lifecycle callbacks (`OnCollisionEnter`, `OnTriggerEnter`) directly to `ScriptableEntity`.
     - No lightweight controller/possession contract (`PlayerController` -> `CharacterControllerComponent` / Pawn) or engine-level Input Action mapping outside Canvas2D (`M20`).
     - `.axle` assemblies instantiate copies without retaining prefab base links or instance overrides (`M24-05` dependency).
2. **Camera System Baseline:**
   - `CameraComponent` currently defines only 4 fields (`FOV`, `NearClip`, `FarClip`, `Primary`).
   - `PerspectiveCamera` supports both Perspective and Orthographic projection plus `[0, 1]` clip matrices (`ZO`), yet `CameraComponent` exposes no projection toggle or ortho size, and `PerspectiveCamera::SetWorldTransform` extracts Euler angles while discarding Roll (`Z = 0.0f`).
   - `Scene::GetPrimaryCameraEntity()` picks the first `Primary` camera (or first camera entity); `EditorLayer` and `RuntimeLayer` cut directly (`CameraCut`) with no transition blending, multi-camera priority, `ViewportRect`, or `RenderTarget`.
   - `SceneExtraction::Extract` falls back to hardcoded `16.0f / 9.0f` aspect ratio when `CameraOverride` is not provided.
   - `ThirdPersonCamera.hpp` exists only as a legacy sample script under `Tests/Fixtures/Assets/scripts/`, using manual `glm::mix` smoothing without Jolt collision sweeps or engine rig components.
   - **Gaps:** No `SpringArmComponent`, no `CameraDirector` blend/shake manager, no secondary/render-target camera views, and no Editor Camera Frustum gizmos, PiP preview, Pilot mode, or `F` Focus / `Alt+Orbit`.
3. **Scripting / UI / Hardcode Leaks (Zero-Legacy Cleanup Targets):**
   - **ImGui Leakage:** `ScriptableEntity` ([`ScriptableEntity.hpp`](../../Engine/Scene/include/Axle/ScriptableEntity.hpp#L45)), `Scene::OnImGuiRender()` ([`Scene.cpp`](../../Engine/Scene/src/Scene.cpp#L405-L414)), [`EditorLayer.cpp`](../../Editor/src/EditorLayer.cpp#L3499-L3502), and `Axle_SetImGuiContext` couple scripts to Dear ImGui, while `Editor/CMakeLists.txt` still gives `AxleScripts` `ThirdParty/imgui` + `Axle::UI` even though `AxleRuntimeScripts` links only `Axle::SceneData Axle::Platform`.
   - **Dead `<Axle/Vehicle.hpp>` Fixtures:** `Tests/Fixtures/Assets/scripts/RacingHUD.hpp`, `CarController.hpp`, and `VehicleChaseCamera.hpp` still `#include <Axle/Vehicle.hpp>` (header already retired; excluded by a regex hack in `Tests/CMakeLists.txt`), and will be deleted cleanly without touching modular `Plugins/Vehicle/`.
   - **Silent Persistence Data Loss & Reflection UB:** `SceneSerializer.cpp` (`L236-241`) and `AssemblySerializer.cpp` (`L202-207`) only save `ScriptName:` and drop all `Float/Int/Bool/Vec3/String/EntityRef` fields; `ScriptFieldRegistry::CalculateOffset` uses unconstructed `char[]` UB; `NativeScriptComponent::Instance` is a copy-unsafe raw owning pointer; `Bind()` heap-allocates temporary instances; `ScriptCompiler` hardcodes `"Release"` and `"build"`; `ContentBrowserPanel` saves scripts to `assets/` instead of `ProjectConfig::ScriptDirectory` (`Scripts/`) and calls legacy `AssetManager::GetOrCreateMetadata`.
   - **Legacy Canvas Hardcodes & Dual Renderers:** `UICanvasDesignerPanel` retains 8 dead Vehicle mock fields; `UICanvasImGuiRenderer` hardcodes 16-tick redline RPM tachometer drawing and duplicates GPU `Canvas2D`; `EditorLayer` injects fake `Engine.FPS = 60`; `RuntimeLayer` hardcodes `SetupPauseMenu()`; `UIDocument::ProcessInput` is skipped in Editor Play and unpaused Runtime.

**Zero-Backward-Compatibility Mandate:** M17 deletes all obsolete paths, single-script YAML fallbacks, `UICanvasImGuiRenderer`, `Axle_SetImGuiContext`, `<Axle/Vehicle.hpp>` fixtures, and legacy `.meta` calls outright rather than maintaining compatibility bridges.

---

## 3. Dependency Boundaries & Module Ownership

All extensions must preserve AxleEngine's acyclic layered dependency contract enforced by `scripts/check_architecture.py`:

```mermaid
flowchart TB
    L0["L0 Core: UUID, JobSystem, Log, Timestep, Curves/Math"]
    L1["L1 Platform: Window, Raw Input, InputActionMap"]
    L2["L2 Asset / RHI / Project: Native Asset IDs, RenderTarget Handles"]
    L3_SD["L3 SceneData (Pure CPU): EntityState, LayerMask, GameplayTags,<br/>CameraData, PrefabRef, SceneCommandBuffer"]
    L3_PH["L3 Physics: Jolt World, SphereSweep/Raycast, Contact/Trigger Buffer"]
    L3_RN["L3 Renderer: PerspectiveCamera, RenderWorld, Frustum & Pass Extraction"]
    L4["L4 Scene & UI: Scene Bridges, CameraDirector, SpringArm Solver,<br/>ScriptStack & Contact Dispatch, Inspector/Viewport Tools"]
    L7["L7 Products: AxleEditor (Pilot/PiP/Frustum Gizmos) & AxleRuntime"]

    L1 --> L0
    L2 --> L1
    L3_SD --> L0
    L3_PH --> L0
    L3_RN --> L2
    L4 --> L3_SD
    L4 --> L3_PH
    L4 --> L3_RN
    L7 --> L4
```

**Critical Boundary Invariants:**
- **`SceneData` (`Engine/SceneData`) stays Graphics-free and Physics-free:** Pure data structs (`EntityStateComponent`, `GameplayTagComponent`, `PrefabInstanceComponent`) live in `SceneData` or `Scene` codecs without pulling Jolt, NRI, or ImGui headers into `Engine/SceneData`.
- **Single Simulation Authority:** Both Editor Play Mode and `AxleRuntime` execute `CameraDirector`, `SpringArm` sweeps, `ScriptStack`, and physics contact dispatch strictly through the shared `SimulationDriver` phases.
- **No Unsound Worker Mutations:** Collision callbacks and script spawns occurring during `ParallelECS` or worker tasks enqueue structural edits via `SceneCommandBuffer` and flush at owner-thread phase boundaries.

---

## 4. Part I: Actor and Gameplay Framework

### 4.1. Entity Activation, Visibility & Lifecycle State (`EntityStateComponent`)

Introduce an optional-by-schema, default-active `EntityStateComponent` (or compact flags stored cleanly alongside identity/hierarchy with automatic defaults on `CreateEntity`):

- **Fields:**
  - `bool EnabledSelf = true` — Whether this entity's scripts, physics bodies/character controllers, audio emitters, and camera components participate in runtime updates.
  - `bool EnabledInHierarchy = true` — Cached hierarchical propagation (`Parent.EnabledInHierarchy && EnabledSelf`), recomputed atomically on flag toggle or `SetParent`.
  - `bool VisibleSelf = true` — Whether meshes, lights, particles, skeletal rigs, and Canvas2D attached to this entity render.
  - `bool VisibleInHierarchy = true` — Cached hierarchical visibility (`Parent.VisibleInHierarchy && VisibleSelf`).
  - `bool HiddenInGame = false` — Renders in Editor Edit/Eject views (e.g., triggers, helper markers, preview props) while hidden in Play Mode and `AxleRuntime`.
  - `bool EditorOnly = false` — Stripped or disabled when exporting/cooking shipping Runtime builds (`M21`).
- **Subsystem Synchronization:**
  - `SceneExtraction` skips entities whose `!VisibleInHierarchy || (isGameplayView && HiddenInGame)`.
  - `ScenePhysicsBridge` and `SceneCharacterBridge` deactivate/reactivate Jolt bodies when `EnabledInHierarchy` transitions (matching sleeping/activation policy without destroying authored shape/body settings).
  - `SceneScriptBridge` triggers `OnEnable()` / `OnDisable()` transitions safely on state flips while keeping `OnCreate()` once-per-runtime-lifetime and `OnDestroy()` on teardown.

### 4.2. Identity, Multi-Tags & Layers (`LayerMask` & `GameplayTagComponent`)

Separate human-readable Outliner labels from engine query/filter metadata:

- **`TagComponent`:** Remains the canonical entity display name shown in Outliner and Inspector header.
- **`LayerComponent`:**
  - `uint8_t LayerIndex = 0` (`0..31`, mapped to named layers in Project Config e.g. `Default`, `Player`, `Environment`, `Trigger`, `Water`, `UI3D`, `IgnoreRaycast`).
  - Helper `uint32_t GetLayerBit() const { return 1u << (LayerIndex & 31); }`.
  - Consumed by `CameraComponent::CullingMask`, `SpringArmComponent::CollisionMask`, Physics raycasts/sweeps, and object picking masks.
- **`GameplayTagComponent`:**
  - Stores a sorted/deduplicated `std::vector<std::string>` (or interned string IDs) for fast gameplay classification (`"Player"`, `"Interactable"`, `"Enemy.Boss"`).
  - `Scene` query helpers: `FindEntitiesByTag(tag)`, `FindEntitiesInLayer(mask)`, `Entity::HasGameplayTag(tag)`.

### 4.3. Zero-UB Reflection, Multi-Script Stack, Full Persistence & Unified Build Pipeline

1. **UB-Free Typed Field Reflection (`ScriptFieldAccessor`):** Replace `CalculateOffset`'s unconstructed `char[]` UB with C++20 pointer-to-member `Read`/`Write` thunks + static `DefaultValue` (`std::variant`), eliminating temporary `Factory()` heap allocations on `Bind()`.
2. **Copy-Safe `ScriptStackComponent` (No Legacy Single-Script Compat):**
   - Replace raw owning pointer `ScriptableEntity* Instance` and single `NativeScriptComponent` cleanly with `ScriptStackComponent` owning `std::vector<ScriptSlot>` (`UUID SlotID`, `ScriptName`, `bool Enabled = true`, `int32_t ExecutionOrder = 0`, `FieldOverrides`, move-only RAII `ScriptRuntimeHandle`).
   - Execute ticks deterministically sorted by `(ExecutionOrder, EntityUUID, SlotID)`.
3. **Full Serialization & UUID Remapping:** Persist `SlotID`, `ScriptName`, `Enabled`, `ExecutionOrder`, and all 6 field maps cleanly in `SceneSerializer` and `AssemblySerializer`, remapping `EntityRef` UUIDs on Assembly instantiation, `DuplicateEntity`, and `Scene::Copy`.
4. **Unified Project `Scripts/` Pipeline:** Store `ProjectConfig::ScriptDirectory = "Scripts"` in `.axleproj`; have `ContentBrowserPanel` generate scripts there (removing `AssetManager::GetOrCreateMetadata`); remove `"Release"`, `"build"`, and `Editor/src/Scripts/` hardcodes from `ScriptCompiler`, `ScriptHotReloadManager`, and `Editor/CMakeLists.txt`; match `Tests/CMakeLists.txt` & `AxleScripts` to the slim Gameplay SDK without `ThirdParty/imgui` or `Axle::UI`; resolve dropped `.hpp` class names from metadata/AST rather than `p.stem()`.
5. **Physics Contact & Trigger Dispatch (`FramePhase::PostStepSync`):**
   - `PhysicsScene` collects thread-safe Jolt `ContactAdded` / `ContactPersisted` / `ContactRemoved` and sensor-trigger overlap pairs during `ExecutePhysicsPhase`.
   - During `FramePhase::PostStepSync` on the main owner thread, `ScenePhysicsBridge` resolves `BodyID -> Entity` and dispatches queued `CollisionInfo` (`OtherEntity`, `ContactPoint`, `Normal`, `Impulse`) to every enabled `ScriptableEntity` slot on both entities:
     - `OnCollisionEnter(const CollisionInfo&)` / `OnCollisionStay(...)` / `OnCollisionExit(...)`
     - `OnTriggerEnter(Entity other)` / `OnTriggerStay(Entity other)` / `OnTriggerExit(Entity other)`

### 4.4. Possession, Gameplay Input Actions & Prefab Evolution

- **Gameplay Input Action Mapping (`InputActionMap`):**
  - Extend `Engine/Platform` input polling with named Actions (`"Jump"`, `"Fire"`, `"Interact"`) and 1D/2D Axes (`"Move"`, `"Look"`) supporting keyboard, mouse, and deadzoned axes, rebindable in Project Settings and isolated cleanly from `M20` Canvas UI focus capture.
- **Controller / Possession Contract (`PlayerControllerComponent`):**
  - Lightweight ECS pattern replacing heavy `APawn` inheritance: an entity carrying `PlayerControllerComponent` references a target `PawnEntity` (`UUID` resolved dynamically) via `Possess(Entity)` / `Unpossess()`.
  - Routes normalized movement/look actions to `CharacterControllerComponent` (or plugin pawns such as Vehicle) and automatically updates `CameraDirector`'s preferred follow/view target.
- **Assembly-to-Prefab Continuity (`PrefabInstanceComponent`):**
  - Store `SourceAssetPath` / `SourceUUID`, `InstanceNodeUUID`, and per-property override records on entities instantiated from `.axle` assemblies so future `M24-05 Prefab variants` can layer property diffs and revert-to-base directly without re-architecting scenes.

### 4.5. ScriptableEntity Purity and Canvas2D UI Bridge

Consolidate and promote the deferred cleanup from [`SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md`](../archive/design/deferred/SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md) into the core Engine contract:

- **Eliminate `OnImGuiRender()`, `UICanvasImGuiRenderer` & Legacy Hardcodes:**
  - Remove `virtual void OnImGuiRender() {}` from [`ScriptableEntity.hpp`](../../Engine/Scene/include/Axle/ScriptableEntity.hpp#L45), `Scene::OnImGuiRender()` from `Scene.hpp` / [`Scene.cpp`](../../Engine/Scene/src/Scene.cpp#L405-L414), Play-mode dispatch from [`EditorLayer.cpp`](../../Editor/src/EditorLayer.cpp#L3499-L3502), and delete all dead `<Axle/Vehicle.hpp>` scripts (`RacingHUD.hpp`, `CarController.hpp`, `VehicleChaseCamera.hpp`) cleanly.
  - **ABI & Script DLL Hygiene:** Bump `AXLE_SCRIPT_ABI_VERSION` (`4 -> 5`) in `ScriptModule.hpp`, remove ImGui context injection (`Axle_SetImGuiContext`, `ScriptHotReloadManager::SyncImGuiContext`), sever `ThirdParty/imgui` + `Axle::UI` from `AxleScripts`/`AxleTestScripts`, and update [`Test_ProjectScriptBoundary.cpp`](../../Tests/src/Test_ProjectScriptBoundary.cpp#L146) to assert script DLLs neither import nor export Dear ImGui.
  - **Unified Clean GPU Canvas2D (Zero Vehicle/FPS/PauseMenu Hardcodes):**
    - Delete `UICanvasImGuiRenderer` and render Editor Play `UICanvasComponent` overlays directly via GPU `Canvas2D`/`CanvasRenderer` (matching `AxleRuntime`).
    - Strip all 8 mock Vehicle variables from `UICanvasDesignerPanel` (replaced with an auto-detected binding inspector), strip hardcoded 16-tick redline RPM drawing from `RadialGauge` & `UIPalettePanel` (adding opt-in `ShowTicks`, `TickCount`, `ThresholdValue`, `ThresholdColor` defaulting OFF), remove fake `Engine.FPS = 60` in `EditorLayer`, and extract hardcoded `SetupPauseMenu()` out of `RuntimeLayer`.
  - Note: Editor UI panels (`SceneHierarchyPanel`, `EntityInspector`, `MaterialGraphStudioPanel`, etc.) and `Engine/Platform/Layer::OnImGuiRender()` remain strictly **Editor-only**.
- **Two-Way Gameplay Script <-> Canvas2D UI Bridge:**
  - **Data Publishing (`ScriptableEntity -> UIDataContext`):** Provide ergonomic typed helpers (`SetUI(key, value)`) resolved from the entity's or scene's `UIDataContext` with zero ImGui/layout coupling.
  - **Action Callbacks (`UIDocument -> ScriptableEntity`) & Active Play Input:** Add owner-scoped `UIDataContext::UnregisterActionsByOwner(UUID)` + `RegisterUIAction(actionName, callback)` auto-cleaned on `OnDestroy()` and hot-reload; run `UIDocument::ProcessInput` in both Editor Play and unpaused Runtime, coordinated cleanly with [`M20 Canvas2D`](../milestones/MILESTONE_20_CANVAS2D/PLAN.md).

---

## 5. Part II — Complete 3-Layer Camera System

### 5.1. Runtime Frame & Rendering Dataflow

```mermaid
flowchart LR
    FC["1. FramePhase::FixedControls<br/>InputActionMap + PlayerController"] --> PH["2. FramePhase::Physics<br/>Jolt Step + Contact/Trigger Queue"]
    PH --> PS["3. FramePhase::PostStepSync<br/>Body Sync + Collision/Trigger Dispatch"]
    PS --> FS["4. FramePhase::FrameScripts<br/>Script OnUpdate + Spawns"]
    FS --> LP["5. FramePhase::LatePresentation<br/>SpringArm Sweep -> Follow/LookAt -> Shake"]
    LP --> CD["6. CameraDirector Resolve & Blend<br/>Priority Sort + Slerp/FOV Blend + CameraCut"]
    CD --> RN["RenderService::RenderView<br/>Main + Secondary ViewportRect / RenderTarget"]
    CD --> AU["SceneAudioBridge<br/>AudioListener Fallback Pose"]
```

### 5.2. Layer 1 — `CameraComponent` & Precision Projection Math

Replace the minimal 4-field `CameraComponent` ([`Components.hpp`](../../Engine/Scene/include/Axle/Components.hpp#L1157-L1166)) with a complete camera component schema:

| Field | Type & Default | Responsibility |
| --- | --- | --- |
| `Projection` | `CameraProjectionMode::Perspective` (`Perspective` / `Orthographic`) | Selects projection matrix mode (`SetPerspective` vs `SetOrthographic`) directly on scene cameras. |
| `FOV` | `float = 45.0f` | Vertical field of view in degrees (Perspective mode). |
| `OrthoSize` | `float = 10.0f` | Vertical world-space half/full span matching `PerspectiveCamera::SetOrthographic`. |
| `NearClip` / `FarClip` | `0.1f` / `1000.0f` | Frustum near/far planes (with ortho bounds validation). |
| `AspectMode` | `MatchViewport` / `FixedAspect` (`float FixedAspectRatio = 16.0f/9.0f`) | Replaces hardcoded `16:9` assumptions in `SceneExtraction`. |
| `Primary` / `Priority` | `bool Primary = false`, `int32_t Priority = 0` | `Priority` resolves active main camera cleanly among enabled cameras (`Primary` promotes baseline priority when true; ties break deterministically by `IDComponent::ID`). |
| `CullingMask` | `uint32_t = 0xFFFFFFFFu` | Filters extracted `MeshInstance3D`, lights, and VFX against entity `LayerComponent` bits. |
| `ViewportRect` | `glm::vec4 = { 0.0f, 0.0f, 1.0f, 1.0f }` | Normalized screen sub-rect (`x, y, w, h`) for split-screen or overlay cameras. |
| `TargetTexturePath` | `std::string` (optional `.axlert` / runtime RT handle) | Enables offscreen camera feeds (security monitor, rear mirror, minimap) without polluting the main swapchain. |
| `BlendTime` / `BlendCurve` | `float = 0.0f`, `CameraBlendCurve::SmoothStep` | Default transition duration when this camera becomes active via `CameraDirector`. |
| `OverridePostProcess` | `bool = false` + `CameraPostProcessOverrides` | Per-camera `Exposure`, `ToneMappingMode`, `BloomIntensity`, and vignette/color tint delta applied atop Project/Scene render settings. |

**Required Math Fixes (`PerspectiveCamera` & `SceneExtraction`):**
- Fix `PerspectiveCamera::SetWorldTransform(const glm::mat4&)` so camera Roll (`transform` local basis `X, Y, Z`) is preserved natively in `m_Rotation` and `m_ViewMatrix`, rather than resetting roll to `0.0f`.
- Pass explicit viewport aspect ratio into `SceneExtraction` options (`ExtractScene`) so off-Editor / headless captures never default silently to `16/9` unless `FixedAspect` is authored.

### 5.3. Layer 2 — Camera Rig & `CameraDirector` Blend Manager

1. **`SpringArmComponent` (Engine-Native Camera Boom):**
   - Attached to a pivot child/parent entity (`TransformComponent`), computing the desired end socket position before child camera propagation.
   - **Parameters:** `TargetLength` (`3.5f`), `SocketOffset` (`glm::vec3`), `TargetOffset` (`glm::vec3`), `ProbeRadius` (`0.2f`), `DoCollisionTest` (`true`), `CollisionMask`, `UseControlRotation`, `EnablePositionLag`, `PositionLagSpeed`, `EnableRotationLag`, `RotationLagSpeed`.
   - **Evaluation (`FramePhase::LatePresentation`):** Casts a Jolt sphere-sweep (`PhysicsScene::SphereCast`) from pivot world origin toward desired arm tip; shortens effective arm distance inside `ProbeRadius` to prevent wall clipping without mutating the authored `TargetLength`.
2. **`CameraFollowComponent` & `CameraShakeComponent`:**
   - Optional lightweight target tracking (`FollowTarget` UUID, damping speeds, optional `LookAtTarget` UUID with deadzone) and additive trauma-driven camera shake (`Trauma`, `DecayRate`, `MaxAngleDeg`, `MaxOffsetMeters`) applied cleanly post-rig.
3. **`CameraDirector` (Per-Scene Active Camera & Blend State):**
   - Evaluates all `EnabledInHierarchy` `CameraComponent` entities targeting the main view.
   - **Priority & Transition:** When the active winning camera switches `FromCam -> ToCam`:
     - If `BlendDuration <= 0.0f` (explicit cut): snaps immediately and raises `ViewRequest::CameraCut = true` so TAA / SSR / DDGI temporal history resets cleanly.
     - If `BlendDuration > 0.0f`: evaluates `CameraBlendCurve` (`Linear`, `SmoothStep`, `CubicEaseInOut`) interpolating world position, `glm::slerp` orientation, `FOV`, and `OrthoSize`, submitting `ViewRequest::CameraCut = false` for smooth cinematic transitions.
   - **Multi-View Dispatch:** Collects secondary enabled cameras owning custom `TargetTexture` or non-overlapping `ViewportRect` sorted ascending by `Priority` and dispatches ordered `ViewRequest` passes through `RenderService`.

### 5.4. Layer 3 — UE5-Style Editor Camera Authoring UX

```mermaid
stateDiagram-v2
    [*] --> EditFreeFly: Scene Opened (Edit Mode)
    EditFreeFly --> PilotCamera: Click "Pilot Camera" on Selected Camera
    PilotCamera --> EditFreeFly: Eject Pilot (Writes final pose to Entity Transform)
    EditFreeFly --> EditPiP: Select Camera Entity in Outliner
    EditPiP --> EditFreeFly: Deselect Camera Entity
    EditFreeFly --> PlayGameCam: Enter Play Mode [F5]
    PlayGameCam --> PlayEjectedFly: Eject Free-Fly [C / F2]
    PlayEjectedFly --> PlayGameCam: Re-possess Game View [C / F2]
    PlayGameCam --> EditFreeFly: Stop Play [Esc / Stop]
```

Integrate directly into [EditorLayer](../../Editor/src/EditorLayer.cpp) and [PerspectiveCameraController](../../Engine/Renderer/include/Axle/PerspectiveCameraController.hpp) following our Slate Obsidian UI patterns:

1. **Camera Frustum Wireframe & Viewport Icon:**
   - Render crisp wireframe frustum bounds (Perspective pyramid or Orthographic box reflecting `FOV` / `OrthoSize`, `NearClip` preview scale, and `Aspect`) plus a billboarded vector Camera icon for all scene cameras except the currently active viewport/piloted camera.
   - Highlight selected camera frustum in `EditorTheme::AccentBlue` (Primary) or muted slate (Secondary).
2. **Picture-in-Picture (PiP) Camera Preview Inset:**
   - When an entity with `CameraComponent` is selected in Edit Mode (and not currently piloted), render a compact collapsible PiP preview card in the bottom-right corner of the `Scene` Viewport via `RenderService::RenderView` (`RenderViewKind::AssetPreview` or dedicated preview view ID) matching the camera's real aspect ratio and settings.
3. **Pilot Selected Camera ("Look Through Camera"):**
   - Toggle button in Inspector header (`CameraComponent`) and Scene Viewport HUD (`Pilot <Name>` banner with Eject button). While piloting, WASD/QE + RMB navigation drives the piloted entity's `TransformComponent` directly (dirtying the scene cleanly for Undo/Save).
4. **Viewport Navigation Ergonomics (`PerspectiveCameraController`):**
   - **Frame Selected (`F`):** Computes world-space AABB/radius of selected entity subtree and smoothly frames camera distance at current view direction.
   - **`Alt + LMB` Orbit:** Orbits editor camera smoothly around selected entity pivot (or last focus point).
   - **Mouse Wheel Fly Speed:** Adjusting scroll wheel while holding RMB scales `m_TranslationSpeed` (`0.5`..`100.0 m/s`) and surfaces the speed factor directly in the top-right Viewport HUD pill.

---

## 6. Verification & Compatibility Contract

Any implementation of this specification must satisfy:
- **Zero Circular Dependencies:** `python scripts/check_architecture.py` passes cleanly (`SceneData` remains free of Physics, Renderer, RHI, and ImGui includes).
- **Serialization & Clone Fidelity:** `.axlescene` and `.axle` round-trips, `Scene::Copy` (Play/Stop clone), and `DuplicateEntity` remap `FollowTarget`, `ControlTarget`, and per-slot `ScriptSlot` entity fields without dangling UUIDs.
- **Multi-Backend Render & Capture Parity:** `CameraDirector` blends, secondary `TargetTexture` views, PiP previews, and Frustum gizmos run without validation errors on **Direct3D 12**, **Vulkan 1.3**, and supported **OpenGL 4.5** compatibility paths.
- **Test Coverage:** Deterministic CPU unit/lifecycle tests (`Test_ActorGameplayUnit.cpp`, `Test_CameraDirectorUnit.cpp`) + native GPU view parity & Editor `--capture-plan` visual verification.
