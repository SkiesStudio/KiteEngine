# Milestone 28 — Production Nanite Virtual Geometry Plan

- **Status:** Proposed — execution starts only at the explicitly released wave, batch, or checkpoint range.
- **Execution Structure:** **6 Release Waves / 13 Batches (`M28-A0`..`M28-F2`) / 21 Atomic Checkpoints (`M28-A0.1` → `M28-F2.2`)** across Phases `57.0`–`57.5`, covering all **18 canonical requirements (`C28-01`..`C28-18`)**.
- **Baseline:** Post-M23 (`186b52d9`) & Post-M27 (`09bf7f75`) — M23 `Engine/SceneRendering`, `Engine/MaterialGraphCompiler`, `UnifiedGeometryArena` (`space8`), `RHIBindlessRegistry` (`space9`), `ClusterLightCulling` (`space3`), `StaticClusterDAGBuilder` (`KTDC` v3 `LODS`/`MSHL`/`CDAG`), and `VisibilityBufferScenePass` + M24 reserved `space4`/`space8`/`space2`/`DecalReceiverMask` contracts + M27 completed Physics stack.
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Companion Follow-On:** Cluster-DAG Virtual Shadow Maps and Opt-In Compute Skeletal Nanite live in [**Milestone 29**](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) (`Phase 58`).
- **Watchdog Governance:** Wrap every multi-second build, CTest, native GPU capture, benchmark, and soak command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary, Scope, Non-Goals & Cross-Milestone Handoffs

Milestone 28 upgrades KiteEngine's M23 Cluster DAG + Visibility Buffer v1 foundation into a **complete, high-throughput, production Nanite Virtual Geometry subsystem** (executed ahead of M24 Probes/Decals and M29 Virtual Shadow Maps so later milestones integrate cleanly without rework):

1. **Wave 0 (`M28-A0`–`A1`, Phase `57.0`) — Fast-Path Foundations, Bounded NRI Int64 Patch & Shared-Vertex Mesh Shaders:** Eliminate per-frame bindless material heap churn and duplicate opaque batch rebuilds (isolated `VisibilityBufferScenePass` / `VisBufferDAGSelect` CPU `< 1.0–1.5 ms` on M23 fixtures); apply bounded `ThirdParty/NRI` patch (`R64_UINT`, `VK_EXT_shader_image_atomic_int64`, granular `atomicsBufferI64`/`atomicsImageI64`/`atomicsSharedI64`) and extend `RHIDeviceCapabilities` + `RenderBackendPolicy`; upgrade `VisBufferMeshShader.hlsl` to single-workgroup shared-vertex transforms (`<= 64` verts / `<= 126` tris) with per-triangle culling and unified 32-bit `R32_UINT` `packedVisID` (`25+7` bit, cutting HW VisBuffer bandwidth 50%).
2. **Wave 1 (`M28-B1`–`B2`, Phase `57.1`) — Two-Stage Deferred VisResolve & Full Material Coverage:** Split `VisBufferResolve.hlsl` into `VisMaterialEvaluate` + `VisDeferredLighting` using transient aliased extended GBuffer targets (preserving M15/M16 Clearcoat/Anisotropy/Sheen parity `PSNR >= 45 dB` and reserving M24 `space4`/`space8`/`space2` ABI slots); compile `MaterialGraph` compute material bins in `Kite::MaterialGraphCompiler` + `ShaderPrewarmer`; enable `SurfaceType::Cutout` (`alpha-test`) and `WorldPositionOffset` (`MaxWPOExtent` + dual-time WPO) programmable VisBuffer rasterization across atomic checkpoints.
3. **Wave 2 (`M28-C1`–`C2`, Phase `57.2`) — Quantized Cluster Compression, N-ary Cluster BVH & Multi-Pass `DispatchIndirect` Traversal:** Upgrade `KTDC` v3 `CDAG` to Schema v2 with crack-free boundary-locked vertex quantization (`>= 3.5x` arena compression) and hierarchical N-ary `ClusterBVHNode` (lifting the `4,096`-node mesh ceiling); replace lane-0 `ClusterDAGCutSelect.hlsl` with deadlock-free Multi-Pass `DispatchIndirect` BVH traversal (`NodeQueueA <-> NodeQueueB`, `<= 10` passes, `>= 65,536` instances, `>= 524,288` visible clusters) integrated with Two-Phase conservative `max()` Hi-Z subtree culling, normal-cone culling, and `SW`/`HW`/`Programmable` queue routing.
4. **Wave 3 (`M28-D1`–`D2`, Phase `57.3`) — Hybrid 64-Bit `InterlockedMin` Standard-Z Compute Software Rasterizer:** Route micro-triangle clusters via projected size heuristics to `VisBufferSWRaster.hlsl` using Standard-Z **`InterlockedMin((asuint(depth) << 32) | packedVisID)`** (`RWTexture2D<uint64_t>` via NRI `R64_UINT` + `RWByteAddressBuffer` 8×8 tile-swizzled fallback) matching HW top-left fill rules; unify HW/SW VisBuffer depth via `VisBufferDepthExport` preserving `D32_FLOAT` Forward/Skeletal `space6`/Transparent arbitration.
5. **Wave 4 (`M28-E1`–`E2`, Phase `57.4`) — Virtual Geometry Fixed-Slot `VPAG` Page Streaming:** Introduce `KTDC` v3 `VPAG` (`Root Page` + LZ4-compressed `64–128 KB` `Streaming Pages` + `FixupDependencies` in `KTPK` v2), a zero-fragmentation `FixedSlotPagePool` (`Default 256 MB` of `128 KB` slots, separate from `UnifiedGeometryArena`), GPU `PageRequest` priority ring feedback, async `JobSystem` I/O + `NRIStreamer` upload, dependency-checked atomic `PageTable` & `HierarchyFixup` patching behind `RHICompletionToken`, coarse resident ancestor fallback, and weighted LRU eviction.
6. **Wave 5 (`M28-F1`–`F2`, Phase `57.5`) — Visual Diagnostics, `AssetLinter` `G001`–`G004` & `10M+`-Triangle Scorecard:** Implement `NaniteVisualizeMode` overlays (`Triangles`, `Clusters`, `DAGLevels`, `HWRasterVsSWRaster`, `OverdrawHeatmap`, `PageStreaming`) + Viewport controls & `RenderDiagnostics` telemetry + Cooker `AssetLinter` `G001`–`G004`; execute the `10M+`-triangle multi-backend (D3D12/Vulkan Debug & Release, `R64_UINT` + buffer fallback, OpenGL `4.5` compatibility, `KTPK` v2 streaming) scorecard, and archive `M28_NANITE_SCORECARD.md` & `M28_CLOSURE_REPORT.md`.

**Non-Goals:** Hardware Ray Tracing BLAS/TLAS/SBT shading remains explicitly owned by deferred [M16 Ray Tracing](../MILESTONE_16_RAY_TRACING/PLAN.md) (`RT-01`..`RT-09`); Cluster-DAG Virtual Shadow Maps and Opt-In Compute Skeletal Nanite are owned by [Milestone 29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) (`Phase 58`); hardware tessellation / procedural displacement maps remain out of scope outside vertex-level `WorldPositionOffset`.

**Cross-Milestone Handoffs:**
- Consumes M21 `KTDC` v3 / `DerivedCacheStore` / `ShaderPrewarmer` / `KTPK` v2, M22 `SceneTransformHistory`, and M23 `SceneRendering` / `MaterialGraphCompiler` / `UnifiedGeometryArena` / `space3` / `space8` / `space9`.
- Preserves M24 reserved ABI slots (`space4 t9..t15`, `t8 space8`, `u5..u6 space2`, `GPUInstanceData::ClusterAndReserved.w`) so [M24 Advanced Scene Rendering](../MILESTONE_24_SCENE_RENDERING/PLAN.md) integrates Probes & Decals directly onto `VisMaterialEvaluate` + `VisDeferredLighting` without rework.
- Feeds M25 Profiler GPU timestamps/VRAM telemetry, feeds virtualized `CDAG` v2 / `VPAG` streaming into **M29 (VSM & Compute Skeletal Nanite)**, and delivers verified geometry foundations into [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md).

---

## 2. Release Waves & Atomic Checkpoint Schedule

### Wave 0 — Fast-Path Foundations, NRI Int64 Patch & Shared-Vertex Mesh Shaders (`M28-A0.1`..`M28-A1.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-A0.1** | `C28-01` | `RHIBindless.hpp/.cpp`, `VisibilityBufferScenePass.cpp`, `SceneFrameState.cpp`, `RHISceneRenderer.cpp` | Replace per-frame `RegisterMaterialRecord` / `FlushMaterialHeap` / `UnregisterMaterialRecord` churn with persistent revision-keyed bindless material handles (`MaxMaterials >= 8192`); eliminate duplicate `PrepareOpaqueBatches` rebuild; cut isolated `VisibilityBufferScenePass` / `VisBufferDAGSelect` CPU `p50` `< 1.5 ms` on M23 scorecard with `0` bindless leaks over `1,000` frames. |
| **M28-A0.2** | `C28-02` | `ThirdParty/NRI/{NRIDescs.h,SharedExternal.hpp,ConversionVK.hpp,ConversionMetal.hpp,DeviceVK.hpp,DeviceD3D12.hpp,DeviceD3D11.hpp,DeviceMetal.hpp}`, `RHICommon.hpp`, `RHIDevice.cpp`, `RHITexture.hpp`, `RHIShader.cpp`, `RenderTransientGraph.cpp`, `RenderBackendPolicy.hpp/.cpp`, `GeometryVisibilityPolicy.cpp`, `Test_RHIIndirectFoundation.cpp` | Apply bounded NRI patch (append-only `nri::Format::R64_UINT`, `VK_EXT_shader_image_atomic_int64`, granular `atomicsBufferI64`/`atomicsImageI64`/`atomicsSharedI64`, explicit `DeviceD3D12::GetFormatSupport`/`DeviceVK::GetFormatSupport(R64_UINT)`, remove premature `DeviceD3D12.hpp:822` overwrite); map into `RHIDeviceCapabilities` (gated by `GetFormatSupport`), `RHITextureFormat::R64_UINT` (`bpp = 8`), `RenderTransientGraph.cpp`, and conditional DXC SPIR-V SM `6_6` image-int64 extension; add `SoftwareRasterizer64` & `VirtualGeometryStreaming` to `BackendFeature`; pass live D3D12 & Vulkan `InterlockedMin` GPU probes on both `RWTexture2D<uint64_t>` (`R64_UINT`) and `RWByteAddressBuffer::InterlockedMin64` (`0` validation errors) + `KiteM28ContractAndPolicyTests`. |
| **M28-A1.1** | `C28-03` | `VisBufferMeshShader.hlsl`, `VisBufferRaster.hlsl`, `VisibilityBufferData.hpp`, `VisibilityBufferPass.cpp`, `Tests/` | Rewrite `VisBufferMeshShader.hlsl` for 1 cluster (`<= 64` unique verts, `<= 126` tris) per mesh workgroup transforming each shared vertex once (`groupshared float4[64]`), adding per-triangle backface/frustum/degenerate/sub-pixel culling + wave compaction; switch HW VisBuffer to unified 32-bit `R32_UINT` `packedVisID = ((cluster + 1) << 7) | triIdx` (50% target bandwidth cut); pass `KiteMeshShaderVisibilityTests`. |

### Wave 1 — Two-Stage Deferred VisResolve & Full Material Coverage (`M28-B1.1`..`M28-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-B1.1** | `C28-04` | `VisMaterialEvaluate.hlsl`, `VisDeferredLighting.hlsl`, `VisibilityBufferPass.*`, `VisibilityBufferScenePass.cpp`, `VisBufferBinning.hlsl` | Split `VisBufferResolve.hlsl` into `VisMaterialEvaluate` (analytic barycentrics + textures + extended transient aliased GBuffer `GBuffer0..3` preserving Clearcoat/Anisotropy/Sheen & M24 `space4 t9..t15` slots) and `VisDeferredLighting` (`space3` clustered lights + shadows + IBL/Probes/GI + M24 `u5..u6 space2` hooks -> HDR), beating M23 `VisBufferResolve` (`19.6 ms` D3D12) and matching `ForwardPBR` parity (`PSNR >= 45 dB`). |
| **M28-B1.2** | `C28-05` | `MaterialGraphHLSL.*`, `MaterialGraphProgram.*`, `ShaderPrewarmer.cpp`, `VisibilityBufferPass.cpp`, `VisibilityBufferScenePass.cpp` | Lower eligible M16 `MaterialGraph` nodes into `space9` compute material bins (`VisMaterialGraphEvaluate_<LayoutHash>`), prewarm into `.kiteshader`, lift `UseMaterialGraph` skip and enable `isSupportedBindlessGraph = true` in `VisibilityBufferScenePass`; verify visual parity vs Forward `MaterialSurface.hlsl` in loose & `KTPK` v2 runtime. |
| **M28-B2.1** | `C28-06` | `VisBufferRaster.hlsl`, `VisBufferMeshShader.hlsl`, `VisibilityBufferPass.cpp`, `VisibilityBufferScenePass.cpp` | Add alpha-tested `SurfaceType::Cutout` programmable VisBuffer raster PSOs (`VS`/`PS` and `MS`/`PS` with `clip(alpha - Cutoff)`) writing unified 32-bit `packedVisID`, removing opaque cutout foliage/fences from Forward fallback when VisBuffer active. |
| **M28-B2.2** | `C28-07` | `MaterialGraphHLSL.*`, `VisBufferRaster.hlsl`, `VisBufferMeshShader.hlsl`, `VisMaterialEvaluate.hlsl`, `MeshInstance` metadata | Add `WorldPositionOffset` (WPO) programmable VisBuffer raster PSOs, per-material/instance `MaxWPOExtent` conservative cluster bound inflation in culling, and dual-time (`t` and `t-1`) WPO evaluation in `VisMaterialEvaluate` for exact derivatives & `ReceiverMotionValidity` motion vectors (`KiteM28ResolveAndMaterialsTests`). |

### Wave 2 — Quantized Cluster Compression, N-ary BVH & Multi-Pass `DispatchIndirect` Traversal (`M28-C1.1`..`M28-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-C1.1** | `C28-08` | `StaticClusterDAG.hpp`, `StaticClusterDAGBuilder.cpp`, `ClusterDAGData.hpp`, `ClusterDAGCommon.hlsli` | Upgrade `KTDC` v3 `CDAG` to Schema v2 (keeping Schema v1 read fallback): per-cluster integer origin + mesh-uniform power-of-two `QuantizeStepShift` across exterior seams, `4B` octahedral normals, tangent + UV quantization, `8`-bit local tri indices (`>= 3.5x` compression), and crack-free boundary bit-equality verification. |
| **M28-C1.2** | `C28-08` | `StaticClusterDAGBuilder.cpp`, `ClusterDAGData.hpp`, `ClusterDAGCommon.hlsli`, `DerivedCacheStore` | Build deterministic N-ary `ClusterBVHNode` hierarchy over cluster groups (lifting `KITE_CDAG_MAX_GPU_NODES = 4096`), packing multi-million-triangle (`1M+` tris/mesh) BVHs cleanly inside `KTDC` v3 / `KTPK` v2 with deterministic unit verification (`KiteM28ClusterCookerTests`). |
| **M28-C2.1** | `C28-09` | `BVHTraverseLevel.hlsl`, `GPUClusterDAGSelector.*`, `VisibilityBufferScenePass.cpp` | Replace lane-0 `ClusterDAGCutSelect.hlsl` with deadlock-free Multi-Pass `DispatchIndirect` BVH traversal (`NodeQueueA <-> NodeQueueB`, `<= 10` passes, `>= 65,536` instances, `>= 524,288` visible clusters) + `MaxWPOExtent` frustum bounds & error selection; verify zero queue corruption and exact equivalence to CPU oracle cuts. |
| **M28-C2.2** | `C28-10` | `BVHTraverseLevel.hlsl`, `GPUClusterCull.*`, `VisibilityBufferScenePass.cpp` | Integrate Two-Phase conservative `max()` Hi-Z culling at BVH inner-node granularity + leaf normal-cone culling + classification into `SWClusterQueue`, `HWClusterQueue`, and `ProgrammableQueue` (`Cutout`/`WPO`), verified by `KiteClusterConeAndHiZTests` & `KiteM28RasterAndCullTests`. |

### Wave 3 — Hybrid 64-Bit `InterlockedMin` Standard-Z Compute Software Rasterizer (`M28-D1.1`..`M28-D2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-D1.1** | `C28-11` | `VisBufferSWRaster.hlsl`, `VisibilityBufferPass.*`, `RHITexture.cpp` | Implement Standard-Z **`InterlockedMin((asuint(depth) << 32) | packedVisID)`** compute SW rasterizer (cleared to `0xFFFFFFFF00000000ull`) supporting both `RWTexture2D<uint64_t>` (`R64_UINT`) and `RWByteAddressBuffer` (`8×8` tile-swizzled fallback) with HW-parity top-left sub-pixel fill rules, decoding quantized `CDAG` v2 clusters routed below `NaniteSWThresholdPx`. |
| **M28-D1.2** | `C28-12` | `VisBufferDepthExport.hlsl`, `VisibilityBufferScenePass.cpp`, `VisMaterialEvaluate.hlsl` | Merge SW `VisBuffer64` + HW `R32_UINT`/`D32_FLOAT` into unified `VisBuffer` (`R32_UINT`) and `SceneDepth` (`D32_FLOAT` via `SV_Depth`), preserving exact depth arbitration with Forward Skeletal (`space6`), Cutout, Transparent, SSAO/GTAO, SSR, and future M29 VSM marking. |
| **M28-D2.1** | `C28-11`, `C28-12` | `Tests/` (`KiteM28RasterAndCullTests`, `KiteM23HybridVisibilityIntegrationTests`) | Verify watertight zero-hole shared edges, bit-level/image parity vs HW-only reference across both `R64_UINT` image-atomic and `RWByteAddressBuffer` fallback paths on D3D12 & Vulkan (`0` RHI validation errors), and measured micro-triangle speedup over HW-only rasterization. |

### Wave 4 — Virtual Geometry Fixed-Slot `VPAG` Page Streaming (`M28-E1.1`..`M28-E2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-E1.1** | `C28-13` | `StaticClusterDAGBuilder.cpp`, `VirtualGeometryData.hpp`, `AssetSerializer.cpp`, `ProjectCooker.cpp`, `KTPK` v2 | Partition `CDAG` v2 meshes into always-resident `Root Page` (`Page 0`) + LZ4-compressed `64–128 KB` `Streaming Pages` (`KTDC` v3 `VPAG`) with topological `FixupDependencies`, shipped deterministically through `DerivedCacheStore` and `KTPK` v2. |
| **M28-E1.2** | `C28-14` | `FixedSlotPagePool.*`, `VirtualGeometryStreamer.*`, `BVHTraverseLevel.hlsl`, `VisibilityBufferScenePass.cpp` | Implement zero-fragmentation `FixedSlotPagePool` (`Default 256 MB` of `128 KB` physical slots, isolated from `UnifiedGeometryArena`), GPU `PageRequest` priority ring readback, async `JobSystem` decode, and `NRIStreamer` upload behind `RHICompletionToken`. |
| **M28-E1.3** | `C28-14` | `VirtualGeometryStreamer.*`, `BVHTraverseLevel.hlsl`, `VisBufferSWRaster.hlsl`, `VisBufferMeshShader.hlsl` | Implement dependency-checked atomic `PageTable` + `HierarchyFixup` GPU patching on upload completion, coarse resident ancestor fallback while finer pages load/evict, and weighted LRU slot eviction with `0` blank frames or T-junction cracks. |
| **M28-E2.1** | `C28-13`, `C28-14` | `Tests/` (`KiteM28StreamingTests`), `Runtime` | Stress-test rapid camera fly-through & `KTPK` v2 packaged streaming under tight pool caps (`32 MB` / `64 MB` VRAM), mid-stream asset unload, and simulated device reset recovery (`PagePoolUsed <= Budget`, `0` missing triangles, `0` leaks). |

### Wave 5 — Visual Diagnostics, `AssetLinter` `G001`–`G004` & `10M+`-Triangle Scorecard (`M28-F1.1`..`M28-F2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M28-F1.1** | `C28-15`, `C28-16` | `NaniteVisualizePass.*`, `AssetLinter.cpp`, `DebugPanel.cpp`, `EditorLayer.cpp`, `RenderDiagnostics.hpp`, `Tests/` | Add `NaniteVisualizeMode` (`Triangles`, `Clusters`, `DAGLevels`, `HWRasterVsSWRaster`, `OverdrawHeatmap`, `PageStreaming`) + Editor Viewport dropdown & `RenderDiagnostics` telemetry; add Cooker `AssetLinter` rules `G001`–`G004`; verify via `KiteM28DiagnosticsAndLintTests` & headless GPU capture. |
| **M28-F2.1** | `C28-17` | `Tests/` (`KiteM28NaniteScorecardTests`), `verify_runtime_export.py` | Execute `KiteM28NaniteScorecardTests` (`10M+` source triangles at `1080p`/`1440p`, `1,000` frames D3D12 & Vulkan Release + Debug sanity, both `R64_UINT` & buffer-atomic fallback, OpenGL `4.5` compatibility, `verify_runtime_export.py` `KTPK` v2 streaming, `check_architecture.py`). |
| **M28-F2.2** | `C28-18` | `docs/reviews/M28_NANITE_SCORECARD.md`, `docs/reviews/M28_CLOSURE_REPORT.md` | Archive `M28_NANITE_SCORECARD.md` and `M28_CLOSURE_REPORT.md` with complete commit ledger, `C28-01`..`C28-18` traceability matrix, Debug/Release verification evidence, and M24/M29/M30 handoff state. |

---

## 3. Granular Phase Checklists (`Phase 57.0`–`57.5`)

### Phase 57.0 — Fast-Path Foundations, NRI Int64 Patch & Shared-Vertex Mesh Shaders (`Wave 0`)
- [ ] **M28-A0.1 (`C28-01`) — Persistent Bindless Material Cache & Single-Pass Opaque Batch Prep:**
  - Replace per-frame `RegisterMaterialRecord` / `FlushMaterialHeap` / `UnregisterMaterialRecord` loops in [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp) with a persistent generation-tracked material cache updated only when materials are created, modified, or destroyed (`RHICompletionToken` retirement).
  - Raise default `RHIBindlessDesc::MaxMaterials` to `>= 8192` within tier budgets and remove redundant `PrepareOpaqueBatches` calls.
  - **Acceptance:** Isolated `VisibilityBufferScenePass` / `VisBufferDAGSelect` CPU `p50` drops below `1.5 ms` on M23's `LayeredOverdraw48Lights` fixture with `0` bindless leaks over `1,000` frames and identical rendered output.
- [ ] **M28-A0.2 (`C28-02`) — Bounded NRI `R64_UINT` / Int64 Atomic Patch, Policy Extensions & Live GPU Probe:**
  - Apply minimal local patch to `ThirdParty/NRI` (`NRIDescs.h`, `SharedExternal.hpp`, `ConversionVK.hpp`, `ConversionMetal.hpp`, `DeviceVK.hpp`, `DeviceD3D12.hpp`, `DeviceD3D11.hpp`, `DeviceMetal.hpp`) appending `nri::Format::R64_UINT` after `D32_SFLOAT_S8_UINT` (zero enum shift), enabling `VK_EXT_shader_image_atomic_int64`, adding granular `atomicsBufferI64` / `atomicsImageI64` / `atomicsSharedI64`, removing the premature `DeviceD3D12.hpp:822` overwrite, and enforcing explicit `GetFormatSupport(Format::R64_UINT)` on D3D12 & Vulkan.
  - Wire [`RHIDeviceCapabilities`](../../../Engine/RHI/include/Kite/RHI/RHICommon.hpp) (`SupportsImageInt64Atomics` gated by both `atomicsImageI64` and `GetFormatSupport(R64_UINT)`), [`RHITextureFormat::R64_UINT`](../../../Engine/RHI/include/Kite/RHI/RHITexture.hpp), `RenderTransientGraph.cpp` (`bytesPerTexel = 8`), conditional SM `6_6` SPIR-V extension handling in `RHIShader.cpp`, and `BackendFeature::{SoftwareRasterizer64, VirtualGeometryStreaming}` in [`RenderBackendPolicy.hpp`](../../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp).
  - **Acceptance:** `KiteM28ContractAndPolicyTests` (`ValidateM23PipelineRootSignature`) confirms all pipelines remain `<= 64` DWORDs without colliding with M24's reserved `space4`/`space8`/`space2` slots, and live D3D12/Vulkan hardware probes in `Test_RHIIndirectFoundation.cpp` pass competing Standard-Z `InterlockedMin` writes on both `RWTexture2D<uint64_t>` (`R64_UINT`) and `RWByteAddressBuffer::InterlockedMin64` with `0` validation errors.
- [ ] **M28-A1.1 (`C28-03`) — Shared-Vertex Mesh Shader, Per-Triangle Culling & Unified 32-Bit `packedVisID`:**
  - Refactor [`VisBufferMeshShader.hlsl`](../../../Engine/Resources/Shaders/VisBufferMeshShader.hlsl) to transform `<= 64` unique cluster vertices once in `groupshared` memory, run per-triangle backface/frustum/degenerate/sub-pixel culling across `<= 126` triangles per group, compact active triangles, and emit unified 32-bit `R32_UINT` `packedVisID = ((visibleClusterIdx + 1u) << 7u) | localTriIdx`.
  - **Acceptance:** `KiteMeshShaderVisibilityTests` verifies exact pixel/ID parity against the indexed visibility reference with `VertexTransforms <= UniqueClusterVertices` and `50%` smaller HW VisBuffer render target.

### Phase 57.1 — Two-Stage Deferred VisResolve & Full Material Coverage (`Wave 1`)
- [ ] **M28-B1.1 (`C28-04`) — Split `VisMaterialEvaluate` & `VisDeferredLighting` Passes (Extended Transient GBuffer):**
  - Replace the single-pass `VisBufferResolve.hlsl` mega-kernel with `VisMaterialEvaluate` (analytic barycentrics + texture `SampleGrad` + reserved M24 DBuffer `space4 t13..t15` hook -> transient aliased `GBuffer0..3` preserving Clearcoat/Anisotropy/Sheen) and `VisDeferredLighting` (`space3` clustered lights + shadows + IBL/Probes/GI + M24 `u5..u6 space2` hooks -> HDR).
  - Preserve `ReceiverNormal`, `ReceiverMaterial`, `ReceiverMotionValidity`, and `CorrespondenceID` outputs identically for TAA/SSR/M16 contracts.
  - **Acceptance:** On M23's 1080p RTX 3070 workloads (`LayeredOverdraw48Lights`, `CloseToFarSubpixel`, and `U9_Materials`), combined `VisMaterialEvaluate + VisDeferredLighting` beats legacy `VisBufferResolve` (`19.6 ms` D3D12) and achieves parity (`PSNR >= 45 dB`) against `ForwardPBR`.
- [ ] **M28-B1.2 (`C28-05`) — Bindless `MaterialGraph` Visibility Resolve & Prewarm Integration:**
  - Extend `Kite::MaterialGraphCompiler` and [`ShaderPrewarmer.cpp`](../../../Engine/Cooker/src/ShaderPrewarmer.cpp) to compile and cache `VisMaterialGraphEvaluate_<LayoutHash>` compute permutations reading `space9` bindless resources.
  - Remove the `UseMaterialGraph` skip and hardcoded `isSupportedBindlessGraph = false` in [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp).
  - **Acceptance:** Eligible M16 Material Graphs render inside Visibility Buffer with zero fallback warnings and match Forward `MaterialSurface.hlsl` within frozen PSNR/channel tolerances on D3D12 & Vulkan (loose & `KTPK` v2 DXC-free runtime).
- [ ] **M28-B2.1 (`C28-06`) — Alpha-Tested `SurfaceType::Cutout` Programmable VisBuffer Raster:**
  - Add programmable `Cutout` VisBuffer raster PSOs (`VS`/`PS` and `MS`/`PS` running `clip(alpha - Cutoff)`) writing identical 32-bit `packedVisID`, removing opaque cutout foliage/fences from Forward fallback when VisBuffer active.
  - **Acceptance:** Foliage cutout meshes render clean silhouettes into the Visibility Buffer without Forward double-drawing or sorting glitches.
- [ ] **M28-B2.2 (`C28-07`) — `WorldPositionOffset` (WPO) Programmable VisBuffer Raster, Bounds Inflation & Dual-Time Motion:**
  - Add programmable WPO VisBuffer raster PSOs, `MaxWPOExtent` conservative cluster bound inflation in BVH/Frustum/Hi-Z culling, and dual-time (`t` and `t-1`) WPO evaluation in `VisMaterialEvaluate` for exact derivatives and `ReceiverMotionValidity` motion vectors.
  - **Acceptance:** Animated WPO meshes exhibit `0` false frustum/Hi-Z culling pops and accurate temporal motion vectors in `KiteM28ResolveAndMaterialsTests`.

### Phase 57.2 — Quantized Cluster Compression, N-ary BVH & Multi-Pass `DispatchIndirect` Traversal (`Wave 2`)
- [ ] **M28-C1.1 (`C28-08`) — Crack-Free Quantized Cluster Vertex Encoding (`CDAG` v2):**
  - Encode cluster vertices relative to per-cluster integer origin using a mesh-uniform power-of-two `QuantizeStepShift` locking exterior seam vertices bit-identically, `4B` octahedral normals, quantized tangent/UVs, and `8`-bit local triangle indices inside `KTDC` v3 `CDAG` Schema v2 (retaining v1 compatibility fallback).
  - **Acceptance:** Achieves `>= 3.5x` geometry arena byte reduction versus 64-byte `RHIVertex3D` + `12 B/tri` indices, with `0` boundary-seam crack deltas across adjacent clusters at differing LODs.
- [ ] **M28-C1.2 (`C28-08`) — Deterministic N-ary Cluster BVH Hierarchy (`ClusterBVHNode`):**
  - Replace flat root lists and `4,096`-node bounds in [`StaticClusterDAGBuilder.cpp`](../../../Engine/Asset/src/StaticClusterDAGBuilder.cpp) and [`ClusterDAGCommon.hlsli`](../../../Engine/Resources/Shaders/ClusterDAGCommon.hlsli) with a compact N-ary BVH over cluster groups inside `KTDC` v3 / `KTPK` v2.
  - **Acceptance:** Successfully cooks, validates, and serializes single meshes exceeding `1,000,000` triangles deterministically.
- [ ] **M28-C2.1 (`C28-09`) — Deadlock-Free Multi-Pass `DispatchIndirect` BVH Traversal (`BVHTraverseLevel.hlsl`):**
  - Replace lane-0 `ClusterDAGCutSelect.hlsl` with bounded ping-pong `NodeQueueA <-> NodeQueueB` `DispatchIndirect` BVH traversal (`<= 10` passes, `>= 65,536` instances, `>= 524,288` active clusters) applying `MaxWPOExtent`-inflated frustum checks and projected error selection.
  - **Acceptance:** Zero GPU TDR/deadlocks and zero queue corruption on `1M+`-triangle meshes and `10,000+` instances; exact equivalence to CPU oracle cuts under disabled occlusion.
- [ ] **M28-C2.2 (`C28-10`) — Subtree Two-Phase Conservative `max()` Hi-Z, Normal-Cone & Queue Routing:**
  - Integrate conservative `max()` Hi-Z culling at BVH inner-node granularity (Phase 1 & Phase 2 retest), leaf normal-cone culling, and output queue classification into `SWClusterQueue`, `HWClusterQueue`, and `ProgrammableQueue`.
  - **Acceptance:** `KiteClusterConeAndHiZTests` & `KiteM28RasterAndCullTests` verify occluded subtrees never expand and cluster queues balance cleanly across D3D12 & Vulkan.

### Phase 57.3 — Hybrid 64-Bit `InterlockedMin` Standard-Z Compute Software Rasterizer (`Wave 3`)
- [ ] **M28-D1.1 (`C28-11`) — 64-Bit `InterlockedMin` Standard-Z Compute Micro-Polygon Rasterizer (`VisBufferSWRaster.hlsl`):**
  - Implement sub-pixel fixed-point edge rasterization in compute using **`InterlockedMin((asuint(depth) << 32) | packedVisID)`** against `0xFFFFFFFF00000000ull` cleared storage (`RWTexture2D<uint64_t>` via NRI `R64_UINT` + `RWByteAddressBuffer` 8×8 tile-swizzled fallback), matching hardware top-left fill rules and classifying micro-triangles below `NaniteSWThresholdPx`.
  - **Acceptance:** Dense sub-pixel meshes (`< 4 px` avg triangle area) render with correct frontmost Standard-Z visibility and `0` RHI validation errors across both storage paths.
- [ ] **M28-D1.2 (`C28-12`) — Unified HW/SW `VisBufferDepthExport` & Arbitration:**
  - Merge SW `VisBuffer64` depth/`packedVisID` with HW `R32_UINT`/`D32_FLOAT` targets cleanly before `VisMaterialEvaluate`, preserving hardware `SceneDepth` (`SV_Depth`) for Skeletal `space6`, Cutout, Transparent, SSAO/GTAO, SSR, and future M29 VSM page marking.
  - **Acceptance:** Seamless pixel depth transitions across adjacent SW-rasterized and HW-rasterized clusters with `0` z-fighting or receiver-depth mismatch.
- [ ] **M28-D2.1 (`C28-11`, `C28-12`) — HW-vs-SW Parity & Sub-Pixel Micro-Triangle Benchmark (`KiteM28RasterAndCullTests`):**
  - Verify watertight zero-hole shared edges, bit/image parity vs HW-only reference on both `R64_UINT` and buffer-atomic fallback paths on D3D12 & Vulkan, and measured sub-pixel speedup over HW-only rasterization.
  - **Acceptance:** All parity and speedup gates pass in Debug & Release with `0` validation errors.

### Phase 57.4 — Virtual Geometry Fixed-Slot `VPAG` Page Streaming (`Wave 4`)
- [ ] **M28-E1.1 (`C28-13`) — Offline `VPAG` Partitioning (`64–128 KB`) & Fixup Tables (`KTPK` v2):**
  - Partition `CDAG` v2 hierarchies into an always-resident `Root Page` + LZ4-compressed `64–128 KB` `Streaming Pages` with topological `FixupDependencies` serialized cleanly through `DerivedCacheStore` and `KTPK` v2.
  - **Acceptance:** Cooker produces deterministic `VPAG` layouts passing CRC/header integrity and `KTPK` v2 mount verification.
- [ ] **M28-E1.2 (`C28-14`) — Zero-Fragmentation `FixedSlotPagePool`, GPU Feedback Ring & Async `NRIStreamer` Upload:**
  - Implement dedicated `FixedSlotPagePool` (`Default 256 MB` of fixed `128 KB` slots, separate from `UnifiedGeometryArena`), prioritized GPU `PageRequests` async readback ring, `JobSystem` worker LZ4 decode, and `NRIStreamer` upload behind `RHICompletionToken`.
  - **Acceptance:** Sustained page streaming maintains `0` external pool fragmentation and zero GPU stalls during camera motion.
- [ ] **M28-E1.3 (`C28-14`) — Dependency-Checked Atomic `PageTable` Patch, Ancestor Fallback & Weighted LRU Eviction:**
  - Apply atomic GPU `PageTable` + `HierarchyFixup` patching only when uploads and child dependencies complete, retain coarser resident ancestors while finer pages load/evict, and reclaim cold `128 KB` slots via weighted LRU.
  - **Acceptance:** Coarser resident ancestors remain visible whenever finer pages are in-flight or evicted (`0` blank frames, holes, or cracks).
- [ ] **M28-E2.1 (`C28-13`, `C28-14`) — Streaming Stress & Device Reset Verification (`KiteM28StreamingTests`):**
  - Run automated camera fly-through tests under tight pool caps (`32 MB` / `64 MB` VRAM) across loose `.kitebin` and `KTPK` v2 packages, including mid-stream asset unload and simulated device reset recovery.
  - **Acceptance:** Zero VRAM leaks (`PagePoolUsed <= Budget`), zero crashes, and clean page convergence within bounded frames on both D3D12 and Vulkan.

### Phase 57.5 — Visual Diagnostics, `AssetLinter` `G001`–`G004` & `10M+` Scorecard (`Wave 5`)
- [ ] **M28-F1.1 (`C28-15`, `C28-16`) — Nanite Debug Visualizers, `RenderDiagnostics` & `AssetLinter` `G001`–`G004`:**
  - Implement `NaniteVisualizeMode` (`Triangles`, `Clusters`, `DAGLevels`, `HWRasterVsSWRaster`, `OverdrawHeatmap`, `PageStreaming`) in `SceneRendering` + Editor Viewport dropdown + `RenderDiagnostics` metrics; add Cooker lint rules `G001`–`G004`.
  - **Acceptance:** Headless GPU capture verifies every view mode renders clean diagnostics and `KiteCooker` flags geometry/streaming lint diagnostics accurately (`KiteM28DiagnosticsAndLintTests`).
- [ ] **M28-F2.1 (`C28-17`) — `10M+`-Triangle Multi-Backend Scorecard & Packaged Export Verification (`KiteM28NaniteScorecardTests`):**
  - Execute `KiteM28NaniteScorecardTests` (`10M+` scene triangles across instanced & unique high-poly assets at `1080p`/`1440p`, `1,000` frames D3D12 & Vulkan Release + Debug sanity across `R64_UINT` + buffer-atomic fallback), OpenGL `4.5` compatibility, `verify_runtime_export.py` (`KTPK` v2 streaming), and `check_architecture.py` (`0` violations).
  - **Acceptance:** `100%` pass across all M28 + M23–M27 regression suites in Debug and Release, verified VRAM streaming cap compliance, and measured speedup over M23 v1 Visibility Buffer.
- [ ] **M28-F2.2 (`C28-18`) — Archive `M28_NANITE_SCORECARD.md` & `M28_CLOSURE_REPORT.md`:**
  - Publish full `10M+`-triangle per-pass scorecard, `C28-01`..`C28-18` requirement-to-evidence audit, explicit `NOT RUN` ledger for any manual UI checks, and clean handoff state to M24, M29, and M30.

---

## 4. Canonical Requirement Traceability Matrix (`C28-01`..`C28-18`)

| Req ID | Requirement Summary | Owning Checkpoints | Architecture Section | Verification Suite | Status |
|---|---|---|---|---|---|
| `C28-01` | Persistent bindless material cache & elimination of duplicate per-frame opaque batch prep (`< 1.5 ms` isolated CPU) | `M28-A0.1` | §4.1 | `KiteM28ContractAndPolicyTests`, `KiteM23AcceptanceAndScorecardTests` | Pending |
| `C28-02` | Bounded `ThirdParty/NRI` `R64_UINT`/int64 atomic patch, granular RHI probes, `RenderBackendPolicy`, & `<= 64`-DWORD Root Sig + M24 ABI parity | `M28-A0.2` | §2.2, §2.3 | `KiteM28ContractAndPolicyTests`, `ArchitectureBoundaryChecks` | Pending |
| `C28-03` | Single-workgroup shared-vertex Mesh Shader (`<= 64` verts / `<= 126` tris), per-triangle culling, & unified 32-bit `R32_UINT` `packedVisID` | `M28-A1.1` | §4.2 | `KiteMeshShaderVisibilityTests`, `KiteM23HybridVisibilityIntegrationTests` | Pending |
| `C28-04` | Two-stage deferred VisBuffer resolve (`VisMaterialEvaluate` + `VisDeferredLighting`) with extended transient GBuffer (`U9_Materials` parity) & M24 slot preservation | `M28-B1.1` | §4.3 | `KiteM28ResolveAndMaterialsTests`, `KiteM23AcceptanceAndScorecardTests` | Pending |
| `C28-05` | Bindless `MaterialGraph` compute bin lowering (`VisMaterialGraphEvaluate`) + `ShaderPrewarmer` `.kiteshader` parity | `M28-B1.2` | §4.3 | `KiteM28ResolveAndMaterialsTests`, `KiteShaderPrewarmTests` | Pending |
| `C28-06` | Alpha-tested `SurfaceType::Cutout` programmable VisBuffer raster (`VS`/`PS` & `MS`/`PS`) writing unified 32-bit `packedVisID` | `M28-B2.1` | §4.3 | `KiteM28ResolveAndMaterialsTests` | Pending |
| `C28-07` | `WorldPositionOffset` (WPO) programmable VisBuffer raster, `MaxWPOExtent` conservative culling inflation, & dual-time (`t`/`t-1`) WPO resolve | `M28-B2.2` | §4.3 | `KiteM28ResolveAndMaterialsTests` | Pending |
| `C28-08` | Crack-free quantized cluster vertex compression (`CDAG` v2, `>= 3.5x`) and N-ary Cluster BVH (`1M+` tris/mesh) | `M28-C1.1`, `M28-C1.2` | §4.4 | `KiteM28ClusterCookerTests`, `DerivedCacheUnitTests` | Pending |
| `C28-09` | Deadlock-free Multi-Pass `DispatchIndirect` BVH GPU traversal (`NodeQueueA <-> B`, `>= 65,536` instances, `>= 524,288` clusters) | `M28-C2.1` | §4.5 | `KiteClusterDAGTests`, `KiteM28RasterAndCullTests` | Pending |
| `C28-10` | Subtree Two-Phase conservative `max()` Hi-Z occlusion + normal-cone culling feeding `SW`/`HW`/`Programmable` cluster queues | `M28-C2.2` | §4.5 | `KiteClusterConeAndHiZTests`, `KiteM28RasterAndCullTests` | Pending |
| `C28-11` | 64-bit `InterlockedMin` Standard-Z compute Software Rasterizer (`R64_UINT` + `RWByteAddressBuffer` 8×8 fallback) & size heuristic | `M28-D1.1`, `M28-D2.1` | §4.6 | `KiteM28RasterAndCullTests` | Pending |
| `C28-12` | Unified HW/SW `VisBufferDepthExport` preserving `D32_FLOAT` arbitration & top-left edge parity | `M28-D1.2`, `M28-D2.1` | §4.6 | `KiteM28RasterAndCullTests`, `KiteM23HybridVisibilityIntegrationTests` | Pending |
| `C28-13` | `KTDC` v3 `VPAG` (`Root Page` + LZ4 `64–128 KB` `Streaming Pages` + `FixupDependencies`) across `DerivedCacheStore` & `KTPK` v2 | `M28-E1.1`, `M28-E2.1` | §4.7 | `KiteM28StreamingTests`, `KitePackagedProductTests` | Pending |
| `C28-14` | Dedicated `FixedSlotPagePool` (`128 KB` slots), GPU `PageRequest` feedback, async `JobSystem` + `NRIStreamer` upload, atomic fixup & LRU eviction | `M28-E1.2`, `M28-E1.3`, `M28-E2.1` | §4.7 | `KiteM28StreamingTests` | Pending |
| `C28-15` | Editor `NaniteVisualizeMode` diagnostic overlays (`Triangles`, `Clusters`, `DAGLevels`, `HW vs SW`, `Overdraw`, `PageStreaming`) | `M28-F1.1` | §4.8 | `KiteM28DiagnosticsAndLintTests` | Pending |
| `C28-16` | Cooker `AssetLinter` rules `G001`–`G004` + `RenderDiagnostics` Nanite telemetry exposure | `M28-F1.1` | §4.8 | `KiteM28DiagnosticsAndLintTests`, `KiteCookerLintTests` | Pending |
| `C28-17` | Integrated `10M+`-triangle 1,000-frame Debug & Release multi-backend scorecard, OpenGL fallback & packaged `KTPK` v2 parity | `M28-F2.1` | §5 | `KiteM28NaniteScorecardTests`, `verify_runtime_export.py` | Pending |
| `C28-18` | Archived `M28_NANITE_SCORECARD.md` & `M28_CLOSURE_REPORT.md` with complete `C28-01`..`C28-18` audit | `M28-F2.2` | §1–§5 | `M28_CLOSURE_REPORT.md` | Pending |

---

## 5. Verification Matrix, Watchdog Commands & Scale Scorecard Gates

### 5.1 Required Target Test Suites

- **CPU Unit Suites:** `KiteM28ContractAndPolicyTests`, `KiteM28ClusterCookerTests`, `KiteM28DiagnosticsAndLintTests`, plus existing `KiteCookerLintTests`, `DerivedCacheUnitTests`, `ArchitectureBoundaryChecks`, `SceneCodecUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests`.
- **Native GPU & Packaged Parity Suites (`D3D12` & `Vulkan`, Debug & Release):** `KiteM28ResolveAndMaterialsTests`, `KiteM28RasterAndCullTests`, `KiteM28StreamingTests`, `KiteShaderPrewarmTests`, `KitePackagedProductTests`, plus all M23 suites (`KiteM23HybridVisibilityIntegrationTests`, `KiteClusterDAGTests`, `KiteMeshShaderVisibilityTests`, `KiteClusterConeAndHiZTests`).
- **Consolidated `10M+`-Triangle Nanite Scale Scorecard (`KiteM28NaniteScorecardTests` -> `docs/reviews/M28_NANITE_SCORECARD.md`):**
  - Evaluates `>= 10,000,000` source triangles at `1080p` and `1440p` across `Full Nanite (R64_UINT SW+HW+Streaming)`, `Full Nanite (Buffer64 Fallback)`, `HW-MeshOnly`, `IndexedVisibility`, `GPUIndirectLOD`, and OpenGL `4.5` (`CPUForward`) on D3D12 and Vulkan (`1,000` measured frames, `0` RHI validation errors, `VRAM <= Budget`, non-positive steady-state memory delta, and measured VisResolve GPU speedup vs M23 v1 baseline).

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
- `docs/reviews/M28_NANITE_SCORECARD.md` — full multi-backend `10M+`-triangle per-pass timings, streaming convergence metrics, `R64_UINT` vs buffer-atomic fallback numbers, and `VisMaterialEvaluate`/`VisDeferredLighting` speedups.
- `docs/reviews/M28_CLOSURE_REPORT.md` — consolidated commit ledger, `C28-01`..`C28-18` traceability audit, Debug/Release verification results, and explicit `NOT RUN` ledger if any interactive UI checks remain manual.
