# Native Scripting Guide

Navigation: [documentation hub](../README.md).

For the implemented registry/DLL contracts, reload failure paths and worker-thread callback behavior, see [SDD: Native scripts](../architecture/SDD.md#10-native-scripts-and-dll-boundary) and [reload sequence](../architecture/RUNTIME_FLOWS.md#7-windows-script-compilation-and-reload). C-linkage exports pass C++ metadata with runtime ABI validation (`KITE_SCRIPT_ABI_VERSION = 4`).

The build handshake also checks compiler, Debug/Release, STL exception mode,
iterator debug level and CRT linkage. Rebuild all script modules after ABI changes.
Reload covers edit, Play and private scenes; a bind failure after commit stops
simulation and retains the new module for safe cleanup.

`OnUpdate` runs once per admitted gameplay frame with scaled simulation dt.
Use `OnFixedUpdate` for controls/physics and `OnLateUpdate` for presentation.
Gameplay suspends at speed zero and while paused; an explicit Step performs one
complete fixed tick. Tick input includes `Input::IsKeyJustPressed` and
`IsKeyJustReleased`; edges survive zero-tick frames and are consumed once.

The development toolbar compiles the configured `KiteScripts` module; it does not
turn an arbitrary header created in the asset browser into a compiled module.
Selected static exports discover project `Scripts/` headers and `.cpp` sources;
register script classes with `KITE_REGISTER_SCRIPT`. Keep shipping gameplay code
there and verify it with `KiteRuntime --check-content`. The player has no script
DLL; Editor development retains its separately validated generation-swap path.
See [plugin/static authoring](../design/PLUGIN_SDK_AUTHORING.md) and
[architecture acceptance](ARCHITECTURE_ACCEPTANCE.md) for the product boundaries.

KiteEngine adopts a high-performance **Hybrid ECS / C++ Native Scripting Architecture**. By writing gameplay code directly in native C++20, your game achieves zero language-bridge overhead, direct SIMD vectorization, and seamless integration with Jolt Physics and EnTT ECS—all while maintaining the ergonomic component-attachment workflows of modern engines.

---

## 🏛️ Scripting Architecture Overview

```plaintext
┌────────────────────────────────────────────────────────────────────────────────────────┐
│                              KITE ENGINE SCRIPTING STACK                               │
├───────────────────────────────────┬────────────────────────────────────────────────────┤
│    LAYER A: MACHINE CONTROLLERS   │            LAYER B: MECHANICAL SYSTEMS             │
│      (OOP - ScriptableEntity)     │            (DOD - Pure EnTT Component)             │
├───────────────────────────────────┼────────────────────────────────────────────────────┤
│ • Low entity count (1 - 50)       │ • Massive bulk entity count (100 - 50,000 parts)   │
│ • Player, Camera, Turrets, Drones │ • Mechanical Hinges, Pistons, Rotors, Debris       │
│ • Intuitive Lifecycle Hooks       │ • Batch memory iteration via registry.view().each()│
│ • Unity-like Component Attachment │ • 100% Cache-friendly, Zero vtable, Maximum SIMD   │
└───────────────────────────────────┴────────────────────────────────────────────────────┘
```

User scripts reside in `Editor/assets/scripts/` and compile into a standalone dynamic shared library: **`KiteScripts.dll`**.

---

## 📜 The `ScriptableEntity` Base Class

Every gameplay script inherits from `Kite::ScriptableEntity` ([`Engine/Scene/include/Kite/ScriptableEntity.hpp`](../../Engine/Scene/include/Kite/ScriptableEntity.hpp)).

### Standard Lifecycle Hooks
```cpp
#pragma once
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/Input.hpp>

class DroneController : public Kite::ScriptableEntity {
public:
    // 1. Called once when the entity is instantiated in Play Mode
    void OnCreate() override {
        // Cache child components or entity references for O(1) runtime access
        m_Propeller = FindChildByTag("Propeller");
    }

    // 2. Called at fixed 60Hz intervals during FramePhase::FixedControls ahead of physics
    void OnFixedUpdate(Kite::Timestep ts) override {
        if (Kite::Input::IsKeyPressed(Kite::KeyCode::Space)) {
            // Apply physics forces/torques or update controller velocities
            if (HasComponent<Kite::RigidBody3D>()) {
                // Manipulate physics body
            }
        }
    }

    // 3. Called every variable display frame during FramePhase::FrameScripts
    void OnUpdate(Kite::Timestep ts) override {
        // General gameplay logic, animations, visual timers
    }

    // 4. Called after physics and animation evaluation during FramePhase::LatePresentation
    void OnLateUpdate(Kite::Timestep ts) override {
        // Camera following, post-physics bone sync, final orientation clamps
    }

    // 5. Current legacy hook (Scheduled for removal in M17-01 in favor of M17-03 Canvas2D SetUI / RegisterUIAction)
    void OnImGuiRender() override {
        // Legacy editor-only fallback; avoid for new HUDs — author in Canvas2D (.kiteasset / UIDataContext)
    }

    // 6. Called when simulation stops or entity is destroyed
    void OnDestroy() override {
        // Cleanup runtime state
    }

private:
    Kite::Entity m_Propeller;
};
```

---

## 🔍 Static Reflection via `KITE_SCRIPT_FIELDS`

KiteEngine includes a lightweight, macro-driven static reflection system that automatically surfaces class variables as interactive controls in the Editor Inspector:

```cpp
class DroneController : public Kite::ScriptableEntity {
public:
    // Expose tunable properties
    float FlightSpeed = 15.0f;
    int BatteryLevel = 100;
    bool TurboMode = false;
    glm::vec3 HoverOffset = { 0.0f, 2.5f, 0.0f };
    std::string CallSign = "Valkyrie-1";
    Kite::UUID TargetBeacon = 0;

    // Macro reflection block (MUST be declared under 'public:')
    KITE_SCRIPT_FIELDS(DroneController,
        KITE_FIELD(FlightSpeed, 1.0f, 50.0f, "Maximum flight speed in m/s"),
        KITE_FIELD(BatteryLevel, 0, 100, "Remaining battery percentage"),
        KITE_FIELD(TurboMode, "Enable afterburner thrusters"),
        KITE_FIELD(HoverOffset, "Target hovering height offset"),
        KITE_FIELD(CallSign, "Radio handle for the drone"),
        KITE_FIELD_ENTITY(TargetBeacon, "Reference to leader beacon entity")
    )
};

// Register script with the central registry
KITE_REGISTER_SCRIPT(DroneController);
```

### Supported Reflected Types:
1. `KITE_FIELD(var, min, max, tooltip)`: Floats and Integers with interactive drag sliders and bounding limits.
2. `KITE_FIELD(var, tooltip)`: Bools (checkboxes), `glm::vec3` (3-axis colored sliders), and `std::string` (text inputs).
3. `KITE_FIELD_ENTITY(var, tooltip)`: 64-bit Entity UUIDs. Renders an interactive Entity Reference slot with drag-and-drop support from the Scene Hierarchy tree.

> [!IMPORTANT]
> The `KITE_SCRIPT_FIELDS` macro **must always be placed under `public:` visibility**. KiteEngine's C++20 concept requires public access to `RegisterFields()`:
> ```cpp
> template<typename T>
> concept HasScriptFields = requires(ScriptFieldRegistry& reg) { T::RegisterFields(reg); };
> ```

---

## 🔄 Dynamic In-Editor Script Hot-Reloading (`F9`)

KiteEngine allows you to modify C++ code and see changes in the running editor without restarting. The reload manager enforces an ABI version handshake (`KITE_SCRIPT_ABI_VERSION = 4`):

```mermaid
sequenceDiagram
    autonumber
    participant Dev as Developer
    participant Editor as KiteEditor
    participant Compiler as Background Compiler Thread
    participant Manager as ScriptHotReloadManager
    participant DLL as KiteScripts_Runtime_<timestamp>.dll

    Dev->>Editor: Edit C++ Code & Press F9 (Compile)
    Editor->>Compiler: Trigger async CMake build (--target KiteScripts)
    Compiler->>Compiler: Compile C++ to KiteScripts.dll
    Compiler-->>Editor: Build Succeeded Notification
    Editor->>Manager: ReloadScripts()
    Manager->>DLL: Copy KiteScripts.dll to unique timestamped shadow DLL
    Manager->>DLL: LoadLibrary(shadow_dll) (Bypasses Windows LNK1104 file lock)
    Manager->>DLL: Validate GetScriptABIVersion() == 4
    Manager->>Manager: Serialize active script fields to memory
    Manager->>Editor: Re-bind new vtables and restore serialized field values
    Editor-->>Dev: [OK] Scripts reloaded after validation
```

---

## 🛠️ Step-by-Step: Creating a New Script

### Step 1: Create the Script Template
In the **Content Browser** panel, navigate to your scripts directory (e.g., `assets/scripts/`), right-click blank space, and select **`Create -> C++ Script (.hpp)`**. Name your script `TurretController.hpp`.

### Step 2: Implement Logic & Reflection
Open the generated file in your preferred IDE (Visual Studio, VS Code, CLion):
```cpp
#pragma once
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/Input.hpp>

class TurretController : public Kite::ScriptableEntity {
public:
    float RotationSpeed = 90.0f;
    float MaxPitch = 45.0f;

    void OnUpdate(Kite::Timestep ts) override {
        if (Kite::Input::IsKeyPressed(Kite::KeyCode::Left)) {
            auto& tc = GetComponent<Kite::TransformComponent>();
            tc.Rotation = glm::angleAxis(glm::radians(RotationSpeed * ts.GetSeconds()), glm::vec3(0, 1, 0)) * tc.Rotation;
        }
    }

    KITE_SCRIPT_FIELDS(TurretController,
        KITE_FIELD(RotationSpeed, 10.0f, 360.0f, "Turret yaw rotation speed in degrees/sec"),
        KITE_FIELD(MaxPitch, 0.0f, 85.0f, "Maximum barrel elevation pitch")
    )
};

KITE_REGISTER_SCRIPT(TurretController);
```

### Step 3: Compile and Attach
1. In KiteEditor, press **`F9`** or click the **`[🔨 Compile]`** toolbar button.
2. Select any entity in the **Scene Hierarchy**.
3. In the **Properties** panel, click **`+ Add Component -> Scripts -> TurretController`** (or drag `TurretController.hpp` directly from the Content Browser onto the entity in the 3D Viewport).
4. Tune `RotationSpeed` via the slider in the Inspector.
5. Press **`F5` (Play)** to test your script live!

---

## 📌 Current Scripting Boundaries & Planned Expansion

In the current implementation:
- Each entity holds at most **one** `NativeScriptComponent` instance directly in the EnTT registry, and `SceneSerializer` currently drops custom script fields on save. Milestone 17 (`M17-01`–`M17-06`, clean cutover with zero backward compat) deletes `NativeScriptComponent`, `OnImGuiRender()`, `Kite_SetImGuiContext`, and broken `<Kite/Vehicle.hpp>` test fixtures, replacing them with UB-free `ScriptFieldAccessor`, copy-safe multi-script `ScriptStackComponent`, full field serialization + `EntityRef` UUID remap, unified `<ProjectRoot>/Scripts/` compilation, and two-way GPU `Canvas2D` (`SetUI` / scoped `RegisterUIAction`).
- `OnCollisionEnter`/`OnTriggerEnter` physics callbacks, `SceneEventBus` typed gameplay events, `Enabled`/`ActiveInHierarchy` toggling (`OnEnable`/`OnDisable`), gameplay `InputActionMap` bindings, and lightweight `PlayerController` possession are scheduled in Stage 2 (`M17-07`–`M17-09`).

These extensions are specified in [Core System Architecture](../design/CAMERA_AND_ACTOR_ARCHITECTURE.md#4-part-i--actor-scripting--canvas2d-framework) ([Script & Canvas Purity](../design/CAMERA_AND_ACTOR_ARCHITECTURE.md#45-scriptableentity-purity--unified-gpu-canvas2d-bridge)) and scheduled in [Milestone 17](../milestones/MILESTONE_17_CORE_SYSTEMS/PLAN.md#phase-461-scripting-cleanup-and-core-refactor).
