# Milestone 49 — GPU Heightfield Terrain, Staging Ring & Real-Time Deformation Architecture

- **Status:** **Completed & Verified (`59a65236`..`HEAD`)** (`Phase 78.0`–`78.3` — `4` Release Waves / `8` Batches `M49-A0`..`M49-D2` / `16` Atomic Checkpoints `M49-A0.1`..`M49-D2.2`, covering `12` Canonical Requirements `C49-01`..`C49-12`); see [`M49_CLOSURE_REPORT.md`](../../reviews/M49_CLOSURE_REPORT.md).
- **Baseline:** Additive, non-breaking extension atop KiteEngine's completed stack: [**M43 Terrain 2.0 & LWC**](../MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/ARCHITECTURE.md), [**M44 Nanite 2.0 & GPU Tessellation (`VisBuffer64`)**](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/ARCHITECTURE.md), [**M45 Foliage 2.0 (`GrassBendMap`)**](../MILESTONE_45_FOLIAGE_2_0/ARCHITECTURE.md), [**M47 Hardware Ray Tracing (`RTPR`/TLAS)**](../MILESTONE_47_HARDWARE_RAY_TRACING/ARCHITECTURE.md), and [**M48 Physical Water (`WaterClipmap` / `AsyncCompute` SWE)**](../MILESTONE_48_PHYSICAL_WATER_SYSTEM/ARCHITECTURE.md).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Architectural Motivation & Non-Breaking Strategy

Today's [`Plugins/Terrain`](../../../Plugins/Terrain/Runtime/include/KiteTerrain/NativeTerrain.hpp) already implements chunked DirtyFlags (`0x7` Render / `0x38` Physics), delayed mouse-up Jolt synchronization via `UpdateStaticHeightFieldRegion`, and `Async` streaming (`enkiTS` `SubmitJob`). However, for **multi-tens-of-kilometers (`32 km+`) open worlds** and **120 FPS real-time gameplay terrain deformation** (artillery craters, tracked-vehicle mud ruts), the current CPU mesh path (`ProceduralVertexPOD` `64 B/vertex` + 4 CPU LODs + `ClusterDAG` rebuild + `memcpy` across C-ABI) incurs high memory overhead per sample and CPU rebuild stalls during rapid continuous deformation.

### Preserved Guarantees (Zero Regression)
1. **Strict Dual-Track Opt-In (`TerrainRenderMode`):** Existing `MeshLODOrNanite` terrains (small/medium maps, overhangs, hole cutouts, cooked `VPAG` `.kitebin` assets) stay **100% untouched** by default. Only terrains opting into `GPUHeightfieldClipmap` activate the M49 clipmap + deform pipeline.
2. **DLL Lifetime & Hot-Reload Safety Preserved:** Rather than letting Engine hold raw pointers into Plugin DLL heap vectors, M49 introduces an **Engine-owned DMA Staging Ring** (`AcquireTextureStagingSlice` / `CommitTextureStagingSlice`) and `RuntimeServices::SubmitParallelFor` (`enkiTS`). Plugins write once directly into Engine-managed staging memory — achieving zero intermediate `memcpy` while maintaining full unload/thread safety.
3. **Unified `VisBuffer64` + `VSM` Pipeline:** `TerrainHeightfieldPass` outputs standard `VisBuffer64` packed keys, Reversed-Z Depth, and Motion Vectors (`Velocity`), so `VisDeferredLighting`, `VirtualSplatPagePool`, `GTAO`, `VolumetricFog`, `VSM`, `WaterCausticsPass`, and `PostProcessPass` work without duplicating shading or lighting code.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json` v3.0.0)

| Layer | Module(s) | Owns in M49 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData`, `PluginSDK` | `MemoryDomain::TerrainClipmap` & `TerrainDeformGrid` in [`MemoryTelemetry.hpp`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp); `RuntimeServices::SubmitParallelFor`; `ProceduralGeometryService` `AcquireTextureStagingSlice` / `CommitTextureStagingSlice` & `SetTerrainClipmap` / `PushTerrainDeformStamps` (`TerrainClipmapDescPOD`, `TerrainDeformStampPOD`); `SceneExtension` extraction (`ExtractTerrainClipmaps`, `ExtractTerrainDeformStamps`). | `RHI`, `SceneRendering`, `<imgui.h>`, `<Jolt/>`, `<entt/>` |
| **Level 1** | `Physics`, `RHI` | Batched & budgeted async `JPH::HeightFieldShape::Clone()` + `SetHeights()` sub-rect patching atop [`PhysicsStaticWorldShapes.cpp`](../../../Engine/Physics/src/PhysicsStaticWorldShapes.cpp#L184); RHI DMA staging ring slice allocation helper. | `Scene`, `Plugins/*`, `<imgui.h>` |
| **Level 2** | `Renderer`, `Asset` | `RenderTerrainClipmap`, `RenderTerrainDeformStamp`, `BlackboardTerrainClipmap`, `TerrainRenderMode`, `TerrainQualityTier`, and `TerrainDebugViewMode` in [`RenderWorld.hpp`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp) & [`SceneRenderSettings.hpp`](../../../Engine/Renderer/include/Kite/SceneRenderSettings.hpp). | `Scene`, `SceneRendering`, `<imgui.h>`, `Plugins/*` |
| **Level 4 (Plugins)** | `Plugins/Terrain`, *(optional hooks in `Plugins/Water`, `Plugins/Foliage`, `Plugins/Vehicle`)* | `TerrainHeightfieldAtlas` (`R16_UNORM`/`R32_FLOAT` tile streaming via `StagingRing` + `ParallelFor`); debug line build dirty-gate fix; vehicle/explosion `TerrainDeformStamp` emitters; budgeted physics dirty-rect dispatcher (`<= 1,000`L/TU). | Private `Engine/*` headers, `RHI`, `SceneRendering`, `<imgui.h>`, `<Jolt/>` |
| **Level 4 (Render)** | `Engine/SceneRendering`, `Engine/Resources/Shaders` | `TerrainClipmapFeature` (`IRenderFeature`): `TerrainDeformationPass` (`AsyncCompute` rolling `RG16_FLOAT` crater/wheel-rut stamps + toroidal scroll), `TerrainHeightfieldPass` (LWC `ViewOriginD` clipmap grid + `VisBuffer64` + `MotionVectors`), `TerrainShadowPass` (`VSM` dirty-rect invalidation), `TerrainDebugView` (`<= 64` DWORDs, `<= 1,000`L/TU). | `<imgui.h>`, `Editor`, private `Plugins/Terrain` internals |
| **Level 5** | `PluginServices`, `Cooker`, `Editor`, `Tests` | `SubmitParallelFor` (`enkiTS`), `StagingRing` lease management, `TerrainCooker` height-page `KTDC` `TERR` v3 encoding, `ShaderPrewarmer::AuditM49TerrainShaders`, `AssetLinter` `T005`–`T008`, `TerrainEditor` mode/quality/brush controls, `KiteM49*Tests`. | `Cooker` excludes `Scene`, `SceneRendering`, `Editor` |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph AuthoringAndGameplay ["Plugins/Terrain + Gameplay / Vehicle / Explosions (CPU, LWC)"]
        TILE_IO["Heightmap Page IO (R16_UNORM / R32_FLOAT, 2-4 B/sample)"]
        STAGING["Engine Staging Ring (AcquireSlice -> ParallelFor enkiTS -> CommitSlice)"]
        STAMPS["TerrainDeformStampPOD (Crater / WheelTrack / MudSink)"]
        PHYS_PATCH["Budgeted Async Jolt Patcher (UpdateStaticHeightFieldRegion)"]
    end

    subgraph Extraction ["SceneExtension -> RenderWorld (ViewOriginD LWC Rebase)"]
        EXT_TC["RenderTerrainClipmap + RenderTerrainDeformStamp[]"]
    end

    subgraph GPU_Async ["AsyncComputeQueue (TerrainDeformationPass)"]
        DEF["TerrainDeformCS (Rolling 1024x1024 RG16_FLOAT: R=DeltaHeight, G=Mud/Scorch)"]
    end

    subgraph GPU_Graphics ["Graphics Queue (TerrainClipmapFeature -> Shared VisBuffer Pipeline)"]
        CLIP["1. Shared LWC Clipmap Rings + Adaptive Tessellation (VisBuffer64 + Reversed-Z Depth + Velocity)"]
        VSM["2. VSM Dirty Rect Shadow Pass (Craters & Ruts Cast Shadows)"]
        DEFER["3. VisDeferredLighting (VirtualSplatPagePool + Wetness/Mud/Scorch + GTAO + Fog + Water/Caustics)"]
    end

    TILE_IO --> STAGING --> EXT_TC
    STAMPS --> EXT_TC
    STAMPS -->|Deep craters > threshold| PHYS_PATCH
    EXT_TC --> DEF
    DEF --> CLIP
    STAGING -.->|HeightmapAtlas SRV| CLIP
    CLIP --> DEFER
    DEF --> VSM
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.5`)

### 4.1 Staging Ring & `enkiTS` `ParallelFor` Contract (`M49-A0`, `C49-02`)
- **Zero-Extra-Copy Upload Path:** `ProceduralGeometryService::AcquireTextureStagingSlice(sceneId, texId, layer, x, y, w, h, &outSlice)` returns an Engine-owned mapped pointer (`DataPtr`, `RowPitchBytes`, `SliceHandle`) backed by an RHI upload/staging ring.
- **Hot-Reload & Shutdown Safety:** Every `SliceHandle` holds a host `CodeLease` and an expiration fence. If a plugin unloads before calling `CommitTextureStagingSlice`, the host cleanly abandons the upload without dangling raw pointers.
- **Worker `ParallelFor`:** `RuntimeServices::SubmitParallelFor` fans work ranges `(startIdx, endIdx)` over Engine's `enkiTS` scheduler without spawning plugin-private thread pools (`std::thread`).

### 4.2 Compact Heightmap Clipmap & `VisBuffer64` Synthesis (`M49-B1`, `C49-04`..`C49-06`)
- **Memory Footprint Target (`32 km × 32 km`):** Store terrain heights as `R16_UNORM` (`2 B/sample`) or `R32_FLOAT` (`4 B/sample`) paged tiles instead of `64 B/vertex` `ProceduralVertexPOD` + triangle index buffers + `ClusterDAG` copies.
- **Shared Clipmap Geometry:** One static concentric LWC ring mesh grid (snapped to ring texel quanta around `ViewOriginD`, matching `WaterClipmapBuilder`) evaluates `H = BaseHeight + DeformDelta` in vertex/compute-tessellation stages, calculates central-difference normals + tangent frame on GPU, and writes `VisBuffer64` keys + Reversed-Z depth + dual-time motion vectors (`Velocity`).
- **Hole & Material Parity:** Supports optional `R8_UNORM` hole bitmask sampling (`clip` / early reject) alongside `VirtualSplatPagePool` (`SplatWeightArray0`/`1`), `MF_WetnessPuddle`, VSM shadow dirty-rect invalidation, and coarse near-field M47 `RayQuery` proxy updates.

### 4.3 `AsyncCompute` Real-Time Deformation (`M49-C1`, `C49-07`..`C49-08`)
- **Toroidal Rolling `RG16_FLOAT` Deform Grid (`1024×1024`, configurable `128 m`–`256 m` span):**
  - Channel `R`: signed vertical height displacement `Δy` (negative crater basin, positive displaced crater rim / extruded mud berm).
  - Channel `G`: surface disturbance factor (`0..1`) modulating wetness, roughness reduction, mud/scorch albedo darkening, and optional foliage crushing (`FoliageBendStamp` / grass exclusion).
- **Zero-Rebuild 120 FPS Cost:** Gameplay emitters (`Explosions`, `Vehicles`) only push small POD `TerrainDeformStampPOD` arrays (`~48–64 B` per stamp). `TerrainDeformCS.hlsl` executes on `AsyncComputeQueue` overlapped with early frame passes (`0` CPU mesh rebuilding).

### 4.4 Budgeted Async Jolt `HeightFieldShape` Patching (`M49-C2`, `C49-09`)
- **Two-Tier Collision Rule:**
  - Shallow cosmetic deformation (`|DepthDelta| < CollisionDeformThreshold`, e.g., tire tracks `< 0.15 m`) remains GPU-only (vehicles query tire sink via `TerrainDeformSample` offset if desired).
  - Gameplay-significant craters (`|DepthDelta| >= CollisionDeformThreshold`) enqueue bounded dirty sub-rectangles into `PhysicsStaticWorldShapes`.
- **Budget & Async Swap:** A per-step patch budget (`MaxPhysicsPatchesPerStep`) caps synchronized `JPH::HeightFieldShape::Clone()` + `SetHeights()` time; optional worker offload builds the cloned `HeightFieldShape` on `enkiTS` prior to atomic `BodyInterface::SetShape()` swap.

### 4.5 Governance Ceilings (`M49-D1`–`D2`, `C49-10`–`C49-12`)
- **File & Shader Caps:** Every `.cpp` TU strictly `<= 1,000` lines; every D3D12 Root Signature `<= 64` DWORDs; full DXIL + Vulkan 1.3 SPIR-V parity (`PSNR >= 45 dB`); `0` `[NRI Error]`; `0` `check_architecture.py` violations; `< 10 ms` GPU frame budget & `0 B` VRAM leak over `1,000` frames at `1080p`/`1440p` with active 120 FPS craters and vehicle mud tracks.
