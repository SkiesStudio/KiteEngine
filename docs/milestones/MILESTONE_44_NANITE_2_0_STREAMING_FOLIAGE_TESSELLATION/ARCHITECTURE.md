# Milestone 44 — Nanite 2.0: Live `VPAG` Streaming, Camera-Relative LWC, Nanite Landscape, Foliage & GPU Tessellation Architecture

- **Status:** **Completed & Verified** (`Phase 73.0`–`73.3` — `4` Release Waves / `8` Batches `M44-A0`..`M44-D2` / `16` Atomic Checkpoints `M44-A0.1`..`M44-D2.2`, covering `12` Canonical Requirements `C44-01`..`C44-12`). See [M44 Scorecard](../../reviews/M44_NANITE_2_0_SCORECARD.md) and [M44 Closure Report](../../reviews/M44_CLOSURE_REPORT.md).
- **Strict Sequencing Baseline (Post-`M36 -> M36B -> M37 -> M37B` + `M43`):** Executes **only after** `feat/m36-material-2.0` (`M36` `Cutout` MaterialGraph VisBuffer), **M36B** (Main-View Reversed-Z `InterlockedMax`, `KiteDepthCommon.hlsli`, `RenderFrameBlackboard`, VSM/Vulkan optimization), **M37** (Open-World Lighting/Atmosphere), **M37B** (`VisDeferredLighting` Tile Binning, live `RenderWorker`, core RHI/Renderer TU splits), and [**M43 Terrain 2.0 & Infinite World Partition**](../MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/ARCHITECTURE.md) (`TranslationD`, `TerrainWorldGrid`) are merged onto `main`, guaranteeing zero merge conflicts and zero rework on legacy Standard-Z or `FrameRecordState` code. Builds atop [M26 Nanite](../MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md), [M29 VSM](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md), [M35 Foliage](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md), [M42 Spline 2.0](../MILESTONE_42_SPLINE_SYSTEM_2_0/ARCHITECTURE.md), and optional [M38 Animation 2.0](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md). Zero mandatory dependency on deferred `M16 RT` (provides RT proxy cook seam only).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Source-Grounded Gap Audit (Nanite 1.0 `M26`/`M29` -> Nanite 2.0)

Milestone 26 established quantized `CDAG` v2 (`12 B` vertices), 4-way `ClusterBVH`, Multi-Pass `DispatchIndirect` BVH cull, 64-bit Compute SW Raster + Shared-Vertex Mesh Shader HW Raster (`R32_UINT` `packedVisID`), Two-Stage `VisMaterialEvaluate` + `VisDeferredLighting`, and `FixedSlotPagePool` (`128 KB` `VPAG` streaming), while M29 added toroidal `16K × 16K` VSMs and Compute Skeletal Nanite (`10.61M` source tris on D3D12 & Vulkan). However, direct source auditing exposes **6 production & UE5-parity gaps** preventing Nanite 1.0 from powering infinite open worlds and full scene geometry:

1. **Live Scene `VPAG` Streaming Is Unwired Outside Tests (`VirtualGeometryStreamer.cpp`, `BVHTraverseLevel.hlsl`, `VSMClusterCull.hlsl`):**
   - [`VirtualGeometryStreamer.cpp`](../../../Engine/SceneRendering/src/VirtualGeometryStreamer.cpp) and `FixedSlotPagePool` currently run only in `Tests/` (`Test_M26Streaming.cpp`, `Test_M26NaniteScorecard.cpp`, `Test_M29BMultiQueueAndConcurrency.cpp`)—never inside `RHISceneRenderer` or `VisibilityBufferScenePass`.
   - [`BVHTraverseLevel.hlsl`](../../../Engine/Resources/Shaders/BVHTraverseLevel.hlsl#L65-L68) reads exclusively from `g_GeometryArena` ([`UnifiedGeometryArena.hpp`](../../../Engine/SceneRendering/include/Kite/UnifiedGeometryArena.hpp#L24), uploading whole assets under a static `256 MB` budget) without binding `FixedSlotPagePool`, checking `GroupResidencyBits`, or calling [`KiteRecordPageRequest`](../../../Engine/Resources/Shaders/VirtualGeometryStreamingCommon.hlsli#L65), while [`VSMClusterCull.hlsl`](../../../Engine/Resources/Shaders/VSMClusterCull.hlsl#L568-L572) only sets a single bit `g_VSMVPAGPageRequests[0] |= 1u`.
   - *Resolution:* Wire `VirtualGeometryStreamer` + `FixedSlotPagePool` (`256 MB–1 GB` budget) live into `RHISceneRenderer`, `VisibilityBufferScenePass`, `BVHTraverseLevel.hlsl`, and `VSMClusterCull.hlsl` with genuine GPU `(AssetRuntimeID, PageIndex, Priority)` feedback and ancestor residency fallback.

2. **Hardcoded Scene Ceilings, Missing SW Early-Z & Oversized `StaticClusterDAGBuilder.cpp` (`VisibilityBufferScenePass.cpp`, `VisBufferSWRaster.hlsl`):**
   - [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L32-L77) caps live scenes at `MaxInstances = 8192u` and `MaxOutputClusters = 32768u`; [`GPUInstanceData.hpp`](../../../Engine/Renderer/include/Kite/GPUInstanceData.hpp#L32) caps `kMaxActiveWPOPassSlots = 4u`; [`VisBufferSWRaster.hlsl`](../../../Engine/Resources/Shaders/VisBufferSWRaster.hlsl#L362-L470) lacks early-Z pre-checks ahead of `InterlockedMax` (`M36B` Reversed-Z); and [`StaticClusterDAGBuilder.cpp`](../../../Engine/Asset/src/StaticClusterDAGBuilder.cpp) spans `3,071` lines.
   - *Resolution:* Raise defaults to `>= 65,536` instances / `>= 524,288` clusters / `16` WPO material slots, add wave-compacted early-Z in `VisBufferSWRaster.hlsl`, and decompose `StaticClusterDAGBuilder.cpp` to `<= 1,000` lines/TU.

3. **No Camera-Relative / Translated-World GPU Rendering (`GPUInstanceData.hpp`, `SceneExtraction.cpp`):**
   - [`GPUInstanceData.hpp`](../../../Engine/Renderer/include/Kite/GPUInstanceData.hpp#L38-L51) uploads raw `float32` world transforms and bounding spheres (`WorldCol0..3`, `WorldBoundsSphere`). Past `±8–16 km` from origin, even double-precision physics (`M29D`) and LWC `TranslationD` (`M43`) suffer severe GPU vertex snapping and shadow shimmer.
   - *Resolution:* Subtract `glm::dvec3 ViewOriginD` on CPU during `SceneExtraction` (and propagate `PrevViewOriginD` motion delta) so byte-locked `256 B` `GPUInstanceData` stays unchanged while achieving `<= 0.5 mm` accuracy at `±100 km` paired with **M36B Reversed-Z** (`>= 50 km` view range).

4. **Terrain Runs Outside Nanite & Blocks `TerrainSplatBlend` from VisBuffer (`SceneExtraction_Entities.cpp`, `MaterialGraphHLSL.cpp`):**
   - [`SceneExtraction_Entities.cpp`](../../../Engine/SceneRendering/src/SceneExtraction_Entities.cpp#L184-L209) builds M43 `Plugins/Terrain` `ProceduralMesh` chunks as plain `RHIMesh` LODs, while [`MaterialGraphHLSL.cpp`](../../../Engine/Asset/src/MaterialGraphHLSL.cpp#L141-L144) rejects `TerrainSplatBlend` from VisBuffer (`MG_BINDLESS_TEXTURE2DARRAY`).
   - *Resolution:* Bridge M43 `TerrainWorldGrid` into M26 `FixedSlotPagePool` + `VisibilityBufferScenePass` + M29 VSM via `SDK::ProceduralGeometryServiceId = 7` `RegisterVirtualGeometryTile` (border-locked tile `CDAG` v2 / `VPAG` with dual-mode Edit Patch-LOD <-> async `enkiTS` `CDAG` swap) and introduce `space9` **`VirtualSplatPagePool`** + PBR 2.0 **`TerrainVirtualSplatBlend`** (per-layer tiling/ORM + RNM Triplanar Albedo/Normal/ORM inside `VisMaterialGraphEvaluate_<LayoutHash>`).

5. **Foliage, Spline Meshes & Skeletal Variants Missing Full Nanite Parity (`GPUIndirectCuller.cpp`, `SplineMeshDeformer`):**
   - M35 `world.InstancedBatches` (`Plugins/Foliage`, M42 `SplineScatter`) render via `GPUIndirectCuller` / Forward+ rather than Nanite VisBuffer; `StaticClusterDAGBuilder` lacks foliage **`PreserveArea`** simplification (causing distant canopies to thin/bald); `VisBufferSWRaster.hlsl` only supports opaque built-ins so dense sub-pixel foliage leaves suffer `2×2` pixel-quad overshading on HW raster; and M42 `SplineMeshDeformer` + Skeletal Cutout/WPO/M38 Morphs remain Forward-only.
   - *Resolution:* Add `PreserveArea` simplification, route `InstancedBatches` into `VisibilityBufferScenePass` + M29 VSM, add **Programmable Cutout/WPO 64-bit Compute SW Raster (`VisBufferSWRasterProgrammable.hlsl`)**, and add GPU spline-deformed cluster evaluation + Skeletal Cutout/WPO/Morph VisBuffer parity.

6. **No Adaptive GPU Nanite Tessellation / Displacement or RT Proxy Seam:**
   - KiteEngine lacks UE 5.3+ micro-polygon **Adaptive GPU Tessellation & Displacement** and cooked coarse RT fallback BLAS proxies.
   - *Resolution:* Add `Displacement` MaterialGraph pins + compute **Adaptive Cluster Dicing (`VisBufferTessellateDice.hlsl`)** feeding sub-pixel displaced micro-triangles directly into the 64-bit SW rasterizer (zero giant tessellation VRAM buffers), plus RT proxy metadata for future M16 RT.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json` v3.0.0)

All Milestone 44 work strictly honors [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` boundary violations; every new/split TU `<= 1,000` lines):

| Layer | Module(s) | Owns in M44 | Must Exclude |
|---|---|---|---|
| **Level 0/1** | `Core`, `RHI` | `MemoryTelemetryRegistry` gauges (`VirtualSplatPool`, `TessellationDiceQueue`); `RHIBindlessRegistry` `VirtualSplatPagePool` atlas/indirection slots within `space9` (`<= 64` DWORDs / `<= 7` descriptor sets). | `Scene`, `SceneRendering`, `Plugins/*` |
| **Level 2** | `Asset` (`<= 1,000`L splits), `Renderer`, `MaterialGraphCompiler`, `PluginSDK` | **`Asset`:** Split `StaticClusterDAGBuilder.cpp` (`<= 1,000`L/TU) + **`PreserveArea`** foliage decimation; **`TerrainVirtualSplatBlend`** PBR 2.0 node + **`Displacement`** MaterialGraph output pins & WPO/Displacement AABB bounds validation; lift `MG_BINDLESS_TEXTURE2DARRAY` restriction for virtual splat graphs. **`Renderer`:** `u_ViewOriginTile`/`u_ViewOriginFrac` constants (`space0`), `NaniteVisualizeMode::{TessellationPatches, VirtualSplatPages, StreamingResidency}`. **`MaterialGraphCompiler`:** Compute `VisMaterialGraphEvaluate_<LayoutHash>` w/ `TerrainVirtualSplatBlend`, `Cutout`, and `Displacement` SW kernels. **`PluginSDK`:** `StructSize`-tiered `ProceduralGeometryServiceId = 7` `RegisterVirtualGeometryTile`, `UpdateVirtualSplatPage`, `UnregisterVirtualGeometryTile` (SHA-256 sync). | `Scene`, `RHIDevice::Init` in `Cooker`/`MaterialGraphCompiler`, `imgui.h`/`Jolt/`/`entt/` in `PluginSDK` |
| **Level 4** | `SceneRendering`, `EngineBundle`, `Plugins/Terrain`, `Plugins/Foliage`, `Plugins/Spline` | **`SceneRendering`:** Wire `VirtualGeometryStreamer` (`FixedSlotPagePool` + `PageRequest` ring) live into `RHISceneRenderer`, `VisibilityBufferScenePass`, `BVHTraverseLevel.hlsl`, `VSMClusterCull.hlsl`; lift limits (`>= 65K` instances, `>= 524K` clusters, `16` WPO slots); Camera-Relative `RenderWorld` extraction (`WorldPosD - ViewOriginD`); `ProceduralVirtualGeometryRegistry` (Nanite Landscape dual-mode Patch-LOD <-> `CDAG` swap); `space9` `VirtualSplatPagePool`; Foliage `InstancedBatches` VisBuffer + `VisBufferSWRasterProgrammable.hlsl`; GPU Spline-deform & Skeletal Cutout/WPO/Morph VisBuffer; `VisBufferTessellateDice.hlsl` adaptive displacement; `NaniteVisualizePass` + `ProfilerPanel` telemetry. **`Plugins/Terrain`:** Submit settled `TerrainWorldGrid` tile `CDAG`/`VPAG` & virtual splat pages via `ServiceId = 7`. **`Plugins/Foliage` / `Plugins/Spline`:** Enable `PreserveArea` / Nanite VisBuffer flags & GPU spline cluster mode. | `imgui.h`, `Jolt/`, `entt/` |
| **Level 5** | `PluginServices`, `Cooker`, `Runtime`, `Editor`, `Tests` | **`PluginServices`:** `ProceduralGeometryService` Virtual Tile & Splat relays. **`Cooker`:** Tile Nanite `CDAG`/`VPAG` (`derived/nanite/terrain_*.kitebin`), `PreserveArea` foliage `VPAG`, coarse RT proxy metadata, `AssetLinter` `G007`–`G010`. **`Runtime`:** Strict VFS `VPAG` streaming for Scene + Landscape + Foliage. | `RHIDevice::Init` in `Cooker` |

---

## 3. End-to-End Nanite 2.0 Architecture & Pipeline Diagram

```mermaid
flowchart TD
    LWC["M43 LWC TranslationD + M43 TerrainWorldGrid + M35 Foliage + M42 Splines"]
    CAM["Camera-Relative Extraction (WorldPosD - ViewOriginD -> GPUInstanceData 256B)"]
    STR["Live VirtualGeometryStreamer (FixedSlotPagePool + PageTable + PageRequests)"]
    CULL["BVHTraverseLevel & VSMClusterCull (65K+ Inst, 524K+ Clusters, VPAG Residency Check)"]
    DICE["VisBufferTessellateDice (Near-Camera Adaptive Micro-Displacement)"]
    SWO["VisBufferSWRaster (Reversed-Z Early-Z InterlockedMax)"]
    SWP["VisBufferSWRasterProgrammable (Cutout / Foliage WPO / Diced Displaced Micro-Tris)"]
    HWR["VisBufferMeshShader / Programmable MS (Shared-Vert -> R32_UINT packedVisID)"]
    VSP["VirtualSplatPagePool (space9 LRU Atlas + TerrainVirtualSplatBlend)"]
    RES["M37B Tile-Binned VisMaterialEvaluate + VisDeferredLighting + M29 VSM"]

    LWC --> CAM --> CULL
    STR <-->|"VPAG Demand Feedback"| CULL
    LWC -->|"Tile CDAG/VPAG"| STR
    LWC -->|"Virtual Splat Pages"| VSP
    CULL -->|"Sub-Pixel Opaque"| SWO
    CULL -->|"Near Displaced Cluster"| DICE --> SWP
    CULL -->|"Sub-Pixel Cutout/Foliage/WPO"| SWP
    CULL -->|"Large / HW Clusters"| HWR
    SWO --> RES
    SWP --> RES
    HWR --> RES
    VSP --> RES
```

---

## 4. Subsystem Technical Contracts (`4.1`–`4.6`)

### 4.1 Live Scene `VPAG` Streaming, Capacity Scaling & Reversed-Z SW Early-Z (`M44-A0`)
- **`VirtualGeometryStreamer` Live Integration:** `RHISceneRenderer` owns `VirtualGeometryStreamer` (`256 MB–1 GB` `FixedSlotPagePool`), uploading `Root` pages on asset registration, checking `GroupResidencyBits` in `BVHTraverseLevel.hlsl` & `VSMClusterCull.hlsl`, emitting deduplicated `(AssetRuntimeID, PageIndex, Priority)` entries into `KiteRecordPageRequest`, falling back cleanly to resident ancestors (`0` frame holes), and streaming requested LZ4 `VPAG` pages on `enkiTS` + `AsyncCopyQueue` (`M29B` DMA).
- **Ceilings & Reversed-Z SW Raster:** Raises live budgets to `>= 65,536` instances, `>= 524,288` active clusters, and `16` WPO material slots; adds wave-compacted early-Z depth pre-checks before `InterlockedMax` inside `M36B`'s Reversed-Z `VisBufferSWRaster.hlsl`.

### 4.2 Camera-Relative / Translated-World Rendering (`M44-A1`)
- All world coordinates subtract `glm::dvec3 ViewOriginD` on CPU before populating `GPUInstanceData::WorldCol0..3` (`PrevWorldCol0..3` shifted with `PrevViewOriginD - ViewOriginD` compensation so temporal TAA/Motion Vectors stay exact during world-origin updates). `space0` binds `u_ViewOriginTile` and `u_ViewOriginFrac` within existing 64-DWORD root limits, yielding **`<= 0.5 mm` precision across `±100 km`** paired with M36B Reversed-Z.

### 4.3 Nanite Landscape & `VirtualSplatPagePool` (`M44-B1`–`B2`)
- **Procedural Tile Bridge (`ProceduralGeometryServiceId = 7`):** `TerrainWorldGrid` submits border-locked quantized `CDAG` v2 / `VPAG` terrain tiles (`QuantizeStepShift` locked across chunk/tile borders for zero cracks and zero skirt dependency) into `ProceduralVirtualGeometryRegistry` -> `FixedSlotPagePool` + `VisibilityBufferScenePass` + M29 VSM. Active sculpted chunks swap seamlessly to fast Patch-LOD preview during strokes and re-bake `CDAG` v2 asynchronously on `enkiTS` upon release.
- **`VirtualSplatPagePool` & `TerrainVirtualSplatBlend`:** Replaces the `2,048`-slice `Texture2DArray` cap with an LRU-cached `space9` 2D Splat Page Atlas + GPU indirection buffer (`>= 4,096` logical tiles supported). Compiles `TerrainVirtualSplatBlend` inside `VisMaterialGraphEvaluate_<LayoutHash>` with per-layer `TilingScale`, `RoughnessScale`, `MetallicScale`, `GroundAlbedoRGB`, RNM Triplanar + far macro-variation across **Albedo, Normal, and ORM**, and Forward+ fallback parity.

### 4.4 Nanite Foliage, Programmable SW Raster, Spline & Skeletal Parity (`M44-C1`–`C2`)
- **`PreserveArea` Foliage Decimation:** `StaticClusterDAGBuilder` preserves projected leaf surface area across hierarchy coarsening so distant forests stay lush.
- **Instanced VisBuffer & Programmable SW Raster (`VisBufferSWRasterProgrammable.hlsl`):** M35 `world.InstancedBatches` and M42 `SplineScatter` evaluate `FoliageWindBend` WPO + `Cutout` alpha tests directly inside both HW Mesh Shaders and a dedicated programmable 64-bit Compute SW Rasterizer for micro-leaf clusters (`>= 2×` speedup on dense forests by avoiding `2×2` HW quad overshading).
- **Spline & Skeletal Extensions:** Optional GPU spline-curve cluster evaluation for `SplineMeshDeformer` meshes and `Cutout` / `WPO` / M38 Morph Target support inside M29 `ComputeDeformedArenaVisBuffer`.

### 4.5 Adaptive GPU Nanite Tessellation & Displacement + RT Seam (`M44-D1`)
- **`VisBufferTessellateDice.hlsl`:** MaterialGraphs driving the `Displacement` output pin (`DisplacementMagnitude`, `DisplacementCenter`, inflating local/BVH AABBs) route near-camera clusters into an adaptive GPU dicing queue that evaluates shared-edge barycentric splits + `Displacement` (`SampleLevel(..., 0)`) on the fly and rasterizes micro-triangles straight into Reversed-Z `VisBuffer64` (`0` giant intermediate vertex buffers in VRAM).
- **Visualizers & RT Seam:** Adds `NaniteVisualizeMode::{TessellationPatches, VirtualSplatPages, StreamingResidency}` overlays, `ProfilerPanel` telemetry, `AssetLinter` `G007`–`G010`, and coarse fallback RT proxy BLAS metadata for future M16 RT.

### 4.6 Explicit Non-Goals (Out of Scope for M44)
- Hardware Ray Tracing BVH/BLAS traversal & Path Tracing execution (owned by deferred `M16 RT`; M44 cooks fallback proxy metadata only).
- Volumetric 3D SDF/voxel terrain or Transparent/Glass refraction inside opaque Visibility Buffer.
- Running M44 prior to `M36 -> M36B -> M37 -> M37B` merging onto `main`.
