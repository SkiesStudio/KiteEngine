# Milestone 45 — Foliage 2.0: Persistence, Authoring Brushes, Zero-Disk Procedural Grass, GPU Instancing & Octahedral Impostors Architecture

- **Status:** **Proposed** (`Phase 74.0`–`74.3` — `4` Release Waves / `8` Batches `M45-A0`..`M45-D2` / `16` Atomic Checkpoints `M45-A0.1`..`M45-D2.2`, covering `13` Canonical Requirements `C45-01`..`C45-13`).
- **Baseline:** Post-[M33–M35 Foliage Ecosystem](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) (`Plugins/Foliage`, `KTDC FOLI`, `SDK::ProceduralGeometryServiceId = 7`, `PluginBusServiceId = 10`, `AssetIOServiceId = 11`), [M41 Plugin Editor UI Platform](../MILESTONE_41_PLUGIN_EDITOR_UI_AND_TOOL_MODES/ARCHITECTURE.md) (`SDK::EditorPanelServiceId = 12`), completed [M42 Spline System 2.0](../MILESTONE_42_SPLINE_SYSTEM_2_0/ARCHITECTURE.md) (`SplineCurve` cached LUT/BVH & 3D clearance), and [M43 Terrain 2.0 & Infinite World](../MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/ARCHITECTURE.md) (`TranslationD` LWC & `TerrainWorldGrid`).
- **Two-Stage Parallel-Safe Scope (Zero Render-Branch Conflict):**
  - **Stage 1 — Waves 0–1 (`M45-A0`..`M45-B2`, Phases `74.0`–`74.1`):** Strictly isolated to `Plugins/Foliage`, `Engine/PluginSDK`, `Engine/PluginServices`, `Engine/Scene`, and `Engine/Cooker` (`0` edits to `Engine/SceneRendering`, `Engine/RHI`, `Engine/Renderer`, `Engine/Asset/MaterialGraph*`, or `.hlsl`). Executes cleanly on `main` immediately alongside/after **M42** and **M43** without conflicting with `feat/m36-material-2.0` (`M36 -> M36B -> M37 -> M37B`).
  - **Stage 2 — Waves 2–3 (`M45-C1`..`M45-D2`, Phases `74.2`–`74.3`):** Executes strictly **after** `M36 -> M36B -> M37 -> M37B` merges (coordinated with [**M44 Nanite 2.0**](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/ARCHITECTURE.md)), wiring end-to-end GPU resource resolution, dedicated `FoliageInstanceMeta` SSBO, Forward+ & VSM instanced drawing, fade/dither/tint shader parity, GPU Compute `PersistentGrassBendMap`, and GPU Octahedral Impostor baking/rendering. **M44** retains ownership of Nanite `CDAG` `PreserveArea` decimation and `VisBufferSWRasterProgrammable.hlsl` atop M45's resolved `world.InstancedBatches` and `FoliageInstanceMeta` layout.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Source-Grounded Gap Audit (7 Structural Foliage Gaps)

Auditing [`Plugins/Foliage`](../../../Plugins/Foliage/Foliage.kiteplugin) against Unreal Engine 5 (`Foliage Mode` / `Landscape Grass Type` / `PCG` / `Pivot Painter 2.0` / `Nanite Foliage`), Unity (`Terrain Trees & Details` / `GPU Resident Drawer`), and Godot 4 (`MultiMeshInstance3D` / `Terrain3DInstancer`) exposes **7 critical render, persistence, brush, streaming, physics, and impostor gaps**:

1. **Broken GPU Render Pipeline & `GPUInstanceData` Layout Conflict (`C45-08`–`C45-10`):**
   - [`FoliagePluginRuntime.cpp`](../../../Plugins/Foliage/Runtime/src/FoliagePluginRuntime.cpp#L183-L204) uploads `MeshPaths[0..3]` and `MaterialPath` without inline LOD vertices/indices. [`SceneExtraction_Entities.cpp`](../../../Engine/SceneRendering/src/SceneExtraction_Entities.cpp#L343-L400) ignores `MaterialPath` and only constructs `rib.NativeView` when `InlineLODCount > 0`, while [`SceneExtraction_Resources.cpp`](../../../Engine/SceneRendering/src/SceneExtraction_Resources.cpp#L417-L576) never resolves `world.InstancedBatches`. Consequently, real `.kitemesh`/`.glb` and `.kitemat` assets render zero triangles (`indexCount = 0`).
   - [`ForwardOpaquePass_IndirectAndPrepass.cpp`](../../../Engine/SceneRendering/src/Passes/ForwardOpaquePass_IndirectAndPrepass.cpp#L276-L299), [`VisibilityBufferScenePass_DAGSelect.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass_DAGSelect.cpp#L44-L132), and [`VSMShadowRaster.cpp`](../../../Engine/SceneRendering/src/Passes/VSMShadowRaster.cpp#L686-L687) iterate only `WorldMeshToInstanceIndex` / `World->Skins`, leaving foliage instances untagged (`tag == 0`, culled by [`GPUFrustumLODCull.hlsl`](../../../Engine/Resources/Shaders/GPUFrustumLODCull.hlsl#L308)). Meanwhile, [`GPUInstanceStream_Delta.cpp`](../../../Engine/SceneRendering/src/GPUInstanceStream_Delta.cpp#L126-L130) overwrites `GPUInstanceData::ClusterAndReserved.yzw` ([`GPUInstanceData.hpp`](../../../Engine/Renderer/include/Kite/GPUInstanceData.hpp#L57)) with `ScaleToZeroStart`/`CullDistance`/`GroundColorTintRGBA8`, colliding directly with Nanite's `ClusterDAGRootOffset`/`ClusterDAGByteSize`/`DecalReceiverMask`.
   - *Resolution:* Resolve `MeshPaths[0..3]`, `MaterialPath`, and `Impostor*Path` inside `SceneExtraction_Resources`, eliminate unconditional per-frame GPU batch re-uploads via dirty-revision tracking, move per-instance foliage parameters out of `ClusterAndReserved` into a dedicated `FoliageInstanceMeta` SSBO, and wire `InstancedBatches` cleanly through Forward+ GPU indirect draws and VSM shadow rasterization.

2. **Dead Fade Shader & CPU-Bound Unbound `PersistentGrassBendMap` (`C45-10`, `C45-11`):**
   - [`FoliageFadeCommon.hlsli`](../../../Engine/Resources/Shaders/FoliageFadeCommon.hlsli#L1-L33) is unreferenced across shaders, and neither Forward+ nor MaterialGraph shaders read `GroundColorTintRGBA8` or `PerInstanceRandom`.
   - `world.GrassBendMap.Texture` ([`SceneExtraction_Entities.cpp`](../../../Engine/SceneRendering/src/SceneExtraction_Entities.cpp#L329-L338)) is never bound to a GPU descriptor set, and [`BuiltinMaterialLowerings.cpp`](../../../Engine/Asset/src/BuiltinMaterialLowerings.cpp#L455-L479) requires manual `grassBendDir` graph wiring instead of sampling the engine bend map. [`PersistentGrassBendMap.cpp`](../../../Engine/SceneRendering/src/PersistentGrassBendMap.cpp#L159-L194) executes scroll, decay, and `<= 2048×2048` rasterization on the CPU with per-frame `std::vector<uint16_t>` allocations (`m_HalfScratch` unused), while zero runtime systems automatically collect Player/Vehicle/Physics bodies into `InteractionStamps` ([`FoliagePluginRuntime.cpp`](../../../Plugins/Foliage/Runtime/src/FoliagePluginRuntime.cpp#L213-L218)).
   - *Resolution:* `#include "FoliageFadeCommon.hlsli"` and `FoliageInstanceMeta` lookups in Forward+ & MaterialGraph surface shaders; replace CPU `PersistentGrassBendMap` work with a GPU Compute update pass (`GrassBendMapUpdateCS.hlsl`) bound in the global frame descriptor set (`FoliageWindBend` auto-samples it); and add a zero-alloc runtime collector (`SceneFoliageInteractionBridge` / `FoliageBenderComponent`) feeding active actors/vehicles into `InteractionStamps`.

3. **Stubbed Octahedral Impostor Pipeline (`C45-12`):**
   - [`FoliagePluginRuntime.cpp`](../../../Plugins/Foliage/Runtime/src/FoliagePluginRuntime.cpp#L183-L204) leaves `ImpostorAlbedoPath`/`NormalPath`/`DepthPath` unbound in `InstancedBatchDescPOD`. Clicking `"Re-bake Impostor"` in [`FoliagePluginEditor.cpp`](../../../Plugins/Foliage/Editor/src/FoliagePluginEditor.cpp#L359-L366) publishes `"foliage.editor.rebake_impostor"` with zero subscribers. [`FoliageImpostorBaker.cpp`](../../../Engine/Cooker/src/FoliageImpostorBaker.cpp#L75-L265) is included in [`ProjectCooker.cpp`](../../../Engine/Cooker/src/ProjectCooker.cpp#L32) but never called, rasterizes only vertex colors with hardcoded `alpha = 255` (ignoring textured foliage cards/cutout), and lacks a dedicated octahedral impostor shader.
   - *Resolution:* Upgrade `FoliageImpostorBaker` to an offscreen RHI capture pipeline evaluating PBR materials + alpha-cutout textures into atlas `.kitetex` assets (`Albedo`, `OctaNormalDepth`, `RoughnessAO`), wire `"foliage.editor.rebake_impostor"` + `FoliageCooker` integration, and render furthest LODs via `FoliageImpostorPass.hlsl` with smooth Bayer dither cross-fade.

4. **Catastrophic `SpeciesPalette` Persistence Loss & Destructive Procedural Re-Scatter (`C45-01`, `C45-03`):**
   - [`FoliagePluginRuntime.cpp`](../../../Plugins/Foliage/Runtime/src/FoliagePluginRuntime.cpp#L321-L339) serializes only 7 scalars (`Visible`, `EnableStreaming`, radii, `CellSizeMeters`, `DataPath`) and omits `SpeciesPalette`, and [`FoliageContainer.cpp`](../../../Plugins/Foliage/Runtime/src/FoliageContainer.cpp#L119-L214) omits species descriptors as well. Reopening any saved scene leaves `SpeciesPalette` empty—disabling `FoliagePhysicsPool` (`L109–110`), NavMesh obstacles, felling (`L79–85`), and auto-rescatter (`L421`). [`FoliagePluginEditor.cpp`](../../../Plugins/Foliage/Editor/src/FoliagePluginEditor.cpp#L257-L478) also lacks Species Palette authoring UI, `Scatter Region`, `Save .kitefoliage`, and Inspector Undo.
   - Furthermore, Terrain/Spline rebuilds ([`FoliagePluginRuntime.cpp`](../../../Plugins/Foliage/Runtime/src/FoliagePluginRuntime.cpp#L424-L440)) run synchronous `ScatterCellDirect` on the main thread and overwrite hand-painted, erased, Density-adjusted, and felled instances.
   - *Resolution:* Introduce versioned `foliage-native-v2` scene payloads, standalone `.kitefoliagespecies` asset descriptors, and `KTDC FOLI` v2 (`SPEC` palette chunk + `OVRD` persistent manual/removed/felled delta mask + `CELL` procedural cache); separate **Procedural**, **Manual/Hand-Painted**, and **Removed/Felled** bitsets so Terrain/Spline edits only regenerate unpinned procedural slots asynchronously.

5. **Broken Authoring Brushes & Missing Static Mesh / Single-Instance Editing (`C45-02`):**
   - [`FoliageBrushes.cpp`](../../../Plugins/Foliage/Editor/src/FoliageBrushes.cpp#L32-L43) and [`L297–310`](../../../Plugins/Foliage/Editor/src/FoliageBrushes.cpp#L297-L310) stamp the single brush-center `worldY` across up to `64 m` radii and hardcode `(0, 1, 0)` normals without per-point terrain/mesh raycasting, slope/height/splat/hole/spline filtering, or stroke-varied RNG seeds. `HasNearbyInstance` (`L254–264`) scans `O(N_total)` linearly; `DensityScale` (`L345–361`) wrongly calls `ScaleInstanceLinear` (3D mesh scaling instead of density thinning/adding); and `ReSeed` (`L363–379`) overwrites species scale bounds (`0.75..1.25`) and resets tilt normals.
   - *Resolution:* Implement per-sample surface queries across both Terrain and Static Mesh surfaces (`PhysicsScene` / procedural proxy raycast filtering), `O(1)` spatial hash spacing checks, true density thin/grow for `DensityScale`, species-respecting `ReSeed`/`Reapply`, `Select`/`Translate/Rotate/Scale` single-instance gizmo editing + `Lasso`, and full coalesced `Undo/Redo`.

6. **Missing Zero-Disk Procedural Grass Rings, Coarse `4 m` Scatter Grid & Fake Streaming/Eviction (`C45-04`–`C45-06`):**
   - Serializing millions of grass blades to `.kitefoliage` breaks open-world disk/RAM budgets; [`FoliageScatterEngine.cpp`](../../../Plugins/Foliage/Runtime/src/FoliageScatterEngine.cpp#L225-L305) captures a coarse `17×17` (`4 m`) grid with 2D XZ spline checks (wiping grass below elevated bridges) and supports only 4 splat layers ([`NativeFoliage.hpp`](../../../Plugins/Foliage/Runtime/include/KiteFoliage/NativeFoliage.hpp#L30)) instead of 8 layers + biome/canopy competition.
   - [`FoliagePluginRuntime.cpp`](../../../Plugins/Foliage/Runtime/src/FoliagePluginRuntime.cpp#L442) re-submits every resident and invisible batch to GPU every frame; [`FoliageCellManager.cpp`](../../../Plugins/Foliage/Runtime/src/FoliageCellManager.cpp#L128-L162) loads synchronously on the main thread and leaves evicted `cell.Species` memory resident; and [`FoliageCooker.cpp`](../../../Engine/Cooker/src/FoliageCooker.cpp#L263-L296) emits unused `.kitefoliagecells` `INDX` stubs.
   - *Resolution:* Add **Procedural Grass Rings** (UE5 `LandscapeGrassType` analog) generated deterministically around the camera on `enkiTS` workers directly from M43 `TerrainWorldGrid` height/8-splat/holes + M42 3D Spline clearance corridors with **0 bytes** serialized to `.kitefoliage`; upgrade `FoliageScatterEngine` to direct exact height/8-splat/slope/noise-clumping/canopy-shade evaluation (64 m × 64 m tile async `enkiTS` jobs); implement LWC double-precision coordinates, true async `enkiTS` cell paging + real RAM freeing on eviction + dirty-revision GPU sync; and load pre-cooked `.kitefoliage` + `INDX` range tables in Strict VFS Shipping mode.

7. **`O(N²)` Physics Pool, Ignored Trunk Orientation & Incomplete Felling (`C45-07`):**
   - [`FoliagePhysicsPool.cpp`](../../../Plugins/Foliage/Runtime/src/FoliagePhysicsPool.cpp#L102-L185) hard-clamps radius to `[30, 50] m`, executes `O(N²)` `std::any_of` scans every frame, hardcodes `RotationWxyz = {1, 0, 0, 0}`, and `OnFellFoliageInstance` ([`FoliagePluginRuntime.cpp`](../../../Plugins/Foliage/Runtime/src/FoliagePluginRuntime.cpp#L79-L85)) does not spawn `DynamicFellingPrefabPath` into the scene.
   - *Resolution:* Replace `std::any_of` with a spatial hash grid around active streaming/physics anchors, honor configured collider radii, orient capsule colliders from instance transforms, and allow `OnFellFoliageInstance` / `SceneFoliageBridge` to optionally instantiate `DynamicFellingPrefabPath` via engine prefab/entity spawning services.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json` v3.0.0)

| Layer | Module(s) | Owns in M45 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData`, `PluginSDK` | **Stage 1:** Extend `SDK::ProceduralGeometryServiceId = 7` (`UpsertInstancedBatch` `StructSize`-tiered `ImpostorTexPaths`, `BatchRevision`, LOD fade constants), `SDK::PhysicsServiceId = 4` (optional tilted capsule / sensor tag), `SDK::WorldQueryServiceId = 9` (`SpawnPrefabAtTransform` or `FoliageFell` entity-spawn request hook, `FoliageBender` transform list), SHA-256 fingerprint sync. | `Engine/SceneRendering`, `Engine/RHI`, `Engine/Renderer`, `.hlsl`, `imgui.h`/`Jolt/`/`entt/` |
| **Level 3** | `Scene` | **Stage 1:** Zero-alloc `FoliageBender` active entity transform collector feeding `InteractionStamps`; optional automatic `DynamicFellingPrefabPath` entity spawn upon `FellFoliageInstance`; double-precision LWC anchor support (`TranslationD`). | `SceneRendering`, `Plugins/*`, `imgui.h` |
| **Level 4** | `Plugins/Foliage` | **Stage 1 (`<= 1,000`L/TU):** `foliage-native-v2` + `.kitefoliagespecies` + `KTDC FOLI` v2 (`SPEC`/`OVRD`/`CELL`); non-destructive Procedural vs Manual/Felled layers; multi-surface Paint/Density/ReSeed/Lasso/Single-Instance Gizmo brushes & complete Foliage Studio UI; Zero-Disk Procedural Grass Rings + 8-splat/Biome/Canopy scatter; async `enkiTS` cell paging + RAM eviction + LWC; dirty-gated GPU upload; `O(1)` spatial Physics pool + NavMesh obstacles + `"foliage.editor.rebake_impostor"` dispatch. | `Engine/*` private headers, `imgui.h`, `Jolt/`, `entt/` |
| **Level 5 (Stage 1)** | `PluginServices`, `Cooker`, `Tests` | **Stage 1:** `PluginServices` bridges for `ProceduralGeometry`, `WorldQuery` (multi-surface editor raycast + felling spawn + bender collector); `FoliageCooker` `KTDC FOLI` v2 + `INDX` streaming index range table + `AssetLinter` `F005`–`F007`. | `Engine/SceneRendering`, `Engine/Asset/MaterialGraph*`, `.hlsl` (Stage 1 only) |
| **Level 2/3/5 (Stage 2)** | `Renderer`, `SceneRendering`, `Asset`, `Shaders`, `Cooker` *(Post-`M36..M37B`)* | **Stage 2:** `SceneExtraction_Resources` resolving `InstancedBatches` (`MeshPaths[0..3]`, `MaterialPath`, impostors), dirty-delta `GPUInstanceStream`, dedicated `FoliageInstanceMeta` SSBO (decoupled from `ClusterAndReserved`), Forward+ GPU indirect draw & VSM shadow passes for `InstancedBatches`, `FoliageFadeCommon.hlsli` + `GroundColorTint` + `PerInstanceRandom` surface shader integration, GPU Compute `GrassBendMapUpdateCS` + global descriptor binding + `BuiltinMaterialLowerings` auto-sample, and GPU Render-to-Texture `FoliageImpostorBaker` + `FoliageImpostorPass.hlsl`. | Private `Plugins/Foliage` internals |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph Stage1 ["Stage 1 — Parallel-Safe on main Post-M42/M43 (Waves 0–1)"]
        ASSETS["SpeciesPalette .kitefoliagespecies + KTDC FOLI v2 (SPEC/OVRD)"]
        BRUSH["Multi-Surface Brushes (Terrain + Static Mesh) & Single-Instance Gizmo"]
        GRASS["enkiTS Procedural Grass Rings (Zero-Disk, 8-Splat + M42 3D Spline Clearance)"]
        PAGER["Async Streaming + LWC + O(1) Physics Pool + Auto Bend Stamps"]
        COOK1["FoliageCooker (KTDC FOLI v2 + INDX + Lint F005..F007)"]
    end

    subgraph Stage2 ["Stage 2 — Post-M36..M37B Merge & Coordinated w/ M44 (Waves 2–3)"]
        EXTRACT["SceneExtraction_Resources (Mesh/Mat Resolve + FoliageInstanceMeta SSBO)"]
        RENDER["Forward+ Indirect Foliage & VSM Shadow Passes (Fade/Dither/Tint)"]
        BENDCS["GPU Compute GrassBendMapUpdateCS + Global FoliageWindBend Sample"]
        IMP["GPU Octahedral Impostor Baker + FoliageImpostorPass"]
        NANITE["M44 Nanite 2.0 (PreserveArea CDAG & VisBufferSWRasterProgrammable)"]
    end

    ASSETS --> PAGER
    BRUSH --> ASSETS
    GRASS --> PAGER
    COOK1 --> PAGER
    PAGER -->|"Dirty Batch Upsert (SDK ServiceId=7)"| EXTRACT
    EXTRACT --> RENDER
    EXTRACT -.->|"Shares InstancedBatches & Meta"| NANITE
    PAGER -->|"Auto InteractionStamps"| BENDCS
    COOK1 --> IMP
    IMP --> RENDER
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.6`) & Explicit Non-Goals

### 4.1 Persistence v2 (`foliage-native-v2` & `KTDC FOLI` v2) and Layered Overrides (`M45-A0`)
- **`foliage-native-v2` & `.kitefoliagespecies`:** Scene payloads store all inline `SpeciesPalette` definitions and optional `.kitefoliagespecies` references losslessly alongside v1 backward compatibility. Moving procedural scatter parameters triggers dirty recomputation of procedural slots only.
- **`KTDC FOLI` v2 (`SPEC` + `OVRD` + `CELL`):** Adds structured species metadata (`SPEC`, 8 splat layer weights, noise clumping, slope/height/biome filters) and a persistent `OVRD` override chunk (hand-painted additions + pinned removals/felling flags) decoupled from replaceable procedural scatter instances.

### 4.2 Authoring Brushes, Foliage Studio UI & Single-Instance Gizmo (`M45-A1`)
- **Multi-Surface Per-Point Placement:** Paint, Erase, DensityScale (true target-density thinning & filling), ReSeed/Reapply, and Lasso brushes sample actual Terrain height/normal/holes/splat/M42-spline clearance or hit arbitrary Static Mesh surfaces per candidate point using an `O(1)` spatial grid and stroke-salted hashes.
- **Full Studio UI & Undo:** `FoliageEditor` exposes full Species Palette authoring (`.kitefoliagespecies` drag-drop, 8 splat sliders, slope/height/noise/canopy/collider/felling prefab), `Scatter Region`, explicit `Save .kitefoliage`, single-instance Select + 3D `Translate/Rotate/Scale` manipulation via `EditorViewportToolServiceId = 8`, `"foliage.editor.rebake_impostor"` execution, and coalesced Undo across all brushes and Inspector mutations.

### 4.3 Zero-Disk Procedural Grass Rings & High-Resolution Biome Scatter (`M45-B1`)
- **Zero-Disk Procedural Grass:** Species flagged `ProceduralGrass` (`IsProceduralOnly = true`) generate deterministic instances per concentric ring (`Ring 0..2`) directly on `enkiTS` workers around `WorldStreamingSourceComponent` / camera anchors by querying M43 `TerrainWorldGrid` (exact height, normal, holes, 8 splat weights, flowmap) and M42 `FoliageExclusionCorridorV1` (respecting 3D bridge clearance). Zero bytes are written to `.kitefoliage` or `KTDC FOLI`.
- **Biome & Canopy Competition:** Replaces the `17×17` (`4 m`) scatter grid with exact procedural queries + coherent simplex noise clumping and parent/canopy shade/radius suppression (large trees suppress shade-intolerant grass or spawn understory ferns cleanly).

### 4.4 True Async Streaming, LWC, `O(1)` Physics Pool & Active Felling/Bending (`M45-B2`)
- **Async Paging & Strict VFS Load:** `FoliageCellManager` streams `KTDC FOLI` v2 cells and `INDX` cooked packages asynchronously on `enkiTS` via `AssetIOServiceId = 11`, genuinely releasing `cell.Species` vectors on eviction (`<= 1,000` lines/TU across `Plugins/Foliage`) and gating GPU buffer updates on a dirty revision counter (`0` idle uploads). Supports `glm::dvec3` LWC cell origins (`M43`).
- **Physics Pool, Felling & Bending:** Uses a uniform spatial hash grid around active physics anchors, applies instance rotation quaternions to trunk capsules, auto-spawns `DynamicFellingPrefabPath` when felled, and auto-collects moving physics/character entities tagged as foliage benders into `InteractionStamps`.

### 4.5 Stage 2: GPU Instanced Rendering, `FoliageInstanceMeta`, Shaders & Compute Bend Map (`M45-C1`–`C2`, Post-`M36..M37B`)
- **Resolved `InstancedBatches` & Clean ABI:** `SceneExtraction_Resources` resolves `MeshPaths[0..3]`, `MaterialPath`, and impostor textures; dirty-tracked `GPUInstanceStream` keeps `GPUInstanceData::ClusterAndReserved` exclusively for Nanite while placing `ScaleToZeroStart`, `CullDistance`, `DitherTransitionWidth`, `GroundColorTintRGBA8`, and `PerInstanceRandom` inside a dedicated `FoliageInstanceMeta` SSBO (`t-slot` / bindless index).
- **Forward+ / VSM Integration & Compute Bend Map:** Renders `InstancedBatches` through `GPUFrustumLODCull` into Forward+ GBuffer/Opaque and M29 VSM shadow casters (`FoliageShadowPolicy`); includes `FoliageFadeCommon.hlsli` for Bayer dither cross-fade, Scale-to-Zero, and `GroundColorTint` shading; moves `PersistentGrassBendMap` scrolling/decay/stamping onto GPU `GrassBendMapUpdateCS.hlsl` bound in the global frame descriptor set so `FoliageWindBend` samples it automatically (`0` CPU texel pack allocations).

### 4.6 Stage 2: GPU Octahedral Impostor Baker, Viewer & Cooker Integration (`M45-D1`–`D2`)
- **Offscreen RHI Impostor Baker:** Evaluates each species mesh + PBR `MaterialGraph` across an `N×N` octahedral hemisphere grid (`Albedos + Cutout Alpha`, `World/View Normals + Depth`), exports mipmapped `.kitetex` atlases, binds into `FoliagePluginRuntime` `"foliage.editor.rebake_impostor"` and `FoliageCooker` + `AssetLinter` `F005`–`F007`, and draws distant canopies via `FoliageImpostorPass.hlsl` paired with dithered LOD transitions.

### Explicit Non-Goals
- **No Raw Engine/UI/Jolt/EnTT Leakage:** `Plugins/Foliage` stays 100% SDK-pure (`0` violations in `check_architecture.py`).
- **No Premature Render Touches Before `M36..M37B`:** Stage 2 checkpoints (`M45-C1`..`M45-D2`) must never modify `Engine/SceneRendering`, `Renderer`, `MaterialGraph*`, or `.hlsl` until `feat/m36-material-2.0` merges into `main`.
- **No Duplicate Nanite `PreserveArea` / Programmable SW Raster:** Owned by [**M44**](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/PLAN.md) atop M45's unified `InstancedBatches` and `FoliageInstanceMeta` ABI.
