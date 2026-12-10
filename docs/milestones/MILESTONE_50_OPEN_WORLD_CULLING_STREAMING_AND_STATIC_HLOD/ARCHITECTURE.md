# Milestone 50 — Open-World 5-Tier Culling, Live World Partition Streaming & Static Mesh HLOD Architecture

- **Status:** **Proposed** (`Phase 79.0`–`79.3` — `4` Release Waves / `8` Batches `M50-A0`..`M50-D2` / `16` Atomic Checkpoints `M50-A0.1`..`M50-D2.2`, covering `12` Canonical Requirements `C50-01`..`C50-12`).
- **Baseline:** Additive, non-breaking completion of KiteEngine's 5-tier open-world culling & streaming stack atop [**M22 Simulation Scale (`SceneSpatialGrid`)**](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md), [**M25 Property Reflection**](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md), [**M26/M44 Nanite 2.0 (`VisBuffer64`, `ClusterDAGCutSelect`, LWC `ViewOriginD`)**](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/ARCHITECTURE.md), [**M29 VSM**](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md), [**M43 Terrain 2.0 & `WorldPartitionSystem`**](../MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/ARCHITECTURE.md), [**M45 Foliage 2.0 (`GPUFoliageInstanceMeta`, Impostors)**](../MILESTONE_45_FOLIAGE_2_0/ARCHITECTURE.md), and [**M49 GPU Terrain Clipmap**](../MILESTONE_49_GPU_TERRAIN_CLIPMAP_AND_DEFORM/ARCHITECTURE.md).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Architectural Motivation & Closing the 3 Open-World Gaps

Modern AAA open-world engines (Unreal Engine 5 World Partition + HLOD + Nanite, Frostbite, Horizon Decima) render million-object worlds at 60–120 FPS by filtering geometry through **five sequential culling funnels** so that high-granularity virtual geometry (`ClusterDAG` / Nanite) only executes on the tiny fraction of objects that truly matter on screen:

1. **Tier 1 — World Partition / Spatial Cell Streaming (CPU/RAM):** Faraway entities outside the streaming ring are never resident in Scene ECS RAM.
2. **Tier 2 — Hierarchical LOD (HLOD) & Impostors:** Distant clusters of buildings, props, terrain, and foliage collapse into a single merged proxy mesh or octahedral impostor.
3. **Tier 3 — GPU Instancing + Distance Cull (Foliage / Scatter):** Millions of repeated props live in GPU instance buffers rather than individual ECS entities.
4. **Tier 4 — Instance-Level Frustum + Hi-Z Occlusion + `MinScreenSize` Pre-Cull:** Standalone static meshes are rejected by bounding-sphere/AABB frustum, Hi-Z occlusion, `MaxDrawDistance`, and projected screen-size (`< 1–2 px`) **before** entering Nanite DAG selection.
5. **Tier 5 — Nanite `ClusterDAG` (`CSSelectCut`) + Per-Cluster Hi-Z:** Only surviving on-screen instances select continuous screen-space error cuts down to their root cluster (`<= 126` tris).

### Audited State of KiteEngine Before M50
KiteEngine already ships **Tier 3** (`Plugins/Foliage` + `GPUFoliageInstanceMeta` + `FoliageImpostorPass` + `SplineScatter`), **Tier 5** (`ClusterDAGCutSelect.hlsl` + `BVHTraverseLevel.hlsl` + `VPAG` streaming + `VisBuffer64`), and Terrain/Foliage subsets of Tier 2 (`TerrainHLOD`, `FoliageImpostorBaker`), plus an offline/test-level `WorldPartitionSystem` skeleton from M43. However, three concrete gaps remain for million-object static-mesh open worlds:

| Gap | Current State in Codebase | M50 Architectural Resolution |
|---|---|---|
| **Gap A — Standalone Static Mesh Distance / `MinScreenSize` Pre-Cull & Broadphase Extraction** | [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp) linearly iterates all `MeshInstance3D` entities; [`SceneDrawListBuilder.cpp`](../../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder.cpp) frustum-culls without distance/screen-size thresholds; [`GPUFrustumLODCull.hlsl`](../../../Engine/Resources/Shaders/GPUFrustumLODCull.hlsl) only applies `CullDistance` to `INSTANCED_FOLIAGE`; [`ClusterDAGCutSelect.hlsl`](../../../Engine/Resources/Shaders/ClusterDAGCutSelect.hlsl) runs at least 1 workgroup & emits up to a `126`-tri root cluster for every frustum-visible distant object even when `< 1 px` on screen. | Add `MaxDrawDistance` & `MinScreenSizePx` to `MeshInstance3D`, optional `SceneSpatialGrid::QueryFrustum` broadphase in `SceneExtraction`, CPU pre-cull in `SceneDrawListBuilder`, and a compact `16 B` `GPUInstanceCullMeta` buffer driving unified GPU Frustum + Two-Phase Hi-Z + Distance + `MinScreenSizePx` instance rejection **before** `CSSelectCut` & `VSMClusterCull` — keeping `GPUInstanceData` byte-locked at `256 B`. |
| **Gap B — Live `WorldPartitionSystem` Entity Spawning & Editor/Runtime Wiring** | [`WorldPartitionSystem::ActivateCompletedJob`](../../../Engine/Scene/src/WorldPartitionSystem.cpp) caches `slot.Payload` without deserializing `SceneDeltaText` into live `Scene` entities or populating `slot.SpawnedEntityUUIDs`, and `WorldPartitionSystem` is not yet instantiated or ticked inside `Scene`, `KiteRuntime`, or `KiteEditor`. | Implement deterministic time-sliced `SceneDeltaText` entity spawning & subsystem mounting (Physics/Audio/Navigation/`SceneSpatialGrid`), wire `WorldPartitionSystem` into `Scene`, `RuntimeLayer`, `EditorSession`, and `PlayModeController`, and add automatic spatial cell partitioning to `ProjectCooker` (`KTDC WPAR` v2 in `KTPK` v2). |
| **Gap C — Static Mesh HLOD Baking & Cell <-> Proxy Swap** | Only Terrain superchunks (`TerrainHLOD`) and Foliage species (`FoliageImpostorBaker`) have distant proxies; standalone architecture/props lack merged HLOD proxies. | Add `StaticMeshHLODBaker` in `Engine/Cooker` (`meshoptimizer` mesh merge + proxy material/atlas -> `KTDC HLOD` `.kitehlod`), runtime `HLODProxyComponent`, and atomic zero-Z-fighting Cell <-> HLOD handoff inside `WorldPartitionSystem`. |

### Preserved Guarantees (Zero Regression)
1. **100% Opt-In & Backward Compatible:** Existing small/medium scenes with `WorldPartitionConfig::Enabled == false` and default `MaxDrawDistance = 0.0f` / `MinScreenSizePx = 0.0f` render identically with zero migration required.
2. **Byte-Locked `256 B` `GPUInstanceData` ABI Preserved:** `sizeof(GPUInstanceData) == 256` remains untouched; per-instance culling metadata travels in a dedicated parallel `16 B` `GPUInstanceCullMeta` SSBO (mirroring M45's `GPUFoliageInstanceMeta` pattern) under `<= 64`-DWORD D3D12 Root Signatures.
3. **Strict Layer Boundaries Preserved:** Zero upward includes or `ImGui`/RHI leaks into `Core`, `SceneData`, `Scene`, or `Cooker` (`scripts/check_architecture.py` `0` violations).

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json` v3.0.0)

| Layer | Module(s) | Owns in M50 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` | `MemoryDomain::WorldPartitionCells` & `MemoryDomain::StaticHLODCache` in [`MemoryTelemetry.hpp`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp); `WorldPartitionContainer` (`KTDC WPAR` v2 `HLODAssetPath` & cell bounds metadata) and `StaticHLODContainer` (`KTDC HLOD` `.kitehlod` header/reader); `HLODParticipation` / `WorldPartitionConfig` HLOD radii in [`WorldPartition.hpp`](../../../Engine/SceneData/include/Kite/WorldPartition.hpp). | `RHI`, `SceneRendering`, `Scene`, `Cooker`, `<imgui.h>` |
| **Level 2** | `Renderer`, `Asset` | `RenderMeshInstance` culling fields (`MaxDrawDistance`, `MinScreenSizePx`, `HLODFadeStart`, `HLODFadeRange`) in [`RenderWorld.hpp`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp); `16 B` `GPUInstanceCullMeta` in [`GPUInstanceData.hpp`](../../../Engine/Renderer/include/Kite/GPUInstanceData.hpp) (`256 B` `GPUInstanceData` unchanged); `SceneRenderSettings` open-world culling defaults & `WorldPartitionDebugViewMode`; `RenderStats` culling counters. | `Scene`, `SceneRendering`, `<imgui.h>` |
| **Level 3** | `Scene` | `MeshInstance3D` (`MaxDrawDistance`, `MinScreenSizePx`, `HLODParticipation`, `WorldPartitionLayer`) & `HLODProxyComponent` in [`Components.hpp`](../../../Engine/Scene/include/Kite/Components.hpp) + M25 codecs in [`SceneComponentCodecs.cpp`](../../../Engine/Scene/src/SceneComponentCodecs.cpp); full live `WorldPartitionSystem` entity spawn/teardown & atomic Cell <-> HLOD residency swap (`Scene::GetWorldPartition()`, `<= 1,000`L/TU). | `RHI`, `SceneRendering`, `Cooker`, `<imgui.h>` |
| **Level 4** | `Engine/SceneRendering`, `Engine/Resources/Shaders` | `SceneSpatialGrid` optional broadphase in [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp); CPU distance/`MinScreenSizePx` pre-cull in [`SceneDrawListBuilder.cpp`](../../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder.cpp); parallel `GPUInstanceCullMeta` upload in `GPUInstanceStream`; unified GPU instance Frustum + Hi-Z + Distance + `MinScreenSizePx` pre-cull ahead of `ClusterDAGCutSelect.hlsl`, `BVHTraverseLevel.hlsl`, `GPUFrustumLODCull.hlsl`, and `VSMClusterCull.hlsl`; optional dithered fade (`<= 64` DWORDs, `<= 1,000`L/TU). | `<imgui.h>`, `Editor`, `Cooker` |
| **Level 5** | `Cooker`, `Editor`, `Runtime`, `Tests` | `StaticMeshHLODBaker` (`Engine/Cooker`), `ProjectCooker` automatic `.kitecell` + `.kitehlod` spatial partitioning into `KTPK` v2, `ShaderPrewarmer::AuditM50OpenWorldShaders`, `AssetLinter` `H001`–`H004`; `RuntimeLayer` & `EditorSession`/`PlayModeController` live `WorldPartitionSystem` ticking; Editor World Partition/HLOD tools, viewport debug overlay & `ProfilerPanel` metrics; `KiteM50*Tests`. | `Cooker` excludes `Scene`, `SceneRendering`, `Editor`; `Runtime` excludes `<imgui.h>` |

---

## 3. Architecture & 5-Tier Data-Flow Diagram

```mermaid
flowchart LR
    subgraph Tier1 ["Tier 1: World Partition Streaming (CPU / RAM / KTPK v2)"]
        ANCHOR["WorldStreamingSourceComponent / Main Camera (LWC dvec3)"]
        WP["WorldPartitionSystem (Hysteresis Rings + enkiTS Async VFS + LRU Budget)"]
        SPAWN["Time-Sliced Entity Spawn / Evict (Physics + SpatialGrid + Audio)"]
    end

    subgraph Tier2 ["Tier 2: Static Mesh HLOD & Foliage Impostors"]
        HLOD_SWAP["Atomic Cell <-> HLODProxyComponent Swap (0 Z-Fighting)"]
        HLOD_ASSET["Cooked KTDC HLOD (.kitehlod: Merged Simplified Proxy + Material Atlas)"]
    end

    subgraph Tier3 ["Tier 3: Broadphase Extraction & GPU Instancing"]
        GRID["SceneSpatialGrid::QueryFrustum Broadphase (Large Scenes)"]
        FOL["M45 Foliage / SplineScatter GPU Instance Buffers"]
        EXT["SceneExtraction + SceneDrawListBuilder (CPU Distance + MinScreenSizePx)"]
    end

    subgraph Tier4 ["Tier 4: GPU Instance-Level Pre-Cull (Before Nanite CSSelectCut)"]
        META["GPUInstanceCullMeta (16 B SSBO, Preserving 256 B GPUInstanceData)"]
        PRECULL["GPU Instance Pre-Cull CS (Frustum + Two-Phase Reversed-Z Hi-Z + MaxDrawDistance + MinScreenSizePx)"]
    end

    subgraph Tier5 ["Tier 5: Nanite 2.0 ClusterDAG & VSM"]
        DAG["ClusterDAGCutSelect (CSSelectCut) + BVHTraverseLevel (Survivors Only)"]
        VIS["VisBuffer64 + VisMaterialEvaluate (Optional Dither Cross-Fade) + VSM"]
    end

    ANCHOR --> WP
    WP -->|Inside StreamInRadius| SPAWN
    WP -->|Outside StreamInRadius| HLOD_SWAP
    HLOD_ASSET -.-> HLOD_SWAP
    SPAWN --> GRID
    HLOD_SWAP --> GRID
    GRID --> EXT
    FOL --> META
    EXT --> META
    META --> PRECULL
    PRECULL -->|0 Root Clusters for Sub-Pixel / Occluded| DAG
    DAG --> VIS
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.5`)

### 4.1 Per-Entity Culling Metadata & `SceneSpatialGrid` Broadphase (`M50-A0`–`A1`, `C50-01`..`C50-03`)
- **`MeshInstance3D` Additions (Backward-Compatible Defaults):**
  - `float MaxDrawDistance = 0.0f;` (`0.0f` = unbounded / defer to World Partition or HLOD; `> 0.0f` = hard cull distance in meters in LWC double space).
  - `float MinScreenSizePx = 0.0f;` (`0.0f` = inherit `SceneRenderSettings::DefaultMinScreenSizePx` when `EnableSmallFeatureInstanceCull` is enabled, default `1.5f` px; `< 0.0f` = never screen-size cull; `> 0.0f` = explicit pixel-height cutoff).
  - `HLODParticipationMode HLODParticipation = HLODParticipationMode::Include;` (`Include = 0`, `Exclude = 1`, `ProxyOnly = 2`).
  - `uint8_t WorldPartitionLayer = 0u;` (`0 = DefaultStreaming`, `1 = AlwaysLoaded`, `2 = SmallProps`, `3 = Landmarks`).
- **Broadphase Extraction Rule:** When `SceneRenderSettings::EnableSpatialGridExtraction` is active and active `MeshInstance3D` count exceeds `SpatialGridExtractionThreshold` (default `4,096`), `SceneExtraction` queries `Scene::GetSpatialGrid().QueryFrustum(...)` using the LWC-rebased frustum enclosing box + 6 planes into a `TrackedTempAllocator` scratch vector, appending a small tracked `AlwaysExtract` list (infinite/unregistered bounds, global sky/editor gizmos). Below threshold, the existing tight EnTT view path runs unchanged.
- **Projected Screen-Size Formula (CPU & GPU Identical):**
  - Given camera-relative sphere center `centerRel` and world-scaled bounding sphere radius `radius`, let `d = max(length(centerRel) - radius, nearPlane)` (conservative closest-point distance so large nearby objects never cull):
  - `projectedHeightPx = (2.0 * radius * abs(Proj[1][1]) * 0.5 * ViewportHeight) / d = (radius * abs(Proj[1][1]) * ViewportHeight) / d`.
  - Cull when `projectedHeightPx < effectiveMinScreenSizePx` (skipped for orthographic views or when `MinScreenSizePx < 0.0f`).

### 4.2 Byte-Locked `256 B` `GPUInstanceData` + `16 B` `GPUInstanceCullMeta` Pre-Cull (`M50-B1`–`B2`, `C50-04`..`C50-06`)
- **`GPUInstanceCullMeta` (`16 B`, `alignas(16)`):**
  - `float MaxDrawDistance;` (`0.0f` = infinite)
  - `float MinScreenSizePx;` (`< 0.0f` = disabled)
  - `float FadeStartDistance;` (`0.0f` = hard cutoff; `> 0.0f` = dithered fade start)
  - `uint32_t CullFlags;` (bit `0`: `IsHLODProxy`, bit `1`: `DisableHiZInstanceCull`, bit `2`: `DisableShadowDistanceCull`, bits `3..31`: reserved).
- **Pre-`CSSelectCut` Instance Filter (`ClusterDAGInstancePreCullCS` / `GPUFrustumLODCull.hlsl`):**
  - Executes 1 thread per candidate instance (`64` threads/group) before `ClusterDAGCutSelect.hlsl` (`CSSelectCut`) builds its `DispatchIndirect` argument buffer.
  - Tests in cheapest-first order: (1) `MaxDrawDistance` (`distSq > maxDistSq`), (2) `MinScreenSizePx` (`projectedHeightPx < minPx`), (3) 6-plane Frustum sphere/AABB test, (4) Two-Phase Reversed-Z Hi-Z projected screen-rect `min(depth)` vs conservative nearest sphere/AABB depth (`DisableHiZInstanceCull` opt-out for WPO/deformers).
  - Compacted surviving `DAGInstanceInput` entries drive `DispatchIndirect` for `CSSelectCut` — guaranteeing **zero** DAG workgroups and **zero** root clusters emitted for culled instances.
  - Shadow cascade culling (`VSMClusterCull.hlsl`) applies `MaxDrawDistance * ShadowDistanceScale` and `MinScreenSizePx * ShadowScreenSizeScale` so sub-pixel props never dirty VSM pages.
  - **Root Signature Ceiling:** Bound inside existing `space8` instance descriptor set (`t` slot reuse/append within `space8`), adding `0` Root Signature DWORDs to graphics passes and staying strictly `<= 64` DWORDs across every compute/graphics pipeline.

### 4.3 Live `WorldPartitionSystem` Entity Lifecycle & `ProjectCooker` Cell Partitioning (`M50-C1`–`C2`, `C50-07`..`C50-09`)
- **Time-Sliced Deterministic Activation:**
  - Worker threads (`enkiTS`) read and decompress `KTDC WPAR` `.kitecell` files from VFS (`WorldPartitionContainer::LoadCellFromVfs`) and parse the scene delta DOM off the main thread.
  - Main-thread `ActivateCompletedJob` instantiates entities under a configurable per-tick budget (`MaxActivationsPerTick`, `MaxEntitySpawnsPerTick = 128`), restores original `UUID`s, records them in `slot.SpawnedEntityUUIDs`, marks `PhysicsScene::MarkBroadPhaseDirty()` once per tick (leveraging M29D), and inserts static meshes into `SceneSpatialGrid`.
  - `EvictSlot` destroys every UUID in `slot.SpawnedEntityUUIDs`, unregisters physics/audio/navigation/spatial-grid handles, notifies linked Terrain/Foliage tiles, and updates `MemoryDomain::WorldPartitionCells`.
- **Editor & Runtime Parity:**
  - `RuntimeLayer` ticks `scene->GetWorldPartition().Tick(scene, anchors, tick)` using active `WorldStreamingSourceComponent` entities (falling back to `CameraDirector` main camera `glm::dvec3`).
  - `EditorSession` optionally previews cell streaming around the Editor viewport camera (with an explicit **Load All / Preview Streaming** toggle so artists never lose access to out-of-range cells during authoring), and `PlayModeController` cleanly snapshots/restores streaming state on Play Exit.
- **`ProjectCooker` Spatial Partitioning:**
  - When a cooked scene has `WorldPartitionConfig::Enabled == true`, `ProjectCooker` classifies every entity by `WorldTileCoord::FromWorldPosition(worldPosD, CellSizeMeters)` (keeping `WorldPartitionLayer == 1` `AlwaysLoaded`, lights, sky, cameras, and persistent managers in the root scene), serializes each populated cell to `world_cells/cell_<tx>_<tz>.kitecell` (`KTDC WPAR` v2), writes a cell index manifest, and packages all cells store-only inside `KTPK` v2 for zero-seek Strict VFS streaming.

### 4.4 Static Mesh HLOD Baker (`KTDC HLOD`) & Zero-Z-Fighting Swap (`M50-D1`–`D2`, `C50-10`..`C50-12`)
- **Offline Baking (`StaticMeshHLODBaker` in `Engine/Cooker`):**
  - Gathers all static `MeshInstance3D` entities marked `HLODParticipation::Include` within each cell (Tier 0 = `1×1` cell, optional Tier 1 = `2×2` super-cell).
  - Transforms vertices into cell-local coordinates (preserving LWC precision), concatenates submeshes, runs `meshoptimizer` (`meshopt_simplifyWithAttributes`) to target triangle budget (e.g., `1,500–4,000` tris per cell proxy) with border preservation, and packs dominant surface albedo/roughness/metallic/normal into a compact `512×512`–`1024×1024` proxy material atlas (`.kitetex` BC7/BC5).
  - Encodes the merged proxy (including optional Nanite `CDAG` v2 blob for Tier 1 super-cells) into `KTDC HLOD` (`.kitehlod`) with source-cell content hash for incremental `DerivedCacheStore` recooking.
- **Atomic Runtime Swap:**
  - Each partitioned cell registers an `HLODProxyComponent` entity in the root/HLOD registry bound to `(TileX, TileZ, HLODLevel)`.
  - State transition invariant:
    - `CellState != Loaded` and `distance <= HLODDrawDistanceMeters` -> `HLODProxy` visible (`EntityStateComponent::Active = true`).
    - On the exact tick `ActivateCompletedJob` completes the final entity batch of `(TileX, TileZ)` -> `HLODProxy` deactivates (or begins a short dither cross-fade window `HLODCrossFadeDurationSec`, default `0.25 s`, where HLOD and cell use complementary Bayer masks so there is zero Z-fighting and zero popping).
    - On `EvictSlot(TileX, TileZ)` -> `HLODProxy` immediately restores visibility before cell entities are removed.

### 4.5 Governance Ceilings (`M50-D1`–`D2`, `C50-10`..`C50-12`)
- **File & Shader Caps:** Every `.cpp` TU strictly `<= 1,000` lines; every D3D12 Root Signature `<= 64` DWORDs; full DXIL + Vulkan 1.3 SPIR-V parity (`PSNR >= 45 dB`); `0` `[NRI Error]`; `0` `check_architecture.py` violations; `AssetLinter` `H001`–`H004` clean; `0 B` steady-state RAM/VRAM leak over `1,000`-frame streaming + HLOD + GPU pre-cull soak across D3D12 & Vulkan.
