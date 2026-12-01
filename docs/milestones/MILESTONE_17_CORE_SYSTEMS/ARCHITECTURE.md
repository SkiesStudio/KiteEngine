# Milestone 17 — Core Systems Overhaul: Scripting, Canvas2D, Actor & Camera Architecture

**Status** — Active target for **Phase 46** (Standalone Clean-Slate System Completion track; 5-Batch / 11-Checkpoint schedule `M17-A`..`M17-E` developed on dedicated parallel worktree `KiteEngine-m17-core` / branch `feat/m17-core-systems` and released checkpoint-by-checkpoint per explicit user authorization). **Stage 1 (`Batch 1 · M17-A`: `35b05103`, `45b44027`, `6d28c5bd` & `Batch 2 · M17-B`: `88085961` + `M17-B2`) is completed and verified**; **Stage 2 / Batch 3 (`M17-C`)** is next. [Execution and acceptance](PLAN.md).

**Primary Specification** — [`CAMERA_AND_ACTOR_ARCHITECTURE.md`](../../design/CAMERA_AND_ACTOR_ARCHITECTURE.md).

---

## 1. Clean-Slate Policy (No Backward Compatibility)

Milestone 17 applies a **strict zero-legacy cutover**:
- **Zero Deprecated Shims:** No `NativeScriptComponent` single-script YAML bridge, no `AssemblyComponent` duplicate alongside `PrefabInstanceComponent`, no `OnImGuiRender()` hooks in `ScriptableEntity` or `Scene`, no `Kite_SetImGuiContext` shim in `KiteScripts.dll`, and no legacy `UICanvasImGuiRenderer` dual rendering path.
- **Complete Legacy `<Kite/Vehicle.hpp>` Purge:** Dead fixture scripts importing the retired header (`Tests/Fixtures/Assets/scripts/RacingHUD.hpp`, `CarController.hpp`, `VehicleChaseCamera.hpp`) and the `EXCLUDE REGEX` workaround in `Tests/CMakeLists.txt` are deleted, with affected legacy tests migrated onto clean plugin-agnostic fixtures (preserving modular `Plugins/Vehicle/` completely intact).
- **Complete Canvas & Runtime Hardcode Purge:** Remove the 8 dead Vehicle mock fields in `UICanvasDesignerPanel.hpp`, delete `UICanvasImGuiRenderer` (including its hardcoded 16-tick redline RPM strokes) across **all three** Editor surfaces (Play overlay, Edit/2D overlay, Designer preview), strip racing copy from `UIPalettePanel.cpp`, remove fake `Engine.FPS = 60` injection from `EditorLayer`, and remove hardcoded `SetupPauseMenu()` + hardcoded `KeyCode::Escape -> m_IsPaused` from `RuntimeLayer`.
- **Correct Asset Metadata Boundary:** Keep `AssetManager::GetOrCreateMetadata` for native assets inside `assets/` (AF-01 embedded-UUID contract), while stopping `ContentBrowserPanel::CreateNewScript` / `CreateNewClass` from invoking it on C++ source files inside `<ProjectRoot>/Scripts/`.

---

## 2. Boundary, Ownership & Decoupling Policy (`architecture_rules.json`)

Module ownership maps 1-to-1 to the 6 enforced levels in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json), with `Kite::ScriptTooling` (`ScriptCompiler`, scheduled for extraction in `M17-B2`) kept strictly out of `KiteRuntime` shipping binaries:

| Layer / Module | Owns in M17 | Must Exclude |
| --- | --- | --- |
| `Level 0` · `Engine/Core` | `CameraBlendCurve` easing math, generic utilities | Scene, Physics, Input, RHI, ImGui |
| `Level 0` · `Engine/SceneData` | Pure CPU data & hierarchical propagation: `EntityStateComponent` (auto-attached in `CreateEntity`, propagated in `SetParent`), `LayerComponent` (0–31), `GameplayTagComponent`, `PrefabInstanceComponent` (replacing `AssemblyComponent`), `PawnControlInputComponent` & `PlayerControllerComponent` (`uint8_t PlayerIndex = 0` forward seam), `SceneCommandBuffer` (including deferred `InstantiatePrefab`), lightweight typed `SceneEventBus` event payloads | Platform, Jolt, NRI/OpenGL/Renderer, UI/ImGui |
| `Level 1` · `Engine/Platform` | Extended `InputContext` (`GetMouseDeltaFn` with cursor-lock spike guard, `IsMouseButtonJustReleasedFn`, DLL-bridged `InputActionMap` queries with `PlayerIndex` parameter + edge-latching seam wired into `SimulationInputAdapter` tick snapshots, UI focus suppression handshake) | ECS, Physics, Renderer, ImGui |
| `Level 1` · `Engine/Physics` | 64-layer Jolt `ObjectLayer` encoding `(isMoving << 5) \| layer` + 32×32 `LayerCollisionMatrix`; `SetBodyInSimulation` (`RemoveBody`/`AddBody`, never sleep-only `DeactivateBody`); `mIsSensor` wiring; layer-filtered `CastRay` & `SphereCast`; thread-safe `PhysicsContactCollector` fed by both `JPH::ContactListener` and `JPH::CharacterContactListener` | `SceneData`, `Scene`, `Renderer`, `ScriptableEntity`, ImGui |
| `Level 2` · `Engine/Project` | `ProjectConfig::ScriptDirectory` (`"Scripts"`), optional `LayerNames`/`LayerCollisionMatrix` & `InputBindings` in `.kiteproj` | Compiler/build processes, Scene |
| `Level 2` · `Engine/Renderer` | Scale-safe/Roll-preserving `PerspectiveCamera::SetWorldTransform`; `ViewRequest` (`ViewportRect`, `ViewClearMode`, `CullingMask`, `IsGameplayView`, `ViewInstanceKey`, `CameraPiP`/`SecondaryCamera`); `RuntimeRenderTargetRegistry` (explicit resolution/format descriptors, `DeviceEpoch`/scene retirement, consumed by `MaterialTextureCache` & `CanvasRenderer`); GPU `CanvasRenderer` fixes (Vulkan `ShaderResource -> ColorAttachment` transition, GL offscreen `Framebuffer*`, reusable `HostUpload` buffers, opt-in `RadialGauge` ticks/threshold); shared `DebugDraw` line-batch path reused by Camera Frustum wireframes (`M17-E1`), `PhysicsDebug`, and `M19` skeleton/IK debug | Gameplay rig state, `SpringArm`, scripting, ImGui |
| `Level 2` · `Engine/UI` (`UI2D` slice) | Explicit `forbidden_include_rules` (`UI`, `Scene`, `Editor`, `Runtime`, `Scripts`) + `forbidden_vendor_includes` (`imgui.h`); shared `UICanvasMapping` (single letterbox/DPI coordinate transform), ancestor-aware & post-iteration-safe `UIDocument::ProcessInput`, owner-scoped `UIDataContext` (`RegisterAction`/`UnregisterActionsByOwner`/`CopyValuesOnly`), generic opt-in `UIRadialGaugeNode` properties | `<imgui.h>`, Editor panels, `Scene`, `Scripts`, hosts |
| `Level 3` · `Engine/Scene` | UB-free `ScriptFieldAccessor` + static `DefaultValue`, copy-safe `ScriptRuntimeHandle` + `ScriptStackComponent` + `ExecutionOrder` + late-spawn `OnCreate`/`OnEnable`, thin public Gameplay SDK headers (no heavy backend `Renderer`/`RHI`/`Jolt` headers leaked into `Scripts` TUs for fast F9 hot-reload), explicit `OnUpdate(dt)` (`FrameScripts`) vs `OnFixedUpdate(fixedDt)` (`FixedControls`) + `UnscaledDeltaTime`/`TimeScale` on `SimulationClock`/`Scene`/`ScriptableEntity`, `RuntimeComponentCodec` & full YAML/UUID-remap persistence, `KITE_SCRIPT_ABI_VERSION = 5`, ImGui-free `ScriptableEntity` (`SetUI`/`RegisterUIAction`/`GetCommandBuffer`/`GetScript<T>`/`GetPhysicsScene`/`DestroySelf`), deferred `SceneRuntimeControl` (`RequestPause`/`SetTimeScale`/`RequestQuit`/`RequestSceneLoad`), owner-tagged double-buffered `SceneEventBus` (`maxDrainDepth = 4`, auto-cleared on reload so `M19`/`M20` emit events without ABI breaks), strict pre-`FreeLibrary` hot-reload & project-switch teardown barrier, O(1) `BodyID -> Entity` & `PostStepSync` contact/trigger dispatch, `PlayerControllerComponent` (`PlayerIndex`), `SpringArmComponent`, `CameraFollowComponent`, `CameraShakeComponent`, `CameraDirector`, `EntityState` sync across all bridges/`SceneExtraction`/`RHIObjectPicker`, multi-view `RenderService`/`RHISceneRenderer`/GL support | `<imgui.h>`, Dear ImGui calls, `Kite::Project`, `Kite::UI`, `Plugins/*`, compiler process spawning (moved to Level 5 Editor tooling in `M17-B2`), legacy `<Kite/Vehicle.hpp>`, `Kite_SetImGuiContext` |
| `Level 4` · `Scripts` | Isolated `Scripts` target (`KiteScripts` / `<ProjectRoot>/Scripts`) mapped cleanly in `architecture_rules.json` with `forbidden_vendor_includes` (`imgui.h`), `forbidden_include_rules` (`UI`, `Editor`, `Runtime`), and `m14_boundary_rules` (no `RHISceneRenderer.hpp`/`SceneRenderer.hpp`); identical Gameplay SDK across Editor DLL hot-reload and Shipping Static `/OPT:REF` builds | `<imgui.h>`, `Kite::UI`, concrete backend renderer headers, host internals |
| `Level 5` · `Engine/UI` (Editor), `Editor`, `ScriptTooling`, `Runtime` | **Editor/Tooling (`ScriptTooling` + `UI` + `Editor`):** Standalone Editor-only `ScriptCompiler` (`Level 5 · Kite::ScriptTooling` / `Editor`, extracted from `Kite::Scene` in `M17-B2` with explicit `CompileRequest` paths); auto-detected binding inspector & GPU offscreen preview in `UICanvasDesignerPanel`; GPU `Canvas2D` Play & Edit/2D overlays (`RectTransformGizmo` aligned via `UICanvasMapping`); `ScriptStack`/`EntityState`/`Layer`/`Tag`/`PrefabInstance` Inspector cards; Play Mode wired to `CameraDirector`, `SceneRuntimeControl` (`RequestQuit` stops Play without closing Editor), cursor-lock recovery on Eject/Stop, and project-switch DLL isolation; Camera Frustum wireframe (via shared `Renderer` `DebugDraw` line batch) + icon, dedicated `CameraPiP` preview, child-aware Pilot Camera, `F` Focus, `Alt+LMB` Orbit, `MMB` Pan, RMB+Scroll Fly Speed HUD; `RuntimeBuild.cpp` & `OpenScriptsDirectory` using `ProjectConfig::ScriptDirectory`. **Runtime:** Zero-ImGui player (never links `ScriptTooling`/`ScriptCompiler`), explicit shipping script registration (`InitializeCompiledScripts`), `CameraDirector` cutover (replacing manual `GetPrimaryCameraEntity`), unpaused `UIDocument::ProcessInput` (without shipping `CheckAndHotReload`), `SceneRuntimeControl` host draining (`RequestPause`/`SetTimeScale`/`RequestQuit`/`RequestSceneLoad`), `VerifySimulationContract` migrated to `ScriptStackComponent`. **Policy:** `architecture_rules.json` forbids `"imgui.h"` across all non-Editor modules, explicitly isolates `UI2D`, and enforces Zero-ImGui + no backend renderer headers on `Scripts`. | `UICanvasImGuiRenderer`, `m_Scene->OnImGuiRender()`, hardcoded `SetupPauseMenu`/`Escape`, Vehicle mock fields, shipping `CheckAndHotReload()`, linking `ScriptCompiler` into `KiteRuntime` |

---

## 3. Core Systems Architecture Diagrams

### 3.1. 6-Level Module & Zero-ImGui Boundary Architecture (`L0` -> `L5`)

```mermaid
flowchart TB
    subgraph L0["L0 Foundation (Pure CPU, Zero-ImGui)"]
        Core["Engine/Core\nUUID, JobSystem, Timestep, CameraBlendCurve"]
        SceneData["Engine/SceneData\nEntity, Transform, Hierarchy, SceneCommandBuffer\nEntityState, Layer 0..31, GameplayTag, PrefabInstance"]
        Core --> SceneData
    end

    subgraph L1["L1 Hardware Services (Zero-ImGui)"]
        Platform["Engine/Platform\nWindow, Input, CursorMode Locked\nM17-C: InputActionMap (Latch + PlayerIndex)"]
        RHI["Engine/RHI\nNRI (D3D12 / Vulkan 1.3), DeviceEpoch\nM17-D: RuntimeRenderTargetRegistry"]
        Physics["Engine/Physics\nJolt 64-Layer + 32x32 Matrix\nFiltered CastRay/SphereCast, ContactCollector"]
        Audio["Engine/Audio\nminiaudio 3D AudioListener"]
    end

    subgraph L2["L2 Resources, Renderer & GPU UI2D (Zero-ImGui)"]
        Project["Engine/Project & Engine/Asset\nProjectConfig, Asset Metadata"]
        Renderer["Engine/Renderer\nRHISceneRenderer, OpenGL, DebugDraw Line Batch\nM17-A: GPU CanvasRenderer (D3D12/VK/GL)\nM17-D: Multi-View, PiP, SecondaryCamera"]
        UI2D["Engine/UI/UI2D (Isolated ImGui-Free Slice)\nCanvas2D, UIDocument, UICanvasMapping\nUIDataContext (Owner-Scoped Actions)"]
    end

    subgraph L3["L3 Scene & Simulation Core (Zero-ImGui)"]
        Scene["Engine/Scene\nSimulationDriver (6-Phase + UnscaledDt)\nScriptStackComponent, ABI v5, Pre-FreeLibrary Barrier\nSceneRuntimeControl, SceneEventBus (Double-Buffered)\nSpringArm, CameraDirector, SceneExtraction"]
    end

    subgraph L4["L4 Gameplay Scripts (Zero-ImGui, No Backend Renderer Headers)"]
        Scripts["KiteScripts / Project Scripts\nIdentical SDK: Editor Hot-Reload DLL & Shipping Static"]
    end

    subgraph L5["L5 Applications & Editor Tooling"]
        Runtime["KiteRuntime (Zero-ImGui Shipping Player)\nRuntimeLayer, GPU Canvas2D, SimulationDriver"]
        ScriptTooling["Kite::ScriptTooling (Editor-Only M17-B2)\nIsolated ScriptCompiler (Intermediate/Scripts)"]
        EditorUI["Engine/UI (Dear ImGui Isolated Strictly Here)\nCanvasDesigner GPU Preview, Inspectors, Gizmos"]
        Editor["KiteEditor\nEditorLayer, Viewport Play + GPU Canvas2D\nFrustum, CameraPiP, Pilot/Eject, Orbit/Fly HUD"]
    end

    SceneData --> Physics
    SceneData --> Renderer
    Core --> Platform
    Core --> RHI
    Core --> Audio
    Core --> UI2D
    Core --> Project

    RHI --> Renderer
    Platform --> Renderer
    UI2D --> Renderer

    SceneData --> Scene
    Platform --> Scene
    Physics --> Scene
    Audio --> Scene
    Renderer --> Scene
    UI2D --> Scene
    Core --> ScriptTooling

    Scene --> Scripts
    Project --> Editor
    Project --> Runtime

    Scene --> Runtime
    Scripts --> Runtime

    UI2D --> EditorUI
    Renderer --> EditorUI
    Scene --> EditorUI

    EditorUI --> Editor
    ScriptTooling --> Editor
    Scene --> Editor
    Scripts --> Editor
```

### 3.2. Unified `SimulationDriver` Frame Pipeline (`SimulationDriver.cpp`)

Both **KiteEditor (Play Mode)** and **KiteRuntime (Shipping)** execute the exact same frame pipeline so gameplay, physics, camera rigs, and Canvas2D behave identically:

```mermaid
flowchart LR
    CmdPre["1. ExecuteCommandBuffer\nStructural Flush"]
    FS["2. FrameScripts\nScriptStack: OnUpdate(dt)\nUnscaledDeltaTime + TimeScale\nSetUI + SceneRuntimeControl"]
    Snap["3. PrepareTickSnapshots\nLattice/Latch Edge Input\nfor 0..N Ticks"]
    subgraph FixedLoop["4. 0..N Fixed Ticks (SIM-01 Contract)"]
        direction LR
        FC["FixedControls\nOnFixedUpdate(fixedDt)\nTick-Latched InputActionMap\nPlayerController -> PawnInput"]
        Phy["Physics\nJolt Step (64-Layer)\nContact + Character Queue"]
        Post["PostStepSync\nBody <-> EntityState Sync\nOnCollision/OnTrigger\nDouble-Buffered SceneEventBus\nCommandBuffer Flush"]
        Anim["AnimationVFX\nSkeletal Pose\nParticle Simulation"]
        FC --> Phy --> Post --> Anim
    end
    Late["5. LatePresentation\nSpringArm (SphereCast) -> CameraFollow\nCameraShake -> CameraDirector Blend/Cut\nOnLateUpdate + AudioListener Sync"]
    GPU["6. GPU Render Pipeline\nPre-Main Secondary RTT Views\nMain Camera View + DebugDraw\nGPU Canvas2D Overlay (D3D12/VK/GL)"]
    Drain["7. End-of-Frame Drain\nSceneRuntimeControl Host Actions\nPause / TimeScale / Quit / SceneLoad"]

    CmdPre --> FS --> Snap --> FixedLoop --> Late --> GPU --> Drain
```

### 3.3. Scripting ABI v5 <-> GPU Canvas2D & Per-Project Build Boundary

```mermaid
flowchart TB
    subgraph Build["Per-Project Build & Isolation Boundary (M17-B2)"]
        Src["ProjectRoot/Scripts/*.cpp"]
        EdBuild["Editor Mode (Kite::ScriptTooling)\nProjectRoot/Intermediate/Scripts/\nHot-Reload DLL (ABI v5)\nPre-FreeLibrary Barrier + State Preserve"]
        ShipBuild["Shipping Mode (KiteRuntime)\nStatic Link (Zero ScriptTooling)\n/OPT:REF Parity + Zero-ImGui"]
        Src --> EdBuild
        Src --> ShipBuild
    end

    subgraph RuntimeCore["Script Execution Core (M17-B1)"]
        Stack["ScriptStackComponent\nMulti-Script Slots + Stable SlotID\nUB-Free ScriptFieldAccessor (6 Types)"]
        Bridge["SceneScriptBridge\nLate-Spawn OnCreate/OnEnable\nOwner-Tagged Cleanup Before FreeLibrary"]
        Stack --> Bridge
    end

    subgraph UIBridge["2-Way Scoped UI Bridge (DONE M17-A2)"]
        ScriptAPI["ScriptableEntity API\nSetUI / RegisterUIAction / UnregisterUIActions\nRequestPause / IsPaused / RequestQuit\nGetUnscaledDeltaTime / GetTimeScale (M17-B1)"]
        DataCtx["UIDataContext\nValues + Owner-Scoped Actions\nUnregisterActionsByOwner(EntityUUID)"]
        Ctrl["SceneRuntimeControl\nEnd-of-Frame Pause / Scale / Quit / Load"]
        Doc["UIDocument (UI2D)\nProcessInput (Ancestor Visibility)\nMouse Hit-Test Blocks 3D Picking"]
        Canvas["GPU CanvasRenderer\nD3D12 / Vulkan 1.3 / OpenGL\nHostUpload VB/IB, 0 Validation Errors"]

        ScriptAPI --> DataCtx
        ScriptAPI --> Ctrl
        DataCtx <--> Doc
        Doc --> Canvas
    end

    EdBuild --> Stack
    ShipBuild --> Stack
    Bridge --> ScriptAPI
```

### 3.4. 3-Layer Camera System & UE5 Editor Camera State Machine (`M17-D` + `M17-E1`)

```mermaid
flowchart TB
    subgraph Layer1["Layer 1: Camera Data & Optics (M17-D1)"]
        CamComp["CameraComponent\nFOV / OrthoSize, Priority, AspectMode\nViewportRect, ClearMode, TargetTexturePath\nRoll & Scale-Safe Transform Math"]
    end

    subgraph Layer2["Layer 2: Rig, Director & Multi-View GPU (M17-D1 & D2)"]
        Rig["Camera Rig Pipeline\nSpringArm (Jolt SphereCast) -> CameraFollow -> CameraShake"]
        Director["CameraDirector\nPriority Select, glm::slerp + FOV Blend, TAA CameraCut"]
        RTT["RuntimeRenderTargetRegistry\nPre-Main Dependency Order, Cycle Guard, DeviceEpoch"]
        MultiView["RHISceneRenderer & OpenGL\nSecondary RTT Views -> Main View -> PiP Inset"]

        CamComp --> Rig --> Director --> MultiView
        RTT --> MultiView
    end

    subgraph Layer3["Layer 3: UE5 Editor Camera UX (M17-E1)"]
        EdUX["Editor Viewport Tools\nShared DebugDraw Frustum Wireframe + Icon\nCameraPiP Inset, Child-Aware Pilot/Eject\nF Focus, Alt+LMB Orbit, MMB Pan, Fly Speed HUD"]
    end

    MultiView --> EdUX
```

```mermaid
stateDiagram-v2
    [*] --> EditFreeFly
    EditFreeFly --> PilotCamera: Pilot Selected Camera (Child-Aware)
    PilotCamera --> EditFreeFly: Eject Pilot
    EditFreeFly --> PlayGameCam: Enter Play (PIE)
    PilotCamera --> PlayGameCam: Enter Play (PIE)
    PlayGameCam --> PlayEjectedFly: Eject (F8 / Toolbar)
    PlayGameCam --> EditFreeFly: Stop Play
    PlayEjectedFly --> PlayGameCam: Possess Game Camera
    PlayEjectedFly --> EditFreeFly: Stop Play
```

---

## 4. Critical Architectural Invariants

1. **Exact `SimulationPhase`, Fixed/Frame Script Split & `UnscaledDeltaTime` Contract:** M17 integrates strictly with [`SimulationDriver.cpp`](../../../Engine/Scene/src/SimulationDriver.cpp#L55-L72) (`ExecuteCommandBuffer` -> `FrameScripts` [`OnUpdate(dt)`] -> `0..N` fixed ticks [`FixedControls` (`OnFixedUpdate(fixedDt)` + tick-latched `InputActionMap`) -> `Physics` -> `PostStepSync` -> `AnimationVFX`] -> `LatePresentation` [`SpringArm` -> `CameraFollow` -> `CameraShake` -> `CameraDirector` + `OnLateUpdate` + `AudioListener`] -> GPU Render Pipeline -> end-of-frame `SceneRuntimeControl` drain). `SimulationInputAdapter` latches edge-triggered `InputActionMap` presses/releases across frame-to-tick boundaries so multi-tick frames never double-fire single presses and zero-tick frames never drop taps. `SimulationClock`, `Scene`, and `ScriptableEntity` expose both simulation-scaled `Timestep` and `UnscaledDeltaTime`/`TimeScale` so Pause Canvas2D animations and Photo-Mode cameras tick cleanly even at `TimeScale == 0`. `LatePresentation` evaluates `SpringArm`/`CameraDirector` safely even when `ticks == 0` or `dt == 0`, and `SceneRuntimeControl` (`RequestPause`, `SetTimeScale`, `RequestQuit`, `RequestSceneLoad`) drains outside `AdvanceFrame` so scripts never destroy an active `Scene` mid-iteration.
2. **Static-Library / DLL, Owner-Tagging & Tooling Isolation Safety:** Because `Core`, `SceneData`, `Platform`, and `Scene` link statically into both Host and `KiteScripts.dll`:
   - Every global input/action query (`InputActionMap`, `MouseDelta`) crosses an explicit `InputContext` function-pointer table (`Kite_SetInputContext`) with `PlayerIndex` forward support, cursor-lock warp-spike suppression, and `CursorMode::Normal` recovery on Eject/Stop.
   - **Zero untagged cross-DLL callbacks** may be stored in Host containers: every script callback, action binding (`UIDataContext`), event listener (`SceneEventBus`), and field accessor thunk carries an explicit owner identity (`(EntityUUID, SlotID)`) and is torn down deterministically prior to `FreeLibrary` (on both F9 reload and Editor project switch). `Scene::Copy` copies `UIDataContext` values only (`CopyValuesOnly`). Automated tests explicitly verify cross-DLL `entt` component access for all M17 components across Host <-> `KiteScripts.dll`.
   - `ScriptCompiler` (CMake/MSBuild child-process orchestration) is extracted out of `Engine/Scene` runtime core into a dedicated Level 5 Editor-only tooling target (`Kite::ScriptTooling` / `Editor`) in `M17-B2`, keeping `KiteRuntime` completely free of compiler process-spawning code and keeping `Engine/Scene` public Gameplay SDK headers lean for fast F9 hot-reload.
3. **Re-Entrancy-Safe `SceneEventBus` & Structural Command Queue:** `SceneEventBus` dispatches through an owner-tagged, double-buffered event queue with bounded cascaded draining (`maxDrainDepth = 4`), snapshot/deferred unsubscribe semantics inside listener invocation, and structural mutations (`InstantiatePrefab`, `DestroyEntity`, `AddComponent`/`RemoveComponent`) queued cleanly through `SceneCommandBuffer`.
4. **Jolt Physics Correctness:** Disabling an entity removes its body from simulation (`RemoveBody`/`AddBody`), never sleep-only `DeactivateBody()`. Contact collection captures both rigid/sensor bodies (`JPH::ContactListener`) and `CharacterVirtual` (`JPH::CharacterContactListener`) without locking `BodyInterface` on Jolt workers, backed by O(1) `BodyID -> Entity` resolution and active-pair exit synthesis.
5. **Multi-Backend GPU Parity, Shared `DebugDraw` & RT Pass Order:** `CanvasRenderer::Submit` uses explicit layout transitions (no `Undefined` + `LoadOp::LOAD` Vulkan UB) and supports offscreen GL `Framebuffer*` targets; `RHISceneRenderer` isolates `CameraPiP` and `SecondaryCamera` views from `AssetPreview` and Main temporal history; `RuntimeRenderTargetRegistry` renders all `TargetTextureId` cameras **before** the Main camera and `Canvas2D` overlay (with `DeviceEpoch`/scene retirement and self-feedback cycle guards); Editor Camera Frustum wireframes (`M17-E1`) render through `Renderer`'s shared `DebugDraw` line-batch path alongside `PhysicsDebug`; and both `EditorLayer` Play Mode and `RuntimeLayer::OnUpdate` execute through `CameraDirector`.

---

## 5. Cross-Milestone Integration Contracts

Canonical numbering matches [`ROADMAP.md`](../../../ROADMAP.md):

1. **Retired Sample Cleanup:** Deleting legacy `<Kite/Vehicle.hpp>` fixture scripts leaves modular [`Plugins/Vehicle/`](../../../Plugins/Vehicle/) untouched; `PawnControlInputComponent` gives `Plugins/Vehicle` a clean SDK-friendly input sink without coupling `Scene -> Vehicle`.
2. **Superseding Archived Script/Canvas Draft:** Deferred [`SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md`](../../archive/design/deferred/SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md) (`SC-01..SC-04`) is fully absorbed and completed in `M17-A1`–`M17-B2`.
3. **Canvas2D Authoring Boundary ([M18](../MILESTONE_18_CANVAS2D/ARCHITECTURE.md)):** `M17-A2` closes the runtime GPU `Canvas2D` path (Play, Edit/2D, Designer preview, Runtime), unified `UICanvasMapping`, ancestor-aware `ProcessInput`, owner-scoped `UIDataContext` actions, and UI focus suppression; `M18` immediately builds visual Canvas authoring transactions, handles, undo/redo, responsive layout/scroll/keyboard nav, and font/image packaging cleanly on top (with zero dependency on M16 RT, Animation, or VFX).
4. **Skeletal Animation & Physics/Event Contracts ([M19](../MILESTONE_19_ANIMATION/ARCHITECTURE.md)):** `SpringArmComponent`, `CameraComponent`, and attached `PrefabInstanceComponent` subtrees evaluate in `SimulationPhase::LatePresentation` after `SimulationPhase::AnimationVFX` so sockets read posed transforms in the same frame. `M19` directly reuses M17's layer/trigger/ignore-body-filtered `PhysicsScene::CastRay`/`SphereCast` for foot-IK/ground queries (`M19-06.3`), reuses the shared `DebugDraw` line-batch route for skeleton/IK visualization, and publishes animation notify markers through M17's owner-scoped `SceneEventBus` seam (`M19-05.6`) without bumping `KITE_SCRIPT_ABI_VERSION`.
5. **VFX Lifecycle & Event Contracts ([M20](../MILESTONE_20_VFX/ARCHITECTURE.md)):** `M20` consumes `EntityStateComponent` activation/visibility, `LatePresentation` socket alignment, and the `SceneEventBus` trigger seam without modifying core script ABI.
6. **Cooker, Prefab Variants & EditorOnly Stripping ([M21](../MILESTONE_21_COOKER/ARCHITECTURE.md)):** `EntityStateComponent::EditorOnly == true` strips editor-only entities during shipping `.kitepak` packaging and dependency traversal, while `PrefabInstanceComponent` (cleanly replacing `AssemblyComponent`) provides the baseline per-node identity anchor consumed directly by `M21-00` (`M21-A0`) Prefab Variants & Scene Authoring Transactions (Scene Undo/Redo).
7. **Simulation Scale & Dormancy ([M22](../MILESTONE_22_SIMULATION_SCALE/ARCHITECTURE.md)):** `EntityStateComponent::EnabledInHierarchy`, `CameraDirector`, and `PhysicsScene::SetBodyInSimulation` integrate cleanly ahead of `M22` significance throttling and hibernation.
