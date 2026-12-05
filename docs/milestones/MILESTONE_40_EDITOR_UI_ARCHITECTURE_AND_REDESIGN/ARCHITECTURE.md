# Milestone 40 — Editor UI Architecture Extraction, `nanosvg` Icon Pipeline & High-Depth Visual Overhaul Architecture

- **Status:** Proposed (`Phase 69.0`–`69.3` — `4` Release Waves / `8` Batches `M40-A0`..`M40-D2` / `16` Atomic Checkpoints `M40-A0.1`..`M40-D2.2`, covering `12` Canonical Requirements `C40-01`..`C40-12`).
- **Baseline:** Post-[M24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md) (`Engine/UI2D` split, `Kite::Engine` dual-mode DLL/static boundary, `Engine/Platform` isolation) & Post-[M25](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md) (`ReflectedPropertyDrawer`, `ComponentInspectorRegistry`, Editor/Studio file splits).
- **Scheduling & Parallelism:** Zero hard dependencies on **M26–M39**. File ownership touches only `Editor/*`, `Engine/UI/*` (relocated to `Editor/UI/*`), `Engine/Resources/*` (Editor-only fonts/icons split to `Editor/Resources/*`), `Engine/Platform/src/Window.cpp` (Win32 dark titlebar opt-in), `ThirdParty/nanosvg/*`, `Tests/*`, and build/architecture governance scripts (`CMakeLists.txt`, `scripts/architecture_rules.json`, `scripts/verify_runtime_export.py`). Executes cleanly in parallel with any rendering or world-system milestone.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Diagnosis & 5 Resolved Editor UI Bottlenecks

Direct source auditing of KiteEngine's Editor UI layer (`117` files / `46,416` lines across `Engine/UI` and `Editor/src`) and visual inspection against modern tool-grade editors (such as Lucky Engine) identified **5 concrete architectural, visual, and maintainability bottlenecks** resolved by **Milestone 40**:

1. **Misplaced `Engine/UI` Ownership & Resource Leakage into `KiteRuntime` (`C40-01`, `C40-02`, `C40-03`):**
   - [`Engine/UI/CMakeLists.txt`](../../../Engine/UI/CMakeLists.txt) defines `KiteUI` (`Kite::UI`) inside `Engine/`, sitting right next to [`Engine/UI2D/CMakeLists.txt`](../../../Engine/UI2D/CMakeLists.txt) (`Kite::UI2D`, the actual in-game Canvas2D runtime subsystem). Although `Kite::UI` is gated by `KITE_BUILD_EDITOR` and linked exclusively by [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt#L37), keeping Editor Dear ImGui panels under `Engine/` blurs engine-vs-editor ownership and causes naming confusion with `UI2D`.
   - Furthermore, [`Runtime/CMakeLists.txt`](../../../Runtime/CMakeLists.txt#L102-L105) copies the entire `Engine/Resources/` tree to `KiteRuntime/Resources`, leaking Editor-only icon fonts (`lucide.ttf`, `codicon.ttf`, `Cousine-Regular.ttf`) and legacy Editor PNGs (`Engine/Resources/Icons/`) into standalone game exports. Meanwhile, [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt#L135) still includes `Engine/UI/include` inside `KITE_SCRIPTS_SDK_INCLUDE_DIRS` despite Script SDK being documented as ImGui-free.
   - *Resolution:* Relocate `Engine/UI/` → `Editor/UI/`, rename target `KiteUI` (`Kite::UI`) → **`KiteEditorUI` (`Kite::EditorUI`)**, update [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) module `UI` → `EditorUI`, strip `Engine/UI/include` from `KITE_SCRIPTS_SDK_INCLUDE_DIRS`, and split Editor-only fonts/icons into `Editor/Resources/` (staged solely by `KiteEditor`, leaving only runtime `Roboto-Medium.ttf` and `Shaders/` in `Engine/Resources/`).

2. **Fragmented 4-Way Icon System Replaced by Runtime `nanosvg` DPI-Aware Atlas (`C40-04`):**
   - Current icon rendering mixes 4 incompatible mechanisms: bundled font glyphs ([`EditorIcons.hpp`](../../../Engine/UI/include/Kite/EditorIcons.hpp)), 549 lines of hand-coded `ImDrawList` primitives ([`UIVectorIcons.hpp`](../../../Engine/UI/include/Kite/UIVectorIcons.hpp)), ~400 lines of saturated neon procedural drawing inside [`ContentBrowserPanel.cpp`](../../../Engine/UI/src/ContentBrowserPanel.cpp#L159-L241), and legacy static PNGs (`Engine/Resources/Icons/icon_*.png`).
   - Meanwhile, the curated 21-icon `24×24` SVG set in `axleengine-editor-icons/icons/` provides clean, uniform technical linework (`stroke-width="1.65"`, rounded caps/joins) and subtle faceted fills (`mesh.svg`).
   - *Resolution:* Vendor **`nanosvg`** (`ThirdParty/nanosvg/nanosvg.h` + `nanosvgrast.h`, zlib license) privately inside `KiteEditorUI` (strictly forbidden in `Engine/` and `Runtime/`), populate `Editor/Resources/Icons/svg/` with all **61 curated `24×24` SVGs** (the 21 user SVGs plus 40 matching SVGs covering transport, preview primitives, component badges, and chrome/diagnostics) while deleting all 37 legacy `.png` icons, and build `EditorIconAtlas` to normalize `currentColor` → `#FFFFFF` in memory (preserving `fill-opacity` shading), rasterize at exact physical pixel sizes (`14/16/18/24 × dpiScale`), and upload a single RGBA8 atlas via `ImGuiLayer` (`GuiTextureLease`) supporting dynamic GPU tinting.

3. **"AI Purple-Blue" Flat Palette & White Native Win32 Titlebar (`C40-05`):**
   - [`EditorTheme.hpp`](../../../Engine/UI/include/Kite/EditorTheme.hpp#L15-L30) encodes a noticeable indigo/blue bias across every background and border token (`B > R,G` by ~20–25%, e.g., `BgPanel #16161B`, `BgElevated #1E1E25`, `BorderSubtle #272730`), paired with pervasive saturated blue/cyan (`AccentBlue #2D7DFF`, `CompileCyan #35B8E6`) across buttons, badges, tabs, and filter pills—while [`Window.cpp`](../../../Engine/Platform/src/Window.cpp#L43) leaves the Win32 window caption bright white.
   - *Resolution:* Replace the palette with a Lucky-Engine-inspired **5-tier Neutral Matte Graphite** surface hierarchy (`R == G == B`, zero blue/purple cast: `#0C0C0C` Void → `#111111` Recessed → `#181818` Panel → `#202020` Surface → `#262626` Header → `#2E2E2E` Hover → `#363636` Active), a restrained **Warm Amber/Gold** active accent (`#D89A3C` / `#E5A94C`), muted semantic icon tints (Gold `#E3B977` lights, Sage `#7ECCAB` colliders, Lavender `#B9A6EA` triggers/joints, Neutral `#D2D2D2` tools/entities), refined typography (`14.0f` regular / `12.5f` small / `16.0f` header), and Win32 DWM Dark Titlebar (`DWMWA_USE_IMMERSIVE_DARK_MODE` + Win11 `DWMWA_CAPTION_COLOR #101010`).

4. **Lack of Physical Depth Primitives & High-Clutter Top/Panel Chrome (`C40-06`, `C40-08`, `C40-09`, `C40-10`):**
   - Flat 1px-bordered rectangles in [`EditorTheme.cpp`](../../../Engine/UI/src/EditorTheme.cpp#L112-L144) and [`EditorWidgets.cpp`](../../../Engine/UI/src/EditorWidgets.cpp), stacked header bars, text-heavy `Type` strings in Hierarchy, verbose Inspector empty-state text + full-width blue `+ Create Entity` button, and saturated asset thumbnails make the UI feel coarse.
   - *Resolution (Option B — Preserve 3-Column Dock Layout):* Keep the proven 3-column + bottom dock topology while upgrading `EditorWidgets` with physical depth primitives (subtle 4–6% white top-edge highlight bevels, soft drop shadows, segmented icon pills, recessed input wells, centered empty states) and redesigning the Top Toolbar, Viewport Header Bar (segmented `EditorIconAtlas` gizmo/space/layout pills), 3-column Scene Hierarchy (`Label | Components [inline 14px SVG icons] | Visibility [visible/hidden eye]` + entity count), Inspector, Content Browser (matte folders + dark gradient cards with uppercase type tags), and Console.

5. **Oversized UI Hotspots, Repeated Spawn Logic & Hardcoded Color Debt (`C40-07`, `C40-11`, `C40-12`):**
   - [`ContentBrowserPanel.cpp`](../../../Engine/UI/src/ContentBrowserPanel.cpp) (`1,807` lines) and [`SceneHierarchyPanel.cpp`](../../../Engine/UI/src/SceneHierarchyPanel.cpp) (`1,024` lines, hosting both `Hierarchy` and `Inspector` windows) have grown bulky; 3D model/prefab drag-drop instantiation is duplicated across 4 sites (`ViewportSceneWindow.cpp`, `EditorLayer.cpp`, and twice in `SceneHierarchyPanel.cpp`); and `378` `IM_COL32(...)` + `62` `PushStyleColor(..., ImVec4(...))` calls bypass `EditorTheme`.
   - *Resolution:* Apply a **surgical refactor** (explicitly avoiding a full 46K-line rewrite): split `ContentBrowserPanel` into 3 cohesive `<= 700`-line TUs, separate `Hierarchy` outliner hosting from `InspectorWindow`, extract one shared `EditorAssetSpawnHelper`, and purge prominent purple/neon hardcodes across secondary panels (`PluginsPanel`, `ProfilerPanel`, `EditorModals`, `EditorPreferences`, `NavMeshBakerPanel`, `UIPalettePanel`) and Studio headers.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 40 changes strictly enforce [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) with **0 baseline allowances**:

| Layer | Module(s) | Owns in M40 | Must Exclude |
|---|---|---|---|
| **Level 1** | `Platform` (`OBJECT`) | Opt-in Win32 DWM Dark Titlebar & caption tint in [`Engine/Platform/src/Window.cpp`](../../../Engine/Platform/src/Window.cpp) (via `dwmapi`); keeps `Roboto-Medium.ttf` in `Engine/Resources/Fonts/`. | `imgui.h`, `nanosvg.h`, `EditorUI`, `Editor` |
| **Level 2** | `UI2D` (`OBJECT`) | Untouched in-game Canvas2D UI runtime (`Kite::UI2D`). | `imgui.h`, `nanosvg.h`, `EditorUI`, `Editor` |
| **Level 5** | `EditorUI` (`STATIC`, `KiteEditorUI` / `Kite::EditorUI`, moved from `Engine/UI`) | `ImGuiLayer`, `EditorTheme`, `EditorWidgets`, `EditorIconAtlas` (`nanosvg` private implementation), `EditorAssetSpawnHelper`, Core Panels (`SceneHierarchyPanel`, `InspectorWindow`, `ContentBrowser*`, `ConsolePanel`, `AssetPreviewPanel`), and Authoring Studios (`MaterialGraph`, `VFX`, `Animation`, `Prefab`, `UICanvasDesigner`, `HLSL`, `Profiler`, `NavMeshBaker`). | `Jolt/`, `Recast`/`Detour`, `Runtime`, `Scripts` |
| **Level 5** | `Editor` (`EXECUTABLE`, `KiteEditor`) | Links `Kite::EditorUI`; stages `Editor/Resources/` (including `Icons/svg/`, `lucide.ttf`, `codicon.ttf`, `Cousine-Regular.ttf`) into `<TargetDir>/Resources/`; removes `Editor/UI/include` from `KITE_SCRIPTS_SDK_INCLUDE_DIRS`; owns Option-B `EditorMenuBar`, `EditorWorkspaceTabs`, `ViewportController` segmented HUD. | `Runtime`, domain plugins (`Spline`, `Terrain`, `Foliage`, `Vehicle`) |
| **Level 5** | `Runtime` (`KiteRuntime`) | Ships **only** `Engine/Resources/` (`Shaders/`, `Roboto-Medium.ttf`) when exported; strictly isolated from `KiteEditorUI`, `nanosvg`, `imgui.h`, and `Editor/Resources/`. | `EditorUI`, `Editor`, `nanosvg.h`, `imgui.h`, Editor fonts/icons |
| **Level 5** | `Tests` | `KiteRenderDiagnosticsTests` (updated `Editor/UI/include`), `KiteM40EditorIconRasterTests` (pure-CPU `nanosvg` rasterization & DPI atlas tests), `ArchitectureBoundaryChecks`, `verify_runtime_export.py`. | Shipping `Runtime` dependency on `EditorUI` |

---

## 3. Data-Flow Architecture (`nanosvg` Icon Pipeline & Depth Design System)

```mermaid
flowchart LR
    subgraph Assets ["Editor-Only Assets (Editor/Resources)"]
        SVGs["21 Curated 24x24 SVGs<br/>Icons/svg/*.svg"]
        Fonts["Editor Fonts<br/>lucide.ttf / codicon.ttf / Cousine"]
    end

    subgraph Raster ["Runtime Vector Pipeline (Editor/UI — KiteEditorUI)"]
        Norm["In-Memory SVG Preprocessor<br/>currentColor -> #FFFFFF (keeps fill-opacity)"]
        NSVG["nanosvg + nsvgrast<br/>Exact Rasterization at size * dpiScale"]
        Atlas["EditorIconAtlas<br/>Packed RGBA8 Atlas + UV Table"]
    end

    subgraph GPU ["GPU & Theme Layer"]
        Lease["ImGuiLayer::GuiTextureLease<br/>(D3D12 / Vulkan SRV)"]
        Theme["EditorTheme<br/>5-Tier Graphite + Warm Amber + Semantic Tints"]
        Widgets["EditorWidgets<br/>Bevel, Shadow, Segmented Pills, Recessed Wells"]
    end

    subgraph Surfaces ["Option-B Editor Chrome & Panels"]
        Chrome["Win32 Dark Caption + Top Bar + Viewport Segmented HUD"]
        Hier["3-Col Hierarchy: Label | Components (14px SVG) | Visibility"]
        Insp["Inspector: Minimal Empty State + Beveled Cards"]
        CB["Content Browser + Console + Studios"]
    end

    SVGs --> Norm --> NSVG --> Atlas --> Lease
    Fonts --> Lease
    Lease --> Widgets
    Theme --> Widgets
    Widgets --> Chrome
    Widgets --> Hier
    Widgets --> Insp
    Widgets --> CB
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.6`) & Explicit Non-Goals

### 4.1 Module Relocation & Resource Boundary (`M40-A0.1`..`M40-A1.2`)
- **Directory & Target Rename:** Move `Engine/UI/` → `Editor/UI/`. Rename CMake target `KiteUI` (`Kite::UI`) → `KiteEditorUI` (`Kite::EditorUI`) in [`CMakeLists.txt`](../../../CMakeLists.txt) (under `if(KITE_BUILD_EDITOR)` or `if(KITE_BUILD_EDITOR OR KITE_BUILD_TESTS)` for header/CPU unit test access) and [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt).
- **Script SDK Cleanliness:** Remove `${CMAKE_SOURCE_DIR}/Engine/UI/include` from `KITE_SCRIPTS_SDK_INCLUDE_DIRS` in [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt#L135), preserving `KiteScripts` strict ImGui/EditorUI isolation.
- **Resource Split:**
  - Move `lucide.ttf`, `LUCIDE_LICENSE.txt`, `codicon.ttf`, `CODICON_LICENSE.txt`, `Cousine-Regular.ttf`, and legacy Editor icons to `Editor/Resources/Fonts/` and `Editor/Resources/Icons/`.
  - Place all 21 SVG files from `axleengine-editor-icons/icons/` into `Editor/Resources/Icons/svg/` and delete the temporary root `axleengine-editor-icons/` folder once migrated.
  - Keep `Roboto-Medium.ttf` and `Shaders/` in `Engine/Resources/` so [`Engine/Platform/src/FontRasterizer.cpp`](../../../Engine/Platform/src/FontRasterizer.cpp#L45-L67) and [`Runtime/CMakeLists.txt`](../../../Runtime/CMakeLists.txt#L102-L105) work cleanly without copying Editor assets.
  - [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt#L97-L101) copies both `Engine/Resources` and `Editor/Resources` into `$<TARGET_FILE_DIR:KiteEditor>/Resources`.
- **Governance Rules:** Update [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`"EditorUI": "Editor/UI"` at `Level5_Applications`, replacing `"UI": "Engine/UI"`; forbid `nanosvg` in all non-`EditorUI` modules) and update [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py#L148-L174) to assert zero `KiteEditorUI` / `nanosvg` / `Editor/Resources` leakage into `KiteRuntime`.

### 4.2 Runtime `nanosvg` SVG Icon Pipeline (`M40-A1.1`, `M40-B0.1`)
- **Vendoring:** Add `ThirdParty/nanosvg/` containing upstream `nanosvg.h`, `nanosvgrast.h`, and `LICENSE.txt`. Implement `NANOSVG_IMPLEMENTATION` and `NANOSVGRAST_IMPLEMENTATION` in a single private TU (`Editor/UI/src/EditorIconAtlas.cpp`) so `nanosvg` symbols never leak into public headers.
- **Canonical Icon Enum (`EditorIconId`):** Covers all **61 SVGs** (21 original + 40 matching authored SVGs; zero legacy `.png` icons remaining):
  - *Viewport Tools (7):* `Select`, `Move`, `Rotate`, `Scale`, `Transform`, `Space`, `Layout`
  - *Scene Components & Visibility (14):* `SkyLight`, `PointLight`, `SpotLight`, `Controller`, `Script`, `Camera`, `Mesh`, `BoxCollider`, `SphereCollider`, `Trigger`, `Joint`, `Entity`, `Visible`, `Hidden`
  - *Transport (4):* `Play`, `Pause`, `Stop`, `StepForward`
  - *Additional Viewport & Tools (6):* `RectTool`, `Snap`, `Grid`, `Globe`, `ResetView`, `Sparkles`
  - *Additional Scene Components & Assets (11):* `DirectionalLight`, `AreaLight`, `Audio`, `VFX`, `Decal`, `Material`, `Animation`, `UICanvas`, `Prefab`, `ReflectionProbe`, `RigidBody`
  - *Asset Preview Primitives (5):* `MeshSphere`, `MeshCube`, `MeshPlane`, `LightKey`, `LightFill`
  - *Chrome, Content Browser & Console (14):* `Save`, `Plus`, `Compile`, `Search`, `Folder`, `FolderOpen`, `Settings`, `Plugins`, `Info`, `Warning`, `Error`, `Undo`, `Lock`, `Unlock`
- **White-Mask Tinting & Multi-Size DPI Packing:**
  - Before calling `nsvgParse`, preprocess each loaded SVG string in memory to normalize `currentColor` (or explicit theme strokes) to `#FFFFFF`, preserving original `fill-opacity` / `stroke-opacity` attributes (e.g., `mesh.svg`'s `.88`, `.44`, `.34` cube faces).
  - Rasterize each icon into discrete logical size buckets (`14px` Hierarchy inline, `16px` compact buttons/menus, `18px` Viewport segmented tools, `24px` inspector/cards) scaled by active `dpiScale` (`1.0f`, `1.25f`, `1.5f`, `2.0f`) with 1px transparent padding to eliminate bilinear UV bleeding.
  - Pack into a single RGBA8 CPU image and register through `ImGuiLayer`'s `GuiTextureRegistrar` (`GuiTextureLease`), safely rebuilding on DPI changes without leaking descriptor slots.
  - Keep bundled `lucide.ttf` / `codicon.ttf` strictly as complementary glyphs for utility actions not present in the 21-icon SVG set (Play/Pause/Step, Search, Save, Compile, Folder, Settings, Undo, Diagnostics).

### 4.3 Lucky-Engine Design System & Win32 Dark Titlebar (`M40-B0.2`, `M40-B1.1`)
- **5-Tier Neutral Matte Graphite Palette** (replacing purple-tinted Slate Obsidian):

| Token | Hex | RGBA (`0..1`) | Role |
|---|---|---|---|
| `BgVoid` | `#0C0C0C` | `(0.047, 0.047, 0.047, 1.00)` | Dockspace rails, split gaps, outer frame |
| `BgRecessed` (`BgInput`) | `#111111` | `(0.067, 0.067, 0.067, 1.00)` | Recessed search wells, input fields, tree bg |
| `BgPanel` | `#181818` | `(0.094, 0.094, 0.094, 1.00)` | Docked panel bodies (Hierarchy, Inspector, Console) |
| `BgElevated` | `#202020` | `(0.125, 0.125, 0.125, 1.00)` | Toolbars, segmented pills, asset cards, popups |
| `BgHeader` | `#262626` | `(0.149, 0.149, 0.149, 1.00)` | Table headers, component card headers |
| `BgHover` | `#2E2E2E` | `(0.180, 0.180, 0.180, 1.00)` | Hovered buttons & rows |
| `BgActive` | `#363636` | `(0.212, 0.212, 0.212, 1.00)` | Pressed controls & active toggles |
| `BorderSubtle` / `BorderStrong` | `#242424` / `#333333` | `(0.141..0.200)` | Clean 1px neutral hairlines (`BorderHud` white 8%) |
| `TextPrimary` / `Secondary` / `Muted` | `#E4E4E4` / `#9E9E9E` / `#666666` | Neutral off-white to mid-gray | Crisp readable hierarchy |
| `AccentPrimary` (Warm Amber) | `#D89A3C` | `(0.847, 0.604, 0.235, 1.00)` | Active gizmo tool, focus rim, selected tab overline |
| `AccentHover` / `AccentSoft` | `#E5A94C` / `@ 20%` | `(0.898, 0.663, 0.298, 1.00 / 0.20)` | Hovered active accent & subtle selected row fill |
| Semantic Icon Tints | `#D2D2D2` / `#E3B977` / `#7ECCAB` / `#B9A6EA` | Neutral / Gold / Sage / Lavender | Tools & meshes / Lights / Colliders / Triggers & Joints |

- **Win32 Dark Titlebar (`Engine/Platform/src/Window.cpp`):** After `glfwCreateWindow`, query `glfwGetWin32Window(m_Window)` under `#ifdef _WIN32` and apply `DwmSetWindowAttribute` dynamically (linking or loading `dwmapi.dll`): set `DWMWA_USE_IMMERSIVE_DARK_MODE` (`20` with fallback `19` for older Win10 builds) to `TRUE`, and on Windows 11 Build `22000+` set `DWMWA_CAPTION_COLOR` (`35`) to `RGB(16, 16, 16)` (`#101010`) and `DWMWA_BORDER_COLOR` (`34`) to `RGB(36, 36, 36)`.

### 4.4 `EditorWidgets` Depth Primitives Contract (`M40-B1.2`)
- **`DrawElevatedSurface` / `DrawRecessedWell`:** Encapsulate micro-depth rendering (soft 1–2px drop shadow below raised pills, subtle `IM_COL32(255, 255, 255, 12)` top-edge rim highlight inside raised controls/headers, darker `IM_COL32(0, 0, 0, 70)` inner top shadow on recessed wells).
- **`BeginSegmentedGroup` / `SegmentedIconButton`:** Render cohesive multi-button capsules (outer rounded frame `#141414` + inner hairline dividers + active Warm Amber pill highlight) replacing scattered standalone buttons.
- **`BeginComponentCard`:** Remove the bright blue left accent bar; use beveled `#222222` header with top highlight rim, optional `EditorIconAtlas` icon, bold title, and muted right menu button.
- **`DrawEmptyState`:** Centered subtle icon + muted primary message + optional subdued secondary hint (no full-width colored action button).

### 4.5 Surgical Panel Decomposition & Option-B UX Spec (`M40-C0.1`..`M40-C2.2`)
- **File Decomposition & Deduplication (No Full Rewrite):**
  - Split `ContentBrowserPanel.cpp` (`1,807` lines) into `ContentBrowserPanel.cpp` (navigation tree + grid layout + state), `ContentBrowserCards.cpp` (Lucky-Engine matte folder/gradient asset card rendering; deletes ~400 lines of saturated procedural drawings), and `ContentBrowserActions.cpp` (creation/import/context menus).
  - Extract Inspector window hosting (`InspectorWindow.cpp`) from `SceneHierarchyPanel.cpp` (`1,024` lines) while preserving shared selection/undo contracts.
  - Centralize the 4× duplicated model/prefab drag-drop instantiation code (`ViewportSceneWindow.cpp`, `EditorLayer.cpp`, `SceneHierarchyPanel.cpp` ×2) into `EditorAssetSpawnHelper`.
- **Option-B Chrome & 4 Core Panels:**
  - **Top Chrome (`EditorMenuBar.cpp`, `EditorWorkspaceTabs.cpp`) & Viewport Bar (`ViewportController.cpp`):** Preserve 3-column dock structure; calm matte toolbar (`Save`, `+ Add`, `Compile`, centered Play/Pause/Step pill, `Plugins`, `Settings` without loud cyan/blue fills); Viewport header uses segmented `EditorIconAtlas` pills (`Select`, `Move`, `Rotate`, `Scale`, `Space`, `Layout`) + compact right toggles.
  - **Scene Hierarchy:** Upgrade to **3 columns (`Label | Components | Visibility`)**: column 0 shows disclosure chevron + entity/mesh icon + tag; column 1 renders inline `14px` `EditorIconAtlas` component badges (Transform, Light, Camera, Mesh, Collider, Trigger, Script, Controller) with tooltips; column 2 renders clickable `Visible`/`Hidden` eye icon synced to `EntityStateComponent` / visibility state. Display live `N entities` counter under the recessed search bar.
  - **Inspector:** Minimalist `"No Entity Selected."` centered empty state, beveled component cards, muted `DrawVec3Control` RGB axis indicators (less saturated, higher legibility).
  - **Content Browser & Console:** Matte neutral folder silhouettes, dark gradient thumbnail cards with small uppercase category footer labels, and subdued Console severity filter pills.

### 4.6 Explicit Non-Goals (Clean Scope Boundaries)
- **No Full Rewrite of the 46K-Line UI Stack:** Specialized Studio panels (`MaterialGraphStudioPanel`, `VFXEditorPanel`, `AnimationStudioPanel`, `PrefabStudioPanel`, `UICanvasDesignerPanel`, `HLSLStudioPanel`) keep their business logic, graph/timeline widgets, and RHI preview pipelines intact, inheriting `EditorTheme`, `EditorWidgets`, and header cleanup automatically.
- **No Frameless Custom Titlebar or Left Activity Rail (Option A):** Option B retains native Win32 window frame behavior (snap layouts, DPI scaling, system menu) enhanced with DWM Dark Mode and preserves the current 3-column + bottom dock layout.
- **No `Engine/UI2D` Behavior Changes:** In-game Canvas2D runtime (`Engine/UI2D`) is completely untouched.
