# Milestone 28 — Production Nanite Virtual Geometry & Virtual Shadow Maps Architecture

- **Status:** Proposed (`Phase 57.0`–`57.6` — `7` Release Waves / `15` Batches / `19` Atomic Checkpoints `M28-A0.1`..`M28-G2.2`, covering `20` Canonical Requirements `C28-01`..`C28-20`).
- **Baseline:** Post-M23 (`186b52d9`) & Post-M27 (`09bf7f75`) — M23 `Engine/SceneRendering`, `Engine/MaterialGraphCompiler`, `UnifiedGeometryArena` (`space8`), `RHIBindlessRegistry` (`space9`), `ClusterLightCulling` (`space3`), `StaticClusterDAGBuilder` (`KTDC` v3 `LODS`/`MSHL`/`CDAG`), and `VisibilityBufferScenePass` + M24 reserved ABI slots (`space4` `t0..t15`, `t8, space8` `u_DecalCorrespondenceHash`, `u5..u6, space2` reflection accumulation UAVs, `GPUInstanceData::ClusterAndReserved.w` `DecalReceiverMask`) + deferred `M16 RT` policy (`RT Off + raster fallback`).
- **Handoffs:** Feeds high-density virtualized geometry, Virtual Shadow Maps, and receiver GBuffer/depth contracts cleanly into [M26 Performance Rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) while keeping `M16 RT` BLAS/TLAS acceleration structures independent (`RT-01`..`RT-09`).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Source-Grounded Baseline Gap Audit (M23 v1 -> Production Nanite)

Milestone 23 established a clean, validation-free Cluster DAG + Visibility Buffer v1 pipeline (`45/46` self-verified leaves in [M23 Closure Report](../../reviews/M23_CLOSURE_REPORT.md)), proving structural isolation (`KITE_ARCH_CHECK PASS`), dual Task/Mesh + Indexed Indirect rasterization, conservative Two-Phase `max()` Hi-Z occlusion, and analytic barycentric derivatives. However, direct source inspection and [M23 Scale Scorecard](../../reviews/M23_SCALE_SCORECARD.md) show that M23 v1 is currently a **"Nanite-lite" foundation** rather than a production virtual-geometry system, with six concrete verified bottlenecks and missing pillars:

1. **Full-Screen Mega-Kernel in [`VisBufferResolve.hlsl`](../../../Engine/Resources/Shaders/VisBufferResolve.hlsl) (`19.64–19.80 ms` D3D12 / `10.96–11.07 ms` Vulkan at 1080p):**
   - A single compute kernel performs 3×64-byte raw `RHIVertex3D` fetches (`192 B`/pixel), dual `worldPos` + `prevWorldPos` matrix multiplies, homogeneous barycentrics + analytical partial derivatives, bindless texture sampling (`SampleGrad`), AND complete `KiteEvaluateSurfaceLighting` (49-light `space3` loop, CSM/local shadows, IBL, probes, DDGI, froxel fog) while writing 5 UAV textures (`out_HDRColor`, `out_ReceiverNormal`, `out_ReceiverMaterial`, `out_ReceiverMotionValidity`, `out_CorrespondenceID`). High VGPR register pressure and memory bandwidth make `VisibilityMeshShader` slower than `GPUIndirectLOD` (`20.62 ms` vs `11.50 ms` D3D12 GPU `p50` on `LayeredOverdraw48Lights`; `14.36 ms` vs `5.73 ms` on `CloseToFarSubpixel`).
2. **Per-Frame Bindless & Batch CPU Churn in [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L535-L617) (`49.8–65.1 ms` CPU `p50`):**
   - Every visible opaque draw registers fresh `RegisterMaterialRecord(matRec)` entries, flushes `FlushMaterialHeap()`, re-runs `PrepareOpaqueBatches()`, and then calls `UnregisterMaterialRecord()` for every handle in `ClearFrameInputs()`. Combined with 9-stage CPU orchestration overhead, CPU `p50` is roughly `2x` `GPUIndirectLOD` (`32.46 ms`).
3. **Unshared Vertices & Zero Per-Triangle Culling in [`VisBufferMeshShader.hlsl`](../../../Engine/Resources/Shaders/VisBufferMeshShader.hlsl#L33-L34):**
   - `KITE_MESH_CHUNK_TRIS = 64u` and `KITE_MESH_CHUNK_VERTS = 192u` expand every triangle independently (`SetMeshOutputCounts(chunkTriCount * 3u, chunkTriCount)`, [lines 133–158](../../../Engine/Resources/Shaders/VisBufferMeshShader.hlsl#L133-L158)), transforming shared meshlet vertices up to ~3× redundantly, splitting 126-triangle meshlets across two mesh shader workgroups, and omitting per-triangle backface/frustum/sub-pixel snap culling.
4. **Hard Per-Mesh and Per-Scene DAG Capacity Ceilings:**
   - [`ClusterDAGCommon.hlsli`](../../../Engine/Resources/Shaders/ClusterDAGCommon.hlsli#L9-L13) caps each mesh at `KITE_CDAG_MAX_GPU_NODES = 4096u` and `KITE_CDAG_MAX_GPU_GROUPS = 2048u` via fixed `groupshared` bitmasks (`gs_ActiveWords[128]`).
   - [`ClusterDAGCutSelect.hlsl`](../../../Engine/Resources/Shaders/ClusterDAGCutSelect.hlsl#L229-L303) dispatches 1 threadgroup per instance with lane 0 (`gtid == 0u`) looping sequentially across levels (`MaxTraversalSteps = 512`).
   - [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L49-L70) hardcodes `MaxInstances = 8192u` and `MaxOutputClusters = 32768u`.
5. **Excluded Material & Deforming Geometry Routes:**
   - [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L414) (`if (mi.Material.UseCustomShader || mi.Material.UseMaterialGraph) continue;`) and [line 484](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L484) (`isSupportedBindlessGraph = false`) exclude all `MaterialGraph` assets from VisBuffer.
   - `Cutout` (alpha-tested foliage), `WorldPositionOffset` (WPO), and `Skeletal` meshes (`ComputeDeformedArenaVisBuffer` declared in [`GeometryVisibilityPolicy.cpp`](../../../Engine/Renderer/src/GeometryVisibilityPolicy.cpp#L373) but unimplemented) fall back to Forward passes.
6. **Four Missing Core Nanite Pillars:**
   - **No 64-bit Atomic Compute Software Rasterizer** for sub-pixel/micro-polygon clusters (causing 2×2 pixel-quad overshading on dense hardware rasterizer meshes).
   - **No Quantized Cluster Vertex Compression** (`UnifiedGeometryArena` stores raw 64-byte `RHIVertex3D` per vertex).
   - **No Virtual Geometry Page Streaming (`64–128 KB` pages):** [`UnifiedGeometryArena.hpp`](../../../Engine/SceneRendering/include/Kite/UnifiedGeometryArena.hpp#L21-L28) admits full assets at once up to a static `256 MB` default without GPU residency feedback or page LRU eviction.
   - **No Cluster-DAG Virtual Shadow Maps (VSM):** [`ShadowPass.cpp`](../../../Engine/SceneRendering/src/Passes/ShadowPass.cpp) and [`RHIShadowDepthAtlas.cpp`](../../../Engine/SceneRendering/src/RHIShadowDepthAtlas.cpp#L110) still submit discrete-LOD `GPUIndirectCuller` draws into fixed CSM/Local atlases.

---

## 2. Layered Module Ownership, RHI Capabilities & `space0..space9` ABI

All Milestone 28 additions strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and must pass `python scripts/check_architecture.py --root .` with **zero allowances**.

### 2.1 Module Ownership Table (`Phase 57`)

| Layer | Module(s) | Owns in M28 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` | `KTDC` v3 container helpers (`VPAG`, quantized `CDAG` v2), lock-free streaming telemetry hooks. | GPU/RHI headers |
| **Level 1** | `RHI` (`Kite::RHI`) | Explicit 64-bit atomic probes (`SupportsShaderInt64`, `SupportsBufferInt64Atomics`, `SupportsImageInt64Atomics`) in `RHIDeviceCapabilities`, `Texture2D<uint64_t>` / `R64_UINT` & `RWByteAddressBuffer` creation helpers, persistent `RHIBindlessRegistry` caching + `MaxMaterials >= 8192`. | `Scene`, `Asset`, `SceneRendering` |
| **Level 2** | `Asset`, `Renderer`, `Cooker` | `Asset`: `CDAG` v2 quantized cluster payload + N-ary `ClusterBVHNode`, `VPAG` streaming page/fixup layouts. `Cooker`: offline Cluster BVH builder, cluster vertex quantization (border-locked), `64–128 KB` page packer, shader prewarming for SW/deferred/VSM/graph bins, and lint rules `G001`–`G004`. `Renderer`: `RenderBackendPolicy` (`SoftwareRasterizer64`, `VirtualGeometryStreaming`, `VirtualShadowMaps`), `NaniteVisualizeMode`, byte-locked VSM/Streaming/SW-Raster HLSL headers. | `Scene`, `RHIDevice::Init` in `Cooker` |
| **Level 2.5** | `MaterialGraphCompiler` | Compute-compatible material-bin HLSL lowering (`VisMaterialGraphEvaluate`) + Cutout/WPO programmable VisBuffer shader generation matching M16 `MAT-E` contracts. | `Scene`, `RHIDevice::Init` |
| **Level 3** | `Scene` | `MeshInstance3D` Nanite/WPO/Streaming hint metadata (pure CPU), `SceneComponentCodecs` round-trip, `Skinning` pose publication inputs. | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering` (`Engine/SceneRendering`) | Persistent bindless material cache, `VirtualGeometryStreamer`, `PersistentClusterCull`, `VisBufferSWRaster` (64-bit SW rasterizer + depth export), `VisMaterialEvaluate` + `VisDeferredLighting` two-stage resolve, `VirtualShadowMapManager` + `VSMMarkPages`/`VSMRenderPages`, `ComputeDeformedArenaVisBuffer` pass, and Nanite debug visualization pass. | Direct `UI`/`ImGui` headers |
| **Level 5** | `UI`, `Editor`, `Runtime`, `Tests` | Inspector diagnostics, Viewport Nanite View Modes (`Triangles`, `Clusters`, `DAGLevels`, `HWRasterVsSWRaster`, `Overdraw`, `VSMPageCache`, `StreamingPages`), packaged `KTPK` v2 streaming tests, and 10M+-triangle GPU scorecards. | Direct bypass of `RenderService` |

### 2.2 RHI Probes & `RenderBackendPolicy` Extensions

Extend [`RHIDeviceCapabilities`](../../../Engine/RHI/include/Kite/RHI/RHICommon.hpp#L70-L114):
- `bool SupportsShaderInt64 = false;` (SM 6.0+ / Vulkan `shaderInt64`)
- `bool SupportsBufferInt64Atomics = false;` (`RWByteAddressBuffer::InterlockedMax64` / `VK_KHR_shader_atomic_int64` `shaderBufferInt64Atomics`)
- `bool SupportsImageInt64Atomics = false;` (SM 6.6 `RWTexture2D<uint64_t>` `InterlockedMax` / `VK_EXT_shader_image_atomic_int64`)

Extend `BackendFeature` ([`RenderBackendPolicy.hpp`](../../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp)):
- `SoftwareRasterizer64` — enabled when `SupportsComputeShaders && SupportsShaderInt64 && (SupportsImageInt64Atomics || SupportsBufferInt64Atomics)` and `SupportsVisibilityBufferFormats`.
- `VirtualGeometryStreaming` — enabled when `SupportsComputeShaders && SupportsVisibilityBufferFormats` and device supports `ByteAddressBuffer` arena (`>= 64 MB` VRAM pool).
- `VirtualShadowMaps` — enabled when `SupportsVisibilityBufferFormats && SupportsStorageTextures && SupportsShaderInt64`.

### 2.3 D3D12 64-DWORD Root Signature & M24 Compatibility Contract

All M28 compute and graphics pipelines MUST preserve the M23/M24 **`space0`..`space9` register space table** and remain strictly below D3D12's **64-DWORD Root Signature** ceiling (`ValidateM23PipelineRootSignature` enforced in CTest):
- **`space0`:** Per-pass push/root constants & view CBVs (`<= 24` DWORDs).
- **`space2`:** Pass-local compute UAV/SRVs (`PageRequests`, `VisSwClusterQueue`, `VisHwClusterQueue`, `OutVisBuffer64`, deferred GBuffer `u0..u4`, VSM `PageTable`/`PhysicalShadowPages`). Coexists cleanly with M24's `u5..u6, space2` (`out_ReflectionEnvironment`/`out_ReflectionResponse`) during lighting resolve.
- **`space3`:** Clustered Forward+ light grid (`ClusterLightConstants`, `ClusterOffsetsCounts`, `ClusterLightIndices`, `LightBuffer`) consumed by `VisDeferredLighting`.
- **`space4`:** Reserved M24 probe/GI/DBuffer float SRV slots `t0..t15` (`t9..t12` octahedral probes, `t13..t15` DBuffer) — **untouched by M28** so M24 DBuffer/Octahedral probes compose directly inside `VisMaterialEvaluate` & `VisDeferredLighting`.
- **`space8`:** Global geometry & visibility domain (`GPUInstanceData`, `UnifiedGeometryArena` / Streaming `PagePool`, `ClusterBVHNodes`, `SelectedClusters`, `VisBuffer`, `t8` reserved for M24 `u_DecalCorrespondenceHash`). Uses `DecalReceiverMask` at `GPUInstanceData::ClusterAndReserved.w` intact.
- **`space9`:** Persistent generation-safe `RHIBindlessRegistry` tables (`g_BindlessMaterials`, `g_BindlessTexturesCube`, `g_BindlessTextures2D[]`, `g_BindlessSamplers[]`).

---

## 3. End-to-End Nanite Pipeline Data Flow

```mermaid
flowchart TD
    RW["RenderWorld (Instances, Persistent Bindless IDs, WPO/Cutout/Skinned Flags)"]
    STR["VirtualGeometryStreamer (VRAM Page Pool, Fixup Table, LRU Cache)"]
    SKIN["ComputeDeformedArena (Skeletal Pre-Pass + Conservative Cluster AABB)"]
    CULL["PersistentClusterCull (Hierarchical BVH + 2-Phase max() Hi-Z + Page Feedback)"]
    QSW["SWClusterQueue (Sub-Pixel / <= Threshold px)"]
    QHW["HWClusterQueue (Large Screen Clusters)"]
    QPRG["ProgrammableQueue (Cutout / WPO Clusters)"]
    SWR["VisBufferSWRaster (64-bit Atomic Depth + VisID)"]
    HWR["VisBufferMeshShader / Indirect (Shared <=64 Verts + Per-Tri Cull)"]
    EXP["VisBufferDepthExport (Synchronize D32 SceneDepth + Forward Ownership)"]
    VSM_M["VSMMarkPages (Read Depth + Light Clipmaps/Local Bounds -> RequestedPages)"]
    VSM_C["VSMPageCache & Cluster-DAG Shadow Raster (HW + 64-bit SW Pages)"]
    MAT["VisMaterialEvaluate (Binned Built-in + MaterialGraph + M24 DBuffer -> Compact GBuffer)"]
    LGT["VisDeferredLighting (space3 Clustered Lights + VSM + IBL/Probes + GI -> HDR)"]

    RW --> STR
    RW --> SKIN
    STR --> CULL
    SKIN --> CULL
    CULL -->|"Missing Page"| STR
    CULL --> QSW --> SWR
    CULL --> QHW --> HWR
    CULL --> QPRG --> HWR
    SWR --> EXP
    HWR --> EXP
    EXP --> VSM_M --> VSM_C
    EXP --> MAT --> LGT
    VSM_C --> LGT
```

---

## 4. Subsystem Technical Contracts (`4.1`–`4.9`)

### 4.1 Persistent Bindless Material Cache & Zero-Churn Submission (`M28-A0`)
- Replace `VisibilityBufferScenePass.cpp`'s per-frame `RegisterMaterialRecord` / `FlushMaterialHeap` / `UnregisterMaterialRecord` pattern with a **persistent material registry cache** keyed by `(MaterialAssetKey, MaterialRevision, ShaderVariantHash)` owned across frames in `RHISceneRenderer` / `SceneFrameState`.
- Raise default `RHIBindlessDesc::MaxMaterials` from `1024u` to `8192u` (within tier budget) and update material slots only on material dirty/create/destroy events with `RHICompletionToken`-gated retirement.
- Eliminate the duplicate `PrepareOpaqueBatches` rebuild during `VisBufferDAGSelect`, cutting `VisibilityBufferScenePass` CPU cost to `< 1.0 ms` on scorecard scenes.

### 4.2 Shared-Vertex Mesh Shader & Per-Triangle Culling (`M28-A1`)
- Rewrite [`VisBufferMeshShader.hlsl`](../../../Engine/Resources/Shaders/VisBufferMeshShader.hlsl) to ingest cluster-local vertex indices directly once per vertex instead of 3× unshared vertex-per-triangle expansion:
  - One mesh workgroup (`[numthreads(128, 1, 1)]` or hardware-optimal `64`/`128` lanes) processes **one complete cluster** (`<= 64` unique vertices, `<= 126` triangles) cleanly in a single group without splitting clusters in half.
  - Phase A (threads `< vertCount`): fetch & transform each unique cluster vertex once into `groupshared float4 gs_ClipPos[64]` and screen-space XY.
  - Phase B (threads `< triCount`): read compressed 3×8-bit local triangle indices, run **per-triangle culling** (degenerate/zero-area, back-face determinant matching instance cull mode & winding, frustum all-out, and sub-pixel raster-grid miss test), compact surviving triangles via prefix sum / `WavePrefixCountBits`, and emit tight `SetMeshOutputCounts(vertCount, survivingTriCount)` + `SV_PrimitiveID` = original cluster triangle index so `VisMaterialEvaluate` decodes exact triangle vertices.

### 4.3 Two-Stage Deferred Visibility Resolve & Full Material Support (`M28-B1`, `M28-B2`)
- Split the `VisBufferResolve.hlsl` mega-kernel into two lightweight passes connected by transient aliased targets (`RenderTransientGraph`):
  1. **`VisMaterialEvaluate`:** Binned compute pass (`8x8` tiles classified by `VisBufferBinning`) that decodes `VisID`, evaluates clip-space homogeneous barycentrics + analytical partial derivatives, pulls attributes, samples bindless textures via `SampleGrad`, blends M24 DBuffer decals (`t13..t15, space4`), and outputs a compact transient GBuffer (`BaseColorAO` `RGBA8_UNORM`, `OctNormalRoughMetal` `RGBA16_SFLOAT` / packed octahedral + `Roughness/Metallic`, `EmissiveFlags` `RGBA16_FLOAT` plus `ReceiverMotionValidity` and `CorrespondenceID`).
  2. **`VisDeferredLighting`:** Reads compact transient GBuffer + `SceneDepth` + `space3` clustered light grid + VSM/CSM shadows + `space4` IBL/Probes/DDGI + `space5` Froxel Fog and writes linear HDR (`RGBA16_FLOAT`), reducing VGPR register pressure by >40% and lifting D3D12 1080p resolve performance past `GPUIndirectLOD`.
- **`MaterialGraph` & Cutout/WPO Programmable Path (`M28-B2`):**
  - Extend `Kite::MaterialGraphCompiler` + `ShaderPrewarmer` to emit binned compute-resolve shader permutations (`VisMaterialGraphEvaluate_<LayoutHash>`) reusing `MaterialGraphBindless` lowering (`space9` textures/samplers + `GPUBindlessMaterialRecord` scalar/parameter payload) and set `isSupportedBindlessGraph = true` for eligible graphs in `VisibilityBufferScenePass`.
  - Route `SurfaceType::Cutout` (alpha-tested masked geometry) and `MaterialGraph` with non-zero `WorldPositionOffset` to a dedicated programmable VisBuffer raster PSO (`VS`/`PS` with `clip(alpha - Cutoff)` or `MS` WPO vertex offset) that records identical `uint2 VisID` (`DrawRecordIndex + 1`, `PrimitiveID`) while matching `VisMaterialEvaluate` WPO reconstruction during shading.

### 4.4 Quantized Cluster Vertex Compression & N-ary Cluster BVH (`M28-C1`)
- Upgrade `KTDC` v3 `CDAG` to **Schema Version `2`** (retaining Schema v1 read fallback + base LOD0 fallback):
  - **Quantized Cluster Payload (`>= 3.5x` arena compression vs 64B `RHIVertex3D`):**
    - Per-cluster quantization origin `int32_t QuantizedOrigin[3]` + uniform power-of-two `QuantizeStepShift` across exterior boundary vertices so shared seam vertices quantize to **exact identical integer lattice coordinates**, preventing T-junction cracks.
    - Packed vertex attributes per unique vertex: quantized delta position (`uint3` variable/bit-packed or `3×16`-bit relative to cluster origin = `6–12 B`), 32-bit octahedral normal (`2×16` SNORM = `4 B`), tangent angle + bitangent sign (`2 B`), quantized UV (`uint16_t2` / `fp16` = `4 B`), optional packed vertex color (`4 B`) -> **~16–22 bytes/vertex** + **3 bytes/triangle** (`uint8_t3` local indices) instead of `64 B/vertex + 12 B/tri`.
  - **Hierarchical N-ary Cluster BVH (`ClusterBVHNode`):** Replace flat root lists and 4,096-node arrays with a compact `4`-way or `8`-way BVH of bounding spheres + error bounds (`ParentMaxError`, `ChildMinError`, child pointers: either inner BVH nodes or leaf cluster-group pointers) per mesh/streaming unit, scaling seamlessly to `1,000,000+` triangles per asset.

### 4.5 Persistent Hierarchical GPU Traversal & Unbounded Queues (`M28-C2`)
- Replace instance-local `ClusterDAGCutSelect.hlsl` with **`PersistentClusterCull.hlsl`**:
  - Maintain global work-stealing device queues (`NodeQueueA`/`NodeQueueB` ping-pong or persistent ring buffer with atomic head/tail counters) initialized with the root BVH nodes of frustum-visible instances (`>= 65,536` scene instances).
  - Any warp/thread processes BVH nodes in parallel: tests Frustum AABB + conservative Phase-1 previous-frame `max()` Hi-Z (deferring occluded subtrees rather than only leaf clusters), checks LOD error criterion `projParentError > thresholdPx`, and either descends into children OR emits leaf clusters whose `projSelfError <= thresholdPx` into candidate cluster buffers (if resident) or `PageRequests` (if unstreamed, automatically substituting the finest resident ancestor cluster).
  - Run `GPUClusterCull` Phase 1/Phase 2 normal-cone + Hi-Z filtering over `>= 524,288` active clusters, emitting compact indirect args for both **`SWClusterQueue`** and **`HWClusterQueue`**, tracked transparently via async readback telemetry.

### 4.6 Hybrid Hardware/Software 64-Bit Atomic Rasterizer (`M28-D1`, `M28-D2`)
- **Pixel-Size Heuristic Classifier:** Clusters whose projected bounding box / average screen triangle edge is `<= NaniteSWThresholdPx` (default `~32` px bbox or `< 4–8` px avg tri edge, outside near-plane clip and unclipped WPO/Cutout) dispatch to `VisBufferSWRaster.hlsl`; larger or clipped/programmable clusters dispatch to `VisBufferMeshShader.hlsl` (or `VisBufferRaster.hlsl`).
- **Compute Software Rasterizer ([`VisBufferSWRaster.hlsl`]):**
  - `[numthreads(128, 1, 1)]` loads up to 64 quantized vertices, transforms them to screen sub-pixel fixed point (8-bit sub-pixel precision matching hardware DX12/Vulkan top-left fill rule parity), runs half-space edge evaluation for triangles up to cluster limits (`<= 32×32` px scanline loop, zero quad overshading), and atomically writes `uint64_t packed = (uint64_t(asuint(depth)) << 32) | packedVisID` into `VisBuffer64` via `InterlockedMax` (`RWTexture2D<uint64_t>` on SM 6.6 / `VK_EXT_shader_image_atomic_int64`, or `RWByteAddressBuffer` 64-bit atomic buffer stride `(y * Width + x) * 8` fallback when only buffer int64 atomics exist).
- **`VisBufferDepthExport` & Hardware Synchronization (`M28-D2`):**
  - Merge HW-rasterized VisBuffer (`RG32_UINT` + hardware `D32_FLOAT` depth) and SW-rasterized `VisBuffer64` (depth + VisID) via fullscreen/compute pass into unified `SceneDepth` (`D32_FLOAT` via depth-export PS or `SV_Depth`) and unified `VisBuffer` (`RG32_UINT`), preserving exact depth ownership arbitration with Forward Skeletal (`space6`) and Cutout/Transparent passes.

### 4.7 Virtual Geometry Page Streaming & Residency Feedback (`M28-E1`, `M28-E2`)
- **Cooker `VPAG` Layout (`M28-E1`):** Partition each `CDAG` v2 asset into:
  - Always-resident **Root Page** (`Page 0`: top BVH nodes + coarsest root clusters so every mesh always draws immediately with zero pop-in).
  - **`64–128 KB` Streaming Pages (`1..N`):** Topologically grouped cluster subtrees + fixup metadata (`FixupDependencies`: child page IDs + parent group enable flags) compressed via LZ4 inside `KTDC` `VPAG` and `KTPK` v2.
- **GPU Demand Feedback & Async `JobSystem` Upload (`M28-E2`):**
  - `PersistentClusterCull` increments priority scores into a bounded GPU `PageRequest` hash/ring buffer (max `~4096` requests/frame) read back asynchronously with `N-frame` ring latency (zero GPU stalls).
  - CPU `VirtualGeometryStreamer` manages a fixed VRAM Page Pool (`Default 256 MB`, configurable budget), decodes requested pages on `JobSystem` worker threads directly from loose `.kitebin` or mounted `KTPK` v2 VFS, streams pages into the GPU pool via `NRIStreamer` (`RHICompletionToken`), updates the GPU `PageTable` + `HierarchyFixup` only after completion + dependency pages are resident, and evicts cold pages via weighted LRU while keeping parent clusters resident as fallback.

### 4.8 Cluster-DAG Virtual Shadow Maps (`M28-F1`, `M28-F2`)
- **Virtual Page Table & Physical Pool (`M28-F1`):**
  - Virtualize shadow space (`16,384 × 16,384` virtual resolution, `128 × 128` virtual pages of `128 × 128` texels) backed by a bounded physical shadow texture atlas (`e.g., 4096 × 4096` `R32_UINT`/`R32_FLOAT`, `1,024` physical pages) for directional clipmap levels and active local spot/point lights.
  - **`VSMMarkPages` pass** reads final `SceneDepth` (plus transparent depth/samples if needed), projects pixels into active light clipmaps/perspectives, and marks referenced virtual page bits atomically.
- **Page Caching, Invalidation & Multi-View Cluster-DAG Shadow Raster (`M28-F2`):**
  - Only uncached or invalidated virtual pages (static page cache invalidated selectively when dynamic objects move inside page bounds or light transforms change beyond snap threshold) are marked dirty and cleared/allocated in the physical pool.
  - Reuse `PersistentClusterCull` multi-view against dirty VSM page bounds to emit SW/HW Cluster-DAG shadow draws directly into physical VSM tiles (`InterlockedMax` 32-bit atomic depth in compute or multi-viewport hardware depth), feeding crisp high-poly shadows into `VisDeferredLighting` and `ForwardOpaquePass`, with clean policy fallback to M23 `RHICascadedShadows`/`RHILocalShadows` when `VirtualShadowMaps` is disabled or unsupported.

### 4.9 Compute-Deformed Skeletal Nanite, Visual Diagnostics & `AssetLinter` (`M28-G1`, `M28-G2`)
- **Compute-Deformed Skeletal Nanite (`M28-G1`):** Activate `EffectiveSkinningRoute::ComputeDeformedArenaVisBuffer` (`GeometryVisibilityPolicy.cpp:373`) via a pre-raster compute skinning pass (`g_SkinBonePalette` `space6` -> transient deformed arena slot + conservative per-cluster bounding sphere recompute) for opt-in high-poly skeletal Nanite meshes, retaining `space6` VS Forward+ fallback for normal rigs.
- **Nanite Diagnostics & `AssetLinter` (`M28-G2`):**
  - Add `NaniteVisualizeMode` (`None`, `Triangles`, `Clusters`, `DAGLevels`, `HWRasterVsSWRaster`, `OverdrawHeatmap`, `PageStreaming`, `VirtualShadowPages`) rendered via a dedicated visualization pass in `SceneRendering` + exposed in Editor Viewport view-mode menu & Profiler telemetry.
  - Extend `Engine/Cooker/src/AssetLinter.cpp` with geometry/Nanite lint rules `G001`–`G004` (non-manifold/zero-area cluster failure, oversized unstreamed mesh warning, invalid VSM physical cache budget, unsupported `MaterialGraph` VisBuffer fallback telemetry).

---

## 5. Fallback Matrix & Platform Degradation Policy

| Hardware / Config Capability | Effective Geometry & Shadow Route | Notes |
|---|---|---|
| D3D12 `SM 6.6` / Vulkan 1.3 (`SupportsImageInt64Atomics` + `MeshShaders` + `BindlessTier >= 1`) | **Full Nanite:** Quantized `CDAG` v2 + Streaming `VPAG` + Persistent BVH Cull + **64-bit Image SW Raster** + Shared-Vert Mesh Shader HW Raster + Two-Stage Deferred VisResolve (`MaterialGraph`/Cutout/WPO) + **Cluster-DAG VSM** | Peak `10M+` triangle throughput; `0` quad overshading on sub-pixel clusters |
| SM 6.5 (`MeshShaders` + `SupportsBufferInt64Atomics`, no `ImageInt64Atomics`) | Same pipeline using **`RWByteAddressBuffer` 64-bit `InterlockedMax` SW Raster** + Depth Export + VSM | Identical visual output; buffer-atomic SW raster path verified cleanly |
| `SupportsMeshShaderInterface == false` or `SupportsShaderInt64 == false` | **Indexed Indirect VisBuffer** (`LODS` / `CDAG` v2 via `RHIIndirectCommandBatch` + Hardware Indirect Count) + Two-Stage Deferred Resolve + VSM/CSM fallback | Preserves full feature parity on older GPUs |
| `MSAA > 1`, `IsSubCapture`, or `SupportsVisibilityBufferFormats == false` | M23 **`GPUCulledIndexedIndirectLOD`** (`GPUIndirectLOD` + `space3` Clustered Forward+ + M23 CSM/Local Atlas) | Preserved intact from M23 |
| OpenGL `4.5` or `GeometryVisibilityMode::CPUForward` | M23 **`CPUForward`** (`LODS` autoLOD + fixed-slot lighting + diagnostics) | Unchanged compatibility path |
