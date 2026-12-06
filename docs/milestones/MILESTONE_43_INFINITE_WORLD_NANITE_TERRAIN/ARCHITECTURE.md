# Milestone 43 — Infinite Open-World Architecture, Nanite Landscape, Terrain 2.0 & Spline Integration Architecture

- **Status:** **Proposed** (`Phase 72.0`–`72.3` — `4` Release Waves / `8` Batches `M43-A0`..`M43-D2` / `16` Atomic Checkpoints `M43-A0.1`..`M43-D2.2`, covering `12` Canonical Requirements `C43-01`..`C43-12`).
- **Baseline:** Post-[M26 Nanite Virtual Geometry](../MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md) (`CDAG` v2 quantized clusters, 4-way `ClusterBVH`, Multi-Pass `DispatchIndirect` BVH cull, 64-bit `InterlockedMin` SW + shared-vertex Mesh Shader HW raster, `R32_UINT` `packedVisID`, Two-Stage `VisMaterialEvaluate` + `VisDeferredLighting`, `FixedSlotPagePool` `VPAG` streaming), [M29 Virtual Shadow Maps](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) (`16K × 16K` toroidal `glm::dvec3` clipmaps), [M29D Physics Scale](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md) (`KITE_PHYSICS_DOUBLE_PRECISION=ON` qualified to `±12,000 m`), [M33](../../milestones/MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md)–[M35](../../milestones/MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) (`Plugins/Terrain`, `Plugins/Spline`, `Plugins/Foliage`, `KTDC TERR` v2, `ProceduralGeometryServiceId = 7`, `PluginBusServiceId = 10`, `AssetIOServiceId = 11`), [M41](../MILESTONE_41_PLUGIN_EDITOR_UI_AND_TOOL_MODES/ARCHITECTURE.md) (`EditorPanelServiceId = 12` / contextual `ViewportToolbar`), and [M42 Spline System 2.0](../MILESTONE_42_SPLINE_SYSTEM_2_0/ARCHITECTURE.md) (cached LUT/BVH & open-world spline ecosystem).
- **Soft Synergy:** Pairs naturally with [M36B Reversed-Z](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md) for `>= 50 km` horizon depth precision (`2 cm` precision at `12 km+`), with **zero hard compile or runtime dependency** on `M36B`, `M37`–`M39`, or deferred `M16 RT`.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Nanite Readiness Audit & 6 Resolved Infinite-World / Terrain 2.0 Gaps

Direct codebase auditing confirms that while **M26 + M29 + M29D** provide strong building blocks (quantized `CDAG` v2, `FixedSlotPagePool` `VPAG` streaming, two-stage VisBuffer resolve, toroidal `glm::dvec3` VSM clipmaps, and double-precision Jolt physics), KiteEngine's current Nanite and Terrain subsystems are **not yet sufficient for UE5-style infinite open worlds**. Six verified blockers must be resolved together:

1. **Terrain Does Not Use Nanite at All (`SceneExtraction_Entities.cpp`, `MaterialGraphHLSL.cpp`):**
   - [`SceneExtraction_Entities.cpp`](../../../Engine/SceneRendering/src/SceneExtraction_Entities.cpp#L184-L209) turns `Plugins/Terrain` `ProceduralMesh` (`procedural://...`) submissions into standard `RHIMesh` LOD chains selected on the CPU by chunk-center distance; Terrain never produces `CDAG`/`VPAG` data and never enters `VisibilityBufferScenePass` (`kGPUInstanceFlagHasClusterDAG`).
   - [`MaterialGraphHLSL.cpp`](../../../Engine/Asset/src/MaterialGraphHLSL.cpp#L141-L144) explicitly excludes `TerrainSplatBlend` from `space9` bindless VisBuffer (`MG_BINDLESS_TEXTURE2DARRAY: Texture2DArray material graphs route via ForwardOpaquePass`), and [`RHIBindless.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L22-L33) indexes `Texture2D[]` and `TextureCube[]` without a Virtual Splat Texture Pool.
   - *Resolution:* Add a virtualized terrain tile pipeline (`ProceduralGeometryServiceId = 7` `RegisterVirtualGeometryTile`) that emits border-locked `CDAG` v2 / `VPAG` geometry into M26 `FixedSlotPagePool` + `VisibilityBufferScenePass` + M29 VSM, paired with a `space9` **`VirtualSplatPagePool`** and compute-compatible **`TerrainVirtualSplatBlend`** node so Nanite Landscape shades natively inside `VisMaterialGraphEvaluate_<LayoutHash>`.

2. **No Large World Coordinates (LWC) or Camera-Relative GPU Rendering (`DataComponents.hpp`, `GPUInstanceData.hpp`):**
   - [`DataComponents.hpp`](../../../Engine/SceneData/include/Kite/DataComponents.hpp#L31-L38) stores `TransformComponent::Translation` and matrices in `float32` (`glm::vec3` / `glm::mat4`), while [`GPUInstanceData.hpp`](../../../Engine/Renderer/include/Kite/GPUInstanceData.hpp#L38-L51) uploads absolute `float32` `WorldCol0..3` matrices and `WorldBoundsSphere` centers—causing severe vertex snapping, camera jitter, and Z-fighting beyond `8–16 km` from the world origin.
   - *Resolution:* Promote CPU world positions to **`glm::dvec3`** (`TranslationD`, `WorldOriginFrame`) synchronized with M29D `KITE_PHYSICS_DOUBLE_PRECISION=ON` and `TransformComponent` backward-compatible serialization, and perform **Camera-Relative Subtraction (`WorldPosD - ViewOriginD`) on CPU during `RenderWorld` extraction** so byte-locked `256 B` `GPUInstanceData` stays unchanged on the GPU with `<= 0.5 mm` precision at `±100 km`.

3. **No World Partition Grid & Hard 2,048-Slice `Texture2DArray` / `8192`-Vertex Ceilings (`TerrainMeshBuilder.cpp`, `TerrainCooker.cpp`):**
   - `Plugins/Terrain` currently owns a single monolithic entity bound to one `.kiteterrain` asset ([`TerrainCooker.cpp`](../../../Engine/Cooker/src/TerrainCooker.cpp#L219) caps dimensions at `8192`).
   - [`TerrainMeshBuilder.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp#L346-L365) assigns 1 chunk = 1 slice in `Splat0Array`/`Splat1Array`, hitting the D3D12/Vulkan `2,048`-slice hard limit above `~1441×1441` (`ChunkSize=33`) or `~2881×2881` (`ChunkSize=65`).
   - *Resolution:* Introduce an unbounded **`WorldPartition`** spatial grid (`WorldTileCoord { int32_t X, Z }`, `KTDC WPAR` `.kitecell` containers, `WorldStreamingSourceComponent` hysteresis streaming) driving both **Terrain World Tiles** (authored multi-tile + procedural infinite biome/seed generator with sparse edit deltas) and streamed Scene entities/Splines/Foliage/NavMesh/Physics, while replacing `ArrayLayers = ChunkCount()` splat arrays with LRU-paged **`VirtualSplatPagePool`** in `space9`.

4. **Static-Cooked Nanite Ceilings & Missing Dual-Mode Live Sculpting Path (`GPUClusterDAGSelector.hpp`):**
   - [`GPUClusterDAGSelector.hpp`](../../../Engine/SceneRendering/include/Kite/GPUClusterDAGSelector.hpp#L25-L27) defaults to `MaxInstances = 4096u`, `MaxOutputClusters = 16384u` (under `kClusterDAGMaxInstances = 131072u` in `ClusterDAGData.hpp`), and M26 only ingests offline-cooked `.kitebin` assets.
   - *Resolution:* Scale open-world `GPUClusterDAGSelectorDesc` to `>= 65,536` instances / `>= 262,144` clusters (configurable `FixedSlotPagePool` up to `512 MB–1 GB`) and support **Dual-Mode Landscape Rendering**: instant Patch-LOD preview (`< 2 ms`/dab) on active sculpting chunks paired with background `enkiTS` incremental `CDAG` v2 tile compilation and atomic swap back onto the Nanite path.

5. **Critical Terrain Streaming, PBR Shader, Hole/LOD & Layer-Undo Bugs (`TerrainStreamPager.cpp`, `TerrainHLOD.cpp`, `TerrainQuery.cpp`, `BuiltinMaterialLowerings.cpp`, `TerrainPluginRuntime.cpp`):**
   - *Streaming defects:* `UploadSingleChunkProxy` never uploads splats ([`TerrainMeshBuilder.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp#L735-L825)); `BuildChunkFromPayload` computes normals without 1-vertex neighbor halos causing seam lines ([L551–571](../../../Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp#L551-L571)); `SampleTerrainSurfaceAtWorldXZ` fails when `Heights` is empty in streaming mode ([`TerrainQuery.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainQuery.cpp#L207)), breaking Foliage/WaterRibbon/SnapToTerrain; HLOD superchunks Z-fight unless all 16 children are resident ([`TerrainHLOD.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainHLOD.cpp#L427-L437)), lack materials ([L446–472](../../../Plugins/Terrain/Runtime/src/TerrainHLOD.cpp#L446-L472)), and bake flat `(0,1,0)` normals ([`TerrainCooker.cpp`](../../../Engine/Cooker/src/TerrainCooker.cpp#L711)); streaming I/O/LZ4 blocks the main thread ([`TerrainStreamPager.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainStreamPager.cpp#L408-L413)); streamed physics skips non-square edge chunks and drops per-layer `SurfaceTagId` ([`TerrainPhysics.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainPhysics.cpp#L312-L379)); and `KTDC CHKH` silently clips sculpted heights outside static `[0, 60]` ([`TerrainContainer.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainContainer.cpp#L370)).
   - *Shader & Mesh defects:* Per-layer `TilingScale`, `RoughnessScale`, and `MetallicScale` are ignored by [`BuiltinMaterialLowerings.cpp`](../../../Engine/Asset/src/BuiltinMaterialLowerings.cpp#L324-L389); Triplanar and Far-Blend only touch Albedo (stretching Normal/ORM on cliffs); `TryCreateOrFallbackMaterialArray` drops all 8 layers to 1×1 colors if any single layer omits a texture path ([`TerrainMeshBuilder.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp#L272-L307)); `HasHoleInRange` enlarges holes by `64×` at LOD3 ([L183](../../../Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp#L183)); and debug overlays run only in Play Mode with fake checkerboard `TerrainLODColors` ([`TerrainPluginRuntime.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp#L443-L524)).
   - *Layer/Undo/Brush defects:* Calling `RecompositeChunks` per single vertex/splat pixel ([`TerrainPluginRuntime.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp#L901-L971), [L1151–1182](../../../Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp#L1151-L1182), [`TerrainAutoSplat.cpp`](../../../Plugins/Terrain/Editor/src/TerrainAutoSplat.cpp#L191-L196)) stalls sculpting and Auto-Splat; Undo ignores `LayerId` ([`TerrainBrushes.cpp`](../../../Plugins/Terrain/Editor/src/TerrainBrushes.cpp#L160-L169)); Layer ops and Erosion lack Undo; Ramp never resets `HasRampStart`; Noise reads mutated heights; and `Elevation`/`Spacing` Inspector edits do not rebuild meshes or physics.
   - *Resolution:* Fix every defect cleanly across Waves 1–2 while decomposing [`TerrainPluginRuntime.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp) (`1,624` lines), [`TerrainMeshBuilder.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp) (`1,086` lines), and [`TerrainContainer.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainContainer.cpp) (`1,356` lines) to `<= 1,000` lines/TU.

6. **Incomplete `Terrain ↔ Spline` Integration & Missing Authoring UI (`TerrainSplineCarver.cpp`, `TerrainPluginEditor.cpp`):**
   - [`TerrainSplineCarver.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainSplineCarver.cpp#L114-L301) triggers `4,096` LUT rebuilds and `O(Verts × Samples)` point-snapping scans (causing scalloped edges and main-thread drag stalls inside [`OnSplineModifiedEvent`](../../../Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp#L813-L847)), ignores entity rotation, lacks Raise-Only / Lower-Only / Bridge-Clearance / River-Channel carving modes, flattens sloped `Junction` approaches & Roundabout inner islands ([L356–398](../../../Plugins/Terrain/Runtime/src/TerrainSplineCarver.cpp#L356-L398)), and [`TerrainPluginEditor.cpp`](../../../Plugins/Terrain/Editor/src/TerrainPluginEditor.cpp#L233-L237) hardcodes spline ID `0`, `width=4.0`, and `offset=0.0` while missing Creation Wizard, 8-Layer PBR Material Editor, Heightmap I/O UI, Erosion settings, and Linked Spline management.
   - *Resolution:* Upgrade to `TerrainSplineCarver` 2.0 using M42 cached LUT/BVH, exact segment projection, 5 carving modes (`Both`, `RaiseOnly`, `LowerOnly`, `BridgeClearance`, `RiverChannel` reading M42 `WaterRibbon`/trench depth), sloped `Junction`/Roundabout carving, debounced drag updates, Transform-sync triggers, `FoliageExclusionCorridorV1` propagation to `Plugins/Foliage`, and a complete Terrain Studio UI.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json` v3.0.0)

All Milestone 43 additions strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and must pass `python scripts/check_architecture.py --root .` with **`0` violations**:

| Layer | Module(s) | Owns in M43 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData`, `PluginSDK` | **Core/SceneData:** `WorldTileCoord { int32_t X, Z }`, `WorldOriginFrame`, `TransformComponent::TranslationD` (`glm::dvec3`) w/ backward-compatible serialization, `WorldPartitionConfig`, `WorldStreamingSourceComponent`, `WorldCellId`, `KTDC WPAR` `.kitecell` reader/writer, `MemoryTelemetryRegistry` domains (`VirtualSplatPool`, `WorldPartitionCells`). **PluginSDK:** `StructSize`-tiered `ProceduralGeometryServiceId = 7` (`RegisterVirtualGeometryTile`, `UpdateVirtualSplatPage`, `UnregisterVirtualGeometryTile`), `WorldQueryServiceId = 9` (`GetWorldOriginD`, `SampleTerrainSurfaceD`), `Contracts/WorldPluginContracts.hpp` (`TerrainWorldGridInterfaceV1`, `FoliageExclusionCorridorV1`), SHA-256 fingerprint update. | GPU/RHI headers, `imgui.h`, `Jolt/`, `entt/` in `PluginSDK` |
| **Level 1** | `RHI`, `Physics`, `Navigation` | `RHIBindlessRegistry` virtual splat atlas/indirection descriptors inside `space9` (`<= 64` DWORDs / `<= 7` descriptor sets); `PhysicsScene` double-precision (`glm::dvec3`) multi-tile `HeightField`/`MeshShape` registration w/ per-quad `SurfaceTagId`; `Navigation` streaming cell tile invalidation across multi-tile worlds. | `Scene`, `SceneRendering`, `Plugins/*` |
| **Level 2** | `Asset`, `Renderer`, `MaterialGraphCompiler` | **`Asset`:** `TerrainVirtualSplatBlend` MaterialGraph node (`VisMaterialGraphEvaluate_<LayoutHash>` compute lowering + per-layer `TilingScale`, `RoughnessScale`, `MetallicScale`, RNM Triplanar Albedo+Normal+ORM), lifting `MG_BINDLESS_TEXTURE2DARRAY` exclusion for virtual-splat graphs. **`Renderer`:** Camera-Relative `ViewOriginD` (`u_ViewOriginTile`, `u_ViewOriginFrac`) constants in `space0`, keeping `GPUInstanceData` byte-locked at `256 B`. **`MaterialGraphCompiler`:** Compute VisBuffer + Forward+ parity generation for `TerrainVirtualSplatBlend`. | `Scene`, `RHIDevice::Init` in `MaterialGraphCompiler` |
| **Level 3** | `Scene` | `WorldPartitionSystem` (async `enkiTS` cell load/unload around `WorldStreamingSourceComponent`, deterministic entity lifecycle, LWC `TransformComponent` sync to M29D `PhysicsScene` & M22 `SceneSpatialGrid`) and `WorldQueryRegistry` double-precision surface query routing. | `SceneRendering`, `Plugins/*`, GPU/RHI headers |
| **Level 4** | `SceneRendering`, `EngineBundle`, `Plugins/Terrain`, `Plugins/Foliage`, `Plugins/Spline` | **`SceneRendering`/`EngineBundle`:** Camera-Relative `RenderWorld` extraction (`WorldPosD - ViewOriginD`), open-world `GPUClusterDAGSelectorDesc` (`>= 65,536` instances / `>= 262,144` clusters, configurable `FixedSlotPagePool`), `VirtualSplatPagePool` (`space9` LRU page atlas breaking the `2,048`-slice cap), `ProceduralVirtualGeometryRegistry` admitting border-locked tile `CDAG` v2 / `VPAG` into M26 `VisibilityBufferScenePass` & M29 VSM, dual-mode Edit Patch-LOD <-> Nanite `CDAG` tile handoff. **`Plugins/Terrain` (`<= 1,000`-line TUs):** `TerrainWorldGrid` (unbounded authored tiles + infinite procedural biome/seed generator + sparse edit tiles), true async `enkiTS` pager, 1-vertex halo normals, per-chunk HLOD visibility mask & sloped normals, auto `[MinHeight, MaxHeight]`, batched Layer Stack & Layer-scoped Undo, `TerrainSplineCarver` 2.0, complete Authoring UI. **`Plugins/Foliage`:** `FoliageExclusionCorridorV1` road/river clearing + streaming `TerrainQuery` fallback. | `imgui.h`, `Jolt/`, `entt/`, or private `Engine/` headers inside plugins |
| **Level 5** | `PluginServices`, `Editor`, `Cooker`, `Runtime` | **`PluginServices`:** `ProceduralGeometryService`, `WorldQueryService`, `PluginBus` gateways for LWC & Virtual Geometry tiles. **`Editor`:** Double-precision camera/gizmo/World Partition grid overlay & streaming source controls. **`Cooker`:** Per-tile Nanite `CDAG`/`VPAG`, per-quad-tagged `.kitephys`, shaded `.kitehlod`, and `KTDC WPAR` `.kitecell` cooking in store-only `KTPK` v2 + `AssetLinter` `W004`–`W007`. **`Runtime`:** Strict VFS pre-cooked `.kitephys`/`.kitehlod`/`WPAR` fast-path loading. | `RHIDevice::Init` in `Cooker`; `Plugins/*` direct headers in `Editor`/`Runtime` |

---

## 3. End-to-End Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph WorldPartition ["Level 0/3: LWC & World Partition"]
        LWC["TransformComponent TranslationD glm::dvec3"]
        WPS["WorldPartitionSystem (enkiTS Async Cell Load/Evict)"]
        WPAR["KTDC WPAR .kitecell / Infinite Seed Generator"]
    end

    subgraph TerrainPlugin ["Level 4: Plugins/Terrain 2.0 (Modular <= 1000L)"]
        GRID["TerrainWorldGrid (Unbounded TX, TZ Tiles)"]
        EDIT["Batched EditLayers + Layer-Scoped Undo"]
        CARVE["TerrainSplineCarver 2.0 (M42 LUT/BVH, Bridge/River)"]
        EX["Terrain -> FoliageExclusionCorridorV1"]
    end

    subgraph Rendering ["Level 2/4: Camera-Relative Nanite Landscape"]
        CAM["Camera-Relative Extract (WorldPosD - ViewOriginD -> GPUInstanceData 256B)"]
        NTL["ProceduralVirtualGeometryRegistry (Border-Locked CDAG v2 + VPAG)"]
        VSP["VirtualSplatPagePool (space9 LRU Atlas, Breaks 2048 Limit)"]
        VIS["M26 VisibilityBufferScenePass + TerrainVirtualSplatBlend + M29 VSM"]
    end

    subgraph RuntimePhysics ["Level 1/5: Physics, Nav, Foliage & Cooker"]
        PHYS["M29D Double-Precision HeightField/Mesh (Per-Quad SurfaceTag)"]
        FOL["Plugins/Foliage + M31 NavMesh Invalidation"]
        COOK["TerrainCooker (CDAG/VPAG, .kitephys, Shaded .kitehlod, WPAR)"]
    end

    WPAR --> WPS --> GRID
    LWC --> CAM
    GRID --> EDIT
    CARVE --> EDIT
    CARVE --> EX --> FOL
    GRID -->|"Edit Dab: Instant Patch-LOD"| CAM
    GRID -->|"Tile Settled / Cooked: Async CDAG v2"| NTL
    GRID -->|"Splat Dirty"| VSP
    NTL --> VIS
    VSP --> VIS
    CAM --> VIS
    GRID --> PHYS
    COOK --> WPAR
```

---

## 4. Detailed Subsystem Technical Contracts (`4.1`–`4.7`)

### 4.1 Large World Coordinates (LWC) & Camera-Relative Rendering (`M43-A0`)
- **CPU `glm::dvec3` World Space:** `TransformComponent` preserves `glm::vec3 Translation` compatibility while adding `glm::dvec3 TranslationD` (`SyncTranslation()`), serialized via `DataComponents` / `SceneComponentCodec` with lossless float32 fallback on legacy scenes. `WorldOriginFrame` represents positions in double precision `(X, Y, Z)` and feeds M29D `ToJoltRVec3(glm::dvec3)` + M29 `ComputeToroidalClipmapLevel(glm::dvec3)` directly.
- **Camera-Relative GPU Submission (`GPUInstanceData` stays `256 B`):** During `SceneExtraction`, all mesh instances, procedural terrain tiles, lights, decals, probes, and foliage batches subtract `ViewOriginD` on CPU before packing `GPUInstanceData::WorldCol0..3` and `PrevWorldCol0..3` (`PrevViewOriginD` deltas included in `MotionVectorsVisComposite`). `space0` binds `u_ViewOriginTile` (`int3`) and `u_ViewOriginFrac` (`float3`) within existing root signature limits for world-space material shaders (`TerrainVirtualSplatBlend`, Triplanar, Froxel Fog), maintaining **`<= 0.5 mm` vertex & shadow stability at `±100 km`**.

### 4.2 World Partition Grid & `KTDC WPAR` Streaming (`M43-A1`)
- **Unbounded `(int32_t TX, int32_t TZ)` Grid:** World space partitions into square grid cells (`TileSizeMeters`, default `256 m` or `512 m`) driven by one or more `WorldStreamingSourceComponent` anchors (Main Camera, Player Pawn, Streaming Volume) with configurable Load/Unload hysteresis rings.
- **`KTDC WPAR` Container & Infinite Fallback:** Authored tiles load asynchronously on `enkiTS` worker threads via `FileSystem::ReadFileRange` / `Package::TryReadEntryRange` from store-only `KTPK` v2 bundles (`KTDC WPAR` cell manifests mapping entities, terrain tile headers, splines, foliage cells, `.kitephys`, and `.kitehlod`). Unauthored coordinates beyond authored tiles can optionally sample a deterministic **Procedural Infinite Biome Generator** (layered Simplex/Ridge/Erosion-approximation + Layer rules) whose sparse user edits save only modified deltas.

### 4.3 Nanite Landscape Pipeline & Dual-Mode Edit Handoff (`M43-B1`)
- **Border-Locked Terrain Tile `CDAG` v2:** Each terrain tile partitions into border-locked heightfield patches cooked (offline by `TerrainCooker` or asynchronously on `enkiTS` in Editor) into `CDAG` v2 quantized cluster groups (`12 B` vertices, mesh-uniform `QuantizeStepShift` guaranteeing exact integer lattice coordinates across chunk and tile edges so `0` T-junction cracks occur without ugly skirt drops) + 4-way `ClusterBVH` + `VPAG` streaming pages.
- **SDK Virtual Geometry Bridge (`ProceduralGeometryServiceId = 7`):** Exposes `StructSize`-tiered `RegisterVirtualGeometryTile`, `UpdateVirtualSplatPage`, and `UnregisterVirtualGeometryTile`, admitting tile hierarchies into `ProceduralVirtualGeometryRegistry` -> `FixedSlotPagePool` -> `VisibilityBufferScenePass` (`R64_UINT` SW / Mesh Shader HW) & M29 `VirtualShadowMapManager`.
- **Dual-Mode Sculpting Handoff & Open-World Capacities:** Raising `GPUClusterDAGSelectorDesc` open-world preset to `>= 65,536` instances / `>= 262,144` visible clusters (`FixedSlotPagePool` configurable up to `512 MB–1 GB`). Active sculpted tiles render instantaneously via lightweight Patch-LOD preview (`< 2 ms`/dab) and asynchronously re-bake `CDAG` v2 on `enkiTS` once the brush stroke completes, swapping seamlessly back into Nanite VisBuffer.

### 4.4 `VirtualSplatPagePool` & `TerrainVirtualSplatBlend` PBR 2.0 (`M43-B1`, `M43-B2`)
- **Breaking the 2,048-Slice Ceiling:** Replaces `Splat0Array`/`Splat1Array` (`ArrayLayers = ChunkCount()`) with `VirtualSplatPagePool` in `space9`: an LRU-managed physical 2D Texture Atlas (each slot holds a `64×64` or `128×128` compressed RGBA splat page + 1-texel bilinear gutter) indexed by a lightweight per-tile GPU Page Indirection Table. Only visible tiles consume VRAM regardless of map size (`10 km²` or `10,000 km²`).
- **Full PBR 2.0 Shading (`BuiltinMaterialLowerings.cpp`):**
  - Supports **per-layer `TilingScale`, `RoughnessScale`, `MetallicScale`, `HeightContrast`, and `GroundAlbedoRGB`** via a compact layer parameter buffer in `space9`.
  - Runs **RNM (Reoriented Normal Mapping) Triplanar + Distance Macro-Variation** across **Albedo, Normal, and ORM** simultaneously (no cliff UV stretching).
  - Decodes in **`VisMaterialGraphEvaluate_<LayoutHash>`** (removing `MG_BINDLESS_TEXTURE2DARRAY` block for `TerrainVirtualSplatBlend`) with full Forward+ parity, independent per-layer fallback textures (no all-or-nothing drop), and exact hole masking (`HOLE` bitmask checked per triangle rather than coarsened `64×` across LODs).

### 4.5 Infinite `TerrainWorldGrid`, Streaming Fixes & Layer-Scoped Undo (`M43-B2`, `M43-C1`)
- **Runtime Correctness Fixes:** True `enkiTS` async pager queue (zero blocking disk/LZ4 on main thread); 1-vertex border halo normal calculation across adjacent chunks/tiles; per-child residency bitmask in `TerrainHLOD` eliminating partial-superchunk Z-fighting + `SetProxyMaterialAndOverrides` + real gradient normals on HLOD; dynamic `[MinHeight, MaxHeight]` auto-expansion before `KTDC CHKH` serialization (zero `0..60m` height clipping); rotation-aware distance checks; resident-tile fallback inside `TerrainQuery` (restoring `WorldQuery` / Foliage / WaterRibbon / Snap-to-Terrain when streaming is active); and non-square edge chunk + per-quad `SurfaceTagId` support in streamed Jolt `TerrainPhysics` and M31 NavMesh.
- **Batched Layer Stack & Safe Undo:** `TerrainLayerStack::BeginEditBatch()` / `EndEditBatch()` defers `RecompositeChunks` to once per brush dab or once for full-map `Auto-Splat` (cutting CPU time by `50×–200×`). Undo deltas record explicit `LayerId` + before/after layer values (`TargetWeights8` / height deltas) alongside full Undo support for Layer Create/Delete/Move/Opacity/Blend and Erosion runs.
- **TU Modularity:** Decompose `TerrainPluginRuntime.cpp` (`1,624` lines), `TerrainMeshBuilder.cpp` (`1,086` lines), and `TerrainContainer.cpp` (`1,356` lines) into `<= 1,000`-line TUs.

### 4.6 `Terrain ↔ Spline 2.0` Carver & Complete Terrain Authoring UX (`M43-C1`, `M43-C2`)
- **`TerrainSplineCarver` 2.0:** Consumes M42's cached `(GeometryRevision, TransformHash)` LUT & segment BVH with **exact continuous segment projection** (zero `4,096` LUT rebuilds, zero curve scalloping, zero cross-bridge branch snapping). Adds 5 carving modes:
  1. `Both` (standard cut-and-fill roadbed),
  2. `RaiseOnly` (fill embankment only, never digs valleys),
  3. `LowerOnly` (cut trench/roadcut only, never builds walls),
  4. `BridgeClearance` (maintains minimum vertical clearance `MinClearanceMeters` beneath elevated splines + optional auto terrain-hole punch at tunnel portals),
  5. `RiverChannel` (reads M42 `WaterRibbon`/`TrenchChannel` width, depth, and bank slope to carve riverbeds and paint bed + shoreline splat layers).
- **Junction & Foliage Sync:** Interpolates `SplineJunction` elevation smoothly toward sloped arm endpoints and preserves Roundabout `InnerIslandRadius` unflattened; debounces drag updates (fast dirty chunk preview, full physics/navmesh commit on release) + listens to entity Transform edits; broadcasts `FoliageExclusionCorridorV1` via `PluginBusServiceId = 10` so `Plugins/Foliage` clears grass/trees along carved corridors.
- **Authoring UX Fixes & Upgrades:** Fix Ramp stroke reset, Noise `oldBox` neighbor sampling, distance-interpolated continuous strokes, terrain-filtered raycasts, reactive `Elevation`/`Spacing` edits with Undo, Edit-mode debug overlays with real per-chunk LOD colors; and add **Terrain Creation / World Partition Wizard**, **8-Layer PBR Material Editor**, **Heightmap/Splatmap Import & Export UI**, **Erosion Settings Dialog**, **Linked Splines/Junctions Manager**, **Eyedropper (`Ctrl+Click`)**, **Terrace/Erosion Brushes**, and `[`/`]` radius hotkeys.

### 4.7 Headless Cooker, Strict VFS Runtime Loading & `AssetLinter` `W004`–`W007` (`M43-D1`)
- `TerrainCooker` compiles per-tile Nanite `CDAG`/`VPAG`, per-quad-tagged `.kitephys` (`BuildWalkableTriangles` passing `outPerTriSurfaceTagIds`), normal-mapped/splat-bound `.kitehlod`, and `KTDC WPAR` `.kitecell` manifests into store-only `KTPK` v2 bundles; `TerrainRuntime` loads cooked `.kitephys`/`.kitehlod`/tile `VPAG` directly in Strict VFS Shipping mode.
- `AssetLinter` adds `W004` (Float32 transform precision risk beyond `±8 km` without LWC enabled), `W005` (Stale/missing per-tile `.kitecell` or `CDAG`/`VPAG` payload), `W006` (`VirtualSplatPagePool` / `FixedSlotPagePool` budget under-provisioned for World Partition view distance), and `W007` (`TerrainSplatBlend` layer material rule / texture validation).

---

## 5. Fallback Matrix, Far-Distance Precision & Explicit Non-Goals

| Capability Tier / Render Policy | Terrain Geometry & Splat Route | Max Recommended View Range |
|---|---|---|
| **Full Nanite Landscape (`R64_UINT` SW + Mesh Shader HW + `BindlessTier >= 1`)** | Border-locked `CDAG` v2 + `VPAG` VisBuffer + `VirtualSplatPagePool` + `TerrainVirtualSplatBlend` compute + M29 VSM | `50 km+` w/ **M36B Reversed-Z** (`<= 8 km` Standard-Z) |
| **Buffer-Atomic / Indexed Indirect VisBuffer (`Cluster <= 128` tris)** | `RWByteAddressBuffer` SW or Indirect Cluster HW VisBuffer + Two-Stage Resolve + `VirtualSplatPagePool` | `50 km+` w/ M36B Reversed-Z (`<= 8 km` Standard-Z) |
| **Fallback (`MSAA > 1`, `CPUForward`, or `BindlessTier == 0`)** | Seam-fixed multi-tile Patch-LOD + halo normals + Forward+ `VirtualSplatPagePool` / per-chunk splat fallback + HLOD superchunks | `16 km+` w/ HLOD |

**Explicit Non-Goals (Out of Scope for M43):**
- Volumetric 3D voxel / Marching-Cubes overhang cave terrain (holes + static cave meshes serve cave entrances).
- Networked multi-user One-File-Per-Actor (OFPA) VCS locking backend for `WorldPartition`.
- Exposing `imgui.h`, `Jolt/`, `entt/`, or private `Engine/` headers across `PluginSDK` or plugins.
- Mandatory dependency on deferred `M16 Ray Tracing` or `M37` Atmosphere/Clouds.
