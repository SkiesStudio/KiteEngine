# Milestone 34 — Advanced Open-World Authoring: Non-Destructive Terrain Layers, Road/River Networks & World Streaming Architecture

**Status:** Proposed (`Phase 63.0`–`63.2` — `3` Release Waves / `6` Batches `M34-A0`..`M34-C2` / `12` Atomic Checkpoints `M34-A0.1`..`M34-C2.2`, covering `9` Canonical Requirements `C34-01`..`C34-09`).  
**Baseline:** Post-[M33](../MILESTONE_33_TERRAIN_AND_SPLINE/PLAN.md) codebase (`Plugins/Terrain`, `Plugins/Spline`, `SDK::ProceduralGeometryServiceId = 7`, `SDK::PhysicsServiceId = 4` `HeightField`/`Mesh`, `SDK::NavigationServiceId = 5` `InvalidateWalkableBounds`, `SDK::EditorViewportToolServiceId = 8`, `SDK::WorldQueryServiceId = 9`, `SDK::PluginBusServiceId = 10`, `SDK::AssetIOServiceId = 11`), M32 (`EngineWind` `b12` & `SDK::EnvironmentServiceId = 6`), M22 (`SimulationScale` dormancy tiers), M24 ([`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) & [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp)), and M21 (`KTDC` / `KTPK` v2). Zero hard dependency on deferred M16 RT; scales cleanly with M26/M29 when active.  
**Scheduling & Handoffs:** Scheduled in Era 5 directly atop **M33** to expand single-terrain world authoring into non-destructive edit layers, multi-step erosion, multi-spline road networks & rivers, and open-world (`4km–16km+`) chunk streaming + Distant HLODs. GPU-instanced Foliage, Trees & Grass (`Plugins/Foliage`) live in [Milestone 35](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md).  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & Resolved Open-World Gaps

Building an advanced open-world authoring & streaming pipeline atop M33 while strictly preserving [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) resolves **3 structural gaps**:

1. **Non-Destructive Terrain Edit Layers & Multi-Step Erosion (`C34-01`–`C34-03`):**
   - M33 writes sculpting strokes and spline carves destructively into a single base height/splat array: once saved and reloaded, moving or deleting a road spline leaves behind baked terrain scars.
   - *Resolution:* Upgrade `KTDC` `TERR` to **v2 (`LAYR` section)** storing an ordered non-destructive layer stack (`BaseHeight`, `SculptLayer`, `StampLayer`, `ErosionLayer`, `SplineCarveLayer` with `Add`/`Max`/`Min`/`Alpha` blend modes, per-layer opacity, mute/solo, and lock). Modifying or deleting a `SplineCarveLayer` recomposites only overlapping chunks against underlying layers in `< 2 ms`/chunk. Add an asynchronous `enkiTS` **Hydraulic & Thermal Erosion Simulator** producing non-destructive height-delta layers plus normalized erosion/deposition flowmaps (`R8_UNORM`) consumed directly by M33's Auto-Splat generator (and optionally by M35 Foliage scatter).

2. **Multi-Spline Road Junctions & Spline Water/Rivers (`C34-04`–`C34-06`):**
   - M33 extrudes individual non-intersecting splines. Real road networks require clean T/X/Y intersections and flowing rivers/canals interacting with terrain depth and wind.
   - *Resolution:* Add `kite.spline/Junction` (multi-spline T/X/Y intersection solver generating stitched deck meshes, continuous lane/crosswalk UVs, smooth banking transitions, static `MeshShape` colliders, M31 `NavAreaId::Road`, and junction-aware non-destructive `SplineCarveLayer` contributions) and `kite.spline/WaterRibbon` (river/canal ribbon mesh with tangent flowmap UVs, Terrain-depth shoreline absorption/foam via `WorldQueryServiceId = 9`, M32 `EngineWind` `b12` surface ripples, a `< 64`-DWORD `MaterialGraph` water lowering across D3D12/Vulkan, and a Jolt trigger/buoyancy volume tagged `SurfaceTagId = Water` / `NavAreaId::Water`).

3. **Open-World Chunk Streaming & Distant Terrain HLOD (`4km–16km+`, `C34-07`–`C34-09`):**
   - M33 keeps all chunks of a terrain resident in RAM/VRAM (~`1km–2km` practical scale). Larger worlds exceed memory budgets and hitch on synchronous chunk loading.
   - *Resolution:* Add an asynchronous `enkiTS` chunk streaming pager over `KTPK` v2 / `DerivedCacheStore` driven by camera/observer rings with configurable `LoadRadius` / `UnloadRadius` hysteresis, strict RAM/VRAM budgets tracked in M24 `MemoryTelemetryRegistry::RegisterCustomDomain("WorldStreamingChunks", MemoryDomainKind::PhysicalBacking)`, pre-cooked coarse **Distant Terrain HLOD** proxy meshes beyond `StreamRadius` (with matching edge skirts so distant hills never pop or show seams), and coordinated mount/unmount of per-chunk Jolt colliders, M22 Simulation Scale dormancy rings, and M31 tiled NavMesh volumes.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M34 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | Reuses [`SectionedBinaryContainer`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp) (`KTDC`), `Kite::Compression` (LZ4), `enkiTS`, M24 `MemoryTelemetryRegistry`. | `RHI`, `Renderer`, `Physics`, `Scene`, `Editor`, `Terrain`, `Spline` |
| **Level 1** | `RHI`, `Physics`, `Navigation` (`OBJECT`) | **`Physics`:** supports dynamic chunk mount/unmount of static `HeightFieldShape`/`MeshShape` bodies and `WaterRibbon` trigger/buoyancy volumes. **`Navigation`:** untouched M31 `DetourTileCache` / `NavigationWorld` core. | `Scene`, `Renderer`, `Editor`, `Terrain`, `Spline` |
| **Level 2** | `Asset`, `Renderer`, `PluginSDK`, `MaterialGraphCompiler` (`OBJECT`) | **`Asset` & `MaterialGraphCompiler`:** adds `WaterRibbonSurface` `MaterialGraph` node/lowering (`< 64` DWORDs / `<= 7` sets, consuming M32 `EngineWind` `b12`). **`Renderer`:** adds `StreamingRings` and `WaterFlow` default-off channels to `ViewportDebugDrawSettings`. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | Coordinates M22 Simulation Scale dormancy rings with streaming chunk residency and routes `WaterRibbon` overlap/buoyancy queries cleanly. | `Plugins/*`, `<imgui.h>`, `Editor`, `RHISceneRenderer.hpp` |
| **Level 4** | `SceneRendering`, `Plugins/Spline`, `Plugins/Terrain` | **`Plugins/Terrain`:** `KTDC` `TERR` v2 `LAYR` stack, async `enkiTS` erosion, async chunk streaming + Distant HLODs. **`Plugins/Spline`:** `kite.spline/Junction` solver & `kite.spline/WaterRibbon` river system. | Plugins strictly exclude Engine, EnTT, Jolt, RHI, and raw ImGui headers (`Kite::SDK` only) |
| **Level 5** | `PluginServices`, `Cooker`, `Editor`, `Runtime` | **`Cooker`:** `TerrainCooker` `TERR` v2 HLOD/streaming cell cooking into `DerivedCacheStore` / `KTPK` v2 + `AssetLinter` `W001`–`W003`. **`Runtime`:** strict VFS streaming load with zero runtime baking. | `Cooker` excludes `Scene`, `Plugins/*`; `Editor` excludes direct plugin includes |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph Authoring ["Editor Viewport & Dynamic Plugin DLLs (Kite::SDK Only)"]
        TerrainRt["TerrainRuntime (TERR v2 LAYR Stack, Async Erosion, Streaming Pager, HLOD)"] -->|"Surface + Depth Queries"| SplineRt["SplineRuntime (Curves, Junctions, WaterRibbon)"]
        SplineRt -->|"Non-Destructive SplineCarveLayer"| TerrainRt
    end

    subgraph Bridges ["Owner-Scoped Engine Bridges & Strict VFS Streaming"]
        TerrainRt -->|"Async Paged KTDC TERR + PHYS + HLOD"| StreamSys["M24 Telemetry (WorldStreamingChunks) + Jolt + M31 Nav + M22 Dormancy"]
        SplineRt -->|"ProceduralGeometryServiceId = 7 + PhysicsServiceId = 4"| RendererCore["SceneExtraction -> RenderWorld::Meshes"]
        TerrainRt -->|"ProceduralGeometryServiceId = 7"| RendererCore
        M32Wind["M32 EngineWind (b12, space0)"] -->|"WaterRipples"| RendererCore
        Cooker["Engine/Cooker (TerrainCooker TERR v2 HLOD)"] -->|"KTPK v2 Strict VFS"| StreamSys
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.3`)

### 4.1 Non-Destructive Terrain Layers & Erosion Simulator (`C34-01`–`C34-03`)

- **`KTDC` `TERR` v2 `LAYR` Container:**
  - Extends M33's `KTDC` `TERR` (`META`/`CHKH`/`HOLE`/`SPLA`) with an optional `LAYR` section storing an ordered stack of height + splat delta layers (`LayerId`, `Name`, `Kind = {Base, Sculpt, Stamp, Erosion, SplineCarve}`, `BlendMode = {Add, Max, Min, Alpha}`, `Opacity`, `Flags = {Visible, Solo, Locked}`, `LinkedSplineUUID`, and sparse LZ4-compressed modified chunk tiles).
  - **Live Recomposition:** Editing, reordering, muting, or moving a `LinkedSplineUUID` (signaled via `SDK::PluginBusServiceId = 10` `"world.spline.modified"`) recalculates only the dirty chunk intersection against the active layer stack (`< 2 ms`/chunk), updating render proxies, Jolt `HeightFieldShape`/`MeshShape` colliders, `WorldQuery` surface data, M31 `InvalidateWalkableBounds`, and emitting `"world.terrain.modified"` cleanly.
- **Asynchronous Hydraulic & Thermal Erosion (`TerrainErosion`):**
  - Runs multi-iteration droplet-based hydraulic erosion and talus-angle thermal weathering on `enkiTS` worker threads over a selected region or full terrain, writing the resulting height difference into a non-destructive `ErosionLayer` and emitting an `R8_UNORM` normalized **Flow/Deposition Mask** into `TerrainAutoSplat` (so riverbeds, scree slopes, and sediment fans texture themselves automatically).

### 4.2 Multi-Spline Road Junctions & Spline Water/Rivers (`C34-04`–`C34-06`)

- **`kite.spline/Junction` Intersection Solver:**
  - Connects 3+ `kite.spline/Spline` endpoints at a shared junction node (T/X/Y/Roundabout topology), computing mitered fillet arcs, smoothly interpolated deck elevation/banking, stitched intersection mesh (`ProceduralVertexPOD` via `ProceduralGeometryServiceId = 7`), UV-continuous asphalt/lane/crosswalk attributes, static `MeshShape` collider, M31 `NavAreaId::Road` deck triangles, and unified non-destructive `SplineCarveLayer` flattening across the intersection footprint.
- **`kite.spline/WaterRibbon` River & Canal System:**
  - Generates flow-aligned ribbon meshes from a spline path (`Width`, `DepthOffset`, `FlowSpeed`), computes shoreline depth relative to the underlying Terrain via `WorldQueryServiceId = 9`, binds M32 `EngineWind` `b12` ripples + flowmap scrolling in `WaterRibbonSurface` (`MaterialGraph` lowering under `< 64` DWORDs / `<= 7` sets on D3D12 & Vulkan), attaches a Jolt sensor volume with `SurfaceTagId = Water` + upward buoyancy impulse hints for rigid bodies/vehicles, and feeds `NavAreaId::Water` into M31 Navigation. Exposes default-off `WaterFlow` debug arrows in M24 `ViewportDebugDrawSettings`.

### 4.3 Open-World Chunk Streaming, Distant HLOD & Cooking (`C34-07`–`C34-09`)

- **Asynchronous `enkiTS` Chunk Pager:**
  - Streams `KTDC` `TERR` chunks and `KTDC` `PHYS` payloads asynchronously from `KTPK` v2 (or `DerivedCacheStore` in Editor) via `SDK::AssetIOServiceId = 11` (`ReadVfsBinaryRange` + `DecompressLZ4`) around active camera/observer positions using `StreamInRadius` and `StreamOutRadius` (`Hysteresis >= 1.25×` chunk size) to prevent boundary thrashing.
  - Enforces configurable RAM and VRAM residency caps reported to M24 `MemoryTelemetryRegistry::RegisterCustomDomain("WorldStreamingChunks", MemoryDomainKind::PhysicalBacking)` with LRU eviction.
- **Distant Terrain HLOD, Coordinated Subsystems & Linting (`W001`–`W003`):**
  - Pre-cooks coarse per-superchunk (e.g., `4×4` chunk) HLOD proxy meshes (`TerrainCooker`) rendered seamlessly beyond `StreamInRadius` with matching boundary skirts.
  - Coordinates chunk mount/unmount with Jolt static bodies (`PhysicsServiceId = 4`), M22 Simulation Scale dormancy tiers (`SimulationScaleService`), and M31 tiled `NavigationWorld` updates; visualizes ring boundaries via default-off `StreamingRings` in `ViewportDebugDrawSettings`.
  - `AssetLinter` rules: `W001` (Error: Streamed `TERR` v2 chunk tile missing/corrupt in `KTPK` v2), `W002` (Error: `WaterRibbon` material exceeds `< 64`-DWORD bounds or misses `EngineWind` contract), `W003` (Warning: Pre-cooked Distant HLOD hash stale relative to `TERR` v2 `LAYR` stack).

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Carved `kite.spline/Spline` entity deleted or moved after saving scene | `TerrainRuntime` detects stale `LinkedSplineUUID` or curve revision mismatch on load/edit, removes/updates the corresponding `SplineCarveLayer`, and recomposites affected chunks from underlying layers cleanly. |
| Camera teleports across a `4km–16km+` streamed world faster than async `enkiTS` disk read | `TerrainRuntime` immediately renders pre-cooked Distant HLOD proxies over unstreamed tiles (zero void holes) while prioritizing nearest-camera chunks in the async pager queue. |
| Streaming RAM/VRAM budget saturated under dense camera motion | LRU evicts farthest hysteresis-cleared chunks (`> StreamOutRadius`) gracefully before allocating new slots, keeping `WorldStreamingChunks` within budget. |
| `TerrainEditor` or `SplineEditor` DLL unloaded mid-session | `PluginServices` owner teardown barrier destroys all `ProceduralGeometry` proxies, Jolt bodies/triggers, `WorldQuery` providers, and viewport tools before `FreeLibrary`. |
| Headless `KiteCooker` runs without Editor/Plugin DLLs | `TerrainCooker` reads `KTDC` `TERR` v2 binary containers (`LAYR` + HLODs) and passive scene YAML via Level-0/Level-2 serializers (`0` plugin DLL or `Engine/Scene` imports). |
