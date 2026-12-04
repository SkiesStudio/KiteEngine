# Milestone 35 — Production Foliage & Vegetation Ecosystem Architecture (`Plugins/Foliage`, Hierarchical Wind, Grass Interaction & Impostors)

**Status:** Proposed (`Phase 64.0`–`64.3` — `4` Release Waves / `8` Batches `M35-A0`..`M35-D2` / `16` Atomic Checkpoints `M35-A0.1`..`M35-D2.2`, covering `12` Canonical Requirements `C35-01`..`C35-12`).  
**Baseline:** Post-[M33](../MILESTONE_33_TERRAIN_AND_SPLINE/PLAN.md) codebase (`Plugins/Terrain`, `Plugins/Spline`, `SDK::ProceduralGeometryServiceId = 7`, `SDK::PhysicsServiceId = 4`, `SDK::NavigationServiceId = 5`, `SDK::EditorViewportToolServiceId = 8`, `SDK::WorldQueryServiceId = 9`, `SDK::PluginBusServiceId = 10`, `SDK::AssetIOServiceId = 11`, `ScriptableEntity` ABI v5), M32 (`EngineWind` `b12` & `SDK::EnvironmentServiceId = 6`), M23 ([`GPUIndirectCuller`](../../../Engine/SceneRendering/include/Kite/GPUIndirectCuller.hpp) / `space8`), M24 ([`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) & [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp)), M21 (`KTDC`/`KTPK` v2), and M14/M16 [`RenderMaterialData`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L61-L99) (`Subsurface`). Optionally consumes [M34](../MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/PLAN.md) erosion flowmaps & chunk streaming pager when active, integrates optionally with [M36 Material System 2.0](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) (`VertexColor`/`InstanceRandom` schemas and `MaterialInstance`) and [M37 Lighting & Atmosphere 2.0](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md) (Physical Sky, `CloudShadowMap`, and Multi-Cascade DDGI), and runs cleanly on non-streamed M33 terrains. Zero hard dependency on deferred M16 RT.  
**Scheduling & Handoffs:** Scheduled in Era 5 directly atop **M33** (parallel or post-M34) to deliver an AAA GPU-instanced forest, grass, and vegetation ecosystem (`Plugins/Foliage`) without bypassing `Kite::SDK` DLL boundaries. Aligned with [M36 Material System 2.0](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) Wave 0 on canonical `VertexColor` and `InstanceRandom` Material Graph node schemas.  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & Resolved Vegetation Gaps

Delivering `100,000+` instanced grass blades, shrubs, and interactive trees through a modular `Kite::SDK` plugin DLL while honoring [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) resolves **6 structural gaps**:

1. **GPU-Instanced Foliage Gateway & Persistent Grass Bend Map (`C35-01`, `C35-02`):**
   - Individual `RenderMeshInstance` proxies cannot scale to `100K+` grass/foliage instances on CPU without saturating extraction time and draw calls, yet `Plugins/Foliage` cannot link `Engine/SceneRendering` or [`GPUIndirectCuller`](../../../Engine/SceneRendering/include/Kite/GPUIndirectCuller.hpp) directly. Meanwhile, instantaneous bend spheres alone let grass snap upright the instant a vehicle passes.
   - *Resolution:* Extend `SDK::ProceduralGeometryServiceId = 7` (`StructSize`-tiered, preserving `SDK::Version == 1`) with `UpsertInstancedBatch` (compact `FoliageInstancePOD` `{WorldTransform3x4, Seed, GroundColorTintRGBA8, ScaleBias, DensityThreshold}`), `UpdateInstancedMask` (per-instance visibility bitmask for felled/removed trees), `DestroyInstancedBatch`, and `SetFoliageInteractionStamps` (instant `BendSpheres` + a camera-centered **Persistent Grass Bend Map** `RG16_FLOAT` RT storing velocity-trail bend directions with configurable temporal spring-back recovery). `SceneExtraction.cpp` routes these batches directly into [`GPUIndirectCuller`](../../../Engine/SceneRendering/include/Kite/GPUIndirectCuller.hpp) (`space8`) and tracks residency under M24 `MemoryTelemetryRegistry::RegisterCustomDomain("FoliageInstances", MemoryDomainKind::PhysicalBacking)`.

2. **SDK-Native `Plugins/Foliage` (`kite.foliage -> kite.terrain, kite.spline`) & Ecological Scatter (`C35-03`–`C35-05`):**
   - Naive density scatter stacks trees on top of each other and ignores roads, rivers, and ground colors.
   - *Resolution:* Create `Plugins/Foliage` (`FoliageRuntime` + `FoliageEditor` DLLs, registered under `Level4_Plugins` in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json)) with `.kitefoliage` (`FoliageSpeciesAsset`) and `KTDC` `FOLI` `64m×64m` spatial cells read/written via `SDK::AssetIOServiceId = 11` (`ReadVfsBinary`, `CompressLZ4`/`DecompressLZ4`). `FoliageScatterEngine` queries Terrain/Spline **without hard DLL links** via `SDK::PluginBusServiceId = 10` (`"kite.terrain.surface/v1"`, `"kite.spline.curve/v1"`, and `"world.terrain.modified"` / `"world.spline.modified"` event subscriptions) plus `SDK::WorldQueryServiceId = 9` — evaluating **Poisson-disk / minimum-radius spacing exclusion**, **parent-child ecological clustering**, Terrain splat layer/height/slope/M34-flowmap weights, Terrain ground-albedo sampling (`ColorTint`), normal alignment, and Spline road/junction/river exclusion corridors (degrading cleanly when either provider plugin is disabled). Supports viewport `Paint`/`Erase`/`DensityScale`/`ReSeed`/`SinglePlace` brushes with `< 64 KB`/stroke cell-delta Undo (`EditorViewportToolServiceId = 8`).

3. **3-Tier Hierarchical Tree Wind, Subsurface Backlight & Ground-Color Root Blend (`C35-07`):**
   - Uniform grass-style sine sway breaks realism on large trees; grass blades without ground-color tinting or backlight look pasted onto terrain.
   - *Resolution:* Add `FoliageWindBend` `MaterialGraph` node & HLSL lowering (`< 64` DWORDs / `<= 7` sets, D3D12 & Vulkan parity) consuming M32 `EngineWind` (`cbuffer EngineWind : register(b12, space0)`), instant `BendSpheres`, and the **Persistent Grass Bend Map**:
     - **3-tier Hierarchical Tree Wind** driven by vertex color channels (`R` = low-frequency trunk sway, `G` = mid-frequency branch bend, `B` = high-frequency leaf flutter modulated by gust/turbulence).
     - **Terrain Ground-Color Root Blending:** Smoothly interpolates lower grass blade albedo toward `FoliageInstancePOD::GroundColorTintRGBA8` (`TerrainRootBlend` height factor) so grass blends seamlessly into soil/turf.
     - **Two-Sided Foliage Subsurface Backlight:** Connects leaf/grass transmission to `RenderMaterialData` `Subsurface` (`SubsurfaceEnabled`, `SubsurfaceColor`, `SubsurfaceRadius`) for sunlit foliage translucency.

4. **Dithered LOD Cross-Fade, Per-Species Shadow Policy & Automated Octahedral Impostors (`C35-08`, `C35-09`):**
   - Abrupt LOD switches pop visibly when moving, grass shadow casting destroys frame budgets, and hand-authoring far tree billboards per species is prohibitively slow.
   - *Resolution:* Add screen-space **Dithered LOD Cross-Fade & Distance Scale-to-Zero Fade** plus **Per-Species Shadow Policy** (`FarCascadeAndVSM` for large trees, `NearOnly` for shrubs, `Disabled` for grass) inside `GPUIndirectCuller` / `SceneExtraction.cpp`, paired with an automated **Octahedral Impostor Baker** (`Engine/Cooker/FoliageImpostorBaker.*`) generating `.kitetex` BC7/BC5 octahedral albedo/normal/depth atlases for far tree LODs.

5. **Proximity Tree Physics Collider Pool & Destructible Instance-to-Entity Swap (`C35-10`, `C35-11`):**
   - Mounting `50,000` static Jolt bodies for every forest tree wastes memory, yet having zero tree colliders lets vehicles (`Plugins/Vehicle`) and characters drive straight through trunks. Furthermore, chopping or knocking down a tree requires turning a static instanced tree into a falling physics object.
   - *Resolution:* Add **`FoliagePhysicsPool`** in `FoliageRuntime` dynamically mounting/unmounting a bounded pool of Jolt `Capsule`/`Cylinder` trunk colliders (`SDK::PhysicsServiceId = 4`) within a configurable `30–50m` proximity radius around active cameras/vehicles/actors (plus optional M31 NavMesh trunk obstacles for large trees), and expose **`FellFoliageInstance`** via C-ABI & [`ScriptableEntity`](../../../Engine/Scene/include/Kite/ScriptableEntity.hpp) ABI v5 (`SDK::WorldQueryServiceId = 9` / `Foliage` bridge) to mask the instance (`UpdateInstancedMask`), release its pool collider, and spawn a Dynamic Physics Prefab Entity cleanly.

6. **Headless `FoliageCooker`, `AssetLinter` `F001`–`F004` & M24 Diagnostic Overlays (`C35-12`):**
   - Register default-off `FoliageCells`, `FoliageCollisionPool`, and `GrassBendMap` channels in [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp), implement headless `FoliageCooker` (`KTDC` `FOLI` + `.kitetex` impostor atlases into `DerivedCacheStore` / `KTPK` v2 with zero `Cooker -> Scene/Plugins/*`), and enforce `AssetLinter` `F001`–`F004`.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M35 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | Reuses `KTDC`, LZ4, `enkiTS`, M24 `MemoryTelemetryRegistry`. **`SceneData`:** adds `ExtensionInstancedBatch` & `ExtensionFoliageBendStamp` POD descriptors in `SceneExtension`. | `RHI`, `Renderer`, `Physics`, `Scene`, `Editor`, `Terrain`, `Spline`, `Foliage` |
| **Level 1** | `RHI`, `Physics`, `Navigation` (`OBJECT`) | **`RHI`:** `RG16_FLOAT` persistent grass bend RT. **`Physics`:** bounded plugin-owned `Capsule`/`Cylinder` static trunk bodies via existing `SDK::PhysicsServiceId = 4`. **`Navigation`:** untouched M31 core. | `Scene`, `Renderer`, `Editor`, `Terrain`, `Spline`, `Foliage` |
| **Level 2** | `Asset`, `Renderer`, `PluginSDK`, `MaterialGraphCompiler` (`OBJECT`) | **`Asset` & `MaterialGraphCompiler`:** `FoliageSpeciesAsset` (`.kitefoliage`), `FoliageWindBend` node & HLSL lowering (`3-tier tree wind`, `GrassBendMap`, `GroundColorTint`, `Subsurface`, `< 64` DWORDs / `<= 7` sets). **`Renderer`:** `FoliageCells`/`FoliageCollisionPool`/`GrassBendMap` default-off channels on `ViewportDebugDrawSettings`. **`PluginSDK`:** `StructSize`-tiered `UpsertInstancedBatch`, `UpdateInstancedMask`, `DestroyInstancedBatch`, `SetFoliageInteractionStamps` on `SDK::ProceduralGeometryServiceId = 7`, plus optional `FellFoliageInstance` hook on `WorldQueryServiceId = 9`. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | Bridges `ScriptableEntity` ABI v5 `FellFoliageInstance` / foliage query helpers cleanly (`0` `Scene -> Foliage` linkage). | `Plugins/*`, `<imgui.h>`, `Editor`, `RHISceneRenderer.hpp` |
| **Level 4** | `SceneRendering`, `Plugins/Foliage` | **`SceneRendering`:** routes `ExtensionInstancedBatch` into [`GPUIndirectCuller`](../../../Engine/SceneRendering/include/Kite/GPUIndirectCuller.hpp) (`space8`) with dithered LOD cross-fade, per-species shadow policy, and updates the rolling `RG16_FLOAT` Persistent Grass Bend Map. **`Plugins/Foliage`:** `FoliageRuntime` & `FoliageEditor` DLLs (Poisson-disk scatter, clustering, `KTDC` `FOLI` cells, `FoliagePhysicsPool`, `FellFoliageInstance`, Paint/Erase brushes). | `Plugins/Foliage` strictly excludes Engine, EnTT, Jolt, RHI, and raw ImGui headers (`Kite::SDK` only) |
| **Level 5** | `PluginServices`, `Cooker`, `Editor`, `Runtime` | **`PluginServices`:** owner/thread/scene-validated instanced batch & interaction stamp storage + teardown barriers. **`Cooker`:** `FoliageCooker` (`KTDC` `FOLI`), `FoliageImpostorBaker` (`.kitetex` octahedral atlases), `AssetLinter` `F001`–`F004`. **`Runtime`:** strict VFS foliage load with zero runtime baking. | `Cooker` excludes `Scene`, `Plugins/*`; `Editor` excludes direct plugin includes |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph Authoring ["Dynamic Plugin DLLs (Kite::SDK Only)"]
        TerrainRt["TerrainRuntime (Surface, Splats, Albedo, M34 Flowmaps)"] -->|"PluginBus (kite.terrain.surface/v1) + WorldQueryServiceId = 9"| FoliageRt["FoliageRuntime (Poisson Scatter, Clustering, KTDC FOLI Cells, FoliagePhysicsPool)"]
        SplineRt["SplineRuntime (Curves, Junctions, WaterRibbon)"] -->|"PluginBus (kite.spline.curve/v1 & Exclusion)"| FoliageRt
        FoliageEd["FoliageEditor (Paint/Erase/ReSeed Brushes)"] <-->|"EditorViewportToolServiceId = 8"| FoliageRt
    end

    subgraph Runtime ["GPU Indirect Rendering, Wind & Physics Bridges"]
        FoliageRt -->|"UpsertInstancedBatch + BendSpheres"| ProcGeo["PluginServices -> SceneExtraction -> GPUIndirectCuller (space8) + Persistent GrassBendMap"]
        FoliageRt -->|"Proximity Trunk Pool (30-50m)"| PhysBridge["SDK::PhysicsServiceId = 4 (Capsule/Cylinder Bodies)"]
        M32Wind["M32 EngineWind (b12, space0)"] -->|"3-Tier Tree Wind + Grass Sway"| ProcGeo
        Scripts["ScriptableEntity ABI v5"] <-->|"FellFoliageInstance (Mask + Spawn Dynamic Entity)"| FoliageRt
        Cooker["Engine/Cooker (FoliageCooker + Octahedral Impostor Baker)"] -->|"KTDC FOLI + .kitetex -> KTPK v2"| ProcGeo
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.4`)

### 4.1 Instanced Gateway, Persistent Grass Bend Map & `Plugins/Foliage` (`C35-01`–`C35-03`)

- **`StructSize`-Tiered `SDK::ProceduralGeometryServiceId = 7` Instancing Extensions:**
  - `FoliageInstancePOD` (`64 bytes`, trivially copyable): `TransformRow0[4]`, `TransformRow1[4]`, `TransformRow2[4]` (`48B` affine 3×4 matrix), `Seed` (`uint32_t`), `GroundColorTintRGBA8` (`uint32_t`), `ScaleBias` (`float`), `DensityAndMaskFlags` (`uint32_t`).
  - Endpoints: `UpsertInstancedBatch` (species mesh asset/impostor LODs, material, cell AABB, `ShadowPolicy`, instance span), `UpdateInstancedMask` (bitmask hide/show for felled instances without re-uploading the full cell), `DestroyInstancedBatch`, and `SetFoliageInteractionStamps` (active `BendSphere` list + player/vehicle velocity stamps).
  - **Persistent Grass Bend Map:** Renderer maintains a camera-centered `512×512` `RG16_FLOAT` toroidal/rolling texture (covering `~64m×64m` around the active camera) updated each frame by decaying existing bend vectors (`exp(-dt * RecoveryRate)`) and stamping active `BendSpheres` so vehicles and characters leave visible grass trails that spring back smoothly over `2–5s`.

### 4.2 Ecological Scatter, Clustering & Viewport Brushes (`C35-04`–`C35-06`)

- **`FoliageScatterEngine` (`FoliageRuntime`):**
  - Evaluates deterministic `64m×64m` `FoliageSpatialCell`s on `enkiTS` worker threads using:
    - **Poisson-Disk / Minimum-Radius Exclusion:** Ensures trees/boulders enforce `MinSpacingMeters` against same-species and higher-priority canopy layers.
    - **Parent-Child Ecological Clustering:** Places shade/undergrowth species (ferns, bushes, fallen logs, saplings) inside radial rings around placed canopy parent instances.
    - **Environmental Masks:** Terrain splat layer weights, height/slope bounds, optional M34 erosion flowmap masks, Terrain ground-albedo sampling (`GroundColorTintRGBA8`), normal alignment (`AlignToNormalBlend`), and Spline road/junction/river exclusion buffers.
  - Integrates seamlessly with M34 chunk streaming when enabled, and falls back to resident cell loading on M33 terrains.
- **`FoliageEditor` Brushes:**
  - Interactive `Paint`, `Erase`, `DensityScale`, `ReSeed`, `SpeciesFilter`, and `SinglePlace` tools via `EditorViewportToolServiceId = 8`, pushing `< 64 KB`/stroke cell-delta Undo records (`PushPluginUndoCommand`) and exposing default-off M24 overlays (`FoliageCells`, `FoliageCollisionPool`, `GrassBendMap`).

### 4.3 Hierarchical Tree Wind, Subsurface Shading, Dithered LOD & Impostors (`C35-07`–`C35-09`)

- **`FoliageWindBend` (`Engine/Asset` + `Engine/MaterialGraphCompiler`):**
  - Validated under `< 64` DWORDs / `<= 7` descriptor sets across D3D12 and Vulkan; consumes canonical `VertexColor` and `InstanceRandom` node schemas aligned with [M36 Material System 2.0](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) Wave 0 (and integrates optionally with M36 `MaterialInstance` foliage variants and M37 Physical Sky / `CloudShadowMap` / Multi-Cascade DDGI):
    - **3-Tier Hierarchical Tree Wind:** Samples M32 `EngineWind` (`b12`, `space0`) per-instance using vertex color weights (`VertexColor`): `R` = low-frequency whole-trunk bend, `G` = mid-frequency branch oscillation (phase-offset by instance `Seed` / `InstanceRandom`), `B` = high-frequency leaf flutter driven by `GustStrength`/`TurbulenceStrength`.
    - **Grass Bending & Root Tint:** Combines M32 wind sway with instant `BendSpheres` + `GrassBendMap` UV lookup, and blends blade base albedo with `GroundColorTintRGBA8`.
    - **Two-Sided Foliage Subsurface Backlight:** Feeds leaf/grass thickness into `RenderMaterialData` `Subsurface` shading for warm backlit sun transmission.
- **Dithered LOD Cross-Fade, Shadow Policy & Automated Octahedral Impostor Baker:**
  - `GPUIndirectCuller` (`space8`) evaluates per-species `ShadowPolicy` (`Full` / `NearOnly` / `None`) and writes smooth LOD cross-fade + `DistanceScaleToZero` factors so dense grass and far forest canopies dissolve cleanly without popping.
  - `Engine/Cooker/FoliageImpostorBaker` renders multi-view octahedral frames (default `8×8` hemisphere directions) offscreen into `.kitetex` BC7/BC5 albedo, normal, and depth atlases used automatically as the final tree LOD (`ImpostorLOD`).

### 4.4 Proximity Tree Colliders, Destructible Swap & Headless Cooking (`C35-10`–`C35-12`)

- **`FoliagePhysicsPool` (`FoliageRuntime` -> `SDK::PhysicsServiceId = 4`):**
  - Tracks active cameras, `PlayerController` pawns, and `Plugins/Vehicle` entities, dynamically creating/reusing up to `MaxActiveTrunkColliders` (e.g., `256`) static Jolt `Capsule`/`Cylinder` bodies within `CollisionRadiusMeters` (`30–50m`), and optionally emits trunk cylinder modifiers for large trees into M31 `RegisterWalkableGeometryProvider`.
- **Interactive / Destructible `FellFoliageInstance` (`Instance-to-Entity Swap`):**
  - Gameplay scripts (`ScriptableEntity` ABI v5) or collision callbacks invoke `FellFoliageInstance(speciesId, cellId, instanceIndex)` to atomically set the instance's hidden bit (`UpdateInstancedMask`), free its pooled static collider, and spawn the species' authored `DynamicFellingPrefab` (e.g., falling log/trunk rigid body with timber audio/VFX).
- **Headless `FoliageCooker` & `AssetLinter` `F001`–`F004` (`Engine/Cooker`):**
  - Packs `KTDC` `FOLI` spatial cells and `.kitetex` octahedral impostor atlases into `DerivedCacheStore` & `KTPK` v2 (`0` `Cooker -> Scene/Plugins/*` imports).
  - `AssetLinter` rules: `F001` (Error: Missing/corrupt `.kitefoliage` or `KTDC` `FOLI` cell referenced by Shipping scene), `F002` (Error: Species mesh/impostor material invalid or exceeds `< 64`-DWORD shader limits), `F003` (Warning: Foliage cell bounds misaligned/orphaned outside Terrain bounds or missing fallback prefab for destructible species), `F004` (Warning: Pre-cooked `FOLI` cell or Octahedral Impostor `.kitetex` hash stale relative to `.kitefoliage`).

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| `FoliageRuntime` / `FoliageEditor` DLL unloaded or reloaded mid-session | `PluginServices` owner teardown barrier destroys all `InstancedBatch`es, `InteractionStamp`s, pooled Jolt trunk bodies, navigation providers, and viewport tools before `FreeLibrary`. |
| Forest density around player temporarily exceeds `MaxActiveTrunkColliders` | `FoliagePhysicsPool` prioritizes closest trunks to active player/vehicles/actors deterministically and logs a throttled warning when pool capacity saturates. |
| `GPUIndirectCuller` / indirect-count unsupported or batch exceeds GPU scratch budget | Falls back cleanly to standard bounded indirect draws / density clamping (`DensityScale`) with structured diagnostics (`Profiler` + `AssetLinter`), never overflowing GPU scratch buffers. |
| Species `OctahedralImpostor` atlas missing or `F004` stale in Strict VFS Runtime | Falls back smoothly to highest-LOD geometry mesh (`DistanceScaleToZero` fade) and logs structured `F001`/`F004` diagnostic without crashing. |
| Destructible tree felled when `DynamicFellingPrefab` is unset | Hides the instanced trunk via `UpdateInstancedMask` and releases its collider cleanly with a diagnostic warning instead of spawning an empty entity. |
| Headless `KiteCooker` runs without Editor/Plugin DLLs | `FoliageCooker` parses `.kitefoliage` and `KTDC` `FOLI` containers via Level-0/Level-2 serializers (`0` plugin DLL or `Engine/Scene` imports). |
