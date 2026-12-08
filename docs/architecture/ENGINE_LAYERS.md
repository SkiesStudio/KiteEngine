# KiteEngine Layer Architecture & Binary Topology

This document defines **KiteEngine's current module hierarchy, dual-mode binary packaging, boundary rules, and cross-layer runtime pipelines** (reflecting M24 Core Refactor, M31 Navigation, M35 Foliage, M40 Editor UI Extraction, and M47 Hardware Ray Tracing). Every rule listed here is mechanically enforced on all commits by [`scripts/check_architecture.py`](../../scripts/check_architecture.py) against [`scripts/architecture_rules.json`](../../scripts/architecture_rules.json) (`version: "3.0.0"`, `baseline_allowances: []`).

---

## 1. Layer Stack & Module Ownership Overview

KiteEngine enforces a strict, unidirectional **33-module architecture** organized across foundational Levels 0–4 and application Level 5. The **19** L0–L4 engine subsystems compile as `OBJECT` libraries and link into a single dual-mode facade target: **`EngineBundle` (`Kite::Engine`)**.

```mermaid
flowchart TD
    subgraph L5["Level 5 — Applications, Editor UI, Tooling & Gameplay"]
        Editor["Editor (KiteEditor.exe)"]
        Runtime["Runtime (KiteRuntime.exe)"]
        Scripts["Scripts (KiteScripts.dll / Compiled)"]
        EditorUI["EditorUI (Editor/UI — ImGui Host, nanosvg, ProfilerPanel)"]
        PluginServices["PluginServices (SoA TypeBuckets + C-ABI Services)"]
        ScriptTooling["ScriptTooling"]
        Cooker["Cooker (Headless)"]
        KiteCooker["KiteCooker CLI (Headless)"]
    end

    subgraph L4B["Level 4 — Unified Dual-Mode Engine Facade"]
        EngineBundle["EngineBundle (Kite::Engine — KiteEngine.dll / Static Lib)"]
    end

    subgraph L4P["Level 4 — Native Domain Plugins (C-ABI SDK Only)"]
        Terrain["Plugins/Terrain"]
        Spline["Plugins/Spline"]
        Foliage["Plugins/Foliage"]
        Vehicle["Plugins/Vehicle"]
    end

    subgraph L4R["Level 4 — Scene Rendering"]
        SceneRendering["SceneRendering (RenderService, RenderWorker, Nanite, VSM, Atmosphere, RT)"]
    end

    subgraph L3["Level 3 — Scene & Simulation"]
        Scene["Scene (EnTT ECS, WorldPartition, Simulation Bridges)"]
        PhysicsDebug["PhysicsDebug (RHIPhysicsDebugRenderer)"]
    end

    subgraph L2["Level 2 — Resources, Visuals & Plugin Infrastructure"]
        Asset["Asset"]
        Renderer["Renderer (RenderGraph v2, Blackboard, Diagnostics)"]
        Animation["Animation (Pure CPU)"]
        VFX["VFX (Pure CPU)"]
        Project["Project"]
        UI2D["UI2D (ImGui-Free In-Game Canvas)"]
        MatComp["MaterialGraphCompiler (CPU/DXC)"]
        Plugin["Plugin"]
        PluginRuntime["PluginRuntime"]
        PluginSDK["PluginSDK (KiteSDK::Runtime / Editor)"]
    end

    subgraph L1["Level 1 — Hardware, OS & Core Domain Services"]
        Platform["Platform (GLFW / Win32)"]
        RHI["RHI (NVIDIA NRI: D3D12 & Vulkan 1.3 + RayTracing + DXC VFS)"]
        Audio["Audio (miniaudio)"]
        Physics["Physics (Jolt 5.2)"]
        Navigation["Navigation (Recast/Detour)"]
    end

    subgraph L0["Level 0 — Foundation"]
        Core["Core (Log, enkiTS JobSystem, Profiler, Memory, DAG, VFS)"]
        SceneData["SceneData (Generic Scene & Transform Types)"]
    end

    Editor --> EditorUI
    Editor --> Cooker
    Editor --> ScriptTooling
    Editor --> PluginServices
    Editor --> EngineBundle

    Runtime --> PluginServices
    Runtime --> EngineBundle

    Scripts --> EngineBundle
    ScriptTooling --> EngineBundle
    EditorUI --> EngineBundle
    PluginServices --> EngineBundle
    Cooker --> EngineBundle
    KiteCooker --> Cooker
    KiteCooker --> EngineBundle

    Terrain --> PluginSDK
    Spline --> PluginSDK
    Foliage --> PluginSDK
    Vehicle --> PluginSDK

    EngineBundle --> SceneRendering
    EngineBundle --> Scene
    EngineBundle --> PhysicsDebug

    SceneRendering --> Scene
    SceneRendering --> PhysicsDebug
    SceneRendering --> MatComp

    Scene --> SceneData
    Scene --> Physics
    Scene --> Navigation
    Scene --> Renderer
    Scene --> Asset
    Scene --> Animation
    Scene --> VFX
    Scene --> Audio
    Scene --> UI2D
    Scene --> MatComp

    PhysicsDebug --> Physics
    PhysicsDebug --> Renderer
    PhysicsDebug --> RHI

    UI2D --> Renderer
    UI2D --> RHI
    UI2D --> Platform

    MatComp --> Asset
    MatComp --> Renderer
    MatComp --> RHI

    PluginRuntime --> Plugin
    PluginRuntime --> PluginSDK

    Renderer --> RHI
    Renderer --> Platform
    RHI --> Platform

    Platform --> Core
    Audio --> Core
    Physics --> Core
    Navigation --> Core
    Asset --> Core
    Project --> Core
    Animation --> Asset
    VFX --> Asset
    Plugin --> Core
    SceneData --> Core
```

> **Architectural Invariant:** Level 5 modules (`Editor`, `Runtime`, `Scripts`, `EditorUI`, `PluginServices`, `ScriptTooling`, `Cooker`, `KiteCooker`) link `Kite::Engine` rather than individual L0–L4 targets, preventing duplicate singletons and ODR/heap-boundary splits across DLL boundaries.

---

## 2. Dual-Mode Binary Topology (`KITE_BUILD_SHARED_ENGINE`)

`Engine/EngineBundle` exposes the L0–L4 engine API in two binary topologies controlled by `KITE_BUILD_SHARED_ENGINE`:

```mermaid
flowchart LR
    subgraph DevMode["Editor / Dev / Test Mode (KITE_BUILD_SHARED_ENGINE=ON, KITE_ENABLE_PROFILER=1)"]
        direction TB
        DevCore["19 L0-L4 OBJECT Libraries"]
        DevDLL["KiteEngine.dll (KITE_BUILDING_ENGINE_DLL)"]
        DevGLFW["glfw3.dll (SHARED)"]
        DevScripts["KiteScripts.dll (Hot-Reloaded, KITE_USE_ENGINE_DLL)"]
        DevEditor["KiteEditor.exe / Test Executables"]

        DevCore --> DevDLL
        DevGLFW --> DevDLL
        DevDLL --> DevEditor
        DevDLL --> DevScripts
        DevScripts -. "FreeLibrary / F9 Hot-Reload" .-> DevEditor
    end

    subgraph ShipMode["Shipping Runtime Mode (KITE_BUILD_SHARED_ENGINE=OFF, KITE_ENABLE_PROFILER=0)"]
        direction TB
        ShipCore["19 L0-L4 OBJECT Libraries"]
        ShipLib["KiteEngine.lib (Static Archive)"]
        ShipStaticGLFW["glfw3 Static + Jolt + NRI"]
        ShipScripts["Compiled Project Scripts (RuntimeScripts.cpp)"]
        ShipPlugins["Frozen Static Plugins (StaticModules.cmake)"]
        ShipExe["KiteRuntime.exe (Monolithic Executable, KITE_SHIPPING)"]

        ShipCore --> ShipLib
        ShipStaticGLFW --> ShipLib
        ShipLib --> ShipExe
        ShipScripts --> ShipExe
        ShipPlugins --> ShipExe
    end
```

### Dual-Mode Guarantees Enforced by CI & Export Gates

| Aspect | Editor / Dev / Tests (`KITE_BUILD_SHARED_ENGINE=ON`) | Shipping `KiteRuntime.exe` (`KITE_BUILD_SHARED_ENGINE=OFF`) |
| :--- | :--- | :--- |
| **Core Packaging** | `KiteEngine.dll` exports `KITE_API` (`__declspec(dllexport)` / `dllimport`) | Monolithic static archive linked directly into `KiteRuntime.exe` |
| **GLFW Linkage** | Shared (`glfw3.dll`) shared across `KiteEngine.dll` and `EditorUI` | Static (`GLFW_LIBRARY_TYPE=STATIC`); `dumpbin /dependents` must not import `glfw3.dll` or `Kite*.dll` |
| **Scripting** | Hot-reloadable `KiteScripts.dll` linked against `Kite::Engine` | Directly compiled into `KiteRuntimePlayer` via generated `RuntimeScripts.cpp` |
| **Plugins** | Host SDK dynamic modules via `PluginRuntime` + `PluginServices` | Frozen plugin graph via `KITE_RUNTIME_PLUGIN_GRAPH` + `Runtime/StaticModules.cmake` |
| **Profiler & ImGui** | `KITE_ENABLE_PROFILER=1` + `ProfilerPanel` in `Editor/UI` (`KiteEditorUI`) | `KITE_ENABLE_PROFILER=0`; `ProfilerSession` absent from `KiteRuntime.map`; `ImGui` & `Jolt/` headers forbidden in `Runtime` |

---

## 3. Complete 33-Module Boundary Matrix

The table below reflects the exact layer assignment and `allowed_target_links` declared in [`scripts/architecture_rules.json`](../../scripts/architecture_rules.json):

| Layer Group | Module | Source Root | Allowed Target Links (`CMake`) | Key Boundary Constraint |
| :--- | :--- | :--- | :--- | :--- |
| **Level 0** | `Core` | `Engine/Core` | `spdlog::spdlog`, `enkiTS`, `KiteLZ4` | Zero upward includes; forbids `GLFW/`, `imgui.h`, `Jolt/`, `NRI`, `NRD`, `Extensions/` |
| **Level 0** | `SceneData` | `Engine/SceneData` | `Kite::Core` | May depend only on `Core` |
| **Level 1** | `Platform` | `Engine/Platform` | `Kite::Core`, `glfw`, `comdlg32`, `gdi32` | Forbids `imgui.h` and L2+ consumers |
| **Level 1** | `RHI` | `Engine/RHI` | `Kite::Core`, `Kite::Platform`, `NRI`, `Slang::Compiler`, `delayimp` | Forbids `entt/`, `Jolt/`, `imgui.h` and consumers |
| **Level 1** | `Audio` | `Engine/Audio` | `Kite::Core` | Pure audio via `miniaudio`; forbids RHI/Renderer |
| **Level 1** | `Physics` | `Engine/Physics` | `Kite::Core`, `Jolt` | Forbids `GLFW/`, `imgui.h`, `NRI`, `NRD`, `Asset`, `Scene`, `Navigation` |
| **Level 1** | `Navigation` | `Engine/Navigation` | `Kite::Core`, `KiteRecastNavigation` | Pure Recast/Detour navigation; zero upward `Scene`/Plugin/Physics deps |
| **Level 2** | `Asset` | `Engine/Asset` | `Kite::Core`, `KiteMeshOptimizer` | CPU-only; forbids `Renderer`, `RHI`, `Navigation`, `Scene`, `EditorUI` |
| **Level 2** | `Renderer` | `Engine/Renderer` | `Kite::Core`, `Kite::Platform`, `Kite::RHI` | Backend-agnostic graph/diagnostics; no `Scene` |
| **Level 2** | `Animation` | `Engine/Animation` | `Kite::Core`, `Kite::Asset`, `KiteMeshOptimizer` | Pure CPU; forbids GPU, `Physics`, `Scene`, `entt/`, `Jolt/` |
| **Level 2** | `VFX` | `Engine/VFX` | `Kite::Core`, `Kite::Asset` | Pure CPU; forbids GPU, `Physics`, `Scene`, `entt/`, `Jolt/` |
| **Level 2** | `Project` | `Engine/Project` | `Kite::Core` | Project manifest only |
| **Level 2** | `UI2D` | `Engine/UI2D` *(headers `Engine/UI2D/include/Kite/UI`, sources `Engine/UI2D/src`)* | `Kite::Core`, `Kite::Platform`, `Kite::Renderer`, `Kite::RHI` | In-game Canvas UI runtime; strictly forbids `imgui.h`, `Jolt/`, `EditorUI`, `Scene` |
| **Level 2** | `Plugin` | `Engine/Plugin` | `Kite::Core` | Base plugin descriptors & discovery |
| **Level 2** | `PluginRuntime` | `Engine/PluginRuntime` | `Kite::Plugin`, `Kite::PluginSDK`, `dl` | Dynamic/static plugin lifecycle host |
| **Level 2** | `PluginSDK` | `Engine/PluginSDK` | `Kite::PluginSDK`, `Kite::RuntimeHost` | Pure opaque C-ABI gateway; forbids `Core`, `entt/`, `Jolt/`, `GLFW/`, `imgui.h` |
| **Level 2** | `MaterialGraphCompiler` | `Engine/MaterialGraphCompiler` | `Kite::Core`, `Kite::Asset`, `Kite::Renderer`, `Kite::RHI` | Pure lowering/DXC reflection; forbids `Scene`, `Physics`, `entt/`, `Jolt/` |
| **Level 3** | `Scene` | `Engine/Scene` | `Kite::SceneData`, `Kite::Core`, `Kite::RHI`, `Kite::Renderer`, `Kite::Animation`, `Kite::Physics`, `Kite::Navigation`, `Kite::Asset`, `Kite::Audio`, `Kite::VFX`, `Kite::UI2D`, `Kite::MaterialGraphCompiler` | EnTT simulation & scene graph; forbids `EditorUI`, `SceneRendering`, `PhysicsDebug`, hosts |
| **Level 3** | `PhysicsDebug` | `Engine/PhysicsDebug` | `Kite::Physics`, `Kite::Renderer`, `Kite::RHI` | Consumes Jolt debug primitives + RHI without `Scene` or `imgui.h` |
| **Level 4** | `SceneRendering` | `Engine/SceneRendering` | `Kite::Scene`, `Kite::MaterialGraphCompiler`, `Kite::SceneData`, `Kite::Core`, `Kite::RHI`, `Kite::Renderer`, `Kite::Animation`, `Kite::Physics`, `Kite::PhysicsDebug`, `Kite::Asset`, `Kite::Audio`, `Kite::VFX`, `Kite::UI2D` | Owns `RenderService`, `RenderWorker`, `SceneExtraction`, and all RHI/RT render passes |
| **Level 4** | `EngineBundle` | `Engine/EngineBundle` | All **19** L0–L4 OBJECT modules above (`Kite::Core`..`Kite::SceneRendering`) | Exposed to Level 5 as `Kite::Engine`; forbids `imgui.h` and `ImGuizmo.h` |
| **Level 4 Plugins** | `Spline` | `Plugins/Spline` | `KiteSDK::Runtime`, `KiteSDK::Editor`, `SplineRuntime` | C-ABI isolated (`PluginSDK` only) |
| **Level 4 Plugins** | `Terrain` | `Plugins/Terrain` | `KiteSDK::Runtime`, `KiteSDK::Editor`, `TerrainRuntime` | C-ABI isolated (cross-plugin comms via `PluginBusServiceId = 10`) |
| **Level 4 Plugins** | `Foliage` | `Plugins/Foliage` | `KiteSDK::Runtime`, `KiteSDK::Editor`, `FoliageRuntime` | C-ABI isolated (`PluginSDK` + `PluginBus` contracts) |
| **Level 4 Plugins** | `Vehicle` | `Plugins/Vehicle` | `KiteSDK::Runtime`, `KiteSDK::Editor`, `VehicleRuntime` | C-ABI isolated (`PluginSDK` only) |
| **Level 5** | `PluginServices` | `Engine/PluginServices` | `Kite::Engine`, `Kite::RuntimeHost` | SoA `TypeBucket` host bridging plugins to `Scene` / `EditorUI` without `SceneRendering` or `PhysicsDebug` |
| **Level 5** | `EditorUI` | `Editor/UI` (`KiteEditorUI`) | `Kite::Engine`, `glfw`, `d3d12`, `dxgi`, `d3dcompiler`, `Vulkan::Vulkan` | Owns `ImGui`, `nanosvg` `EditorIconAtlas`, Studio panels, and `ProfilerPanel`; strictly forbids `Jolt/` headers |
| **Level 5** | `ScriptTooling` | `Engine/ScriptTooling` | `Kite::Engine` | Editor script codegen/build helper; no `Scene`, `EditorUI`, or `Renderer` |
| **Level 5** | `Cooker` | `Engine/Cooker` | `Kite::Engine`, `KiteBCnEncode` | Headless cook/lint/export lib; forbids `imgui.h`, `GLFW/`, `RHIDevice::Init` |
| **Level 5** | `KiteCooker` | `Tools/KiteCooker` | `Kite::Cooker`, `Kite::Engine` | Headless CLI; forbids `EditorUI`, `Renderer`, `RHI`, `Physics`, `RHIDevice::Init` |
| **Level 5** | `Editor` | `Editor` | `Kite::Engine`, `Kite::Cooker`, `Kite::EditorUI`, `Kite::PluginServices`, `Kite::EditorHost`, `Kite::ScriptTooling` | Authoring IDE; accesses domain plugins only through SDK registrations |
| **Level 5** | `Scripts` | `Editor/src/Scripts` | `Kite::Engine` | Gameplay DLL; forbids `EditorUI`, `Editor`, `Runtime`, `imgui.h`, `Jolt/` |
| **Level 5** | `Runtime` | `Runtime` | `Kite::Engine`, `Kite::RuntimePlayer`, `Kite::PluginServices` | Standalone player; forbids `EditorUI`, `Editor`, `Cooker`, `imgui.h`, `Jolt/` |

---

## 4. Key Cross-Layer Runtime Pipelines & Firewalls

```mermaid
flowchart LR
    subgraph ShaderFlow["1. Virtual Shader Filesystem and Parity"]
        HLSL["Engine/Resources/Shaders/*.hlsl + .hlsli"]
        Pak["Data.kitepak (shaders/)"]
        ShadLib["RHIShaderLibrary (Level 1 RHI)"]
        DXCHandler["VfsDxcIncludeHandler (IDxcIncludeHandler)"]
        ShadComp["RHIShaderCompiler (DXC DXIL + SPIR-V + lib_6_6 RT)"]
        Prewarmer["ShaderPrewarmer (Level 5 Cooker)"]

        HLSL --> ShadLib
        Pak --> ShadLib
        ShadLib --> DXCHandler
        DXCHandler --> ShadComp
        ShadComp --> Prewarmer
    end

    subgraph ProfFlow["2. Pass-Agnostic GPU + CPU Profiling"]
        RS["RenderService (Level 4 SceneRendering)"]
        RG["RenderGraph + IRenderGraphPassObserver (Level 2 Renderer)"]
        CmdBuf["RHICommandBuffer Counters + NRI Queries (512)"]
        ProfSess["ProfilerSession (Level 0 Core)"]
        ProfPanel["ProfilerPanel UI (Level 5 EditorUI — No Jolt/ImGui Header)"]

        RS --> RG
        RG --> CmdBuf
        CmdBuf --> ProfSess
        ProfSess --> ProfPanel
    end

    subgraph DebugFlow["3. Unified Depth-Tested and X-Ray Debug Draw"]
        DDSettings["ViewportDebugDrawSettings (Level 2 Renderer)"]
        Extract["SceneExtraction (Bounds, Lights, Probes, RT/VSM/Atmo Channels)"]
        WorldLines["RenderWorld::DebugLines"]
        PhysDbg["RHIPhysicsDebugRenderer (Dual Buckets: DepthTest True/False)"]

        DDSettings --> Extract
        Extract --> WorldLines
        WorldLines --> PhysDbg
    end
```

### Notable Header & Source Isolation Rules (`scripts/architecture_rules.json`)

1. **Concrete Renderer Firewall (`m14_boundary_rules`):** `Editor`, `Runtime`, `EditorUI`, and `Scripts` are forbidden from including `Kite/RHISceneRenderer.hpp`; all Level 5 callers interact exclusively through `RenderService` ([`RenderService.hpp`](../../Engine/SceneRendering/include/Kite/RenderService.hpp)).
2. **Jolt Isolation in UI & Runtime (`forbidden_vendor_includes`):** `EditorUI` ([`ProfilerPanel.hpp`](../../Editor/UI/include/Kite/ProfilerPanel.hpp)), `UI2D`, `Runtime`, and `Scripts` are strictly forbidden from including `Jolt/`. Physics telemetry flows through pure POD structs (`ProfilerPhysicsTelemetrySnapshot` in [`Profiler.hpp`](../../Engine/Core/include/Kite/Profiler.hpp) and [`RenderDiagnostics.hpp`](../../Engine/Renderer/include/Kite/RenderDiagnostics.hpp)).
3. **ImGui & `nanosvg` Firewall Across Core Engine & Runtime:** Every L0–L4 module (including `UI2D`, `PluginSDK`, `EngineBundle`, and all Plugins) plus `Runtime`, `Scripts`, `Cooker`, and `KiteCooker` are strictly forbidden from including `imgui.h`. Only Level 5 `Editor/UI` (`KiteEditorUI`) and `Editor` use Dear ImGui (`nanosvg` stays private to `KiteEditorUI`).
4. **Headless Cooker Firewall (`forbidden_source_patterns`):** `Cooker`, `KiteCooker`, and `MaterialGraphCompiler` forbid `RHIDevice::Init`, guaranteeing zero GPU initialization during offline cooking/export.
5. **UI Render-Free Header Verification:** Regression test `Test_ProfilerPanelHeaderGuard.cpp` compiles against `ProfilerPanel.hpp` and verifies neither `JPH_NAMESPACE_BEGIN` (Jolt) nor `IMGUI_VERSION` (ImGui) is pulled transitively.

---

## 5. Architecture Verification Command

Run the zero-allowance checker at any time under the inactivity watchdog:

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
```
