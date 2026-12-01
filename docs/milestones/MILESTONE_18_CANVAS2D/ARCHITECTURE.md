# Milestone 18 — Canvas2D and In-Game UI Architecture

**Status** — **Delivered & Verified (`M18-A1`..`M18-C2`; `bc8b33c5`..`cc6cb45e`; see [M18_C2_GEMINI_DELIVERY.md](../../reviews/M18_C2_GEMINI_DELIVERY.md)); Consolidated Independent Codex Closure (`M18-C3`) remains Open/Pending.** Clean-Slate Canvas2D & Visual UI Studio target for **Phase 47** (3-Batch / 7-Checkpoint schedule `M18-A1`..`M18-C3`). Built directly atop the completed **M17 Core Systems** baseline merged on `main` (`2661fc38`) with zero dependency on deferred M16 Ray Tracing (`RT-01`..`RT-09`), M19 Animation, or M20 VFX. [Execution and acceptance plan](PLAN.md).

---

## 1. Clean-Slate Policy (Zero `.kiteui`, Zero Legacy Dual Paths)

Milestone 18 applies a strict clean-slate cutover across the Canvas2D authoring, runtime, font, and rendering pipeline:

1. **Single Canonical Asset Format (`.kiteasset`, `AssetKind::Canvas`):** Permanently purge the legacy `.kiteui` extension and all transparent `.kiteui -> .kiteasset` fallback redirects across `UIParser`, `SceneSerializer`, `UICanvasDesignerPanel`, `EntityInspector`, `ContentBrowserPanel`, `AssetTypes`, `AssetMetadataSerializer`, and test fixtures. Every Canvas2D document is a native `.kiteasset` file with root block `Canvas { ... }`, `AssetDSL::PeekAssetKind == AssetKind::Canvas`, and an AF-01 embedded `# KiteFileIdentity: 1` UUID (zero `.meta` sidecars).
2. **Strict Separation of Immutable Definition vs Mutable Runtime Instance:** Eliminate the legacy single-object `UIDocument` model that mixed authored properties, binding mutations, computed rectangles, and hover/press/focus state—and eliminated Play/Edit aliasing caused by shallow-copying `std::shared_ptr<UIDocument>` during `Scene::Copy`. Authored trees live in immutable `UIDocumentDef` records keyed by stable `uint64_t UINodeUID` (**zero raw `UINode*` handles** across selection, bindings, or scene boundaries); every Scene and Designer Preview owns an isolated `UIInstance`.
3. **Single Unified Layout Model (`RectTransform` Only):** Delete the legacy dual-layout branch (`UseRectTransform == false` with parallel `Anchor`/`Position`/`Size` fields and `SyncTransformFromLegacy`/`SyncLegacyFromTransform`). Every node uses one canonical `RectTransform` model with anchors, offsets, pivot, min/max constraints, margin, padding, rotation/scale, and deterministic flow rules.
4. **Single Coordinate Authority (`UICanvasMapping`) & Single Authoring Session (`UICanvasSession`):** Replace the four divergent coordinate transforms across `UIDocument`, `EditorLayer`/`RuntimeLayer`, `RectTransformGizmo`, and `UIPalettePanel` with one shared `UICanvasMapping` in `Kite::UI2D`. Replace split-brain direct `UINode*` mutations across `UICanvasDesignerPanel` and `SceneHierarchyPanel`/Scene Viewport with one transaction-safe `UICanvasSession` + `UICanvasHistory` (mirroring M16's `MaterialGraphSession`).
5. **Cross-Platform VFS Font Pipeline & M17 Drift Cleanup:** Delete the Win32 GDI `CreateFontW("Consolas")` hardcoding in `FontRasterizer` and the incomplete `std::ifstream` `UIFont::LoadFromKiteFont` stub. Replace them with a cross-platform UTF-8 `.ttf`/`.otf` rasterizer reading bytes through `FileSystem::ReadBinaryFile` (loose + mounted `.kitepak`). Complete remaining `RuntimeLayer` hygiene by removing leftover hardcoded `KeyCode::Escape -> m_IsPaused` and shipping-runtime `CheckAndHotReload()` polling.

---

## 2. Product Boundaries & 6-Level Module Ownership (`architecture_rules.json`)

Every M18 subsystem respects the 6 enforced layers in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and passes `scripts/check_architecture.py` with zero baseline allowances and strict Zero-ImGui enforcement outside Level 5 Editor UI:

| Layer / Module | Owns in M18 | Must Exclude |
| --- | --- | --- |
| `Level 0` · `Engine/Core` | `BlockText` (parser with `TextSourceLocation`, escaping, comment stripping), `FileSystem` (VFS `.kitepak` reads, `Exists`, atomic writes, AF-01 `WriteIdentifiedTextFile`/`ReadFileIdentity`), `DecodedImage`, `UUID`, `Path` | Platform, RHI, Renderer, UI2D, UI, Scene, ImGui |
| `Level 1` · `Engine/Platform` | Cross-platform UTF-8 `FontRasterizer` (explicit `M18-C1` vendor addition of standalone public-domain `ThirdParty/stb/stb_truetype.h` + `stb_rect_pack.h` reading `.ttf`/`.otf` via `FileSystem::ReadBinaryFile`, exact glyph/kerning/line metrics, revision-keyed coverage atlas cache with `Engine/Resources/Fonts/Roboto-Medium.ttf` default); `Input` / `InputActionMap` UI focus suppression (`SetGameplayInputBlocked`) and keyboard/pointer/wheel state | Win32 GDI font hardcoding, `ThirdParty/imgui/*`, RHI, Renderer, Asset, Scene, UI2D, UI, ImGui |
| `Level 2` · `Engine/Asset` | `AssetType::Canvas` / `AssetKind::Canvas` strictly mapped to `.kiteasset` (`Canvas { ... }`); `.kiteui` purged from `AssetTypes.hpp` and `AssetMetadataSerializer.cpp`; `AssetCooker` preflight/packaging hooks consuming typed UI dependencies | `.kiteui` extensions/redirects, Renderer, RHI, Scene, UI, ImGui |
| `Level 2` · `Engine/Renderer` | Immutable `CanvasRenderPacket` & `CanvasDrawBatch` contracts (`CanvasRenderer.hpp`); `CanvasRenderer` with **run-length `(Texture, ScissorRect)` batching**, **per-frame `HostUpload` vertex/index ring buffers** synchronized with `RHIDescriptorRing` completion tokens, explicit straight-alpha blending convention, D3D12/Vulkan/OpenGL offscreen RTT & swapchain parity; `ImageTextureCache` & `RuntimeRenderTargetRegistry` (`rt://`) `DeviceEpoch` leases | Direct DOM/layout evaluation, Scene, Editor UI, ImGui |
| `Level 2` · `Engine/UI` (`UI2D` slice — Zero-ImGui) | Immutable `UIDocumentDef` (`UINodeUID`, `UINodeDef`, `UIBindingDef`, `UIDependency`, `UIValidationDiagnostic`); `BlockText`-backed `UIParser` + strict validator + `EnumerateDependencies()`; single `UICanvasMapping`; unified `RectTransform` & `UILayoutEngine` (`Row`, `Column`, `ScrollView`, `Min/Max`, `Margin`/`Padding`, `ZIndex`, `ClipChildren`); mutable per-consumer `UIInstance` (bindings with defaults, layout cache, pointer capture, hit-blocking, focus/keyboard nav, deferred action queue); `UICanvasPacketBuilder` (emits `CanvasRenderPacket`); pure-CPU `UICanvasSession` + `UICanvasHistory` (typed transactions, undo/redo, selection by `UINodeUID`, candidate source validation); owner-scoped `UIDataContext` | `<imgui.h>`, Editor panels, `Scene`, `Scripts`, `.kiteui` shims, raw `UINode*` public handles, legacy dual layout |
| `Level 3` · `Engine/Scene` | `UICanvasComponent` (`UUID AssetHandle`, `AssetPath`, `DataSourceEntityID`, `SortOrder`, `Visible`, `RenderTargetId`, immutable `Definition`, per-scene `UIInstance` — preserving `KITE_SCRIPT_ABI_VERSION = 5` unchanged); deep per-scene `UIInstance` creation in `RuntimeComponentCodec` (zero Edit/Play sharing); shared `SceneUISystem` (deterministic canvas sorting, `ScriptStackComponent` -> scoped `UIDataContext` sync, pointer/wheel/keyboard routing, deferred generation-validated action drain at simulation/UI boundary); VFS-safe `SceneSerializer` (`FileSystem::Exists` + AF-01 UUID resolution) | Dear ImGui, direct Editor widgets, shallow-copied mutable `UIDocument` |
| `Level 5` · `Engine/UI` (Editor), `Editor`, `Runtime` | **Editor UI & `EditorLayer`:** Instanced `RectTransformGizmo` (non-singleton, driven by `UICanvasMapping` + `UICanvasSession` drag transactions); unified visual `UICanvasDesignerPanel` (Hierarchy, Palette drag-drop, interactive GPU Canvas Preview, Inspector, Font/Image asset pickers, dynamic `.kiteasset` source editor, isolated sample data & action log, `DocumentGuard` integration); thin Scene Viewport 2D preview overlay sharing `UICanvasMapping` (zero direct raw `UINode*` mutation in `SceneHierarchyPanel`). **Runtime:** Zero-ImGui `RuntimeLayer` executing `SceneUISystem` over VFS-mounted `.kitepak` assets (zero hardcoded `Escape` pause, zero shipping `CheckAndHotReload()`). | Global `RectTransformGizmo::Get()`, 64KB fixed source `char[]`, split-brain raw `UINode*` editing, `.kiteui` pickers/dialogs, shipping hot-reload or hardcoded pause keys |

---

## 3. Core Architecture Diagrams

### 3.1. End-to-End Authoring, Runtime & Rendering Data Flow

```mermaid
flowchart LR
    File[".kiteasset (AssetKind::Canvas)\nBlockText + AF-01 Embedded UUID"]
    Parser["UIParser & Validator (UI2D)\nBlockText + Schema Checks"]
    Session["UICanvasSession & History (UI2D)\nWorking Def, Undo/Redo, Selection by NodeUID\nCandidate Source Validation"]
    Def["UIDocumentDef (Immutable)\nStable uint64 NodeUIDs\nTyped Tree, Bindings & Dependencies"]
    Inst["UIInstance (Per-Scene / Per-Preview)\nEvaluated Values, Layout Cache\nPointer Capture, Focus, Scroll, Action Queue"]
    Map["UICanvasMapping (Single Source)\nLogical <-> Viewport <-> Physical Pixels"]
    Ctx["UIDataContext\n(Scene / ScriptStack / Isolated Mock)"]
    Packet["CanvasRenderPacket (Immutable)\nZ-Sorted, Clipped, Batched Quads\nFont / Image / RT Leases"]
    Renderer["CanvasRenderer (Renderer / RHI)\nRun-Length Batching + Per-Frame Upload Ring\nD3D12 / Vulkan 1.3 / OpenGL"]
    Actions["SceneUISystem Action Drain\nScene + Generation Validated Boundary"]
    Cook["AssetCooker & M21 Graph\nTyped Required/Optional Dependencies"]

    File <--> Parser
    Parser --> Def
    Session <--> File
    Session --> Def
    Def --> Inst
    Map --> Inst
    Ctx --> Inst
    Inst --> Packet
    Inst --> Actions
    Packet --> Renderer
    Def --> Cook
```

### 3.2. Clean Edit / Play / Preview Isolation Model

```mermaid
flowchart TB
    Asset["Shared Immutable UIDocumentDef\n(const, Generation N)"]
    subgraph Designer["UICanvasDesignerPanel (Editor)"]
        Sess["UICanvasSession\nPrivate Working Def + Undo Stack"]
        PrevInst["Isolated Preview UIInstance\nSample UIDataContext + Local Action Log"]
        Sess --> PrevInst
    end
    subgraph EditScene["m_EditorScene"]
        EditInst["Edit Preview UIInstance\n(Read-Only Layout/Render)"]
    end
    subgraph PlayScene["m_RuntimeScene (Scene::Copy)"]
        PlayInst["Play UIInstance\nLive Gameplay UIDataContext\nIsolated Hover/Focus/Scroll/Actions"]
    end

    Asset --> EditInst
    Asset --> PlayInst
    Sess -. "Explicit Save / Reload" .-> Asset
```

---

## 4. Detailed Subsystem Contracts

### 4.1. Asset Schema, Stable Identity & Validation (`UIDocumentDef` + `UIParser`)

- **Canonical File Format:** `.kiteasset` with root block `Canvas { ... }` and `# KiteFileIdentity: 1` (managed exclusively via `FileSystem::WriteIdentifiedTextFile` and `FileSystem::ReadFileIdentity`). Zero `.kiteui` reads, writes, filters, or redirects remain in production code.
- **Stable Node Identity (`UINodeUID`):** Every node in `UIDocumentDef` carries a non-zero `uint64_t NodeUID` (persisted as `uid: <u64>`, auto-assigned deterministically on creation or parse if newly created, never recycled within a document) alongside an optional human-readable `Name`/`ID` string (used for symbolic lookup and explicit keyboard navigation targets). All parent/child links, bindings, selection sets, focus targets, and undo snapshots reference `UINodeUID` — never raw `UINode*` pointers or vector indices.
- **Strict `BlockText` Codec:** `UIParser` parses via `Kite::BlockText::Parse` to surface exact `(Line, Column)` diagnostics. Validation enforces:
  1. Single `Canvas` root block, bounded nesting depth (`<= 64`), acyclic parentage, unique `UINodeUID`s, and unique non-empty symbolic `id`s within a document.
  2. Strict node kind allowlist (`Canvas`, `Panel`/`Rectangle`, `Text`, `Image`, `Button`, `ProgressBar`, `RadialGauge`, `Row`, `Column`, `ScrollView`) — unknown node kinds fail validation with exact source location instead of silently falling back to `Rectangle`.
  3. Finite numeric values (`std::isfinite` on all floats/vec2/vec4; `MinSize >= 0`, `MaxSize >= MinSize` when bounded, `FontSize > 0`, `ReferenceResolution > 0`).
  4. Full lossless round-trip of all properties (`uid`, `id`, `visible`, `enabled`, `raycastTarget`, `zIndex`, `clipChildren`, full `RectTransform`, `minSize`, `maxSize`, `margin`, `padding`, `normalColor`/`hoverColor`/`pressedColor`/`disabledColor`, `autoSize`, `font`, `fontSize`, `textAlign`, `texture`, `scrollBar`/axes, bindings, defaults, and actions) with proper string quoting/escaping via `BlockText::QuoteString`.
- **Typed Dependency Enumeration (`EnumerateDependencies()`):** Every validated `UIDocumentDef` exposes `std::vector<UIDependency>` containing `{ OwnerNodeUID, PropertyName, Kind (Image | Font | CanvasTemplate | RuntimeTarget), AssetRef, Required }`. Native assets resolve through embedded AF-01 UUIDs; raw images (`.png`, `.tga`, etc.) and raw fonts (`.ttf`, `.otf`) resolve through canonical project-root-relative paths. Runtime targets (`rt://...`) are tagged as dynamic non-packaged references so `AssetCooker` and M21 reachability do not misclassify them as missing files. Computed rectangles, hover/focus/capture state, scroll offsets, and sample preview values are never serialized.

### 4.2. Authoring Transactions & Unified Visual Studio (`UICanvasSession` + `UICanvasDesignerPanel`)

- **Transaction Model (`UICanvasSession` + `UICanvasHistory`):** Mirrors M16's `MaterialGraphSession` pattern inside pure-CPU `Kite::UI2D`:
  - Maintains `m_Working` and `m_Saved` `UIDocumentDef`, monotonic `WorkingRevision` and `SavedRevision`, and `SelectedNodeUIDs`.
  - Supports `BeginTransaction(label)` / `CommitTransaction()` / `CancelTransaction()` so continuous gizmo drags, slider scrubs, or multi-node moves collapse into **one atomic undo step**; branching after undo discards the redo tail while preserving dirty tracking against `SavedRevision`.
  - Typed mutators (`CreateNode`, `DeleteNodes`, `DuplicateNodes`, `ReparentNode`, `ReorderNode`, `SetNodeTransform`, `SetNodeProperty`, `SetNodeBinding`, `RemoveNodeBinding`) validate invariants before committing; invalid edits fail atomically with a structured `UIValidationDiagnostic` without corrupting working state.
  - **Direct Source Editing Gate:** Direct edits in the Source Editor operate on a candidate text buffer (`std::string`, no 64KB cap). Compiling parses and validates a candidate `UIDocumentDef`; if invalid, the previous valid working/preview `UIDocumentDef` remains intact and rendered alongside exact `(Line, Column)` error diagnostics.
  - **Atomic Persistence, Dirty Guards & Editor Scene Sync:** `Save` / `SaveAs` uses `FileSystem::WriteIdentifiedTextFile` (preserving UUID on Save, generating a new UUID on Save As). A failed save leaves the prior committed file bytes untouched and keeps the working session dirty. On a successful Save, Editor notifies active `m_EditorScene` `UICanvasComponent` bindings (via an explicit publish callback or `FileSystem::GetPathWriteRevision` check) so matching scene previews rebind the new immutable `UIDocumentDef` immediately without shipping filesystem polling. `UICanvasDesignerPanel` plugs into `EditorLayer::m_DocumentGuard` so close/reopen/project-switch actions honor Save / Discard / Cancel cleanly.
- **Unified Authoring UX (Eliminating Split-Brain Editing):**
  - `UICanvasDesignerPanel` is the canonical Visual Canvas Studio: Hierarchy panel (reparent/reorder/delete/duplicate), Widget Palette (click + drag-drop), Interactive GPU Preview Canvas with instanced `RectTransformGizmo` (non-singleton) and responsive viewport presets (`16:9`, `21:9 Ultrawide`, `Narrow`, `Fit Window`, DPI `1.0x/1.5x/2.0x`), Typed Property & Binding Inspector with Font/Image pickers, Auto-Detected Sample Data Controls + Isolated Action Log, and Synchronized `.kiteasset` Source View.
  - **Scene Viewport 2D Mode (`EditorLayer` + `SceneHierarchyPanel`):** Renders in-scene `UICanvasComponent` overlays using the exact same `UICanvasMapping` and GPU `CanvasRenderPacket`, and exposes scene-level attachment properties (`AssetPath`, `DataSourceEntityID`, `SortOrder`, `Visible`, `RenderTargetId`, `"Open in Canvas Designer"`). Direct raw `UINode*` mutation in `SceneHierarchyPanel` is removed; any visual editing routes through `UICanvasSession` so undo history, dirty state, and disk synchronization stay consistent.

### 4.3. Coordinate Space, Unified `RectTransform` & Deterministic Layout (`UICanvasMapping` + `UILayoutEngine`)

- **Single Coordinate Authority (`UICanvasMapping`):**
  - Defines three explicit spaces and exact bidirectional transforms (`LogicalToViewport`, `ViewportToLogical`, `LogicalToPhysical`, `PhysicalToLogical`):
    1. **Canvas Logical Space:** Logical units (`LogicalSize`, e.g., responsive `ViewportPhysical / EffectiveScale` in `ScaleWithScreenSize` mode, or `ReferenceResolution` in fixed/letterbox preview).
    2. **Viewport / Preview Space:** ImGui window / OS client screen coordinates (`ViewportOrigin`, `ViewportSize`, `ContentOrigin`, `ContentSize`).
    3. **Physical Render-Target Space:** Framebuffer / swapchain / offscreen RTT pixel coordinates (`PhysicalSize`, `DPIScale`, `EffectiveScale`).
  - **Responsive Scale Policy:** Supports `ScaleWithScreenSize` (with configurable match weight `0 = Width`, `1 = Height`, `0.5 = Balanced`, expanding the root logical rectangle to cover the true viewport aspect ratio so `TopRight`, `BottomRight`, and `StretchAll` anchors hug edges natively on `16:9`, `21:9` ultrawide, and narrow viewports!) alongside `ConstantPixelSize` and `LetterboxFit`.
  - Consumed identically by `UILayoutEngine`, `UICanvasPacketBuilder`, `UIInstance::ProcessPointer`, `RectTransformGizmo`, and `UIPalettePanel` drag-drop — guaranteeing zero drift between visual rendering, hit-testing, and manipulation handles.
- **Deterministic Two-Pass Layout (`UILayoutEngine`):**
  1. **Pass 1 (Bottom-Up Measure):** Computes intrinsic `DesiredSize` (exact `FontRasterizer` text bounds for `AutoSize` `Text`, child sums + spacing + padding for `Row`/`Column`, content bounds for `ScrollView`), clamped deterministically by `[MinSize, MaxSize]` and non-negative zero-area guards.
  2. **Pass 2 (Top-Down Arrange):** Applies parent content rect (inset by parent `Padding`), child `RectTransform` (`AnchorMin`, `AnchorMax`, `Pivot`, `AnchoredPosition`, `SizeDelta`, `Margin`), and `MinSize`/`MaxSize` clamping. `Row` and `Column` arrange children **once** along the primary axis (fixing the double-arrange bug) with cross-axis alignment and explicit overflow behavior. `ScrollView` arranges its content subtree inside an offset viewport rect and clamps `ScrollOffset` to `[0, max(0, ContentSize - ViewportSize)]`.
  3. **Hierarchical Clipping, OBB Transform & Stacking:** Computes each node's effective `VisibleInHierarchy`, `EnabledInHierarchy`, axis-aligned `ClipRect` (intersected with parent `ClipRect` whenever `ClipChildren` or `ScrollView` is active; hardware `SetScissor` clipping is strictly axis-aligned in canvas/physical space and does not produce rotated scissor masks), world-space transformed quad corners (applying `Rotation` & `Scale` around `Pivot`, with local-space inverse transform stored for exact OBB hit-testing), and builds a deterministic **flat ordered display/hit list** sorted stably by `(ParentOrder, ZIndex, SiblingIndex)`. Both draw emission and reverse hit-testing iterate this exact same list.

### 4.4. Runtime Bindings, Input Routing, Focus & Deferred Actions (`UIInstance` + `SceneUISystem`)

- **Typed Binding Engine:** Evaluates bindings inside `UIInstance` (never mutating `UIDocumentDef`) with:
  - `Direct` (`"{Player.Health}"`), multi-placeholder `Interpolated` (`"HP: {Player.HP} / {Player.MaxHP}"`), and `Ternary` (`"{Player.LowHP ? #FF3344FF : #22C55EFF}"`).
  - **Explicit Default / Fallback Values:** Every binding declares an optional default (or preserves the node's authored literal value from `UIDocumentDef`) applied deterministically whenever a key is absent or removed from `UIDataContext`.
  - **Documented Type Conversions:** Exact conversion matrix across `int32_t`, `float`, `bool`, `std::string`, and `glm::vec4`, plus dirty invalidation of layout whenever a bound property affects geometry (`text`, `visible`, `size`, `padding`, `value` where applicable).
- **Pointer, Wheel & Keyboard Focus Routing (`UIInstance`):**
  - **Reverse Draw-Order Hit-Test (Clip + OBB):** Iterates the sorted display list in reverse; skips nodes where `!VisibleInHierarchy` or where the pointer lies outside the node's effective axis-aligned `ClipRect` (a clipped or hidden node can **never** receive a pointer hit), and tests pointer inclusion in the node's local OBB space (inverse-transformed by `Rotation` and `Scale` around `Pivot`).
  - **Hit-Blocking & Disabled Semantics:** Any node with `RaycastTarget == true` (default `true` on `Panel`, `Image`, `Button`, `ScrollView`; `false` on decorative `Text`) blocks clicks from falling through to lower siblings/canvases. Disabled controls (`!EnabledInHierarchy`) still block raycasts if `RaycastTarget == true` but cannot hover, press, focus, or emit actions.
  - **Pointer Capture:** Pressing on an interactive control (`Button`, `ScrollView` drag) captures `CapturedNodeUID` until pointer release; `OnClickAction` triggers strictly on **release while still over the captured, visible, enabled, unclipped node** (mouse and touch compatible). Mouse wheel events route to the topmost hovered `ScrollView` ancestor.
  - **Keyboard & Gamepad Focus Navigation:** `NavigateFocus(Up | Down | Left | Right | Next | Prev)` resolves explicit `NavUp`/`NavDown`/`NavLeft`/`NavRight` targets by symbolic ID with deterministic fallback to next/previous focusable visible+enabled control in document order; `ActivateFocused` dispatches the focused control's action.
  - **Deterministic Focus/Capture Reset:** Focus and pointer capture automatically clear whenever the targeted node becomes hidden, disabled, clipped out, deleted, or on document reload, Play/Stop transition, or Scene teardown.
- **Scene-Owned Deferred Action Dispatch (`SceneUISystem`):**
  - During `UIInstance::ProcessPointer` / `ActivateFocused`, triggered actions are pushed into a bounded `PendingActions` queue (`{ ActionName, SourceCanvasEntityUUID, SourceNodeUID }`) rather than invoking script callbacks inline mid-iteration.
  - `SceneUISystem::DrainUIActions` drains the queue at the explicit Scene/UI frame boundary (outside `UIInstance` iteration), validating scene liveness and runtime generation before calling `UIDataContext::TriggerAction` (owner-scoped per M17). Actions can safely reload UI, pause, quit (`SceneRuntimeControl`), or change scenes with zero UAF risk.
  - `SceneUISystem` also consolidates the `ScriptStackComponent` -> scoped `UIDataContext` synchronization and multi-canvas `SortOrder` arbitration so `EditorLayer` and `RuntimeLayer` execute the exact same code path.

### 4.5. Cross-Platform Font Pipeline, Batched Renderer & Packaging (`FontRasterizer` + `CanvasRenderer`)

- **Cross-Platform UTF-8 TTF/OTF Font System (`FontRasterizer` + `UIFont`):**
  - Vendors standalone public-domain `stb_truetype.h` + `stb_rect_pack.h` into `ThirdParty/stb/` as an explicit authorized `M18-C1` vendor addition (completely separate from `ThirdParty/imgui/`).
  - Reads `.ttf`/`.otf` font files strictly through `FileSystem::ReadBinaryFile()` so loose Editor projects and packaged VFS `Data.kitepak` Runtimes share one identical code path.
  - Decodes UTF-8 codepoints (ASCII + Latin extended / Vietnamese / symbols such as `•`), dynamically packs RGBA8 coverage bitmaps (white RGB + glyph alpha in `A`) at quantized physical pixel sizes (`round(FontSize * EffectiveScale)` capped to bounded atlas pages) with exact `stbtt_GetCodepointHMetrics`, `stbtt_GetCodepointBitmapBox`, ascent/descent, and `stbtt_GetCodepointKernAdvance` so `MeasureText` and emitted glyph quads match pixel-for-pixel while feeding directly into `Canvas2D`'s existing `BitmapText` (`PrimitiveType == 4`) shader route.
  - Per-node `UITextNode::FontPath` references project-root-relative `.ttf`/`.otf` files; empty `FontPath` resolves to the bundled engine default `Engine/Resources/Fonts/Roboto-Medium.ttf` (packaged alongside shaders into `Data.kitepak` by `AssetCooker`).
- **Immutable `CanvasRenderPacket` & Batched `CanvasRenderer`:**
  - `UICanvasPacketBuilder` produces an immutable `CanvasRenderPacket` containing sorted/rotated quad vertices (`CanvasVertex`, 80-byte aligned), indices, coalesced `CanvasDrawBatch` spans (`{ IndexOffset, IndexCount, TextureSlot, ScissorRect }`), image/font/runtime-target resource descriptors, and explicit `AlphaMode` (`StraightAlpha` default with clear blend equation parity across D3D12, Vulkan, and OpenGL: `RGB = Src*SrcA + Dst*(1-SrcA)`, `A = SrcA*1 + Dst*(1-SrcA)`).
  - **Run-Length Batching:** `CanvasRenderer` coalesces consecutive quads sharing the same `(TextureSlot, ScissorRect)` into a single `DrawIndexed` and single descriptor set binding—reducing typical HUD draw calls and descriptor allocations by 90%+ without changing the minimal shader layout.
  - **Per-Frame Upload Ring Buffers:** `CanvasRenderer::Storage` replaces its single shared `Vertices`/`Indices` `HostUpload` buffers with completion-stamped ring slots (aligned with `RHIDescriptorRing` slots), eliminating GPU read-while-write hazards across frames-in-flight and multi-surface Editor frames (Scene Viewport + Designer Preview in the same frame).
  - **Missing-Resource Policy & Diagnostics:** Missing **required** textures or fonts emit explicit structured diagnostics (owning canvas asset, `UINodeUID`, property, path) and fail strict cook/packaging validation; missing **optional** assets (explicitly marked `optional: true`) render a deterministic documented fallback (magenta/checker placeholder or bundled default font) with a single deduplicated warning rather than silently drawing an opaque white quad.

---

## 5. Critical Architectural Invariants

1. **Zero `.kiteui` Leakage & Full AF-01 Identity:** Zero production code, file dialogs, asset pickers, serializers, or active tests read, write, or redirect `.kiteui`. `AssetType::Canvas` / `AssetKind::Canvas` maps exclusively to `.kiteasset` (`Canvas { ... }`) with AF-01 embedded identity, and `UICanvasComponent` persists both `UUID AssetHandle` and `AssetPath` so Canvas attachments survive move/rename.
2. **Zero Raw-Pointer DOM Coupling & ABI v5 Preservation:** Neither `UICanvasSession`, `UIInstance`, `UIBindingDef`, nor any Editor panel stores raw `UINode*` pointers across frame or mutation boundaries. Every node reference is a stable `uint64_t UINodeUID`. `ScriptableEntity` (`KITE_SCRIPT_ABI_VERSION = 5`) remains untouched.
3. **Zero Edit/Play State Contamination:** `UIDocumentDef` is immutable once validated. `Scene::Copy` instantiates fresh `UIInstance` objects in `RuntimeComponentCodec`; Editor Play Mode and Designer Preview can never mutate `m_EditorScene`'s canvas state.
4. **Single Coordinate & Ordering Truth:** Layout, GPU draw emission, pointer hit-testing, `RectTransformGizmo`, and drag-drop all evaluate through `UICanvasMapping` and the exact same `(ZIndex, SiblingIndex)` sorted + clipped display list.
5. **Re-Entrancy-Safe Deferred Actions:** No script action callback executes inside `UIInstance::ProcessPointer` or `ActivateFocused`. Actions drain strictly at the `SceneUISystem` frame boundary with scene & generation validation.
6. **VFS-First Asset Loading & Packaging Parity:** `UIParser::ParseFile`, `SceneSerializer` (`FileSystem::Exists`), `FontRasterizer`, and `ImageTextureCache` load strictly through `FileSystem` so loose Editor and detached `Data.kitepak` Runtime behave identically.
7. **Frame-Safe GPU Submission:** Every `CanvasRenderer::Submit` writes into an idle ring buffer slot stamped with `RHIFrameContext::GetCompletion()`; zero Vulkan/D3D12 validation errors across simultaneous Scene + Designer Preview + RTT submissions.
8. **Zero-ImGui Lock:** `Kite::UI2D`, `Kite::Platform`, `Kite::Renderer`, `Kite::Scene`, `Kite::Scripts`, and `KiteRuntime` remain 100% ImGui-free, verified continuously by `scripts/check_architecture.py`.

---

## 6. Cross-Milestone Integration Contracts

- **Upstream Baseline ([M17 Core Systems](../MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md)):** Consumes M17's GPU `CanvasRenderer` RHI foundation, owner-scoped `UIDataContext`, `SceneRuntimeControl`, `ScriptStackComponent`, `EntityStateComponent::VisibleInHierarchy`/`HiddenInGame`/`EditorOnly`, `Input::SetGameplayInputBlocked`, and `RuntimeRenderTargetRegistry` (`rt://`). Closes remaining baseline drift (`UICanvasMapping` implementation and `RuntimeLayer` `Escape`/`CheckAndHotReload` cleanup) inside M18.
- **Parallel Independence from Deferred M16 Ray Tracing ([M16](../MILESTONE_16_RAY_TRACING/PLAN.md)):** M18 shares M16 Material Graph Studio's (`MAT-E` accepted) transactional session design (`MaterialGraphSession` pattern) and unified `.kiteasset` discipline, while maintaining **zero dependency** on deferred M16 Ray Tracing (`RT-01`..`RT-09`), M19 Animation, or M20 VFX.
- **Downstream Handoff to [M21 Cooker & Linter](../MILESTONE_21_COOKER/ARCHITECTURE.md):** Supplies `UIDocumentDef::EnumerateDependencies()` (typed required/optional `Image`, `Font`, `CanvasTemplate`, `RuntimeTarget` edges with owning `UINodeUID` and field context) plus a real packaged scene fixture attaching a Canvas `.kiteasset` HUD with custom `.ttf` font and `.png` image dependencies.
- **Downstream Handoff to [M24 Advanced Scene Rendering](../MILESTONE_24_SCENE_RENDERING/PLAN.md):** Preserves clean screen-space overlay and `rt://` render-to-texture composition boundaries independent of 3D visibility/lighting route changes.
