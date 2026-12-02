# Milestone 28 — Production Nanite Virtual Geometry & Virtual Shadow Maps Plan

- **Status:** Proposed — execution starts only at the explicitly released wave, batch, or checkpoint range.
- **Execution Structure:** **7 Release Waves / 15 Batches (`M28-A0`..`M28-G2`) / 19 Atomic Checkpoints (`M28-A0.1` → `M28-G2.2`)** across Phases `57.0`–`57.6`, covering all **20 canonical requirements (`C28-01`..`C28-20`)**.
- **Baseline:** Post-M23 (`186b52d9`) & Post-M27 (`09bf7f75`) — M23 `Engine/SceneRendering`, `Engine/MaterialGraphCompiler`, `UnifiedGeometryArena` (`space8`), `RHIBindlessRegistry` (`space9`), `ClusterLightCulling` (`space3`), `StaticClusterDAGBuilder` (`KTDC` v3 `LODS`/`MSHL`/`CDAG`), and `VisibilityBufferScenePass` + M24 reserved `space4`/`space8`/`space2`/`DecalReceiverMask` contracts + M27 completed Physics stack.
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Watchdog Governance:** Wrap every multi-second build, CTest, native GPU capture, benchmark, and soak command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary, Scope, Non-Goals & Cross-Milestone Handoffs

Milestone 28 upgrades KiteEngine's M23 Cluster DAG + Visibility Buffer v1 foundation into a **complete, high-throughput, production Nanite Virtual Geometry and Virtual Shadow Map (VSM) subsystem**:

1. **Wave 0 (`M28-A0`–`A1`, Phase `57.0`) — Fast-Path Foundations & Shared-Vertex Mesh Shaders:** Eliminate per-frame bindless material heap churn and duplicate opaque batch rebuilds (`CPU p50` `< 1.0 ms` target on M23 fixtures); extend `RHIDeviceCapabilities` (`SupportsShaderInt64`, `SupportsBufferInt64Atomics`, `SupportsImageInt64Atomics`) and `RenderBackendPolicy`; upgrade `VisBufferMeshShader.hlsl` to single-workgroup shared-vertex transforms (`<= 64` verts / `<= 126` tris) with per-triangle culling.
2. **Wave 1 (`M28-B1`–`B2`, Phase `57.1`) — Two-Stage Deferred VisResolve & Full Material Coverage:** Split `VisBufferResolve.hlsl` into `VisMaterialEvaluate` + `VisDeferredLighting` using transient aliased GBuffer targets (`VisBufferResolve <= M23 GPUIndirectLOD` cost on RTX 3070 1080p); compile `MaterialGraph` compute material bins in `Kite::MaterialGraphCompiler` + `ShaderPrewarmer`; enable Cutout (`alpha-test`) and `WorldPositionOffset` (WPO) programmable VisBuffer rasterization.
3. **Wave 2 (`M28-C1`–`C2`, Phase `57.2`) — Quantized Cluster Compression, N-ary Cluster BVH & Persistent Hierarchical Traversal:** Upgrade `KTDC` v3 `CDAG` to Schema v2 with crack-free boundary-locked vertex quantization (`>= 3.5x` arena compression) and hierarchical Cluster BVH nodes (removing the `4,096`-node mesh ceiling); replace per-instance sequential cut selection with global work-stealing `PersistentClusterCull.hlsl` (`>= 65,536` instances, `>= 524,288` visible clusters) integrated with Two-Phase conservative `max()` Hi-Z.
4. **Wave 3 (`M28-D1`–`D2`, Phase `57.3`) — Hybrid 64-Bit Compute Software Rasterizer:** Route micro-triangle clusters via projected size heuristics to `VisBufferSWRaster.hlsl` using 64-bit atomic `InterlockedMax((Depth << 32) | VisID)` (`RWTexture2D<uint64_t>` + `RWByteAddressBuffer` fallback) matching HW top-left fill rules; unify HW/SW VisBuffer depth via `VisBufferDepthExport` preserving `D32_FLOAT` Forward/Skeletal arbitration.
5. **Wave 4 (`M28-E1`–`E2`, Phase `57.4`) — Virtual Geometry Page Streaming:** Introduce `KTDC` v3 `VPAG` (`64–128 KB` Root + Streaming pages compressed in `KTPK` v2), GPU `PageRequest` priority ring feedback, async `JobSystem` I/O + `NRIStreamer` upload, atomic Page Table + Fixup dependency patching, and weighted LRU VRAM eviction without pop-in or frame drops.
6. **Wave 5 (`M28-F1`–`F2`, Phase `57.5`) — Cluster-DAG Virtual Shadow Maps (VSM):** Implement `16K × 16K` virtual shadow pages (`128 × 128` texels) backed by a bounded physical shadow pool, `VSMMarkPages` depth feedback, selective static/dynamic page caching & invalidation, multi-view Cluster-DAG HW/SW shadow rasterization, and clean fallback to M23 CSM/Local Atlases.
7. **Wave 6 (`M28-G1`–`G2`, Phase `57.6`) — Compute-Deformed Skeletal Nanite, Visual Diagnostics, Linter & 10M+ Scorecard:** Activate `ComputeDeformedArenaVisBuffer` for opt-in high-poly rigs, implement `NaniteVisualizeMode` overlays + Inspector/Profiler controls + Cooker `AssetLinter` `G001`–`G004`, execute the `10M+`-triangle multi-backend (D3D12/Vulkan Debug & Release + OpenGL fallback + `KTPK` v2 streaming) scorecard, and archive `M28_NANITE_SCORECARD.md` & `M28_CLOSURE_REPORT.md`.

**Non-Goals:** Hardware Ray Tracing BLAS/TLAS/SBT shading remains explicitly owned by deferred [M16 Ray Tracing](../MILESTONE_16_RAY_TRACING/PLAN.md) (`RT-01`..`RT-09`); hardware tessellation / procedural displacement maps remain out of scope outside vertex-level `WorldPositionOffset`.

**Cross-Milestone Handoffs:**
- Consumes M21 `KTDC` v3 / `DerivedCacheStore` / `ShaderPrewarmer` / `KTPK` v2, M22 `SceneTransformHistory`, M23 `SceneRendering` / `MaterialGraphCompiler` / `UnifiedGeometryArena` / `space3` / `space8` / `space9`, and M24 reserved `space4` / DBuffer slots.
- Feeds M25 Profiler GPU timestamps/VRAM telemetry and delivers the verified virtualized geometry & VSM pipeline into [M26 Performance Rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md).

---

## 2. Release Waves & Atomic Checkpoint Schedule

### Wave 0 — Fast-Path Foundations & Shared-Vertex Mesh Shaders (`M28-A0.1`..`M28-A1.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-A0.1** | `C28-01` | `RHIBindless.hpp/.cpp`, `VisibilityBufferScenePass.cpp`, `SceneFrameState.cpp`, `RHISceneRenderer.cpp` | Replace per-frame `RegisterMaterialRecord` / `FlushMaterialHeap` / `UnregisterMaterialRecord` churn with persistent revision-keyed bindless material handles (`MaxMaterials >= 8192`); eliminate duplicate `PrepareOpaqueBatches` rebuild; cut `VisBufferDAGSelect` CPU `p50` `< 1.5 ms` on M23 scorecard. |
| **M28-A0.2** | `C28-02` | `RHICommon.hpp`, `RHIDevice.cpp`, `RenderBackendPolicy.hpp/.cpp`, `GeometryVisibilityPolicy.cpp` | Probe `SupportsShaderInt64`, `SupportsBufferInt64Atomics`, `SupportsImageInt64Atomics` on D3D12/Vulkan; add `SoftwareRasterizer64`, `VirtualGeometryStreaming`, `VirtualShadowMaps` to `BackendFeature` & `ResolveEffectiveViewRoute`; verify `<= 64`-DWORD Root Signatures via `ValidateM23PipelineRootSignature`. |
| **M28-A1.1** | `C28-03` | `VisBufferMeshShader.hlsl`, `VisibilityBufferPass.cpp`, `Tests/` | Rewrite `VisBufferMeshShader.hlsl` for 1 cluster (`<= 64` unique verts, `<= 126` tris) per mesh workgroup transforming each shared vertex once (`groupshared float4[64]`), adding per-triangle backface/frustum/degenerate culling + compaction preserving exact `SV_PrimitiveID` parity against indexed reference. |

### Wave 1 — Two-Stage Deferred VisResolve & Full Material Coverage (`M28-B1.1`..`M28-B2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-B1.1** | `C28-04` | `VisMaterialEvaluate.hlsl`, `VisDeferredLighting.hlsl`, `VisibilityBufferPass.*`, `VisibilityBufferScenePass.cpp`, `VisBufferBinning.hlsl` | Split `VisBufferResolve.hlsl` into `VisMaterialEvaluate` (analytic barycentrics + textures + M24 DBuffer -> transient aliased compact GBuffer) and `VisDeferredLighting` (`space3` clustered lights + shadows + IBL/Probes/GI -> HDR), beating M23 `VisBufferResolve` (`19.6 ms` D3D12) and matching `ForwardPBR` parity (`PSNR >= 45 dB`). |
| **M28-B1.2** | `C28-05` | `MaterialGraphHLSL.*`, `MaterialGraphProgram.*`, `ShaderPrewarmer.cpp`, `VisibilityBufferPass.cpp`, `VisibilityBufferScenePass.cpp` | Lower eligible M16 `MaterialGraph` nodes into `space9` compute material bins (`VisMaterialGraphEvaluate_<LayoutHash>`), prewarm into `.kiteshader`, lift `UseMaterialGraph` skip and enable `isSupportedBindlessGraph = true` in `VisibilityBufferScenePass`; verify visual parity vs Forward `MaterialSurface.hlsl`. |
| **M28-B2.1** | `C28-06` | `VisBufferRaster.hlsl`, `VisBufferMeshShader.hlsl`, `VisMaterialEvaluate.hlsl`, `VisibilityBufferScenePass.cpp` | Add programmable VisBuffer raster PSOs for `SurfaceType::Cutout` (`clip(alpha - Cutoff)`) and `WorldPositionOffset` (`MaterialGraph` WPO evaluation replicated consistently during `VisMaterialEvaluate`), removing opaque foliage/WPO meshes from Forward fallback when VisBuffer active. |

### Wave 2 — Quantized Cluster Compression, N-ary Cluster BVH & Persistent Traversal (`M28-C1.1`..`M28-C2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-C1.1** | `C28-07` | `StaticClusterDAG.hpp`, `StaticClusterDAGBuilder.cpp`, `ClusterDAGData.hpp`, `ClusterDAGCommon.hlsli` | Upgrade `KTDC` v3 `CDAG` to Schema v2 (keeping Schema v1 read fallback): per-cluster origin + uniform power-of-two quantization step across exterior seams, `4B` octahedral normals, tangent + UV quantization, `8`-bit local tri indices (`>= 3.5x` compression), and crack-free boundary bit-equality verification. |
| **M28-C1.2** | `C28-07` | `StaticClusterDAGBuilder.cpp`, `ClusterDAGData.hpp`, `ClusterDAGCommon.hlsli`, `DerivedCacheStore` | Build deterministic N-ary `ClusterBVHNode` hierarchy over cluster groups (removing `KITE_CDAG_MAX_GPU_NODES = 4096`), packing multi-million-triangle BVHs cleanly inside `KTDC` v3 / `KTPK` v2 with deterministic unit verification. |
| **M28-C2.1** | `C28-08`, `C28-09` | `PersistentClusterCull.hlsl`, `GPUClusterDAGSelector.*`, `GPUClusterCull.*`, `VisibilityBufferScenePass.cpp` | Replace lane-0 `ClusterDAGCutSelect.hlsl` with global work-stealing `PersistentClusterCull.hlsl` (`>= 65,536` instances, `>= 524,288` visible clusters), BVH subtree Two-Phase `max()` Hi-Z culling + normal-cone culling + cut-error test emitting `SWClusterQueue` & `HWClusterQueue`. |

### Wave 3 — Hybrid 64-Bit Atomic Compute Software Rasterizer (`M28-D1.1`..`M28-D1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-D1.1** | `C28-10`, `C28-11` | `VisBufferSWRaster.hlsl`, `VisibilityBufferPass.*`, `RHITexture.cpp` | Implement 64-bit `InterlockedMax((Depth << 32) | VisID)` compute SW rasterizer (`RWTexture2D<uint64_t>` SM 6.6 + `RWByteAddressBuffer` fallback) using HW-parity top-left sub-pixel edge fill rules, decoding quantized `CDAG` v2 clusters routed below pixel-size threshold (`NaniteSWThresholdPx`). |
| **M28-D1.2** | `C28-10`, `C28-11` | `VisBufferDepthExport.hlsl`, `VisibilityBufferScenePass.cpp`, `VisMaterialEvaluate.hlsl` | Merge SW `VisBuffer64` + HW `RG32_UINT`/`D32_FLOAT` into unified `VisBuffer` and `SceneDepth` (`SV_Depth` export), preserving exact depth arbitration with Forward Skeletal (`space6`), Cutout, Transparent, and `VisMaterialEvaluate`, proving bit-level/image parity vs HW-only reference. |

### Wave 4 — Virtual Geometry Page Streaming (`M28-E1.1`..`M28-E2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-E1.1** | `C28-12`, `C28-13` | `StaticClusterDAGBuilder.cpp`, `VirtualGeometryData.hpp`, `AssetSerializer.cpp`, `ProjectCooker.cpp`, `KTPK` v2 | Partition `CDAG` v2 meshes into always-resident `Root Page` (`Page 0`) + LZ4-compressed `64–128 KB` `Streaming Pages` (`KTDC` v3 `VPAG`) with topological `FixupDependencies`, shipped transparently through `DerivedCacheStore` and `KTPK` v2. |
| **M28-E1.2** | `C28-12`, `C28-13` | `VirtualGeometryStreamer.*`, `UnifiedGeometryArena.*`, `PersistentClusterCull.hlsl`, `VisibilityBufferScenePass.cpp` | Implement fixed-budget VRAM Page Pool (`Default 256 MB`), GPU `PageRequest` ring readback, async `JobSystem` decode + `NRIStreamer` upload, atomic `PageTable` + `HierarchyFixup` patching behind `RHICompletionToken`, coarse resident ancestor fallback, and weighted LRU eviction. |
| **M28-E2.1** | `C28-12`, `C28-13` | `Tests/` (`KiteM28StreamingTests`), `Runtime` | Stress-test rapid camera fly-through & `KTPK` v2 packaged streaming under constrained pool budgets (`32 MB` / `64 MB` VRAM cap), verifying `0` missing-triangle holes, `0` frame crashes, bounded pool memory, and clean reload/device-reset eviction. |

### Wave 5 — Cluster-DAG Virtual Shadow Maps (`M28-F1.1`..`M28-F2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-F1.1** | `C28-14`, `C28-15` | `VirtualShadowMapData.hpp`, `VirtualShadowMapManager.*`, `VSMMarkPages.hlsl` | Define `16K × 16K` virtual shadow page tables (`128 × 128` texel pages) and bounded physical atlas pool; implement `VSMMarkPages` reading `SceneDepth` to mark visible directional clipmap & local-light virtual shadow pages atomically. |
| **M28-F1.2** | `C28-14`, `C28-15` | `VSMPageCache.*`, `VSMClusterRaster.hlsl`, `ShadowPass.cpp`, `VisDeferredLighting.hlsl`, `ForwardPBR.hlsl` | Implement physical page LRU caching + selective dirty invalidation (on moving instances or light snap shifts), multi-view Cluster-DAG HW/SW shadow raster into dirty VSM tiles, and unified VSM sampling in `VisDeferredLighting` & Forward passes with clean CSM/Local Atlas fallback. |
| **M28-F2.1** | `C28-16` | `Tests/` (`KiteM28VSMTests`) | Verify directional clipmaps + local shadow lights against `M23` CSM/Local references, proving static cache hit reuse (`>= 90%` static frames), dynamic mover invalidation accuracy, zero shadow detachment/acne regressions, and physical pool overflow safety. |

### Wave 6 — Compute Skeletal Nanite, Visual Diagnostics, Linter & 10M+ Scorecard (`M28-G1.1`..`M28-G2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-G1.1** | `C28-17` | `ComputeSkinningArena.*`, `VisBufferSkeletalSkin.hlsl`, `VisibilityBufferScenePass.cpp`, `RenderWorld.hpp` | Activate `EffectiveSkinningRoute::ComputeDeformedArenaVisBuffer` for opt-in high-poly skeletal meshes: compute skinning + cluster AABB refit feeding Nanite HW/SW raster while keeping normal rigs cleanly on `space6` Forward+. |
| **M28-G2.1** | `C28-18`, `C28-19` | `NaniteVisualizePass.*`, `AssetLinter.cpp`, `DebugPanel.cpp`, `EditorLayer.cpp`, `Tests/` | Add `NaniteVisualizeMode` (`Triangles`, `Clusters`, `DAGLevels`, `HWRasterVsSWRaster`, `Overdraw`, `PageStreaming`, `VirtualShadowPages`) + Editor Viewport dropdown & Telemetry panel; add `AssetLinter` rules `G001`–`G004` enforcing cooked geometry & streaming budgets. |
| **M28-G2.2** | `C28-20` | `Tests/` (`KiteM28NaniteScorecardTests`), `docs/reviews/M28_NANITE_SCORECARD.md`, `docs/reviews/M28_CLOSURE_REPORT.md` | Execute full D3D12/Vulkan Debug & Release verification, `10M+`-triangle 1,000-frame soak (`SW+HW` vs `HW-only` vs `GPUIndirectLOD`), OpenGL `4.5` compatibility, `verify_runtime_export.py` (`KTPK` v2 streaming + VSM), `check_architecture.py`, and publish final scorecard & closure report. |

---

## 3. Granular Phase Checklists (`Phase 57.0`–`57.6`)

### Phase 57.0 — Fast-Path Foundations & Shared-Vertex Mesh Shaders (`Wave 0`)
- [ ] **M28-A0.1 (`C28-01`) — Persistent Bindless Material Cache & Single-Pass Opaque Batch Prep:**
  - Replace per-frame `RegisterMaterialRecord` / `FlushMaterialHeap` / `UnregisterMaterialRecord` loops in [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp) with a persistent generation-tracked material cache updated only when materials are created, modified, or destroyed (`RHICompletionToken` retirement).
  - Raise default `RHIBindlessDesc::MaxMaterials` to `>= 8192` within tier budgets and remove redundant `PrepareOpaqueBatches` calls.
  - **Acceptance:** `VisBufferDAGSelect` CPU `p50` drops below `1.5 ms` on M23's `LayeredOverdraw48Lights` fixture with `0` bindless leaks over `1,000` frames and identical rendered output.
- [ ] **M28-A0.2 (`C28-02`) — Int64 Atomic Probes, `RenderBackendPolicy` Extensions & Root Signature Invariant:**
  - Probe `SupportsShaderInt64`, `SupportsBufferInt64Atomics`, `SupportsImageInt64Atomics` on D3D12 (`SM 6.6`) and Vulkan (`1.3`) in [`RHIDevice`](../../../Engine/RHI/include/Kite/RHI/RHIDevice.hpp).
  - Add `SoftwareRasterizer64`, `VirtualGeometryStreaming`, and `VirtualShadowMaps` to `BackendFeature` in [`RenderBackendPolicy.hpp`](../../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp) with explicit downgrade paths.
  - **Acceptance:** `ValidateM23PipelineRootSignature` confirms all new/updated pipeline families remain strictly `<= 64` DWORDs without colliding with M24's reserved `space4`/`space8`/`space2` slots.
- [ ] **M28-A1.1 (`C28-03`) — Shared-Vertex Mesh Shader & Per-Triangle Culling:**
  - Refactor [`VisBufferMeshShader.hlsl`](../../../Engine/Resources/Shaders/VisBufferMeshShader.hlsl) to transform `<= 64` unique cluster vertices once in `groupshared` memory, run per-triangle backface/frustum/degenerate culling across `<= 126` triangles per group, compact active triangles, and emit original cluster primitive IDs.
  - **Acceptance:** `KiteMeshShaderVisibilityTests` verifies exact pixel/ID parity against the indexed visibility reference while eliminating per-triangle vertex duplication (`VertexTransforms <= UniqueClusterVertices`).

### Phase 57.1 — Two-Stage Deferred VisResolve & Full Material Coverage (`Wave 1`)
- [ ] **M28-B1.1 (`C28-04`) — Split `VisMaterialEvaluate` & `VisDeferredLighting` Passes:**
  - Replace the single-pass `VisBufferResolve.hlsl` mega-kernel with `VisMaterialEvaluate` (material attribute + derivative reconstruction + M24 DBuffer blend -> transient aliased GBuffer targets) and `VisDeferredLighting` (`space3` clustered lights + shadows + IBL/Probes/GI -> HDR).
  - Preserve `ReceiverNormal`, `ReceiverMaterial`, `ReceiverMotionValidity`, and `CorrespondenceID` outputs identically for TAA/SSR/M16 contracts.
  - **Acceptance:** On M23's 1080p RTX 3070 workloads (`LayeredOverdraw48Lights` and `CloseToFarSubpixel`), combined `VisMaterialEvaluate + VisDeferredLighting` beats legacy `VisBufferResolve` (`19.6 ms` D3D12) and achieves parity (`PSNR >= 45 dB`) against `ForwardPBR`.
- [ ] **M28-B1.2 (`C28-05`) — Bindless `MaterialGraph` Visibility Resolve & Prewarm Integration:**
  - Extend `Kite::MaterialGraphCompiler` and [`ShaderPrewarmer.cpp`](../../../Engine/Cooker/src/ShaderPrewarmer.cpp) to compile and cache `VisMaterialGraphEvaluate_<LayoutHash>` compute permutations reading `space9` bindless resources.
  - Remove the `UseMaterialGraph` skip and hardcoded `isSupportedBindlessGraph = false` in [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp).
  - **Acceptance:** Eligible M16 Material Graphs render inside Visibility Buffer with zero fallback warnings and match Forward `MaterialSurface.hlsl` within frozen PSNR/channel tolerances on D3D12 & Vulkan (loose & `KTPK` v2 DXC-free runtime).
- [ ] **M28-B2.1 (`C28-06`) — Cutout (`Alpha-Test`) & `WorldPositionOffset` Programmable VisBuffer Raster:**
  - Support alpha-tested `SurfaceType::Cutout` (foliage/fences) and `MaterialGraph` `WorldPositionOffset` in programmable VisBuffer raster PSOs (`VS`/`PS` and `MS`), replicating WPO deformation cleanly inside `VisMaterialEvaluate` derivatives & motion vectors.
  - **Acceptance:** Foliage cutout and animated-WPO meshes write accurate `VisID` and motion validity into the Visibility Buffer without silhouette artifacts or Forward double-drawing.

### Phase 57.2 — Quantized Cluster Compression, N-ary BVH & Persistent Traversal (`Wave 2`)
- [ ] **M28-C1.1 (`C28-07`) — Crack-Free Quantized Cluster Vertex Encoding (`CDAG` v2):**
  - Encode cluster vertices relative to per-cluster integer origin using a uniform mesh quantization grid locking exterior seam vertices bit-identically, `4B` octahedral normals, quantized tangent/UVs, and `8`-bit local triangle indices inside `KTDC` v3 `CDAG` Schema v2 (retaining v1 compatibility fallback).
  - **Acceptance:** Achieves `>= 3.5x` geometry arena byte reduction versus 64-byte `RHIVertex3D` + `12 B/tri` indices, with `0` boundary-seam crack deltas across adjacent clusters at differing LODs.
- [ ] **M28-C1.2 (`C28-07`) — Deterministic N-ary Cluster BVH Hierarchy (`ClusterBVHNode`):**
  - Replace flat root lists and `4,096`-node bounds in [`StaticClusterDAGBuilder.cpp`](../../../Engine/Asset/src/StaticClusterDAGBuilder.cpp) and [`ClusterDAGCommon.hlsli`](../../../Engine/Resources/Shaders/ClusterDAGCommon.hlsli) with a compact N-ary BVH over cluster groups inside `KTDC` v3 / `KTPK` v2.
  - **Acceptance:** Successfully cooks, validates, and serializes single meshes exceeding `1,000,000` triangles deterministically.
- [ ] **M28-C2.1 (`C28-08`, `C28-09`) — Global Work-Stealing `PersistentClusterCull` & Two-Phase Hi-Z Subtree Culling:**
  - Replace lane-0 `ClusterDAGCutSelect.hlsl` with persistent work-stealing `PersistentClusterCull.hlsl` supporting `>= 65,536` instances and `>= 524,288` output clusters, culling BVH inner nodes against Frustum & conservative `max()` Hi-Z in Phase 1/Phase 2 and routing leaves to `SWClusterQueue` or `HWClusterQueue`.
  - **Acceptance:** Zero node/cluster queue corruption on `1M+`-triangle meshes and `10,000+` instances; exact equivalence to CPU oracle cuts under disabled occlusion.

### Phase 57.3 — Hybrid 64-Bit Compute Software Rasterizer (`Wave 3`)
- [ ] **M28-D1.1 (`C28-10`, `C28-11`) — 64-Bit Atomic Compute Micro-Polygon Rasterizer (`VisBufferSWRaster.hlsl`):**
  - Implement sub-pixel fixed-point edge rasterization in compute using `InterlockedMax((Depth << 32) | VisID)` via `RWTexture2D<uint64_t>` (SM 6.6 / Vulkan `shaderImageInt64Atomics`) and `RWByteAddressBuffer` 64-bit atomic fallback, matching hardware top-left fill conventions and classifying micro-triangles below `NaniteSWThresholdPx`.
  - **Acceptance:** Dense sub-pixel meshes (`< 4 px` avg triangle area) render watertight (`0` missing pixels along shared edges) faster than HW rasterization with `0` RHI validation errors on D3D12 and Vulkan.
- [ ] **M28-D1.2 (`C28-10`, `C28-11`) — Unified HW/SW `VisBufferDepthExport` & Arbitration:**
  - Merge SW `VisBuffer64` depth/VisID with HW `RG32_UINT`/`D32_FLOAT` targets cleanly before `VisMaterialEvaluate`, preserving hardware `SceneDepth` for Skeletal `space6`, Cutout, Transparent, SSAO/GTAO, SSR, and VSM page marking.
  - **Acceptance:** Seamless pixel depth transitions across adjacent SW-rasterized and HW-rasterized clusters with `0` z-fighting or receiver-depth mismatch.

### Phase 57.4 — Virtual Geometry Page Streaming (`Wave 4`)
- [ ] **M28-E1.1 (`C28-12`, `C28-13`) — Offline `VPAG` Partitioning (`64–128 KB`) & Fixup Tables (`KTPK` v2):**
  - Partition `CDAG` v2 hierarchies into an always-resident `Root Page` + LZ4-compressed `64–128 KB` `Streaming Pages` with dependency fixup tables serialized cleanly through `DerivedCacheStore` and `KTPK` v2.
  - **Acceptance:** Cooker produces deterministic `VPAG` layouts passing CRC/header integrity and `KTPK` v2 mount verification.
- [ ] **M28-E1.2 (`C28-12`, `C28-13`) — GPU Feedback Requests, Async `JobSystem` I/O, Atomic Page Table Patch & LRU Pool:**
  - Emit prioritized `PageRequests` from `PersistentClusterCull`, decode requested pages asynchronously on `JobSystem` workers, stream into the fixed-budget VRAM Page Pool via `NRIStreamer`, apply dependency-checked atomic page-table fixups on completion, and evict cold pages via weighted LRU.
  - **Acceptance:** Coarser resident ancestors remain visible whenever finer pages are in-flight or evicted (`0` blank frames or cracks).
- [ ] **M28-E2.1 (`C28-12`, `C28-13`) — Streaming Stress & Device Reset Verification (`KiteM28StreamingTests`):**
  - Run automated camera fly-through tests under tight pool caps (`32 MB` / `64 MB` VRAM) across loose `.kitebin` and `KTPK` v2 packages, including mid-stream asset unload and simulated device reset recovery.
  - **Acceptance:** Zero VRAM leaks (`PagePoolUsed <= Budget`), zero crashes, and clean page convergence within bounded frames on both D3D12 and Vulkan.

### Phase 57.5 — Cluster-DAG Virtual Shadow Maps (`Wave 5`)
- [ ] **M28-F1.1 (`C28-14`, `C28-15`) — Virtual Shadow Page Table, Physical Pool & Depth-Driven `VSMMarkPages`:**
  - Implement `16K × 16K` virtual page tables (`128 × 128` pages) and bounded physical shadow page pool, reading `SceneDepth` to mark only camera-visible directional clipmap and local-light shadow pages.
  - **Acceptance:** Virtual-to-physical page allocation never overflows bounded pool budgets even when dozens of local lights overlap.
- [ ] **M28-F1.2 (`C28-14`, `C28-15`) — Page Caching, Invalidation, Cluster-DAG Shadow Raster & Lighting Sampling:**
  - Cache static VSM pages across frames with selective dirty invalidation on dynamic movers/lights, rasterize dirty VSM tiles via Cluster-DAG HW/SW path (`InterlockedMax` depth), and wire VSM shadow lookup cleanly into `VisDeferredLighting` & `ForwardPBR` with fallback to M23 CSM/Local Atlases.
  - **Acceptance:** Static camera scenes maintain `>= 90%` cached VSM pages/frame while dynamic shadow casters update immediately with crisp sub-pixel silhouette detail.
- [ ] **M28-F2.1 (`C28-16`) — VSM Multi-Backend Parity & Regression Gate (`KiteM28VSMTests`):**
  - Verify directional clipmaps + local spot/point VSM pages against CSM/Local Atlas references, testing page exhaustion fallback, invalidation accuracy, and `0` RHI validation errors on D3D12 & Vulkan.
  - **Acceptance:** All VSM parity and stress assertions pass in Debug & Release.

### Phase 57.6 — Compute Skeletal Nanite, Visual Diagnostics, Linter & 10M+ Scorecard (`Wave 6`)
- [ ] **M28-G1.1 (`C28-17`) — Compute-Deformed Skeletal Nanite (`ComputeDeformedArenaVisBuffer`):**
  - Implement pre-raster compute skinning (`g_SkinBonePalette` `space6`) into transient deformed arena slots with per-cluster conservative bounding sphere refits for opt-in high-poly skeletal meshes, preserving normal `space6` VS Forward+ fallback.
  - **Acceptance:** Deformed high-poly skeletal meshes write valid `VisID` and accurate temporal motion vectors without bind-pose mismatch or clipping artifacts.
- [ ] **M28-G2.1 (`C28-18`, `C28-19`) — Nanite Debug Visualizers, Telemetry & `AssetLinter` `G001`–`G004`:**
  - Implement `NaniteVisualizeMode` (`Triangles`, `Clusters`, `DAGLevels`, `HWRasterVsSWRaster`, `Overdraw`, `PageStreaming`, `VirtualShadowPages`) in `SceneRendering` + Editor Viewport dropdown + Profiler metrics; add Cooker lint rules `G001`–`G004`.
  - **Acceptance:** Headless GPU capture verifies every view mode renders clean diagnostics and `KiteCooker` flags geometry/streaming lint diagnostics accurately.
- [ ] **M28-G2.2 (`C28-20`) — 10M+-Triangle Multi-Backend Scorecard & Milestone Closure:**
  - Execute `KiteM28NaniteScorecardTests` (`10M+` scene triangles across instanced & unique high-poly assets, `1,000` frames D3D12 & Vulkan Release + Debug sanity), OpenGL `4.5` compatibility, `verify_runtime_export.py` (`KTPK` v2 streaming + VSM), and `check_architecture.py` (`0` violations); archive `docs/reviews/M28_NANITE_SCORECARD.md` and `docs/reviews/M28_CLOSURE_REPORT.md`.
  - **Acceptance:** `100%` pass across all M28 + M23–M27 regression suites in Debug and Release, verified VRAM streaming cap compliance, and measured speedup over M23 v1 Visibility Buffer.

---

## 4. Canonical Requirement Traceability Matrix (`C28-01`..`C28-20`)

| Req ID | Requirement Summary | Owning Checkpoints | Architecture Section | Verification Suite | Status |
|---|---|---|---|---|---|
| `C28-01` | Persistent bindless material cache & elimination of duplicate per-frame opaque batch prep | `M28-A0.1` | §4.1 | `KiteM28ContractAndPolicyTests`, `KiteM23AcceptanceAndScorecardTests` | Pending |
| `C28-02` | Explicit 64-bit atomic RHI probes, `RenderBackendPolicy` feature flags, and `<= 64`-DWORD Root Sig + M24 ABI compliance | `M28-A0.2` | §2.2, §2.3 | `KiteM28ContractAndPolicyTests`, `ArchitectureBoundaryChecks` | Pending |
| `C28-03` | Single-workgroup shared-vertex Mesh Shader (`<= 64` verts / `<= 126` tris) with per-triangle culling | `M28-A1.1` | §4.2 | `KiteMeshShaderVisibilityTests`, `KiteM23HybridVisibilityIntegrationTests` | Pending |
| `C28-04` | Two-stage deferred VisBuffer resolve (`VisMaterialEvaluate` + `VisDeferredLighting`) with transient GBuffer & M24 DBuffer parity | `M28-B1.1` | §4.3 | `KiteM28ResolveAndMaterialsTests`, `KiteM23AcceptanceAndScorecardTests` | Pending |
| `C28-05` | Bindless `MaterialGraph` compute bin lowering (`VisMaterialGraphEvaluate`) + `ShaderPrewarmer` `.kiteshader` parity | `M28-B1.2` | §4.3 | `KiteM28ResolveAndMaterialsTests`, `KiteShaderPrewarmTests` | Pending |
| `C28-06` | Cutout (`alpha-test`) and `WorldPositionOffset` (WPO) programmable VisBuffer raster + matching resolve derivatives | `M28-B2.1` | §4.3 | `KiteM28ResolveAndMaterialsTests` | Pending |
| `C28-07` | Crack-free quantized cluster vertex compression (`CDAG` v2, `>= 3.5x`) and N-ary Cluster BVH (`1M+` tris/mesh) | `M28-C1.1`, `M28-C1.2` | §4.4 | `KiteM28ClusterCookerTests`, `DerivedCacheUnitTests` | Pending |
| `C28-08` | Persistent global work-stealing hierarchical BVH GPU traversal (`>= 65,536` instances, `>= 524,288` clusters) | `M28-C2.1` | §4.5 | `KiteClusterDAGTests`, `KiteM28RasterAndCullTests` | Pending |
| `C28-09` | Subtree Two-Phase conservative `max()` Hi-Z occlusion + normal-cone culling feeding SW/HW cluster queues | `M28-C2.1` | §4.5 | `KiteClusterConeAndHiZTests`, `KiteM28RasterAndCullTests` | Pending |
| `C28-10` | 64-bit `InterlockedMax` compute Software Rasterizer (`Texture2D<uint64_t>` + `RWByteAddressBuffer` fallback) & size heuristic | `M28-D1.1`, `M28-D1.2` | §4.6 | `KiteM28RasterAndCullTests` | Pending |
| `C28-11` | Unified HW/SW `VisBufferDepthExport` preserving `D32_FLOAT` arbitration & top-left edge parity | `M28-D1.1`, `M28-D1.2` | §4.6 | `KiteM28RasterAndCullTests`, `KiteM23HybridVisibilityIntegrationTests` | Pending |
| `C28-12` | `KTDC` v3 `VPAG` (`Root Page` + LZ4 `64–128 KB` `Streaming Pages` + `FixupDependencies`) across `DerivedCacheStore` & `KTPK` v2 | `M28-E1.1`, `M28-E1.2`, `M28-E2.1` | §4.7 | `KiteM28StreamingTests`, `KitePackagedProductTests` | Pending |
| `C28-13` | GPU `PageRequest` feedback, async `JobSystem` + `NRIStreamer` upload, atomic page-table patching & LRU eviction | `M28-E1.1`, `M28-E1.2`, `M28-E2.1` | §4.7 | `KiteM28StreamingTests` | Pending |
| `C28-14` | Virtual Shadow Map `16K × 16K` page tables, bounded physical pool & depth-driven `VSMMarkPages` | `M28-F1.1`, `M28-F1.2` | §4.8 | `KiteM28VSMTests` | Pending |
| `C28-15` | Selective static/dynamic VSM page caching + invalidation & multi-view Cluster-DAG HW/SW shadow rasterization | `M28-F1.1`, `M28-F1.2` | §4.8 | `KiteM28VSMTests` | Pending |
| `C28-16` | Multi-backend VSM parity (directional clipmaps + local lights) with clean M23 CSM/Local Atlas fallback | `M28-F2.1` | §4.8 | `KiteM28VSMTests`, `verify_runtime_export.py` | Pending |
| `C28-17` | Compute-deformed skeletal Nanite (`ComputeDeformedArenaVisBuffer`) + per-cluster AABB refit & `space6` fallback | `M28-G1.1` | §4.9 | `KiteM28SkeletalNaniteTests`, `KiteSkinnedRenderingTests` | Pending |
| `C28-18` | Editor `NaniteVisualizeMode` diagnostic overlays (`Triangles`, `Clusters`, `DAGLevels`, `HW vs SW`, `VSM`, `Streaming`) | `M28-G2.1` | §4.9 | `KiteM28DiagnosticsAndLintTests` | Pending |
| `C28-19` | Cooker `AssetLinter` rules `G001`–`G004` + Profiler Nanite telemetry exposure | `M28-G2.1` | §4.9 | `KiteM28DiagnosticsAndLintTests`, `KiteCookerLintTests` | Pending |
| `C28-20` | Integrated `10M+`-triangle 1,000-frame Debug & Release multi-backend scorecard, OpenGL fallback & packaged `KTPK` v2 closure | `M28-G2.2` | §5 | `KiteM28NaniteScorecardTests`, `verify_runtime_export.py`, `M28_CLOSURE_REPORT.md` | Pending |

---

## 5. Verification Matrix, Watchdog Commands & Scale Scorecard Gates

### 5.1 Required Target Test Suites

- **CPU Unit Suites:** `KiteM28ContractAndPolicyTests`, `KiteM28ClusterCookerTests`, `KiteM28DiagnosticsAndLintTests`, plus existing `KiteCookerLintTests`, `DerivedCacheUnitTests`, `ArchitectureBoundaryChecks`, `SceneCodecUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests`.
- **Native GPU & Packaged Parity Suites (`D3D12` & `Vulkan`, Debug & Release):** `KiteM28ResolveAndMaterialsTests`, `KiteM28RasterAndCullTests`, `KiteM28StreamingTests`, `KiteM28VSMTests`, `KiteM28SkeletalNaniteTests`, `KiteShaderPrewarmTests`, `KitePackagedProductTests`, plus all M23/M24 suites (`KiteM23HybridVisibilityIntegrationTests`, `KiteClusterDAGTests`, `KiteMeshShaderVisibilityTests`, `KiteClusterConeAndHiZTests`).
- **Consolidated `10M+`-Triangle Nanite Scale Scorecard (`KiteM28NaniteScorecardTests` -> `docs/reviews/M28_NANITE_SCORECARD.md`):**
  - Evaluates `>= 10,000,000` source triangles at `1080p` and `1440p` across `Full Nanite (SW+HW+Streaming+VSM)`, `HW-MeshOnly`, `IndexedVisibility`, `GPUIndirectLOD`, and OpenGL `4.5` (`CPUForward`) on D3D12 and Vulkan (`1,000` measured frames, `0` RHI validation errors, `VRAM <= Budget`, non-positive steady-state memory delta, and measured VisResolve GPU speedup vs M23 v1 baseline).

### 5.2 Mandatory Watchdog Verification Commands

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- cmake --build build --config Debug --parallel 16
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Debug -R "^(M28|KiteM28|M23|KiteM23|Architecture|DerivedCache|KiteCookerLint).*" --output-on-failure
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- cmake --build build --config Release --parallel 16
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Release -R "^(M28|KiteM28|M23|KiteM23|Architecture|DerivedCache|KiteCookerLint).*" --output-on-failure
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- python scripts/verify_runtime_export.py --configuration Release --output build/agent-runs/m28-export build/Editor/Release/KiteEditor.exe
```

### 5.3 Deliverables
- `docs/reviews/M28_NANITE_SCORECARD.md` — full multi-backend `10M+`-triangle per-pass timings, streaming convergence metrics, and VSM cache hit/invalidation measurements.
- `docs/reviews/M28_CLOSURE_REPORT.md` — consolidated commit ledger, `C28-01`..`C28-20` traceability audit, Debug/Release verification results, and explicit `NOT RUN` ledger if any interactive UI checks remain manual.
