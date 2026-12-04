# Milestone 33 — Production World Authoring: SDK-Native Terrain & Spline Ecosystem Architecture

**Status:** Proposed (`Phase 62.0`–`62.3` — `4` Release Waves / `8` Batches `M33-A0`..`M33-D2` / `16` Atomic Checkpoints `M33-A0.1`..`M33-D2.2`, covering `12` Canonical Requirements `C33-01`..`C33-12`).  
**Baseline:** Post-M24/M25/M26/M27/M28/M30/M31 codebase — M24 Dual-Mode `Kite::Engine` + [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) + `Profiler`, M25 SoA dense `PluginServices` + `StructSize`-tiered Batch C-ABI + [`SceneTransactionHistory`](../../../Engine/Scene/include/Kite/SceneTransactionHistory.hpp) (`ExtensionYaml`), M26 `MaterialGraph` bindless compute/WPO + `< 64`-DWORD / `<= 7`-set ABI, M27 [`PhysicsShapeCache`](../../../Engine/Physics/include/Kite/PhysicsShapeCache.hpp) / `PhysicsShapeSerializer` (`KTDC` `PHYS`) / `SurfaceTagRegistry` / `SDK::PhysicsServiceId = 4`, M28 Decals/Probes, M31 [`SDK::NavigationServiceId = 5`](../MILESTONE_31_NAVIGATION/PLAN.md) (`RegisterWalkableGeometryProvider`), and existing foundation plugin DLLs [`Plugins/Spline`](../../../Plugins/Spline/README.md) & [`Plugins/Terrain`](../../../Plugins/Terrain/README.md) (`kite.terrain -> kite.spline` DAG already wired in [`Terrain.kiteplugin`](../../../Plugins/Terrain/Terrain.kiteplugin) & [`Plugins/Terrain/CMakeLists.txt`](../../../Plugins/Terrain/CMakeLists.txt)).  
**Scheduling & Handoffs:** Scheduled in Era 5 **post-M26 and post-M30** (integrating directly with M31 Navigation via `RegisterWalkableGeometryProvider` without modifying `Engine/Navigation`, and supplying real surface traction, roads, and terrain geometry to `Plugins/Vehicle`).  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Plugin-SDK Architecture & Resolved Codebase Gaps

Upgrading `Plugins/Spline` and `Plugins/Terrain` from minimal wireframe foundations into production world-authoring systems while strictly honoring [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) resolves **5 structural codebase gaps**:

1. **Zero-Violation Procedural Mesh & Texture Rendering Across the Plugin DLL Boundary (`C33-01`, `C33-02`):**
   - [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) strictly forbids `PluginSDK` from linking Engine/RHI/Renderer and forbids `PluginServices` from importing `SceneRendering`. As a result, current `Plugins/Terrain` and `Plugins/Spline` can only emit wireframe `DebugLines`.
   - *Resolution:* Mirror the existing [`SceneExtension::ExtractDebug`](../../../Engine/SceneData/include/Kite/SceneExtension.hpp#L40) seam by adding POD `ExtensionProceduralMesh` / `ExtensionProceduralTexture` descriptors and `SceneExtension::ExtractProceduralMeshes(...)` in Level-0 `Engine/SceneData`. Expose owner-scoped **`SDK::ProceduralGeometryServiceId = 7`** (`SDK::Version == 1`, POD) from `Engine/PluginServices` (Level 5), and extract revision-keyed `RHIMesh` / `RHITexture` / `MaterialGraph` overrides into [`RenderWorld::Meshes`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L100-L119) inside Level-4 [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp). This preserves zero-cycle layering while automatically giving Terrain chunks and Spline meshes D3D12/Vulkan parity, Forward+/VisBuffer shading, shadows, reflection probes, and M28 decals.

2. **Static `HeightField` & `Mesh` Colliders on `SDK::PhysicsServiceId = 4` (`C33-03`):**
   - [`PhysicsShapeCache.hpp`](../../../Engine/Physics/include/Kite/PhysicsShapeCache.hpp#L19-L28) currently defines `PhysicsShapeKind` `0..7` (`Box`..`Mesh`) without `HeightField`, and [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp#L161-L189) `PhysicsService` exposes no static collider creation or mutation APIs for plugin DLLs.
   - *Resolution:* Add `PhysicsShapeKind::HeightField = 8` backed by `JPH::HeightFieldShapeSettings` (supporting holes via `JPH::HeightFieldShapeConstants::cNoCollisionValue` and per-quad `PhysicsMaterialList` mapped to M27 `SurfaceTagId`) alongside `CreateStaticHeightFieldBody`, `CreateStaticMeshBody`, `UpdateStaticBody`, and `DestroyPluginOwnedBody` in `Engine/Physics`. Expose these through **`StructSize`-tiered `SDK::PhysicsService` extensions** (preserving `SDK::Version == 1`, `PhysicsServiceId = 4`, and strict owner teardown barriers in `PluginServices`).

3. **Dedicated `SDK::EditorViewportToolServiceId = 8` & Binary Delta Undo (`C33-03`, `C33-10`):**
   - [`EditorHost.cpp`](../../../Engine/PluginSDK/src/EditorHost.cpp#L18-L24) enforces an exact `StructSize == sizeof(services)` check on `EditorServices` (`id = 2`), and [`SceneTransactionHistory.hpp`](../../../Engine/Scene/include/Kite/SceneTransactionHistory.hpp#L65-L67) snapshots full `ExtensionYaml` text per edit—which would quickly exhaust its `64 MB` Undo budget and stall the Editor on `1024×1024` terrain brush strokes.
   - *Resolution:* Introduce versioned **`SDK::EditorViewportToolServiceId = 8`** (`SDK::Version == 1`, keeping existing `EditorServices` `id = 2` consumers such as `Plugins/Vehicle` intact) providing viewport tool registration, screen-to-world raycasts, 3D gizmo/control-point pick & drag handles, brush falloff ring rendering, richer Inspector widgets (`DragVec3`, `SliderFloat`, `Checkbox`, `Combo`, `AssetPicker`), and **`PushPluginUndoCommand`** backed by `SceneTransactionHistory::PushCustomCommand` so terrain sculpting stores compact dirty-chunk tile deltas (`< 64 KB`/stroke) instead of full YAML dumps.

4. **Chunked Binary `KTDC` `TERR` Container vs. Lightweight Scene ECS Payload (`C33-07`, `C33-12`):**
   - [`NativeTerrain.hpp`](../../../Plugins/Terrain/Runtime/include/KiteTerrain/NativeTerrain.hpp) currently serializes raw ASCII height floats inline (`<= 256×256`) and is disconnected from [`TerrainAsset.hpp`](../../../Engine/Asset/include/Kite/TerrainAsset.hpp).
   - *Resolution:* Keep the `kite.terrain/Terrain` ECS payload inside `.kitescene` lightweight (`< 2 KB` — referencing a `.kiteasset` `AssetKind::Terrain` + binary `KTDC` `TERR` chunk asset, grid metadata, layer/material palette, and `SurfaceTag` mappings; automatically migrating legacy `"terrain-native-v1"` inline payloads). Store 16-bit quantized heights, hole bitmasks, and 4/8-layer `RGBA8` splat weightmaps in chunked `KTDC` `TERR` containers cooked offline into `DerivedCacheStore` & `KTPK` v2 by `Engine/Cooker` without `Cooker -> Scene/Terrain/Spline` reverse links.

5. **Native Cross-Plugin DAG (`kite.terrain -> kite.spline`) & Zero-Churn M31 Navigation Bridge (`C33-06`, `C33-11`):**
   - [`Terrain.kiteplugin`](../../../Plugins/Terrain/Terrain.kiteplugin#L11) and [`Plugins/Terrain/CMakeLists.txt`](../../../Plugins/Terrain/CMakeLists.txt#L5-L9) already enforce `TerrainRuntime -> SplineRuntime` and `TerrainEditor -> SplineEditor`. Spline-to-Terrain carving queries `SplineRuntime`'s narrow C-ABI curve sampler directly, deforming height chunks, painting the configured Road splat layer, updating per-quad Jolt `HeightFieldShape` `SurfaceTagId`, and invalidating dirty bounds in M31's `NavigationWorld`. Both plugins feed M31 Navigation exclusively via `SDK::NavigationServiceId = 5` (`RegisterWalkableGeometryProvider`), requiring zero changes to `Engine/Navigation`.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M33 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | Reuses [`SectionedBinaryContainer`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp) (`KTDC`), `Kite::Compression` (LZ4), M24 `MemoryTelemetryRegistry` & `Profiler`. **`SceneData`:** adds `ExtensionProceduralMesh` / `ExtensionProceduralTexture` descriptors, `ExtractProceduralMeshes`, and `PushCustomUndo` extension bridge. | `RHI`, `Renderer`, `Physics`, `Scene`, `Editor`, `Terrain`, `Spline` |
| **Level 1** | `Physics`, `Navigation` (`OBJECT`) | **`Physics`:** `PhysicsShapeKind::HeightField = 8` (`JPH::HeightFieldShapeSettings` + holes + per-quad `SurfaceTagId`), plugin-owned static `HeightField`/`Mesh` body lifecycle. **`Navigation`:** untouched M31 `RegisterWalkableGeometryProvider` contract. | `Scene`, `Renderer`, `RHI`, `Editor`, `Terrain`, `Spline` |
| **Level 2** | `Asset`, `Renderer`, `PluginSDK`, `MaterialGraphCompiler` (`OBJECT`) | **`Asset` & `MaterialGraphCompiler`:** extends [`TerrainAsset`](../../../Engine/Asset/include/Kite/TerrainAsset.hpp) for chunk/splat metadata + `TerrainSplatBlend` `MaterialGraph` node & HLSL lowering (`< 64` DWORDs / `<= 7` sets). **`Renderer`:** `RenderWorld` procedural mesh/texture resolution support. **`PluginSDK`:** `SDK::ProceduralGeometryServiceId = 7`, `SDK::EditorViewportToolServiceId = 8`, `StructSize`-tiered `SDK::PhysicsServiceId = 4` extensions. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | `SceneTransactionHistory::PushCustomCommand` for compact plugin delta Undo/Redo; forwards plugin static collider calls & scene lifetime bounds cleanly. | `Plugins/Terrain`, `Plugins/Spline`, `<imgui.h>`, `Editor`, `RHISceneRenderer.hpp` |
| **Level 4** | `SceneRendering`, `EngineBundle`, `Plugins/Spline`, `Plugins/Terrain` | **`SceneRendering`:** [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp) resolves `ExtensionProceduralMesh` / `ExtensionProceduralTexture` proxies into `RenderWorld::Meshes` (cached by content revision). **`Plugins/Spline`:** `SplineRuntime` & `SplineEditor` DLLs (curves, road extrusion, `MeshShape`, gizmos, M31 `NavAreaId::Road`). **`Plugins/Terrain`:** `TerrainRuntime` & `TerrainEditor` DLLs (chunks, LODs, splatmaps, `HeightField`, brushes, Spline carving). | Plugins strictly exclude Engine, EnTT, Jolt, RHI, and raw ImGui headers (`Kite::SDK` only) |
| **Level 5** | `PluginServices`, `Cooker`, `UI`, `Editor`, `Runtime` | **`PluginServices`:** owner/thread/scene-validated implementations of `ProceduralGeometryServiceId = 7`, extended `PhysicsServiceId = 4`, and `EditorViewportToolServiceId = 8` + teardown barriers. **`Editor`:** [`ViewportController.cpp`](../../../Editor/src/Services/ViewportController.cpp) / [`ViewportGizmos.cpp`](../../../Editor/src/Services/ViewportGizmos.cpp) / Inspector tool host. **`Cooker`:** `TerrainCooker` & `SplineCooker` (`KTDC` `TERR` + `PHYS` pre-cook into `DerivedCacheStore`/`KTPK` v2) + `AssetLinter` `T001`–`T004`. **`Runtime`:** strict VFS chunked load with zero runtime baking. | `Cooker` excludes `Scene`, `Terrain`, `Spline`; `Editor` excludes direct `Spline`/`Terrain` includes |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph Authoring ["Editor Viewport & Dynamic Plugin DLLs (Kite::SDK Only)"]
        EditorHost["Editor ViewportController + ViewportGizmos + TransactionHistory"] <-->|"SDK::EditorViewportToolServiceId = 8 (Ray, Gizmos, Ring, Delta Undo)"| SplineEd["SplineEditor + TerrainEditor DLLs"]
        SplineRt["SplineRuntime DLL (spline-native-v2 + C-ABI Sampler)"] -->|"kite.terrain -> kite.spline Carving Query"| TerrainRt["TerrainRuntime DLL (KTDC TERR Chunks, LODs, Splatmaps)"]
    end

    subgraph Bridges ["Owner-Scoped Engine Bridges & Strict VFS Runtime"]
        SplineRt -->|"SDK::ProceduralGeometryServiceId = 7"| ProcGeo["PluginServices -> SceneData::ExtractProceduralMeshes -> RenderWorld::Meshes"]
        TerrainRt -->|"SDK::ProceduralGeometryServiceId = 7"| ProcGeo
        SplineRt -->|"SDK::PhysicsServiceId = 4 (MeshShape)"| PhysBridge["PluginServices -> PhysicsScene (JPH::MeshShape / JPH::HeightFieldShape)"]
        TerrainRt -->|"SDK::PhysicsServiceId = 4 (HeightField + Holes + SurfaceTagId)"| PhysBridge
        SplineRt -->|"SDK::NavigationServiceId = 5 (NavAreaId::Road)"| NavWorld["M31 NavigationWorld (WalkableGeometryProvider)"]
        TerrainRt -->|"SDK::NavigationServiceId = 5 (Dirty Chunk Triangles)"| NavWorld
        Cooker["Engine/Cooker (TerrainCooker + SplineCooker)"] -->|"KTDC TERR + PHYS -> DerivedCacheStore / KTPK v2"| RuntimeVFS["KiteRuntime (Strict VFS Chunk Load)"]
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.4`)

### 4.1 World-Authoring Plugin SDK Gateways (`C33-01`–`C33-03`)

- **`SDK::ProceduralGeometryServiceId = 7` (`SDK::Version == 1`, POD C-ABI):**
  - Vertex layout (`ProceduralVertexPOD`, `56 bytes`, trivially copyable): `Position[3]`, `Normal[3]`, `Tangent[4]`, `UV0[2]`, `UV1[2]`, `Color[4]`.
  - Endpoints (owner-, thread-, and scene-validated): `CreateMeshProxy`, `UpdateMeshProxy` (revisions increment only on dirty chunk rebuilds), `DestroyMeshProxy`, `UpsertProceduralTexture` (`R16_UNORM`, `RG16_FLOAT`, `RGBA8_UNORM`), `UpdateTextureRegion`, `DestroyProceduralTexture`, `SetProxyMaterialAndOverrides` (binds `.kiteasset` material + procedural splat/tint textures), `SetProxyTransformAndBounds`, and `SetProxyVisibilityAndLOD`.
  - **Engine Extraction & Telemetry:** `SceneData::ExtractExtensionProceduralMeshes` collects active proxies without allocations; [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp) caches RHI vertex/index buffers and `RHITexture` resources keyed by `(OwnerId, ProxyId, ContentRevision)`, emitting standard `RenderMeshInstance` entries for Forward+, VisBuffer, shadows, and decals, and reporting resident memory to M24 `MemoryTelemetryRegistry::RegisterCustomDomain("ProceduralPluginGeometry", MemoryDomainKind::PhysicalBacking)`.
- **`StructSize`-Tiered `SDK::PhysicsServiceId = 4` Static Collider Extensions (`C33-03`):**
  - Appends `CreateStaticHeightFieldBody` (grid dimensions, cell spacing, height scale/offset, quantized `uint16_t` or `float` samples, hole bitmask -> `JPH::HeightFieldShapeConstants::cNoCollisionValue`, per-quad material index + `SurfaceTagId` palette), `UpdateStaticHeightFieldRegion` (incremental sub-rect updates without full-terrain teardown), `CreateStaticMeshBody` (indexed triangle soup + `SurfaceTagId` material slots), and `DestroyPluginBody`.
  - All plugin-created bodies remain tracked by `(OwnerId, SceneId, BodyId)` inside `PluginServices` for deterministic cleanup on entity destroy, scene unload, or plugin DLL stop.
- **`SDK::EditorViewportToolServiceId = 8` (`SDK::Version == 1`, `C33-03`, `C33-10`):**
  - Preserves [`EditorServices`](../../../Engine/PluginSDK/src/EditorHost.cpp) (`id = 2`) untouched for existing plugins.
  - Exposes `RegisterViewportTool` / `UnregisterViewportTool` (active tool state, mouse press/drag/release + hover callbacks), `RaycastViewport` (returns world hit pos, normal, distance, entity), `DrawGizmoHandle` (interactive 3D translate/tangent/disc handles routed through [`ViewportGizmos.cpp`](../../../Editor/src/Services/ViewportGizmos.cpp)), `DrawBrushDecalRing` (terrain-projected falloff reticle), rich Inspector primitives (`DragVec3`, `SliderFloat`, `Checkbox`, `Combo`, `AssetPicker`), and **`PushPluginUndoCommand`** backed by `SceneTransactionHistory::PushCustomCommand`.

### 4.2 Production `Plugins/Spline` (`C33-04`–`C33-06`)

- **Spline Data Model (`NativeSpline` `spline-native-v2` with backward-compatible `"spline-native-v1"` reader):**
  - `SplineInterpolationMode::{Linear, CatmullRom, CubicBezier, Hermite}`, `bool ClosedLoop`, per-control-point `{Position[3], TangentIn[3], TangentOut[3], Width, RollDeg, MaterialSlot, SurfaceTag}`.
  - Precomputes uniform arc-length lookup tables (`SampleAtDistance`, `SampleAtParam`, `ClosestPointOnSpline`) using parallel-transport + up-vector stabilization to prevent banking flips on vertical curves.
- **Narrow C-ABI Curve Exports (`SplineRuntime`):**
  - Exports `kite_spline_sample_at_distance`, `kite_spline_closest_point`, `kite_spline_get_bounds`, and `kite_spline_for_each_in_scene` (alongside existing `kite_spline_width` / `kite_spline_step`) so `TerrainRuntime` queries live spline geometry cleanly across DLL boundaries.
- **Procedural Mesh Extrusion, Physics & M31 Navigation:**
  - `SplineExtruder` generates adaptive-curvature road/track/curb cross-section meshes (`MaterialSlot` + continuous arc-length UV + tangents + LOD strips) and submits chunked proxies through `ProceduralGeometryServiceId = 7`, plus optional static `MeshShape` colliders through `PhysicsServiceId = 4`.
  - Registers with M31 `SDK::NavigationServiceId = 5` (`RegisterWalkableGeometryProvider`) marking extruded drivable decks with `NavAreaId::Road` (or override per surface tag).
- **Editor Tooling (`SplineEditor`):**
  - Viewport point selection, 3D translation & Bézier tangent handles, per-point Roll/Width editing, Shift-click append/split, and Undo/Redo transactions via `EditorViewportToolServiceId = 8`.

### 4.3 Production `Plugins/Terrain` (`C33-07`–`C33-09`)

- **Chunked `KTDC` `TERR` Container & Lightweight ECS Component:**
  - Aligns [`TerrainAsset`](../../../Engine/Asset/include/Kite/TerrainAsset.hpp) with a binary [`SectionedBinaryContainer`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp) (`Magic = "KTDC"`, `DomainFourCC = "TERR"`):
    - `META` (v1): world size, chunk grid `ChunksX × ChunksZ`, `SamplesPerChunk` (`33` or `65`), `ChunkWorldSize`, height scale/min/max, active layer count (`<= 8`), layer descriptors (`Name`, `MaterialPath`, `AlbedoPath`, `NormalPath`, `ORMPath`, `TilingMeters`, `SurfaceTag`).
    - `CHKH`: LZ4-compressed (via `Core::Compression`) 16-bit height tiles (`ChunksX * ChunksZ`).
    - `HOLE`: per-quad hole bitmask.
    - `SPLA`: LZ4-compressed 4- or 8-layer `RGBA8` normalized splat weightmaps per chunk.
  - The `kite.terrain/Terrain` scene payload (`terrain-native-v2`, auto-migrating `"terrain-native-v1"`) stays `< 2 KB` in `.kitescene`, storing the `.kiteasset` / `.kiteterrain` reference, world bounds, LOD thresholds, physics collision settings, and layer overrides.
- **Chunked LOD Mesh Builder & Multi-Layer PBR Splat Material:**
  - Builds per-chunk LOD `0..3` meshes with crack-free boundary skirts (matching adjacent chunk LOD edges cleanly), omits hole quads, and uploads dirty chunk buffers via `ProceduralGeometryServiceId = 7` and splat weightmap textures via `UpsertProceduralTexture`.
  - Adds **`TerrainSplatBlend`** node & HLSL lowering in `Engine/Asset` / `Engine/MaterialGraphCompiler` (`4`/`8` layer albedo/normal/roughness blending + optional slope-weighted triplanar cliff blending), validated strictly under M26/M32 `< 64`-DWORD and `<= 7`-set bounds across D3D12 and Vulkan.
- **Chunked Jolt `HeightFieldShape` & M31 Navigation Provider:**
  - Creates/updates per-chunk Jolt `HeightFieldShape` static colliders via `SDK::PhysicsServiceId = 4` (respecting holes via `cNoCollisionValue` and per-quad dominant-layer `SurfaceTagId` -> M27 `PhysicsScene` & `Plugins/Vehicle` traction).
  - Supplies frustum/chunk-culled walkable triangles + `SurfaceTagId`s to M31 `SDK::NavigationServiceId = 5` (`RegisterWalkableGeometryProvider`), emitting dirty chunk invalidations when heights or splat layers change.

### 4.4 Sculpting Brushes, Spline-to-Terrain Carving, Cooking & Linting (`C33-10`–`C33-12`)

- **Viewport Sculpting Brushes (`TerrainEditor`):**
  - Brush modes: `RaiseLower`, `Smooth`, `Flatten`, `Ramp` (two-point ramp tool), `PaintLayer` (automatic sum-to-1 weight normalization across active layers), and `PaintHoles`.
  - Configurable `Radius`, `Strength`, `FalloffCurve`, and `Hardness`; renders a projected ring reticle (`DrawBrushDecalRing`); updates dirty chunks incrementally (`< 2 ms`/dab) capped by a per-frame rebuild budget; pushes compact `ChunkDeltaUndoCommand` records (`< 64 KB`/stroke) via `PushPluginUndoCommand`.
- **Spline-to-Terrain Carving (`TerrainEditor` + `TerrainRuntime` -> `SplineRuntime`):**
  - Evaluates selected `kite.spline/Spline` curves via `SplineRuntime`'s C-ABI sampler; deforms terrain heights within `Width * 0.5 + EmbankmentFalloff` honoring spline `RollDeg` banking, blends Road splat weights cleanly, updates affected Jolt `HeightFieldShape` regions + `SurfaceTagId`s, triggers M31 Navigation dirty-tile rebuild notifications, and wraps the entire operation in a single atomic Undo/Redo transaction.
- **Headless Cooking & `AssetLinter` `T001`–`T004` (`Engine/Cooker`):**
  - `TerrainCooker` & `SplineCooker` inspect `TerrainAsset`, `.kiteterrain` (`KTDC` `TERR`), and passive scene spline payloads (zero `Cooker -> Scene/Terrain/Spline` linkage), pre-cooking `KTDC` `PHYS` heightfield/track collision shapes into `DerivedCacheStore` and packing `.kiteterrain` + `.kitephys` into `KTPK` v2 for zero-bake Strict VFS `KiteRuntime`.
  - `AssetLinter` rules: `T001` (Error: Shipping scene references missing/corrupt `.kiteterrain`), `T002` (Error: Terrain layer texture/material exceeds pack references or fails BCn validation), `T003` (Warning: Spline control points degenerate/self-intersecting or invalid `SurfaceTag`), `T004` (Warning: Pre-cooked `KTDC` `PHYS` heightfield hash stale relative to `.kiteterrain`).

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Plugin DLL (`Terrain` or `Spline`) unloaded or reloaded while holding active proxies, physics bodies, or viewport tools | `PluginServices` owner teardown barrier automatically destroys all registered procedural meshes/textures, Jolt static bodies, and viewport tools before `FreeLibrary`, ensuring zero dangling pointers or VRAM/physics leaks. |
| Legacy scene authored with `"terrain-native-v1"` or `"spline-native-v1"` inline text | `TerrainRuntime` / `SplineRuntime` upgrade v1 payloads losslessly in memory on load and promote to v2 format on next save without breaking existing sample scenes. |
| Missing splat/layer texture or material in Strict VFS Runtime | Fall back cleanly to default checker/slate terrain material with structured diagnostic log; collision and navigation continue functioning normally. |
| Sculpting stroke or Spline carve spanning many chunks at `1024×1024+` scale | `TerrainRuntime` queues dirty chunks onto a per-frame rebuild budget (physics/mesh updates spread smoothly without stalling UI) while Undo retains only modified chunk sub-tiles capped by `SceneTransactionHistory` limits. |
| User disables `kite.spline` while `kite.terrain` is enabled | Enforced by [`Terrain.kiteplugin`](../../../Plugins/Terrain/Terrain.kiteplugin#L11) declared dependency graph prior to activation, preventing unresolved symbol loads. |
| Headless `KiteCooker` runs without loading Editor/Plugin DLLs | `TerrainCooker` / `SplineCooker` parse `.kiteterrain` (`KTDC` `TERR`) and scene passive YAML via Level-0/Level-2 serializers directly (`0` plugin DLL or `Engine/Scene` imports). |
