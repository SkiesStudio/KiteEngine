# Milestone 43 — Terrain 2.0, Infinite Multi-Tile World Partition & Spline Integration Architecture

- **Status:** **Completed & Verified** (`Phase 72.0`–`72.3` — `4` Release Waves / `8` Batches `M43-A0`..`M43-D2` / `16` Atomic Checkpoints `M43-A0.1`..`M43-D2.2`, covering `12` Canonical Requirements `C43-01`..`C43-12`; [`M43_CLOSURE_REPORT.md`](../../../docs/reviews/M43_CLOSURE_REPORT.md)).
- **Baseline:** Post-[M29D Double-Precision Physics](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md) (`KITE_PHYSICS_DOUBLE_PRECISION=ON`), [M31 Navigation](../MILESTONE_31_NAVIGATION/ARCHITECTURE.md), [M33](../../milestones/MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md)–[M35](../../milestones/MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) (`Plugins/Terrain`, `Plugins/Foliage`, `KTDC TERR` v2, `ProceduralGeometryServiceId = 7`, `PluginBusServiceId = 10`, `AssetIOServiceId = 11`), [M41](../MILESTONE_41_PLUGIN_EDITOR_UI_AND_TOOL_MODES/ARCHITECTURE.md) (`EditorPanelServiceId = 12`, contextual `ViewportToolbar`), and [M42 Spline System 2.0](../MILESTONE_42_SPLINE_SYSTEM_2_0/ARCHITECTURE.md).
- **Decoupled Parallel-Safe Scope (Zero Render-Branch Conflict):** Deliberately **excludes** `Engine/SceneRendering`, `Engine/RHI`, `Engine/Renderer`, `Engine/Asset/MaterialGraph*`, and `.hlsl` files so M43 can execute immediately on `main` right after **M42** in parallel with `M36 -> M36B -> M37 -> M37B`. GPU Camera-Relative extraction, Nanite Landscape (`CDAG`/`VPAG`), and `space9` `VirtualSplatPagePool` execute cleanly in [**Milestone 44 (Nanite 2.0)**](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/ARCHITECTURE.md) once the rendering branch merges.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Source-Grounded Gap Audit (Terrain 2.0, World Partition & `Terrain ↔ Spline`)

Auditing [`Plugins/Terrain`](../../../Plugins/Terrain/Terrain.kiteplugin), [`TerrainCooker.cpp`](../../../Engine/Cooker/src/TerrainCooker.cpp), and cross-plugin consumers (`Plugins/Spline`, `Plugins/Foliage`) against Unreal Engine 5 (`Landscape` / `World Partition`), Unity (`Terrain Tools`), and Godot 4 (`Terrain3D`) exposes **6 structural CPU, streaming, physics, authoring, and spline-carving gaps**:

1. **Single-Entity `8192`-Vertex Cap & Missing CPU LWC / World Partition Grid (`TerrainCooker.cpp`, `DataComponents.hpp`):**
   - [`DataComponents.hpp`](../../../Engine/SceneData/include/Kite/DataComponents.hpp#L31-L38) stores `TransformComponent::Translation` in `float32`, while `Plugins/Terrain` represents the entire world as a single entity (`Width/Depth <= 8192` in [`TerrainCooker.cpp`](../../../Engine/Cooker/src/TerrainCooker.cpp#L219)).
   - *Resolution:* Add `glm::dvec3 TranslationD` + `WorldOriginFrame` to `TransformComponent` synced directly to M29D `ToJoltRVec3` Physics and M22 `SceneSpatialGrid`; introduce an unbounded `(int32_t TX, int32_t TZ)` `WorldPartitionSystem` (`KTDC WPAR` `.kitecell` streaming) paired with multi-tile + procedural infinite `TerrainWorldGrid`.

2. **Broken Streaming Mode (`TerrainMeshBuilder.cpp`, `TerrainQuery.cpp`, `TerrainHLOD.cpp`, `TerrainStreamPager.cpp`, `TerrainPhysics.cpp`):**
   - [`TerrainMeshBuilder.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp#L735-L825) (`UploadSingleChunkProxy`) never uploads chunk splats into `Splat0ArrayTexId`/`Splat1ArrayTexId`; [`L346–365`](../../../Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp#L346-L365) packs 1 chunk = 1 slice, exceeding the D3D12/Vulkan `2,048`-slice `Texture2DArray` limit above `1441×1441`; and [`L551–571`](../../../Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp#L551-L571) omits 1-vertex neighbor halos causing normal lighting seams on chunk borders.
   - [`TerrainQuery.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainQuery.cpp#L207) rejects queries when `Heights.empty()` (always true during streaming), breaking `WorldQuery` / Snap-to-Terrain / WaterRibbon depth / Foliage placement.
   - [`TerrainHLOD.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainHLOD.cpp#L427-L472) overlaps partial superchunks with resident chunks (Z-fighting) and never binds HLOD materials; [`TerrainCooker.cpp`](../../../Engine/Cooker/src/TerrainCooker.cpp#L711) hardcodes `(0, 1, 0)` normals.
   - [`TerrainStreamPager.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainStreamPager.cpp#L408-L413) runs file I/O & LZ4 decompression synchronously on the main thread; [`TerrainPhysics.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainPhysics.cpp#L312-L379) skips non-square streamed edge chunks and drops per-layer `SurfaceTagId`; and [`TerrainContainer.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainContainer.cpp#L370) clips heights outside static `[0, 60]`.
   - *Resolution:* Move chunk/cell I/O + LZ4 onto `enkiTS`; bind a bounded **LRU Chunk-Splat Pool (`<= 2048` active resident slices)**; add 1-vertex halo normals, per-layer independent texture fallbacks (eliminating [`TryCreateOrFallbackMaterialArray`](../../../Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp#L272-L307) all-or-nothing collapse), exact hole masks (`HasHoleInRange`), per-child HLOD residency masking + material/normal parity, auto `[MinHeight, MaxHeight]` tracking, and resident-tile `TerrainQuery` / edge-chunk Physics / per-quad `SurfaceTagId` parity.

3. **`O(N × ChunkSize²)` Edit-Layer Recomposition Bottleneck & Unsafe Undo (`TerrainPluginRuntime.cpp`, `TerrainBrushes.cpp`, `TerrainAutoSplat.cpp`):**
   - [`TerrainPluginRuntime.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp#L901-L971) and [`L1151–1182`](../../../Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp#L1151-L1182) call `LayerStack.RecompositeChunks` per vertex / per splat pixel—stalling brushes and hanging `Auto-Splat` ([`TerrainAutoSplat.cpp`](../../../Plugins/Terrain/Editor/src/TerrainAutoSplat.cpp#L191-L196)).
   - [`TerrainBrushes.cpp`](../../../Plugins/Terrain/Editor/src/TerrainBrushes.cpp#L160-L169) stores composited heights without `LayerId` (corrupting stacks when switching layers before `Ctrl+Z`), while [`TerrainLayerPanel.cpp`](../../../Plugins/Terrain/Editor/src/TerrainLayerPanel.cpp#L112-L124) and Erosion omit Undo entirely.
   - *Resolution:* Add `BeginEditBatch`/`EndEditBatch` (`>= 50×` speedup) and `LayerId`-scoped Undo across brushes, `Auto-Splat`, Layer Stack operations, and Erosion.

4. **Incomplete & Buggy `Terrain ↔ Spline` Carving (`TerrainSplineCarver.cpp`, `TerrainPluginEditor.cpp`):**
   - [`TerrainSplineCarver.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainSplineCarver.cpp#L114-L301) triggers `4,096` LUT rebuilds and brute-force `O(Verts × Samples)` point-snapping scans causing scalloped curves, ignores terrain rotation, executes synchronous full re-carves on every drag frame ([`OnSplineModifiedEvent`](../../../Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp#L813-L847)), always forces heights onto bridges/tunnels (lacking Raise-Only, Lower-Only, Bridge-Clearance, River-Channel modes), flattens sloped `Junction` approaches & Roundabout inner islands, and lacks `Foliage` exclusion feedback.
   - *Resolution:* `TerrainSplineCarver` 2.0 using M42 cached LUT/BVH, exact segment projection, 5 carving modes (`Both`, `RaiseOnly`, `LowerOnly`, `BridgeClearance`, `RiverChannel`), sloped `Junction`/Roundabout handling, debounced drag + Transform sync, and `FoliageExclusionCorridorV1`.

5. **Brush, Inspector, Debug Overlay & Missing Studio UI Gaps (`TerrainPluginEditor.cpp`):**
   - Ramp never resets `HasRampStart`; Noise reads mutated neighbor heights; `Elevation`/`Spacing` edits skip dirty rebuilds/Undo; raycasts hit trees/buildings above terrain; debug overlays fail in Edit Mode with checkerboard fake `TerrainLODColors`; and Editor lacks Creation/Partition Wizard, 8-Layer Material Editor UI, Heightmap I/O UI, Erosion settings, and Linked Spline UI.
   - *Resolution:* Fix all brush/Inspector/overlay bugs, add Eyedropper/Terrace/Erosion brushes + `[`/`]` hotkeys, and deliver the full Terrain Studio drawer.

6. **Cooker / Strict VFS Parity & Oversized TUs (`TerrainCooker.cpp`, `Plugins/Terrain`):**
   - [`TerrainCooker.cpp`](../../../Engine/Cooker/src/TerrainCooker.cpp#L559-L573) passes `nullptr` for `outPerTriSurfaceTagIds`; `TerrainRuntime` never loads cooked `.kitephys`/`.kitehlod`; and `TerrainPluginRuntime.cpp` (`1,624`L), `TerrainMeshBuilder.cpp` (`1,086`L), and `TerrainContainer.cpp` (`1,356`L) exceed the `<= 1,000`-line TU standard.
   - *Resolution:* Pass per-quad `SurfaceTagId`, generate `WPAR` `.kitecell` + shaded `.kitehlod`, load cooked binaries in Strict VFS Shipping mode, and decompose all `Plugins/Terrain` TUs to `<= 1,000` lines.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json` v3.0.0)

| Layer | Module(s) | Owns in M43 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData`, `PluginSDK` | `TransformComponent::TranslationD` (`glm::dvec3`), `WorldTileCoord`, `WorldOriginFrame`, `WorldPartitionConfig`, `WorldStreamingSourceComponent`, `WorldCellId`, `KTDC WPAR` `.kitecell` helpers, `MemoryTelemetryRegistry` (`WorldPartitionCells`). `PluginSDK`: `StructSize`-tiered `WorldQueryServiceId = 9` (`GetWorldOriginD`, `SampleTerrainSurfaceD`), `Contracts/WorldPluginContracts.hpp` (`TerrainWorldGridInterfaceV1`, `FoliageExclusionCorridorV1`), SHA-256 fingerprint sync. | `Engine/SceneRendering`, `Engine/RHI`, `Engine/Renderer`, `.hlsl`, `imgui.h`/`Jolt/`/`entt/` in `PluginSDK` |
| **Level 3** | `Scene` | `WorldPartitionSystem` (async `enkiTS` cell load/evict, entity lifecycle, M29D `ToJoltRVec3` Physics sync, M22 `SceneSpatialGrid` LWC sync) & `WorldQueryRegistry` double-precision terrain query dispatch. | `SceneRendering`, `Plugins/*`, GPU/RHI headers |
| **Level 4** | `Plugins/Terrain`, `Plugins/Foliage` | `Plugins/Terrain` (`<= 1,000`-line TUs): multi-tile + procedural infinite `TerrainWorldGrid`, `enkiTS` async `TerrainStreamPager`, LRU Chunk-Splat Pool (`<= 2048` slices), halo normals, exact holes, HLOD bitmask & material binding, auto height range, streaming `TerrainQuery` & per-quad `SurfaceTagId` physics/navmesh, batched `TerrainLayerStack` & `LayerId`-scoped Undo, `TerrainSplineCarver` 2.0, full Terrain Studio Editor UI. `Plugins/Foliage`: `FoliageExclusionCorridorV1` + streaming query fallback. | `Engine/*` private headers, `imgui.h`, `Jolt/`, `entt/` |
| **Level 5** | `PluginServices`, `Cooker`, `Runtime`, `Tests` | `PluginServices`: `WorldQueryService` LWC endpoints & `PluginBus` relays. `Cooker`: per-quad-tagged `.kitephys`, normal-mapped `.kitehlod`, `KTDC WPAR` `.kitecell` packing in store-only `KTPK` v2, `AssetLinter` `W004`–`W006`. `Runtime`: Strict VFS `.kitephys`/`.kitehlod`/`WPAR` load. | `Engine/SceneRendering`, `Engine/Asset/MaterialGraph*`, `.hlsl` |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph CPUWorld ["Level 0/3: CPU LWC and World Partition"]
        LWC["TransformComponent TranslationD glm::dvec3"]
        WPS["WorldPartitionSystem (enkiTS Async Cell Load/Evict)"]
        WPAR["KTDC WPAR .kitecell / Infinite Seed Generator"]
    end

    subgraph TerrainCore ["Level 4: Plugins/Terrain 2.0 (Modular <= 1000L)"]
        GRID["TerrainWorldGrid (Multi-Tile + Procedural Infinite)"]
        EDIT["Batched TerrainLayerStack + LayerId Undo"]
        CARVE["TerrainSplineCarver 2.0 (M42 LUT/BVH, 5 Modes)"]
        PAGER["Async StreamPager + LRU Splat Pool <= 2048 + Halo Normals"]
    end

    subgraph WorldConsumers ["Level 1/4/5: Physics, Nav, Foliage & Cooker"]
        PHYS["M29D Double Physics (MeshShape + Per-Quad SurfaceTagId)"]
        FOL["Plugins/Foliage (Exclusion Corridor + Streaming Query)"]
        M44["Handoff Seam -> M44 Nanite 2.0 (CDAG Landscape & VirtualSplat)"]
        COOK["TerrainCooker (.kitephys, Shaded .kitehlod, WPAR)"]
    end

    WPAR --> WPS --> GRID
    LWC --> WPS
    LWC --> PHYS
    CARVE --> EDIT
    GRID --> EDIT --> PAGER
    CARVE --> FOL
    GRID --> PHYS
    GRID -.->|"Post-M37B Cutover"| M44
    COOK --> WPAR
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.6`) & Explicit Non-Goals

### 4.1 CPU LWC & Unbounded World Partition (`M43-A0`–`A1`)
- **`TransformComponent` (`glm::dvec3 TranslationD`):** Preserves `glm::vec3 Translation` compatibility while driving M29D `ToJoltRVec3`, M22 `SceneSpatialGrid`, `WorldQueryServiceId = 9`, and `WorldPartitionSystem` at double precision (`<= 0.1 mm` accuracy across `±100 km`).
- **`WorldPartitionSystem` (`KTDC WPAR` `.kitecell`):** Partitions scenes into `(int32_t TX, int32_t TZ)` grid cells around `WorldStreamingSourceComponent` anchors with hysteresis Load/Unload rings, streaming cell entities, terrain tiles, splines, foliage cells, `.kitephys`, and `.kitehlod` asynchronously via `enkiTS` over `FileSystem::ReadFileRange` / `Package::TryReadEntryRange`.
- **`TerrainWorldGrid`:** Supports both multi-tile authored `.kiteterrain` regions and an optional **Procedural Infinite Biome/Seed Generator** for coordinates beyond authored tiles, saving sparse sculpting/spline deltas cleanly.

### 4.2 Streaming Correctness, LRU Chunk-Splat Pool & Safe Layer Undo (`M43-B1`–`B2`)
- **LRU Chunk-Splat Pool (`ArrayLayers <= 2048`):** Maps active resident chunks onto fixed slices inside `Splat0Array`/`Splat1Array` so streamed open-world terrains never violate GPU `2,048`-slice caps on the Forward+ path before M44.
- **Mesh/HLOD/Physics Correctness:** 1-vertex neighbor halos eliminate chunk-border lighting seams; `TryCreateOrFallbackMaterialArray` falls back per missing layer rather than all-or-nothing; `HasHoleInRange` stops `64×` coarse-LOD hole expansion; HLOD tracks per-child residency bitmasks (`0` Z-fighting), binds materials, and computes real slope normals; `KTDC` serialization auto-expands `[MinHeight, MaxHeight]`; `TerrainQuery` reads resident tiles & procedural infinite generators; streamed Physics builds `MeshShape` fallbacks on edge chunks and emits per-quad `SurfaceTagId` alongside NavMesh & `TerrainCooker`.
- **Batched `TerrainLayerStack` & `LayerId`-Scoped Undo:** `BeginEditBatch`/`EndEditBatch` defers `RecompositeChunks` to once per brush dab or once for `Auto-Splat` (`>= 50×` speedup). Every stroke/layer/erosion/param Undo stores `(LayerId, Chunk/Tile delta)` safely across layer reorders and opacity changes.

### 4.3 `TerrainSplineCarver` 2.0 & Complete Terrain Studio UI (`M43-C1`–`C2`)
- **`TerrainSplineCarver` 2.0:** Reuses M42 cached `(GeometryRevision, TransformHash)` LUTs and segment BVH with continuous segment projection (`>= 20×` speedup, `0` curve scalloping, rotation-aware local transforms). Supports `Both`, `RaiseOnly`, `LowerOnly`, `BridgeClearance` (optional auto tunnel-portal holes), and `RiverChannel` (reading M42 `WaterRibbon`/`TrenchChannel` width/depth/bank slope + painting bed/shoreline splats), plus sloped `Junction` approaches, preserved Roundabout inner islands, debounced drag updates, entity Transform sync, and `FoliageExclusionCorridorV1`.
- **Authoring UX:** Fixes Ramp, Noise, continuous stroke interpolation, `Elevation`/`Spacing` reactivity, terrain-only raycasting, and Edit-mode real LOD/Slope overlays; delivers Creation/Partition Wizard, 8-Layer PBR Material Editor UI, Heightmap/Splatmap I/O UI, Erosion settings dialog, Linked Splines/Junctions manager, Eyedropper (`Ctrl+Click`), Terrace/Erosion brushes, and `[`/`]` hotkeys across `<= 1,000`-line TUs.

### 4.4 Cooker Parity & Strict VFS Loading (`M43-D1`)
- `TerrainCooker` emits per-quad `SurfaceTagId` `.kitephys`, shaded `.kitehlod`, and `KTDC WPAR` `.kitecell` packages in store-only `KTPK` v2; `TerrainRuntime` loads pre-cooked assets in Strict VFS Shipping mode; `AssetLinter` adds `W004` (Float32 far-origin precision risk), `W005` (Missing/stale `.kitecell`), and `W006` (Streaming ring / tile-grid config diagnostics).

### 4.5 Explicit Non-Goals (Out of Scope for M43)
- **No GPU / Shader / SceneRendering / Nanite changes** (Camera-Relative GPU `ViewOriginD`, Nanite Landscape `CDAG`/`VPAG`, and `space9` `VirtualSplatPagePool` belong strictly to **M44** after `M36..M37B`).
- No 3D volumetric voxel caves or multi-user networked OFPA actor file locking.
- Zero `imgui.h`, `Jolt/`, `entt/`, or private `Engine/` headers in `PluginSDK` or plugins.
