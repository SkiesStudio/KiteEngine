# M54 · Render and Material Performance Hardening, Bindless Unification & Terrain RVT Architecture

**Phase 83 · Proposed** · [Implementation plan](PLAN.md) · [Roadmap](../../../ROADMAP.md) · [M50 architecture](../MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/ARCHITECTURE.md) · [M52 architecture](../MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/ARCHITECTURE.md) · [M53 architecture](../MILESTONE_53_MATERIAL_EXPRESSION_DOMAINS_AND_SHADING/ARCHITECTURE.md)

Milestone 54 removes the measured CPU bottlenecks, dual-track custom-material overhead, product rollout technical debt, and high-resolution multi-layer terrain pixel-shading cost identified across `M50`, `M52`, and post-`M52` profiling. It intentionally does **not** duplicate `M53`'s expression nodes, material domains, or character/water shading models; instead it provides the unified bindless submission path, persistent material storage, transient VRAM aliasing convergence, and Runtime Virtual Texturing (RVT) cache required for high-framerate open worlds.

---

## 1. Observed Baseline & Bottleneck Inventory

| Bottleneck / Debt Area | Directly Measured / Observed Evidence | Primary Source |
|---|---|---|
| **M50 Open-World CPU Extraction & Proxy Spikes** | On RTX 3070 (`1920x1080` High), GPU p95 is `8.3–10.7 ms`, but Frame p95 reaches `28.5–31.5 ms` with spikes `> 50 ms`; `Scene::Extract` measures `9.13–11.91 ms` (revisit spikes `30.26–31.77 ms`), and streaming pump p99 is `2.68 ms`. | [`docs/reviews/M50_OPEN_WORLD_SCORECARD.md`](../../reviews/M50_OPEN_WORLD_SCORECARD.md), [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp), [`WorldPartitionSystem_Lifecycle.cpp`](../../../Engine/Scene/src/WorldPartitionSystem_Lifecycle.cpp) |
| **Procedural Material Lookup Overhead in Extraction** | `ResolveProceduralMaterialRecord` constructs a temporary `MaterialComponent`, calls `InspectMaterialAssetFile` / `Load` / `SyncToRHI`, and allocates material strings on procedural paths. | [`SceneExtraction_Entities.cpp`](../../../Engine/SceneRendering/src/SceneExtraction_Entities.cpp#L65-L130) |
| **Dual-Track Material Submission (Bindless vs. Forward `space0`)** | Standard meshes use GPU-driven VisBuffer + `space9` bindless, whereas custom `MaterialGraph` assets using `Texture2DArray` (e.g., `M_TerrainSplat`) fall back to per-frame `SceneDrawListBuilder` `space0` CBVs and descriptor range updates (`prep = 1.26 ms` vs `0.48 ms` checkerboard). | [`SceneDrawListBuilder.cpp`](../../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder.cpp), [`SceneDrawListBuilder_SortAndPrepare.cpp`](../../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder_SortAndPrepare.cpp), [`RHIResource.cpp`](../../../Engine/RHI/src/RHIResource.cpp), [`RHIDescriptorPool.cpp`](../../../Engine/RHI/src/RHIDescriptorPool.cpp) |
| **Render Rollout Policy Convergence Debt** | `EvaluateRenderProductRollout` still reports `RENDER_PRODUCT_POLICY mode=synchronous worker=off parallel_recording=off transient_aliasing=off`, and several non-history scene targets remain persistent/imported in `RenderGraph` v2. | [`RenderRollout.cpp`](../../../Engine/SceneRendering/src/RenderRollout.cpp#L30-L39), [`RHISceneRendererPasses_TransientSchedule.cpp`](../../../Engine/SceneRendering/src/RHISceneRendererPasses_TransientSchedule.cpp) |
| **Multi-Layer Terrain Pixel Cost Scaling** | At `1103x579`, `OpaqueAndSky` GPU is `0.698 ms` on flat 2-layer `M_TerrainSplat` and `1.145 ms` on sculpted 2-layer terrain covering ~90% of the viewport (`Test.kitescene`). Scaling to 4–8 layers at `1440p`/`4K` grows `O(Layers * Pixels)` without world-space caching (`M53` marks RVT out of scope). | [`BuiltinMaterialLowerings.cpp`](../../../Engine/Asset/src/BuiltinMaterialLowerings.cpp), [`M53 PLAN.md`](../MILESTONE_53_MATERIAL_EXPRESSION_DOMAINS_AND_SHADING/PLAN.md#L112) |

> **Audit Note on Lighting Parity:** Split-sum GGX multiscatter energy compensation (`ggxEnergyCompensation`) is already present in [`SurfaceLightingCommon.hlsli`](../../../Engine/Resources/Shaders/SurfaceLightingCommon.hlsli#L852-L855). M54 leaves shading-model expansion and `M52 Wave 2` visual sign-off untouched in their respective scopes.

---

## 2. Ownership, Boundaries & Non-Overlap with `M50` / `M52` / `M53`

| Module | M54 Ownership | Architectural Invariants |
|---|---|---|
| `Engine/RHI` | `RHIBindlessRegistry` `Texture2DArray` slot table (`space9`), persistent buffer allocation helpers | D3D12 (DXIL) & Vulkan 1.3 (SPIR-V) parity; `<= 64`-DWORD root signatures; `0` `[NRI Error]` under validation |
| `Engine/MaterialGraphCompiler` | `BindlessEligibility` extension for `Texture2DArray`, persistent material slot indexing, RVT fast-path shader defines | Keep `128 B` base / `32 B` relief contracts intact; zero runtime DXC compiles in Shipping `StrictPackageMode` |
| `Engine/Scene` | Budgeted `WorldPartitionSystem` time-slicing (`<= 1.5 ms/frame`), HLOD readiness pre-upload coordination | Preserve deterministic save/restore, `SceneSpatialGrid` parity, and M22 dormancy contracts |
| `Engine/SceneRendering` | Dirty-tracked delta `SceneExtraction`, Persistent Custom Material SSBO, Instanced Terrain Draw Batching, `RenderGraph` v2 non-history transient aliasing, `RenderRollout` unification, `TerrainRVTPagePool` | Keep `256 B` `GPUInstanceData` byte-locked; keep every C++ TU `<= 1,000` lines; zero `KITE_ARCH_CHECK` violations |
| `Engine/Cooker` & `AssetLinter` | `ShaderPrewarmer::AuditM54HardeningShaders`, Strict VFS `KTPK` v2 verification | Full parity with existing `verify_runtime_export.py` 5 cases |
| `Plugins/Terrain` | Dirty-region invalidation hooks into `TerrainRVTPagePool` on sculpt/splat/carve edits | Strictly via existing SDK services (`PluginBus` / `ProceduralGeometry`); zero renderer leakage into plugins |
| `Editor` & `Runtime` | Synchronize default product rollout with M37B `RenderWorker` (`--sync-render` opt-out) | Deterministic capture support preserved under `--sync-render` |

---

## 3. Unified Runtime Data Flow

```mermaid
flowchart LR
    Scene["Scene + WorldPartition<br/>(<= 1.5 ms/frame pump + async proxy DMA)"] --> DeltaExt["Delta SceneExtraction<br/>(Dirty Slots + Cached Proc Materials)"]
    DeltaExt --> PersistentMat["Persistent Custom Material SSBO<br/>+ space9 Bindless (Texture2D & Texture2DArray)"]
    DeltaExt --> InstBatch["Instanced / Indirect Draw Lists<br/>(Terrain Chunks & Custom Meshes)"]
    PersistentMat --> Passes["SurfaceNormalPrepass / VisBuffer / OpaqueAndSky"]
    InstBatch --> Passes
    TerrainEdits["Terrain Sculpt & Spline Carve"] --> RVT["TerrainRVTPagePool<br/>(Budgeted Tile Bake -> O(1) RVT Cache)"]
    RVT --> Passes
    Passes --> TransientRG["RenderGraph v2 Transient Aliasing<br/>(Placed / Aliased Non-History Targets)"]
    TransientRG --> Worker["Live Pipelined RenderWorker<br/>(D3D12 & Vulkan Parity)"]
```

---

## 4. Wave 1 — Delta `SceneExtraction` & Time-Sliced Streaming (`P04`–`P08`)

1. **Procedural Material Cache (`P04`)**:
   - Cache `ResolveProceduralMaterialRecord` results in a generation-scoped map keyed by `(MaterialPath, ContentRevision, Hash(TextureBindings))` so repeated frames never re-create `MaterialComponent` or touch VFS/disk inspection.
2. **Dirty-Tracked Persistent Extraction Table (`P05`)**:
   - Maintain persistent `RenderMeshInstance` / `RenderMaterialRecord` extraction slots indexed by stable `EntityID` / extraction key. Only entities created, destroyed, moved, re-materialed, or changed in visibility re-run transform/material packing.
3. **Time-Sliced World Partition Pump & Async Proxy Pre-Upload (`P06`–`P07`)**:
   - Enforce a hard `<= 1.5 ms/frame` CPU budget in `WorldPartitionSystem` cell activation/eviction and incremental spatial grid insertion.
   - Schedule first-time HLOD proxy mesh/texture decode and GPU DMA upload via `enkiTS` + `AsyncCopyQueue` **before** emitting cell readiness receipts, eliminating `30 ms` frame spikes on cell revisit.

---

## 5. Wave 2 — Unified Bindless Custom `MaterialGraph` & Instanced Terrain (`P09`–`P14`)

1. **`space9` Bindless `Texture2DArray` Support (`P09`–`P10`)**:
   - Extend `RHIBindlessRegistry` with a dedicated `Texture2DArray` bindless table (seeded with a `1x1x1` neutral fallback at slot `0`).
   - Update `MaterialGraphProgram::AnalyzeBindlessEligibility` and `MaterialGraphRuntime` so graphs backed by `Texture2DArray` (such as `M_TerrainSplat` and layered blends) qualify for `space9` bindless execution under the `<= 64`-DWORD root signature limit.
2. **Persistent Custom Material Parameter SSBO (`P11`–`P12`)**:
   - Allocate persistent material parameter records inside a shared GPU `ByteAddressBuffer`/`StructuredBuffer` updated via dirty-slot delta copies only when material generation or scalar overrides change.
   - Pass `MaterialSlotIndex` via root constants or per-instance metadata so custom Forward+ and `SurfaceNormalPrepass` draws execute with **zero per-frame `space0` CBV allocations** and **zero per-frame `DescriptorSet` range updates**.
3. **Instanced Terrain Chunk Batching (`P13`)**:
   - Store per-chunk `Model` matrix and `ChunkSliceIndex` in an instanced structured buffer for terrain chunks sharing `M_TerrainSplat`, collapsing `16+` separate terrain chunk draw calls into **1 instanced draw call** in both `SurfaceNormalPrepass` and `OpaqueAndSky`.

---

## 6. Wave 3 — Product Render Policy, Transient VRAM Aliasing & Concurrency (`P15`–`P18`)

1. **Real Non-History Transient Aliasing (`P15`)**:
   - Audit all non-history intermediate scene textures (`SurfaceNormal`, intermediate GBuffer/diffuse scratch, SSR/GTAO scratch, bloom mip chain) in `RHISceneRendererPasses_TransientSchedule.cpp` and convert eligible targets to `RenderGraph` v2 aliased transient lifetimes while leaving temporal history targets (`TAA`, `HiZ`, `SSRHistory`, `DDGI`) persistent.
2. **RenderRollout Convergence & Parallel Recording Gate (`P16`–`P17`)**:
   - Align `RenderRollout.cpp` with M37B's pipelined `RenderWorker` default in `KiteEditor` and `KiteRuntime` (retaining `--sync-render` for deterministic automated captures and debugging).
   - Benchmark post-Wave 1–2 Open-World `CommandRecordMs` (`1080p` High): enable scoped `ParallelCommandRecording` only if `p95 > 2.0 ms`; if `< 1.5 ms`, cleanly retire unused parallel-recording scaffolding rather than carrying dead product flags.

---

## 7. Wave 4 — Terrain Runtime Virtual Texturing (RVT) (`P19`–`P22`)

1. **`TerrainRVTPagePool` (`P19`)**:
   - Introduce a bounded physical cache (`Albedo + Roughness` and `Normal + ORM + AO` physical atlases) driven by virtual page tables around the camera (`ViewOriginD`-aware LWC tiling), reusing the LRU / toroidal residency patterns already proven in VSM and `VirtualSplatPagePool`.
2. **Budgeted Baking & Sculpt/Spline Invalidation (`P20`)**:
   - Bake only newly visible or dirty terrain pages each frame up to a configurable tile budget (`e.g., 4–8 pages/frame`), hooking M33/M43 sculpt strokes and spline carves to invalidate touched page rects cleanly.
3. **`O(1)` Shader Consumption with Transparent Fallback (`P21`)**:
   - When an RVT page is resident, `TerrainSplatBlend` samples the cached physical atlas in `O(1)` (`2–3` texture reads regardless of `4–8` terrain layers). Whenever RVT is disabled or a page is still warming up, the shader transparently falls back to direct splat blending with zero visual holes.

---

## 8. Frozen Acceptance Budgets (RTX 3070, 60-frame steady & 1,000-frame soak, D3D12 + Vulkan)

| Workload | Metric | Target |
|---|---|---|
| **M50 Open-World (`1920x1080` High)** | Frame p95 / p99 / Pump p99 / Over `50 ms` | `<= 16.67 ms` / `<= 25.0 ms` / `<= 2.0 ms` / `0` frames |
| **Sandbox Textured Terrain (`Test.kitescene`, 2-Layer)** | `SurfaceNormals` `prep` CPU / Steady custom `Desc` delta | `<= 0.55 ms` / `+0` per added chunk |
| **RenderGraph Transient Targets (`1080p`/`1440p`)** | Transient target VRAM peak | `>= 30%` reduction vs. Wave 0 persistent baseline |
| **Terrain RVT (8-Layer `1440p`)** | `OpaqueAndSky` GPU / Page bake budget | `<= 1.0 ms` steady state / no frame spikes `> 1.5 ms` on camera cut |
| **Stability & Architecture** | `check_architecture.py` / `1,000`-frame soak | `0` violations / `0` `[NRI Error]` / `0 B` VRAM leak / `PSNR >= 45 dB` parity |
