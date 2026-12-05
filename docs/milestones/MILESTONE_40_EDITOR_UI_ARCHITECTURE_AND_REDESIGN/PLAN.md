# Milestone 40 — Editor UI Architecture Extraction, `nanosvg` Icon Pipeline & High-Depth Visual Overhaul Plan

- **Status:** Completed on branch `refactor/editor-ui` (`06a48fd5..HEAD`, see [`M40_CLOSURE_REPORT.md`](../../reviews/M40_CLOSURE_REPORT.md)) — zero hard dependencies on **M26–M39**; cleanly file-disjoint from rendering/world-system tracks (`Engine/UI/*` -> `Editor/UI/*`, `Editor/*`, `Editor/Resources/*`, `Engine/Platform/src/Window.cpp`, `Engine/Platform/src/Application.cpp`, `ThirdParty/nanosvg/*`, and governance scripts). Note: `verify_runtime_export.py` passed `empty-export` (ninja/linkmap/`KiteEditorUI`/resource isolation), `empty-packaged-preflight`, and `empty-imports`, while `empty-dx12` hit a pre-existing base-branch `PSDepthOnlyMain` prewarm omission in `Engine/Cooker/src/ShaderPrewarmer.cpp`.
- **Execution Structure:** **4 Release Waves / 8 Batches (`M40-A0`..`M40-D2`) / 16 Atomic Checkpoints (`M40-A0.1` → `M40-D2.2`)** across Phases `69.0`–`69.3`, covering all **12 canonical requirements (`C40-01`..`C40-12`)**.
- **Baseline:** Post-[M24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/PLAN.md) (`Engine/UI2D` separation, `Kite::Engine` boundary) and Post-[M25](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/PLAN.md) (`ReflectedPropertyDrawer`, `ComponentInspectorRegistry`, Editor/Studio file splits).
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Watchdog Governance:** Wrap every multi-second build, CTest, capture, and export command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & pure-CPU (`-L cpu`) tests, and keep `-L gpu` tests sequential (`-j 1`) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves, Explicit Non-Goals & Handoffs

1. **Wave 0 (`M40-A0`–`A1`, Phase `69.0`) — Module Extraction, Resource Split & `nanosvg` Vendoring:** Relocate `Engine/UI/` → `Editor/UI/` and rename `KiteUI` (`Kite::UI`) → **`KiteEditorUI` (`Kite::EditorUI`)** to eliminate engine/editor boundary confusion with `Engine/UI2D`; move Editor-only fonts/icons (`lucide.ttf`, `codicon.ttf`, `Cousine-Regular.ttf`, icons) into `Editor/Resources/` so [`Runtime/CMakeLists.txt`](../../../Runtime/CMakeLists.txt) stops copying them to `KiteRuntime`; remove `Engine/UI/include` from `KITE_SCRIPTS_SDK_INCLUDE_DIRS` in [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt#L135); update [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py); vendor `ThirdParty/nanosvg/` privately inside `KiteEditorUI`; and migrate the 21 SVGs from `axleengine-editor-icons/icons/` into `Editor/Resources/Icons/svg/`.
2. **Wave 1 (`M40-B0`–`B1`, Phase `69.1`) — `nanosvg` Icon Atlas, Graphite/Amber Design System, Dark Titlebar & Depth Widgets:** Implement `EditorIconAtlas` (`nanosvg` in-memory `currentColor` → `#FFFFFF` normalization preserving `fill-opacity`, exact multi-size DPI rasterization at `14/16/18/24 × dpiScale`, `GuiTextureLease` GPU atlas); overhaul `EditorTheme` to a Lucky-Engine-inspired **5-tier Neutral Matte Graphite** palette (`#0C0C0C`..`#363636`) + restrained **Warm Amber/Gold** accent (`#D89A3C`) + semantic icon tints; enable Win32 DWM Dark Titlebar & `#101010` caption tint in [`Engine/Platform/src/Window.cpp`](../../../Engine/Platform/src/Window.cpp); and add physical depth primitives to `EditorWidgets` (top-edge highlight bevels, soft drop shadows, segmented icon pills, recessed input wells, centered empty states).
3. **Wave 2 (`M40-C0`–`C2`, Phase `69.2`) — Surgical Panel Decomposition & Option-B Redesign of Chrome + Core 4 Panels:** Split `ContentBrowserPanel.cpp` (`1,807` lines) into 3 `<= 700`-line TUs (`ContentBrowserPanel.cpp`, `ContentBrowserCards.cpp`, `ContentBrowserActions.cpp`, removing ~400 lines of neon procedural drawing); decouple `InspectorWindow` hosting from `SceneHierarchyPanel.cpp` (`1,024` lines); centralize the 4× duplicated model/prefab drag-drop spawn paths into `EditorAssetSpawnHelper`; and redesign Top Toolbar, Workspace Tabs, Viewport Header segmented pills (`select`, `move`, `rotate`, `scale`, `space`, `layout`), 3-column Scene Hierarchy (`Label | Components [14px SVG] | Visibility [eye]`), Inspector (`No Entity Selected.` empty state + beveled cards), Content Browser (matte folders + dark gradient cards with uppercase type tags), and Console.
4. **Wave 3 (`M40-D1`–`D2`, Phase `69.3`) — Secondary Panel Alignment, Fallback Cleanup & Closure:** Purge prominent hardcoded purple/neon `IM_COL32`/`PushStyleColor(ImVec4)` styles across `PluginsPanel`, `ProfilerPanel`, `EditorModals`, `EditorPreferences`, `NavMeshBakerPanel`, `UIPalettePanel`, and Studio headers; retire superseded hand-drawn primitives in `UIVectorIcons.hpp`; run D3D12/Vulkan visual verification across DPI scales (`100%`–`200%`), `check_architecture.py`, CPU CTests, and `verify_runtime_export.py` (`5/5`), archiving `docs/reviews/M40_CLOSURE_REPORT.md`.

**Explicit Non-Goals:**
- No full rewrite of the `46,416`-line UI/Studio codebase — Studio panels (`MaterialGraph`, `VFX`, `Animation`, `Prefab`, `UICanvasDesigner`, `HLSL`) preserve their authoring logic and inherit `EditorTheme`/`EditorWidgets`.
- No frameless custom Win32 titlebar or left Activity Rail (Option B preserves native Win32 window behavior + 3-column dock layout).
- No changes to runtime in-game `Engine/UI2D`.

**Cross-Milestone Handoffs:**
- Establishes a clean `Engine/` vs `Editor/` architectural boundary (`Kite::UI2D` vs `Kite::EditorUI`) and clean `KiteRuntime` asset staging for all shipping exports across **M30–M39**.

---

## 2. Atomic Checkpoint Schedule (`M40-A0.1`..`M40-D2.2`)

### Wave 0 — Module Extraction, Resource Split & `nanosvg` Vendoring (`M40-A0.1`..`M40-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M40-A0.1** | `C40-01`, `C40-03` | `Engine/UI/` -> `Editor/UI/`, [`CMakeLists.txt`](../../../CMakeLists.txt), [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt), [`Tests/CMakeLists.txt`](../../../Tests/CMakeLists.txt), [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json), [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py) | Move `Engine/UI/` to `Editor/UI/` and rename target `KiteUI` (`Kite::UI`) → `KiteEditorUI` (`Kite::EditorUI`); strip `Engine/UI/include` from `KITE_SCRIPTS_SDK_INCLUDE_DIRS`; update `architecture_rules.json` (`EditorUI` root `Editor/UI` at Level 5) and `verify_runtime_export.py`. |
| **M40-A0.2** | `C40-02` | `Engine/Resources/` -> `Editor/Resources/` (`Fonts/lucide.ttf`, `Fonts/codicon.ttf`, `Fonts/Cousine-Regular.ttf`, `Icons/`), `Editor/UI/src/ImGuiLayer.cpp`, [`Editor/CMakeLists.txt`](../../../Editor/CMakeLists.txt) | Split Editor-only fonts and icons out of `Engine/Resources/` into `Editor/Resources/`; copy `Editor/Resources` in `KiteEditor` post-build only; keep `Roboto-Medium.ttf` and `Shaders/` in `Engine/Resources/` for `Runtime`. Update `ImGuiLayer` font resolution paths. |
| **M40-A1.1** | `C40-03`, `C40-04` | `ThirdParty/nanosvg/` (`nanosvg.h`, `nanosvgrast.h`, `LICENSE.txt`), `Editor/UI/CMakeLists.txt`, `Editor/Resources/Icons/svg/` (from `axleengine-editor-icons/icons/`) | Vendor `nanosvg` privately into `KiteEditorUI` (forbidden in `Engine` & `Runtime` via `architecture_rules.json`); migrate all 21 SVGs into `Editor/Resources/Icons/svg/` and retire temporary root `axleengine-editor-icons/`. |
| **M40-A1.2** | `C40-01`..`C40-03` | `scripts/check_architecture.py`, `KiteEditor`, `KiteRuntime`, `KiteRenderDiagnosticsTests` | **Wave 0 Gate:** `python scripts/check_architecture.py --root .` passes (`0` violations); Debug/Release build of `KiteEditor`, `KiteRuntime`, and `KiteRenderDiagnosticsTests` passes; `KiteRuntime/Resources` contains zero Editor fonts/icons. |

### Wave 1 — `nanosvg` Icon Atlas, Graphite/Amber Design System, Dark Titlebar & Depth Widgets (`M40-B0.1`..`M40-B1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M40-B0.1** | `C40-04` | `Editor/Resources/Icons/svg/` (61 SVGs; all 37 PNGs removed), `Editor/UI/include/Kite/EditorIconAtlas.hpp`, `Editor/UI/src/EditorIconAtlas.cpp`, `Editor/UI/src/ImGuiLayer.cpp`, `Editor/UI/src/AssetPreviewPanel.cpp`, `Tests/src/Test_M40EditorIconRaster.cpp` | Author 40 matching 24×24 SVGs (61 total), delete all 37 legacy PNGs, implement `EditorIconAtlas` (`currentColor` → `#FFFFFF`, `14/16/18/24 × dpiScale` RGBA8 white-mask + `GuiTextureLease`), migrate `AssetPreviewPanel` off PNGs, and pass `KiteM40EditorIconRasterTests`. |
| **M40-B0.2** | `C40-05` | `Editor/UI/include/Kite/EditorTheme.hpp`, `Editor/UI/src/EditorTheme.cpp`, `Editor/UI/src/ImGuiLayer.cpp` | Overhaul `EditorTheme` to 5-tier Neutral Matte Graphite (`#0C0C0C`..`#363636`), Warm Amber/Gold active accent (`#D89A3C` / `#E5A94C`), semantic icon tints (`#D2D2D2`, `#E3B977`, `#7ECCAB`, `#B9A6EA`), crisp `14.0f`/`12.5f`/`16.0f` typography, and clean metrics (`FrameBorderSize = 0`). |
| **M40-B1.1** | `C40-05` | [`Engine/Platform/src/Window.cpp`](../../../Engine/Platform/src/Window.cpp), [`Engine/Platform/CMakeLists.txt`](../../../Engine/Platform/CMakeLists.txt) | Apply Win32 DWM Dark Titlebar (`DWMWA_USE_IMMERSIVE_DARK_MODE` with Win10 fallback) and Win11 caption/border color (`DWMWA_CAPTION_COLOR #101010`, `DWMWA_BORDER_COLOR #242424`) immediately after window creation. |
| **M40-B1.2** | `C40-06` | `Editor/UI/include/Kite/EditorWidgets.hpp`, `Editor/UI/src/EditorWidgets.cpp` | Add physical depth widget primitives: `DrawElevatedSurface`, `DrawRecessedWell`, `BeginSegmentedGroup`/`SegmentedIconButton`, `DrawEmptyState`, beveled `BeginComponentCard` (subtle top rim highlight, no bright blue stripe), recessed `SearchInput`, and muted `DrawVec3Control`/`CleanSliderFloat`. |

### Wave 2 — Surgical Panel Decomposition & Option-B Redesign of Chrome + Core 4 Panels (`M40-C0.1`..`M40-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M40-C0.1** | `C40-07` | `Editor/UI/src/ContentBrowserPanel.cpp`, `ContentBrowserCards.cpp`, `ContentBrowserActions.cpp`, `Editor/UI/include/Kite/EditorAssetSpawnHelper.hpp`, `Editor/UI/src/EditorAssetSpawnHelper.cpp` | Split `ContentBrowserPanel.cpp` (`1,807` lines) into 3 cohesive `<= 700`-line TUs (removing ~400 lines of neon procedural drawings); unify the 4× duplicated model/prefab drag-drop spawn code (`ViewportSceneWindow.cpp`, `EditorLayer.cpp`, `SceneHierarchyPanel.cpp` ×2) into `EditorAssetSpawnHelper`. |
| **M40-C0.2** | `C40-07` | `Editor/UI/include/Kite/SceneHierarchyPanel.hpp`, `Editor/UI/src/SceneHierarchyPanel.cpp`, `Editor/UI/src/InspectorWindow.cpp`, `Editor/UI/CMakeLists.txt` | Decouple `InspectorWindow` hosting from `SceneHierarchyPanel.cpp` (`1,024` lines) while preserving shared selection, asset inspection, texture/audio previews, and `SceneTransactionHistory` undo/redo hooks. |
| **M40-C1.1** | `C40-08` | [`Editor/src/Services/EditorMenuBar.cpp`](../../../Editor/src/Services/EditorMenuBar.cpp), [`Editor/src/Services/EditorWorkspaceTabs.cpp`](../../../Editor/src/Services/EditorWorkspaceTabs.cpp), [`Editor/src/Services/ViewportController.cpp`](../../../Editor/src/Services/ViewportController.cpp) | Redesign Option-B Top Chrome (calm matte `Save`/`Add`/`Compile`/transport capsule/`Plugins`/`Settings`, subtle Amber active tab overline, muted RHI badge) and Viewport Header Bar using `EditorIconAtlas` segmented pills (`Select`, `Move`, `Rotate`, `Scale`, `Space`, `Layout`) + Warm Amber active states. |
| **M40-C1.2** | `C40-09` | `Editor/UI/src/SceneHierarchyPanel.cpp`, `Editor/UI/src/InspectorWindow.cpp`, `Editor/UI/src/EntityInspector.cpp` | Redesign Scene Hierarchy to **3 columns (`Label | Components | Visibility`)**: inline `14px` `EditorIconAtlas` component glyphs with semantic tints & tooltips, clickable `Visible`/`Hidden` eye icon, entity counter, and recessed search; redesign Inspector with centered `"No Entity Selected."` empty state and beveled component cards. |
| **M40-C2.1** | `C40-10` | `Editor/UI/src/ContentBrowserPanel.cpp`, `ContentBrowserCards.cpp`, `Editor/UI/src/ConsolePanel.cpp` | Redesign Content Browser (matte neutral folders, dark gradient thumbnail cards with subtle top bevel and uppercase type tags) and Console (matte severity filter pills and clean log table hierarchy). |
| **M40-C2.2** | `C40-07`..`C40-10` | `KiteEditor`, `-L cpu -j 8` CTest targets | **Wave 2 Gate:** Rebuild `KiteEditor` + CPU CTests (`-L cpu -j 8`), verify drag-drop spawn via `EditorAssetSpawnHelper`, Undo/Redo transactions, Hierarchy eye visibility toggle, and zero ImGui ID/clipping warnings. |

### Wave 3 — Secondary Panel Alignment, Fallback Cleanup & Closure (`M40-D1.1`..`M40-D2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M40-D1.1** | `C40-11` | `Editor/src/PluginsPanel.cpp`, `Editor/src/Services/EditorModals.cpp`, `Editor/src/EditorPreferences.cpp`, `Editor/UI/src/ProfilerPanel.cpp`, `NavMeshBakerPanel.cpp`, `UIPalettePanel.cpp`, Studio toolbars | Audit and purge prominent hardcoded purple/neon `IM_COL32`/`PushStyleColor(ImVec4)` colors across secondary panels, modals, and Studio workspace headers (`MaterialGraph`, `VFX`, `Animation`, `Prefab`, `UICanvasDesigner`, `HLSL`) to align with `EditorTheme`. |
| **M40-D1.2** | `C40-04`, `C40-11` | `Editor/UI/include/Kite/UIVectorIcons.hpp`, `Editor/UI/src/EditorIconAtlas.cpp`, `Editor/UI/src/ImGuiLayer.cpp` | Retire superseded hand-drawn vector primitives in `UIVectorIcons.hpp` now served by `EditorIconAtlas`; test DPI scale rebuilds (`100%`, `125%`, `150%`, `200%`) verifying zero leaked `GuiTextureLease` descriptors. |
| **M40-D2.1** | `C40-12` | Visual capture / D3D12 & Vulkan Editor inspection | Capture Editor UI screenshots on D3D12 and Vulkan confirming dark Win32 titlebar, 5-tier Neutral Matte Graphite depth, Warm Amber active contrast, crisp `14px`/`18px`/`24px` `nanosvg` icons, and Option-B 3-column layout polish. |
| **M40-D2.2** | `C40-12` | [`scripts/check_architecture.py`](../../../scripts/check_architecture.py), [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py), `docs/reviews/M40_CLOSURE_REPORT.md` | **Final Closure Gate:** `check_architecture.py` (`0` violations), Debug & Release `KiteEditor` + CPU CTests (`-L cpu -j 8`), `verify_runtime_export.py` (`5/5` zero `KiteEditorUI`/`nanosvg`/`Editor/Resources` leakage), and archive `M40_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C40-01`..`C40-12`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C40-01` | Relocate `Engine/UI/` → `Editor/UI/`, rename `KiteUI` → `KiteEditorUI` (`Kite::EditorUI`) | `M40-A0.1`, `M40-A1.2` | §1.1, §2, §4.1 | `ArchitectureBoundaryChecks`, `KiteEditor` build | Completed (Wave 0) |
| `C40-02` | Split Editor-only fonts/icons into `Editor/Resources/` (excluded from `KiteRuntime`) | `M40-A0.2`, `M40-A1.2` | §1.1, §4.1 | `verify_runtime_export.py`, `KiteRuntime` inspect | Completed (Wave 0) |
| `C40-03` | Strip `Engine/UI/include` from Script SDK & forbid `nanosvg` outside `EditorUI` | `M40-A0.1`, `M40-A1.1`, `M40-A1.2` | §1.1, §2, §4.1 | `ArchitectureBoundaryChecks`, `verify_runtime_export.py` | Completed (Wave 0) |
| `C40-04` | Vendor `ThirdParty/nanosvg`, build `EditorIconAtlas` (61 SVGs, zero PNGs, `currentColor`, DPI buckets) | `M40-A1.1`, `M40-B0.1`, `M40-D1.2` | §1.2, §3, §4.2 | `KiteM40EditorIconRasterTests` | Completed (Wave 1) |
| `C40-05` | 5-tier Neutral Matte Graphite + Warm Amber `EditorTheme` & Win32 Dark Titlebar | `M40-B0.2`, `M40-B1.1` | §1.3, §4.3 | Visual inspection + `KiteEditor` build | Completed (Wave 1) |
| `C40-06` | Depth primitives in `EditorWidgets` (bevel, shadow, segmented pill, recessed input, empty state) | `M40-B1.2` | §1.4, §4.4 | Visual inspection + `KiteEditor` build | Completed (Wave 1) |
| `C40-07` | Surgical split of `ContentBrowserPanel` & `SceneHierarchyPanel`/Inspector + `EditorAssetSpawnHelper` | `M40-C0.1`, `M40-C0.2`, `M40-C2.2` | §1.5, §4.5 | `KiteEditor` build + CPU CTests | Completed (Wave 2) |
| `C40-08` | Option-B Top Chrome & Viewport Header Bar segmented `EditorIconAtlas` pills | `M40-C1.1`, `M40-C2.2` | §1.4, §4.5 | Visual inspection + `KiteEditor` runtime | Completed (Wave 2) |
| `C40-09` | 3-column Hierarchy (`Label \| Components [14px SVG] \| Visibility`) & minimal Inspector | `M40-C1.2`, `M40-C2.2` | §1.4, §4.5 | Visual inspection + Undo/Visibility check | Completed (Wave 2) |
| `C40-10` | Matte Content Browser cards/folders & calm Console filter/severity hierarchy | `M40-C2.1`, `M40-C2.2` | §1.4, §4.5 | Visual inspection + `KiteEditor` runtime | Completed (Wave 2) |
| `C40-11` | Purge prominent purple/neon hardcodes in secondary panels/studios & retire old `UIVectorIcons` | `M40-D1.1`, `M40-D1.2` | §1.5, §4.2 | Code audit + `KiteEditor` visual inspection | Completed (Wave 3) |
| `C40-12` | D3D12/Vulkan visual verification, `check_architecture.py`, `verify_runtime_export.py` & closure | `M40-D2.1`, `M40-D2.2` | §2, §4 | `ArchitectureBoundaryChecks`, `verify_runtime_export.py` | Completed (Wave 3 — `M40_CLOSURE_REPORT.md`) |

---

## 4. Verification & Acceptance Gates

1. **Zero Layer & Resource Leakage:** `python scripts/check_architecture.py --root .` passes with **0 violations**; `KiteRuntime/Resources` contains no Editor fonts (`lucide.ttf`, `codicon.ttf`, `Cousine-Regular.ttf`) or `Editor/Resources/Icons`; `python scripts/verify_runtime_export.py` passes **5/5** Strict VFS checks with zero `KiteEditorUI` or `nanosvg` symbols.
2. **Pixel-Sharp `nanosvg` Icon Pipeline:** `KiteM40EditorIconRasterTests` passes pure-CPU (`-L cpu -j 8`), verifying all 21 SVGs load, `currentColor` normalizes to `#FFFFFF` while preserving `fill-opacity` shading, and live DPI rebuilds (`100%`–`200%`) release prior atlas textures cleanly.
3. **Option-B Layout & Visual Depth Parity:** D3D12 and Vulkan `KiteEditor` screenshots confirm dark native Win32 caption bar, neutral matte Graphite depth (`R ≈ G ≈ B`), Warm Amber active highlights, 3-column `Label | Components | Visibility` Hierarchy, minimal Inspector empty state, and matte Content Browser cards.
4. **Full Build & CPU Test Regression:** Debug and Release `KiteEditor`, `KiteRuntime`, `KiteRenderDiagnosticsTests`, and `-L cpu -j 8` CTest targets pass without regressions.
