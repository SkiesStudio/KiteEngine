# Milestone 41 — Plugin Editor UI Platform, Activity Rail, Exclusive Viewport Modes & Authoring Tool Drawers Architecture

- **Status:** **Completed & Verified** (`b7974420`..`daea9012`, `Phase 70.0`–`70.2` — `3` Release Waves / `6` Batches `M41-A0`..`M41-C2` / `12` Atomic Checkpoints `M41-A0.1`..`M41-C2.2`, covering `10` Canonical Requirements `C41-01`..`C41-10`; see [`M41_CLOSURE_REPORT.md`](../../reviews/M41_CLOSURE_REPORT.md)).
- **Baseline:** Post-[M40 Editor UI Architecture & Redesign](../MILESTONE_40_EDITOR_UI_ARCHITECTURE_AND_REDESIGN/ARCHITECTURE.md) (`KiteEditorUI`, `EditorIconAtlas` `nanosvg` pipeline, 5-tier Graphite + Warm Amber `#D89A3C` `EditorTheme`, `EditorWidgets`), [M33 Production Terrain & Spline](../MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md) (`SDK::EditorViewportToolServiceId = 8`, `Plugins/Terrain`, `Plugins/Spline`), [M34 Advanced World & Streaming](../MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/ARCHITECTURE.md) (`TerrainLayerPanel`, `Junction`, `WaterRibbon`), and [M35 Production Foliage](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) (`Plugins/Foliage`). Zero hard dependencies on `M29`, `M29B`, `M29C`, `M30`, or `M36`–`M39`.
- **Scheduling & Handoffs:** Runs in **Era 7** directly atop **M40** (`KiteEditorUI`) and **M33–M35** (`Plugins/Terrain`, `Plugins/Spline`, `Plugins/Foliage`, `Plugins/Vehicle`), transforming plugin authoring UX from Inspector-only controls into a cohesive **Godot/Blender-style Activity Rail + UE5 Exclusive Viewport Mode + Dockable Tool Drawer** platform while preserving strict C-ABI isolation (`0` `imgui.h` or `nanosvg` leakage into plugins, `PluginSDK`, `PluginServices`, or `KiteRuntime`).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 5 Resolved Plugin UX Gaps

Today, KiteEngine plugins (`Terrain`, `Spline`, `Foliage`, `Vehicle`) already expose rich authoring logic via [`SDK::EditorServices::RegisterInspector`](../../../Engine/PluginSDK/include/Kite/SDK/CoreTypes.hpp#L93-L102) and [`SDK::EditorViewportToolService`](../../../Engine/PluginSDK/include/Kite/SDK/EditorViewportTool.hpp#L84-L116), but all plugin UI is buried inside [`SceneHierarchyPanel::DrawComponents`](../../../Editor/UI/src/EntityInspector.cpp#L102-L371). Clicking empty space closes the Inspector and hides sculpting controls; multiple plugins share no exclusive Viewport Mode arbitration; and `Foliage` has no interactive viewport brush tool. **Milestone 41** resolves **5 structural UX and C-ABI gaps**:

1. **Host-Owned Plugin Panel & Mode ABI (`SDK::EditorPanelServiceId = 12`, `C41-01`, `C41-02`):**
   - [`CoreTypes.hpp`](../../../Engine/PluginSDK/include/Kite/SDK/CoreTypes.hpp#L14-L26) defines service IDs `1..11` (`AssetIOServiceId = 11` highest) and [`EditorServices`](../../../Engine/PluginSDK/include/Kite/SDK/CoreTypes.hpp#L93-L102) exposes only `RegisterInspector`, `Text`, `DragFloat`, and `Button`.
   - *Resolution:* Introduce `Engine/PluginSDK/include/Kite/SDK/EditorPanel.hpp` (`SDK::EditorPanelServiceId = 12`, included by [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp) and covered by [`Engine/PluginSDK/CMakeLists.txt`](../../../Engine/PluginSDK/CMakeLists.txt) SHA-256 fingerprint). Plugins register `StructSize`-tiered POD descriptors (`EditorPanelDescPOD`: `PanelId` enforcing `<plugin-id>/` prefix, `Title`, `IconName`, `Kind = ViewportMode | UtilityPanel`, `PreferredSlot = LeftToolDrawer | RightDock | BottomDock`, `LinkedViewportToolId`, `TargetComponentTypeId`, `OnActivated`, `OnDeactivated`, `Draw`) backed by `RegistrationRegistry::RegisterFor` leases for leak-free unload/reload.

2. **Hybrid Activity Rail + UE5 Exclusive Viewport Modes + Dockable Tool Drawer (`C41-04`, `C41-05`, `C41-06`):**
   - [`EditorLayer.cpp`](../../../Editor/src/EditorLayer.cpp#L737-L797) manages `KiteMainDockspace` (`dock_left`, `dock_main`, `dock_right`, `dock_bottom`) without a dedicated tool rail or exclusive mode state machine.
   - *Resolution:* Render a slim **`38px` vertical Plugin Activity Rail** at the far-left edge of the workspace dock container (automatically collapsing to **`0px`** when `0` plugin panels are registered). The rail is split into two zones:
     - **Top Zone (Exclusive Viewport Modes):** Default **`Select`** icon plus one icon per registered `ViewportMode` (`Terrain`, `Foliage`, `Spline`, etc.). Exactly one mode is active at any time (highlighted with M40 **Warm Amber `#D89A3C`**). Activating a mode opens its dockable Tool Drawer (`dock_left` / `dock_right` user-dockable), sets `ExplicitActiveViewportToolId` to `LinkedViewportToolId`, and displays a compact Viewport HUD pill (`Mode: <Title> [Exit]`). Pressing `Esc` or clicking the active icon returns cleanly to `Select`. Entering **Play Mode** automatically suspends edit-only modes and restores or stays safe without stale tool captures.
     - **Bottom Zone (Utility Panels):** Independent toggles for `UtilityPanel` plugins (e.g., `Vehicle Telemetry`, future `Weather` / `AI`) that open dockable windows without exiting the active Viewport Mode. All registered panels also sync with `Window -> Plugin Tools` in [`EditorMenuBar.cpp`](../../../Editor/src/Services/EditorMenuBar.cpp).

3. **Rich M40-Themed C-ABI Widget & Drag-Drop Library (`C41-03`):**
   - [`PluginEditorServices.cpp`](../../../Editor/src/PluginEditorServices.cpp#L65-L124) currently implements only basic `DragFloat`/`Button`/`Text`/`Checkbox`/`Combo`/`SliderFloat` and a raw text-only `AssetPicker`.
   - *Resolution:* Expand `EditorPanelService` with host-drawn, M40-styled layout & input widgets rendered strictly on the Editor host using [`EditorTheme.hpp`](../../../Editor/UI/include/Kite/EditorTheme.hpp) and [`EditorWidgets.hpp`](../../../Editor/UI/include/Kite/EditorWidgets.hpp): `SectionHeader`, `Separator`, `SameLine`, `Spacing`, `BeginDisabled`/`EndDisabled`, `BeginTabBar`/`BeginTabItem`/`EndTabItem`/`EndTabBar`, `TextColored`, `Tooltip`, `SegmentedButtons` (rapid brush/mode pill grids), `ToggleButton`, `DragInt`, `SliderInt`, `ColorEdit4`, `InputText`, and `AssetDropPicker` (accepting `CONTENT_BROWSER_ITEM` drag-and-drop payloads matching [`EditorAssetSpawnHelper.cpp`](../../../Editor/UI/src/EditorAssetSpawnHelper.cpp) plus valid extension filtering).

4. **Target Auto-Discovery & Zero-Friction Entity Creation (`C41-02`, `C41-07`):**
   - Previously, `ToolIsActive` and `ToolOnViewportEvent` in [`TerrainPluginEditor.cpp`](../../../Plugins/Terrain/Editor/src/TerrainPluginEditor.cpp#L132-L208) required the user to keep the Terrain entity selected in Hierarchy; losing selection made sculpting stop and hid the UI.
   - *Resolution:* Expose `FindEntitiesWithComponent` (`O(1)` lookup over [`PluginServicesInternal.hpp`](../../../Engine/PluginServices/src/PluginServicesInternal.hpp#L76-L82) SoA `TypeBucket`s), `SelectEntity`, and `CreateEntityWithComponent` (host-executed inside a `SceneTransactionHistory` Undo scope, auto-selecting the new entity). `EditorPanelContextPOD` supplies `(ActiveSceneId, SelectedEntity, PrimaryTargetEntity)`, and `PluginServiceSession::QueryViewportToolCapture` / `DispatchViewportToolFrame` route events to the active mode's explicit `PrimaryTargetEntity` even when Hierarchy selection changes or clears. Empty scenes show a one-click `+ Create <Component> Entity` onboarding button inside the Tool Drawer.

5. **First-Party Plugin Adoption & Clean Inspector/Tool Separation (`C41-08`, `C41-09`, `C41-10`):**
   - Adopt the new platform across all 4 built-in plugins:
     - [`Plugins/Terrain/Editor/src/TerrainPluginEditor.cpp`](../../../Plugins/Terrain/Editor/src/TerrainPluginEditor.cpp) & [`TerrainLayerPanel.cpp`](../../../Plugins/Terrain/Editor/src/TerrainLayerPanel.cpp) → **`"kite.terrain/SculptMode"`** (3-tab Tool Drawer: *Sculpt*, *Layers*, *World Tools*, linked to `"kite.terrain/SculptTool"`, auto-targeting or creating `"kite.terrain/Terrain"`).
     - [`Plugins/Foliage/Editor/src/FoliagePluginEditor.cpp`](../../../Plugins/Foliage/Editor/src/FoliagePluginEditor.cpp) → **`"kite.foliage/PaintMode"`** + newly wired interactive **`"kite.foliage/PaintTool"`** viewport raycast/brush ring/stroke undo.
     - [`Plugins/Spline/Editor/src/SplinePluginEditor.cpp`](../../../Plugins/Spline/Editor/src/SplinePluginEditor.cpp) → **`"kite.spline/EditMode"`** (linked to `"kite.spline/SplineEditTool"`).
     - [`Plugins/Vehicle/Editor/src/VehiclePluginEditor.cpp`](../../../Plugins/Vehicle/Editor/src/VehiclePluginEditor.cpp) → **`"kite.vehicle/TelemetryPanel"`** (`UtilityPanel` for live chassis/wheel diagnostics).
   - Component Inspectors remain clean data views (`Elevation`, `Grid spacing`, `Cell Size`, diagnostics) with a single `"Open <Plugin> Tool"` button that activates the corresponding Activity Rail panel.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 41 changes strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` allowances):

| Layer | Module(s) | Owns in M41 | Must Exclude |
|---|---|---|---|
| **Level 0** | `PluginSDK` (`Engine/PluginSDK`) | `SDK::EditorPanel.hpp` (`EditorPanelServiceId = 12`, POD descriptors, widget/discovery/entity-creation function pointers), `PluginSDK.hpp` include, `CMakeLists.txt` SHA-256 fingerprint input. | `imgui.h`, `nanosvg`, `entt/`, `Jolt/`, `GLFW/`, `Editor/UI` |
| **Level 5** | `PluginServices` (`Engine/PluginServices`) | `EditorPanelService.cpp` (panel registry, `<plugin-id>/` ownership validation, `RegistrationRegistry` lease teardown, `TypeBucket` `FindEntitiesWithComponent`, exclusive tool-mode arbitration, host-callback forwarding). | `imgui.h`, `nanosvg`, `Recast`/`Detour`, `Editor/UI` |
| **Level 5** | `EditorUI` (`Editor/UI`, `Editor/Resources`) | 4 new `24×24` curated SVGs (`terrain.svg`, `foliage.svg`, `spline.svg`, `vehicle.svg` -> `65` total), `ResolveEditorIconByName`, `EditorIconAtlas` unit test coverage (`Test_M40EditorIconRaster.cpp`). | `Jolt/`, `Recast`/`Detour` |
| **Level 5** | `Editor` (`Editor/src`) | `PluginActivityRail` (`38px` vertical rail, Warm Amber `#D89A3C` active mode state machine, `Esc` exit, Play-Mode suspension, `0px` auto-hide), `PluginEditorServices` M40-styled widget bindings + `CONTENT_BROWSER_ITEM` drag-drop + Undo `CreateEntityWithComponent`, `EditorLayer` dockspace reservation, `EditorMenuBar` `Window -> Plugin Tools`, `ViewportSceneWindow` mode pill + target routing. | `Recast`/`Detour`, leaking `ImGuiContext*` or raw `imgui.h` to plugins |
| **Level 5 Plugins** | `Plugins/Terrain`, `Plugins/Foliage`, `Plugins/Spline`, `Plugins/Vehicle` | Migrated `ViewportMode` / `UtilityPanel` drawers (`Terrain` 3-tab sculpt/layers/world, `Foliage` PaintTool + PaintMode, `Spline` EditMode, `Vehicle` TelemetryPanel) + slimmed Inspectors. | `imgui.h`, `nanosvg`, `Engine/*` private headers |
| **Level 5** | `Runtime` (`KiteRuntime.exe`) | **Unchanged & Excluded** — `verify_runtime_export.py` confirms `EditorPanel` UI, `KiteEditorUI`, and `Editor/Resources` never enter Shipping builds. | `imgui.h`, `nanosvg`, `Editor/*` |

---

## 3. Data-Flow & Exclusive Mode Architecture

```mermaid
flowchart LR
    subgraph PluginDLL ["Plugin Editor DLL (Zero ImGui / Zero nanosvg)"]
        PReg["kite_plugin_start()<br/>RegisterPanel + RegisterViewportTool"]
        PDraw["DrawCallback(EditorPanelContextPOD*)<br/>+ ViewportToolCallbacksPOD"]
    end

    subgraph HostABI ["Engine/PluginServices (EditorPanelServiceId = 12)"]
        Reg["RegistrationRegistry Lease<br/>+ &lt;plugin-id&gt;/ Prefix Guard"]
        Bucket["TypeBucket Auto-Discovery<br/>(FindEntitiesWithComponent)"]
        ToolArb["Exclusive Mode Arbitration<br/>(LinkedViewportToolId)"]
    end

    subgraph EditorHost ["Editor + KiteEditorUI (M40 Theme & Atlas)"]
        Rail["PluginActivityRail (38px)<br/>Top: Select + Modes | Bottom: Utilities"]
        Drawer["Dockable Tool Drawer / Utility Window<br/>(M40 EditorWidgets + DragDrop AssetPicker)"]
        VP["Scene Viewport<br/>(Mode Pill + Raycast + Decal Ring + Esc)"]
    end

    PReg -->|"EditorPanelDescPOD"| Reg
    Reg --> Rail
    Rail -->|"Activate Mode"| ToolArb
    ToolArb -->|"Deactivate Prev / Activate Next"| VP
    Bucket --> Drawer
    Drawer -->|"Calls Host C-ABI Widgets"| PDraw
    VP -->|"Target Entity + Mouse Ray"| PDraw
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.5`) & Explicit Non-Goals

### 4.1 `SDK::EditorPanelServiceId = 12` C-ABI Contract (`M41-A0`)
- **Service Table (`Engine/PluginSDK/include/Kite/SDK/EditorPanel.hpp`):**
  - `StructSize`-tiered PODs (`Version = SDK::Version`, `SdkFingerprint`) guarded on the owner main thread (`Access()` / `CanDraw()`).
  - **Lifecycle & Mode Control:** `RegisterPanel`, `UnregisterPanel`, `SetActiveMode(owner, panelId)` (`nullptr` returns to `Select`), `SetPanelOpen(owner, panelId, open)`, `IsPanelOpen`.
  - **Scene Discovery & Safe Entity Actions:** `FindEntitiesWithComponent(owner, sceneId, typeId, outEntities, maxCount, outTotalCount)`, `SelectEntity(owner, sceneId, entityUUID)`, `CreateEntityWithComponent(owner, sceneId, displayName, typeId, outEntityUUID)` (executes inside `SceneTransactionHistory` Undo scope).
  - **Host M40 Widgets (available inside both `Draw` panel and `RegisterInspector` scopes):** `SectionHeader`, `Separator`, `SameLine`, `Spacing`, `BeginDisabled`/`EndDisabled`, `BeginTabBar`/`BeginTabItem`/`EndTabItem`/`EndTabBar`, `Text`, `TextColored` (mapped to semantic tone enum: `Default`, `Muted`, `Accent`, `Success`, `Warning`, `Error`), `Tooltip`, `Button`, `ToggleButton`, `Checkbox`, `DragFloat`, `DragInt`, `SliderFloat`, `SliderInt`, `Combo`, `SegmentedButtons`, `ColorEdit4`, `InputText`, and `AssetDropPicker`.

### 4.2 Exclusive Viewport Mode & Play-Mode State Machine (`M41-B1`, `M41-B2`)
- **Single-Active Mode Guarantee:** Clicking mode `B` while mode `A` is open synchronously invokes `A.OnDeactivated` (canceling any active stroke safely), clears `A`'s `LinkedViewportToolId`, activates `B`, invokes `B.OnActivated`, focuses `B`'s Tool Drawer window, and locks `ExplicitActiveViewportToolId` to `B.LinkedViewportToolId`.
- **Target Resolution Priority:** For an active `ViewportMode` with `TargetComponentTypeId`:
  1. If the currently selected Hierarchy entity owns `TargetComponentTypeId`, target it (`PrimaryTargetEntity`).
  2. Otherwise, retain the last valid target entity if it still owns `TargetComponentTypeId`.
  3. Otherwise, auto-select the first entity in `TypeBucket` matching `TargetComponentTypeId` (`FindEntitiesWithComponent`); if `0` exist, `PrimaryTargetEntity = 0` and the drawer displays `+ Create <Type> Entity`.
- **Exit & Play Safety:** Pressing `Esc` (when no popup/text input holds focus), clicking the active mode icon again, or clicking `[Exit]` on the Viewport HUD pill returns to `Select`. Transitioning into `SceneState::Play` / `Pause` suspends active edit-only `ViewportMode` capture (`IsViewportModeSuspendedForPlay()`) and restores cleanly on return to `SceneState::Edit`.

### 4.3 Activity Rail Layout, Icon Mapping & M40 Visual Spec (`M41-B1`)
- **Geometry & Auto-Hide:** `PluginActivityRail` occupies a fixed `38.0f` logical pixel strip along the left edge of `dockspacePos` (between the Menu/Toolbar chrome and `KiteMainDockspace`). When `RegisteredPanels.empty()`, rail width collapses to `0.0f` (`100%` identical to M40 layout).
- **Icon Pipeline:** Adds 4 matching `24×24` monochrome `currentColor` SVGs to `Editor/Resources/Icons/svg/` (`terrain.svg`, `foliage.svg`, `spline.svg`, `vehicle.svg`), extending `EditorIconId` from `61` to `65` icons and exposing `ResolveEditorIconByName(std::string_view iconName)` (falling back gracefully to `EditorIconId::Plugins` for third-party plugins).
- **M40 Visual Tokens:** Rail background `EditorTheme::BgBase`, hover `EditorTheme::BgHover`, active button fill `EditorTheme::AccentPrimarySoft` with a `2px` left/border highlight in `EditorTheme::AccentPrimary` (`#D89A3C`), and white-mask icon tinting via `EditorIconAtlas::DrawCentered`.

### 4.4 First-Party Plugin Adoption Matrix (`M41-C1`)

| Plugin | Panel ID | Kind | Icon Name | Linked Viewport Tool | Tool Drawer Tabs / Controls | Slimmed Inspector Role |
|---|---|---|---|---|---|---|
| **Terrain** | `"kite.terrain/SculptMode"` | `ViewportMode` | `"terrain"` | `"kite.terrain/SculptTool"` | **Sculpt** (8-mode `SegmentedButtons`, Radius/Strength/Falloff/Flatten/Noise/Rotation sliders, `AssetDropPicker` Alpha Stamp), **Layers** (`TerrainLayerPanel` non-destructive stack), **World** (Auto-Splat, Carve Spline, Erosion, Save KTDC) | Elevation, Grid spacing, dimension summary, `"Open Sculpt Mode"` button |
| **Foliage** | `"kite.foliage/PaintMode"` | `ViewportMode` | `"foliage"` | `"kite.foliage/PaintTool"` *(new)* | **Paint / Erase** `SegmentedButtons`, Radius/Density/Scale sliders, live raycast brush ring + Undo strokes, Species summary, Re-bake Impostor | Cell Size, Stream In Radius, Trunk Collision Radius, `"Open Paint Mode"` button |
| **Spline** | `"kite.spline/EditMode"` | `ViewportMode` | `"spline"` | `"kite.spline/SplineEditTool"` | Selected control point coords/tangents, Add/Delete point, Curve Mode & Cross-Section Profile `SegmentedButtons`, Snap-to-Terrain toggle | Spline Width/Step, Junction/WaterRibbon params, `"Open Spline Mode"` button |
| **Vehicle** | `"kite.vehicle/TelemetryPanel"` | `UtilityPanel` | `"vehicle"` | *(none)* | Live Chassis & Wheel telemetry diagnostics + Reset Dynamics (does not steal Viewport Mode) | Chassis/Wheel static tuning + config validation |

### 4.5 Explicit Non-Goals (Out of Scope for M41)
- **Zero Raw `ImGuiContext*` or Custom Shader/Texture UI in Plugins:** Third-party plugins will not receive raw `ImGui` pointers or upload custom GPU icons/fonts across the ABI in M41; they use the M40 host widget table and `IconName` mapping (`Plugins` fallback for custom names).
- **No Node-Graph Canvas C-ABI:** Visual node-graph editing remains in built-in Studios (`MaterialGraph`, `VFX`, `Animation`).
- **No Changes to `Engine/UI2D` or `KiteRuntime`:** M41 affects strictly Editor authoring UX; Shipping `KiteRuntime` binary size and strict VFS asset packages remain untouched.
