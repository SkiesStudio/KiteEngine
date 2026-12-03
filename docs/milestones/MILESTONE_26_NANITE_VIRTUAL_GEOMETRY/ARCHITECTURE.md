# Milestone 26 — Production Nanite Virtual Geometry Architecture

- **Status:** Proposed (`Phase 55.0`–`55.5` — `6` Release Waves / `12` Batches / `25` Atomic Checkpoints `M26-A0.1`..`M26-F2.2`, covering `18` Canonical Requirements `C26-01`..`C26-18`).
- **Baseline:** Post-M24 (`7a94bbeb`), Post-M25 (`ab0e62e7`), Post-M27 (`09bf7f75`), & M28 Partial (`C28-07.1` at `79c3b90f`) — M23 `Engine/SceneRendering`, `Engine/MaterialGraphCompiler`, `UnifiedGeometryArena` (`space8`), `RHIBindlessRegistry` (`space9`), `ClusterLightCulling` (`space3`), `StaticClusterDAGBuilder` (`KTDC` v3 `LODS`/`MSHL`/`CDAG`), and `VisibilityBufferScenePass` + M24 Dual-Mode `Kite::Engine` (`KITE_API` DLL boundary, Shader VFS `RHIShaderLibrary`, `MemoryTelemetryRegistry`, `Profiler`) + M25 Tier-1 `PropertyReflection` (`ReflectedComponentCodec<T>`) & decomposed Editor services + landed M28 Waves 0–2 (`OctahedralPrefilter`, `DecalBufferPass`, `VisBufferStage1Extract.hlsl`, `ApplyDecalDBuffer`, `space4` `t9..t15`, `t8, space8` `u_DecalCorrespondenceHash`, `u11..u12, space2` reflection accumulation UAVs, `GPUInstanceData::ClusterAndReserved.w` `DecalReceiverMask`) + deferred `M16 RT` policy (`RT Off + raster fallback`).
- **Cross-Milestone Ordering Contract (Zero Rework):**
  - **M26 executes after [M24 (Core Refactor & Diagnostics)](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md) & [M25 (Reflection, Editor/UI Split & Batch Plugins)](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md), and before remaining M28 acceptance (`C28-07.2`..`C28-09.3` in [M28 Advanced Scene Rendering](../MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md)), [M29 (Virtual Shadow Maps)](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md), and [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md).** M26 builds directly on M24's 100% RHI-native D3D12/Vulkan foundation, Shader VFS, `Kite::Engine` host isolation, `ProfilerPanel` GPU/VRAM telemetry, and `ViewportDebugDrawSettings`, establishes the two-stage deferred `VisMaterialEvaluate` + `VisDeferredLighting` resolve pipeline while preserving all landed M28 ABI slots (`space4` `t9..t15`, `t8, space8`, `u11..u12, space2`) and keeping landed `DecalBufferPass`, `VisBufferStage1Extract.hlsl`, and `OctahedralPrefilter` functional across every wave, so remaining M28 acceptance & re-integration complete cleanly without duplicating work on legacy M23 `VisBufferResolve.hlsl`.
  - Virtual Shadow Maps (VSM) and Compute-Deformed Skeletal Nanite are cleanly separated into [**Milestone 29**](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) (`Phase 58`), allowing M26 to stabilize the complete virtualized static/programmable geometry pipeline before shadow virtualization.
- **Handoffs:** Feeds virtualized `CDAG` v2, Multi-Pass BVH culling, `VPAG` streaming, and two-stage `VisMaterialEvaluate` / `VisDeferredLighting` into **M28** (Probes/Decals), **M29** (Cluster-DAG VSM & Compute Skeletal Nanite), and [**M30 Performance Rollout**](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md), while keeping `M16 RT` (`RT-01`..`RT-09`) independent.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Source-Grounded Baseline Gap Audit (M23 v1 -> Production Nanite)

Milestone 23 established a clean, validation-free Cluster DAG + Visibility Buffer v1 pipeline (`45/46` self-verified leaves in M23 Closure Report *(archived in Git)*), proving structural isolation (`KITE_ARCH_CHECK PASS`), dual Task/Mesh + Indexed Indirect rasterization, conservative Two-Phase `max()` Hi-Z occlusion, and analytic barycentric derivatives. However, direct source inspection and M23 Scale Scorecard *(archived in Git)* show that M23 v1 is currently a **"Nanite-lite" foundation** rather than a production virtual-geometry system, with six concrete verified bottlenecks and missing pillars:

1. **Full-Screen Mega-Kernel in [`VisBufferResolve.hlsl`](../../../Engine/Resources/Shaders/VisBufferResolve.hlsl) (`19.64–19.80 ms` D3D12 / `10.96–11.07 ms` Vulkan at 1080p):**
   - A single compute kernel performs 3×64-byte raw `RHIVertex3D` fetches (`192 B`/pixel), dual `worldPos` + `prevWorldPos` matrix multiplies, homogeneous barycentrics + analytical partial derivatives, bindless texture sampling (`SampleGrad`), AND complete `KiteEvaluateSurfaceLighting` (49-light `space3` loop, CSM/local shadows, IBL, probes, DDGI, froxel fog) while writing 5 UAV textures (`out_HDRColor`, `out_ReceiverNormal`, `out_ReceiverMaterial`, `out_ReceiverMotionValidity`, `out_CorrespondenceID`). High VGPR register pressure and memory bandwidth make `VisibilityMeshShader` slower than `GPUIndirectLOD` (`20.62 ms` vs `11.50 ms` D3D12 GPU `p50` on `LayeredOverdraw48Lights`; `14.36 ms` vs `5.73 ms` on `CloseToFarSubpixel`).
2. **Per-Frame Bindless & Batch CPU Churn in [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L535-L617) & [`StampCompletion`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L1487-L1493):**
   - Every visible opaque draw registers fresh `RegisterMaterialRecord(matRec)` entries, flushes `FlushMaterialHeap()`, re-runs `PrepareOpaqueBatches()`, and then calls `UnregisterMaterialRecord()` for every handle in `StampCompletion()`.
   - *Measurement Baseline Clarification:* `M23_SCALE_SCORECARD.md` records `49.8–65.1 ms` full-frame `RenderWorldView` CPU `p50` (measured around the whole renderer call in `Test_M23AcceptanceAndScorecard.cpp`, where `GPUIndirectLOD` already incurs `32.46 ms` D3D12 / `28.73 ms` Vulkan). `M26-A0.1` therefore gates **isolated `VisibilityBufferScenePass` / `VisBufferDAGSelect` CPU time (`< 1.0–1.5 ms`)** and eliminates the `~21–32 ms` CPU gap relative to `GPUIndirectLOD`.
3. **Unshared Vertices, 64-Bit HW VisID & Zero Per-Triangle Culling in [`VisBufferMeshShader.hlsl`](../../../Engine/Resources/Shaders/VisBufferMeshShader.hlsl#L33-L34):**
   - `KITE_MESH_CHUNK_TRIS = 64u` and `KITE_MESH_CHUNK_VERTS = 192u` expand every triangle independently (`SetMeshOutputCounts(chunkTriCount * 3u, chunkTriCount)`, [lines 133–158](../../../Engine/Resources/Shaders/VisBufferMeshShader.hlsl#L133-L158)), transforming shared meshlet vertices up to ~3× redundantly, splitting 126-triangle meshlets across two workgroups, writing a full `64-bit` `RG32_UINT` target instead of packed `32-bit` `R32_UINT`, and omitting per-triangle backface/frustum/sub-pixel culling.
4. **Hard Per-Mesh & Per-Scene DAG Capacity Ceilings and Lane-0 Traversal:**
   - [`ClusterDAGCommon.hlsli`](../../../Engine/Resources/Shaders/ClusterDAGCommon.hlsli#L9-L13) caps each mesh at `KITE_CDAG_MAX_GPU_NODES = 4096u` and `KITE_CDAG_MAX_GPU_GROUPS = 2048u` via fixed `groupshared` bitmasks (`gs_ActiveWords[128]`).
   - [`ClusterDAGCutSelect.hlsl`](../../../Engine/Resources/Shaders/ClusterDAGCutSelect.hlsl#L229-L303) dispatches 1 threadgroup per instance with lane 0 (`gtid == 0u`) looping sequentially across levels (`MaxTraversalSteps = 512`).
   - [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L49-L70) hardcodes `MaxInstances = 8192u` and `MaxOutputClusters = 32768u`.
5. **Excluded Material & Programmable Geometry Routes:**
   - [`VisibilityBufferScenePass.cpp`](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L414) (`if (mi.Material.UseCustomShader || mi.Material.UseMaterialGraph) continue;`) and [line 484](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp#L484) (`isSupportedBindlessGraph = false`) exclude all `MaterialGraph` assets from VisBuffer.
   - `Cutout` (alpha-tested foliage) and `WorldPositionOffset` (WPO) fall back to Forward passes. (Opt-in `ComputeDeformedArenaVisBuffer` for skeletal rigs is owned by M29.)
6. **Three Missing Core Virtual Geometry Pillars (plus VSM in M29):**
   - **No 64-bit Atomic Compute Software Rasterizer** for sub-pixel/micro-polygon clusters (causing 2×2 pixel-quad overshading on dense hardware rasterizer meshes).
   - **No Quantized Cluster Vertex Compression** (`UnifiedGeometryArena` stores raw 64-byte `RHIVertex3D` per vertex).
   - **No Virtual Geometry Page Streaming (`64–128 KB` pages):** [`UnifiedGeometryArena.hpp`](../../../Engine/SceneRendering/include/Kite/UnifiedGeometryArena.hpp#L21-L28) admits full assets at once up to a static `256 MB` default using a 64B-aligned byte free-list rather than a zero-fragmentation fixed-slot streaming pool with GPU residency feedback and LRU eviction.

---

## 2. Layered Module Ownership, Bounded `ThirdParty/NRI` Patch, RHI Capabilities & `space0..space9` ABI

All Milestone 26 additions strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and must pass `python scripts/check_architecture.py --root .` with **zero allowances**.

### 2.1 Module Ownership Table (`Phase 55`, Post-M24 `architecture_rules.json` v3.0.0)

Every M26 public class/API across Levels `0`–`4` linked into `KiteEngine.dll` (`EngineBundle` / `Kite::Engine`) and consumed by `Cooker`, `Editor`, `Runtime`, or `Tests` MUST carry `KITE_API`.

| Layer | Module(s) | Owns in M26 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` | `KTDC` v3 container helpers (`VPAG`, quantized `CDAG` v2), `Package::TryReadEntryRange(...)` + `FileSystem::ReadFileRange(...)` for `O(1)` random-access `VPAG` streaming reads, `MemoryTelemetryRegistry` domain (`NaniteFixedSlotPagePool`, `PhysicalBacking` vs `LogicalBreakdown`), and `KITE_PROFILE_SCOPE` lock-free telemetry hooks. | GPU/RHI headers |
| **Level 1** | `ThirdParty/NRI` *(bounded patch)*, `RHI` (`Kite::RHI`) | NRI `nri::Format::R64_UINT`, Vulkan `VK_EXT_shader_image_atomic_int64`, granular `atomicsBufferI64`/`atomicsImageI64`/`atomicsSharedI64` queries; `RHIDeviceCapabilities` probes, `RHITextureFormat::R64_UINT` creation helpers, `RHIShader.cpp` SM `6_6` compute compilation + SPIR-V `ReconcileSPIRVDescriptorBindings` (`R64ui` / `Int64Atomics`), persistent `RHIBindlessRegistry` caching + `EvaluateTierBudget` lifting `MaxMaterials` to `8192` across Tier 1 & Tier 2 (`t0, space9` single descriptor). | `Scene`, `Asset`, `SceneRendering` |
| **Level 2** | `Asset`, `Renderer`, `MaterialGraphCompiler` | `Asset`: `CDAG` v2 quantized cluster payload + N-ary `ClusterBVHNode`, `VPAG` streaming page/fixup layouts, `MaterialGraph` `WorldPositionOffset` output pin + WPO subgraph validation, and `MaterialGraphHLSL::LowerBindlessCompute` (reading per-instance graph parameters/texture indices from `g_MaterialGraphParamHeap` instead of per-draw `b2/b3, space0` cbuffers). `Renderer`: `RenderBackendPolicy` (`SoftwareRasterizer64`, `VirtualGeometryStreaming`), `RenderTransientGraph` (`R64_UINT`, `RG16_FLOAT` format support), `NaniteVisualizeMode`, byte-locked Streaming/SW-Raster HLSL headers loaded via `RHIShaderLibrary` VFS (zero new inline C++ shader strings / CMake templates). `MaterialGraphCompiler`: compute-compatible material-bin HLSL lowering (`VisMaterialGraphEvaluate_<LayoutHash>`) + Cutout/WPO programmable VisBuffer & `MaxWPOExtent` / dual-time WPO shader generation matching M16 `MAT-E` contracts. | `Scene`, `RHIDevice::Init` in `MaterialGraphCompiler` |
| **Level 3** | `Scene` | `MeshInstance3D` Nanite / `MaxWPOExtent` / Streaming hint metadata (pure CPU), registered via M25 Tier-1 `PropertyReflection` (`MakeProperty<MeshInstance3D, ...>` inside `RegisterReflectedCodec<MeshInstance3D>` — yielding automatic `.kitescene` serialization, prefab deltas, Undo/Redo, and `ReflectedPropertyDrawer` Inspector UI). | `SceneRendering`, `EngineBundle`, GPU/RHI headers |
| **Level 4** | `SceneRendering` (`Engine/SceneRendering`), `EngineBundle` | Persistent bindless material cache, multi-material submesh instance mapping (`InstanceMaterialTable` or per-submesh instances), `FixedSlotPagePool` + `VirtualGeometryStreamer`, `MultiPassBVHCull` (`DispatchIndirect`), `CSClearVisBuffer64` + `VisBufferSWRaster` (`InterlockedMin` 64-bit SW rasterizer) + `VisBufferDepthExport` (scheduled before `VisBufferStage1Extract` / Forward Prepass / `GTAOPass` / `DecalBufferPass`), updated `VisBufferStage1Extract.hlsl` (`R32_UINT` `packedVisID` + quantized `CDAG` v2), `RenderTransientGraph`-aliased `GBuffer0..3` & `VisBuffer64`, `VisMaterialEvaluate` + `VisDeferredLighting` two-stage resolve, programmable Cutout/WPO VisRaster, and `NaniteVisualizePass`; `EngineBundle` exposes `KITE_API` symbols for Dual-Mode `Kite::Engine`. | Direct `UI`/`ImGui` headers |
| **Level 5** | `Cooker`, `UI`, `Editor`, `Runtime`, `Tests` | `Cooker` (links `Kite::Engine` + `KiteBCnEncode`): offline Cluster BVH builder, cluster vertex quantization (border-locked), `64–128 KB` LZ4 `VPAG` packer (stored via `PackageCompressionCodec::None` in `KTPK` v2 to prevent double-LZ4 and preserve `O(1)` byte-range reads), `ShaderPrewarmer` SM `6_6` + SW/deferred/programmable/graph-bin/WPO prewarming, and `AssetLinter` `G001`–`G004`. `UI`/`Editor` (post-M25 decomposed `Editor/src/Services/ViewportSceneWindow.cpp`, `ViewportController.cpp`, `EditorMenuBar.cpp`, `ReflectedPropertyDrawer`, M24 `ProfilerPanel`): Inspector diagnostics, Viewport Nanite View Modes, `RenderDiagnostics` telemetry readouts, packaged `KTPK` v2 streaming tests, and `10M+`-triangle GPU scorecards. | `RHIDevice::Init` in `Cooker`; direct bypass of `RenderService` |

### 2.2 Authorized Bounded `ThirdParty/NRI` Patch & RHI Capability Probes

While a `RWByteAddressBuffer` tile-swizzled 64-bit buffer path is functionally sufficient without touching vendor code, per user authorization (2026-12-02) documented in [`NRI_INTEGRATION_CONTRACT.md`](../../design/NRI_INTEGRATION_CONTRACT.md#1-pin-and-scope), Milestone 26 (`M26-A0.2a`..`M26-A0.2b`) applies a minimal, source-tracked local patch (~50 lines) to pinned `ThirdParty/NRI` (no unrequested upstream vendor upgrade) to unlock native hardware-tiled 2D `RWTexture2D<uint64_t>` image atomics and accurate capability splitting across D3D12 (`SM 6.6`) and Vulkan `1.3`:

1. **Append-Only `nri::Format::R64_UINT` (`ThirdParty/NRI`):**
   - Append `R64_UINT` at the **end** of `NriEnum(Format, uint8_t, ...)` in [`NRIDescs.h`](../../../ThirdParty/NRI/Include/NRIDescs.h#L358-L361) (immediately after `D32_SFLOAT_S8_UINT`, before `MAX_NUM`) so zero existing format enum indices shift and Metal vertex-prefix arrays (`g_AccelerationStructureVertexFormats`, `g_IRVertexFormats`) remain undisturbed.
   - Append matching entries to `g_dxgiFormats` (`{DXGI_FORMAT_R32G32_TYPELESS, DXGI_FORMAT_R32G32_UINT}`) and `g_formatProps` (`64`-bit integer, `stride = 8`) in [`SharedExternal.hpp`](../../../ThirdParty/NRI/Source/Shared/SharedExternal.hpp), replace `Format::UNKNOWN` at `VK_FORMAT_R64_UINT = 110` ([line 866](../../../ThirdParty/NRI/Source/Shared/SharedExternal.hpp#L866)), and append matching entries to `g_Formats` in `ConversionVK.hpp` (`VK_FORMAT_R64_UINT`) and `ConversionMetal.hpp` (`{MTL::PixelFormatInvalid, MTL::VertexFormatInvalid}`).
2. **Enable `VK_EXT_shader_image_atomic_int64`, Granular `ShaderFeatures` & Honest `GetFormatSupport` (`ThirdParty/NRI`):**
   - In [`DeviceVK.hpp`](../../../ThirdParty/NRI/Source/VK/DeviceVK.hpp): add `APPEND_EXT(true, VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME)` (~line 634), `PNEXTCHAIN_APPEND_FEATURES(true, EXT, ShaderImageAtomicInt64, SHADER_IMAGE_ATOMIC_INT64)` (~line 970), populate `atomicsBufferI64` / `atomicsSharedI64` / `atomicsImageI64` / `atomicsI64` (~line 1663), and clear `FormatSupportBits::STORAGE_TEXTURE_ATOMICS` for `Format::R64_UINT` inside `DeviceVK::GetFormatSupport()` when `!m_Desc.shaderFeatures.atomicsImageI64`.
   - In [`DeviceD3D12.hpp`](../../../ThirdParty/NRI/Source/D3D12/DeviceD3D12.hpp): remove the premature `atomicsI64` overwrite at line 822 (preserving NVAPI/AGS flags until `shaderModel` is known); populate `atomicsImageI64` (`options9.AtomicInt64OnTypedResourceSupported`), `atomicsSharedI64` (`options9.AtomicInt64OnGroupSharedSupported`), `atomicsBufferI64` (`(shaderModel >= 66 && options1.Int64ShaderOps) || options9.AtomicInt64OnTypedResourceSupported || options11.AtomicInt64OnDescriptorHeapResourceSupported`), and `atomicsI64` at ~line 1251; explicitly gate `STORAGE_TEXTURE_ATOMICS` / `STORAGE_BUFFER_ATOMICS` for `Format::R64_UINT` on `m_Desc.shaderFeatures.atomicsImageI64` inside `DeviceD3D12::GetFormatSupport()` (~line 2190) because D3D12 does not report 64-bit typed UAV atomics via `D3D12_FORMAT_SUPPORT2_UAV_ATOMIC_*` on `DXGI_FORMAT_R32G32_UINT`.
   - Initialize `atomicsBufferI64`, `atomicsImageI64`, and `atomicsSharedI64` cleanly in `DeviceD3D11.hpp` and `DeviceMetal.hpp` alongside `atomicsI64`.
   - Extend `nri::ShaderFeatures` ([`NRIDescs.h`](../../../ThirdParty/NRI/Include/NRIDescs.h#L2325)) with `atomicsBufferI64`, `atomicsImageI64`, and `atomicsSharedI64` while keeping `atomicsI64` intact for backward compatibility.

Extend [`RHIDeviceCapabilities`](../../../Engine/RHI/include/Kite/RHI/RHICommon.hpp#L70-L114), [`RHITextureFormat`](../../../Engine/RHI/include/Kite/RHI/RHITexture.hpp#L10-L32), `RenderTransientGraph.cpp`, and `RHIShader.cpp`:
- `bool SupportsShaderInt64 = false;` (`modernBackend && desc.shaderFeatures.nativeI64`)
- `bool SupportsBufferInt64Atomics = false;` (`SupportsShaderInt64 && desc.shaderFeatures.atomicsBufferI64`)
- `bool SupportsImageInt64Atomics = false;` (`SupportsShaderInt64 && desc.shaderFeatures.atomicsImageI64` **and** `GetFormatSupport(Format::R64_UINT)` includes `STORAGE_TEXTURE | STORAGE_TEXTURE_ATOMICS`)
- `bool SupportsSharedInt64Atomics = false;` (`SupportsShaderInt64 && desc.shaderFeatures.atomicsSharedI64`)
- `RHITextureFormat::R64_UINT` (`bpp = 8u`, mapping to `nri::Format::R64_UINT`, guarded by `SupportsImageInt64Atomics`, plus `bytesPerTexel = 8` for `R64_UINT` and `RG16_FLOAT` format support in `RenderTransientGraph.cpp`).
- Conditional `-fspv-extension=SPV_EXT_shader_image_int64` and `cs_6_6` compute shader model support in `RHIShader.cpp` (plus `ShaderPrewarmer.cpp` SM `6_6` prewarm entries with graceful fallback when a device lacks SM `6_6`), and verified `ReconcileSPIRVDescriptorBindings` handling of `OpTypeImage` `R64ui` / `Int64Atomics`.
- **Portable 64-bit Clear Policy:** Clear `VisBuffer64` (`R64_UINT` or `RWByteAddressBuffer`) via a lightweight compute clear kernel (`CSClearVisBuffer64`) writing `0xFFFFFFFF00000000ull` rather than relying on `CmdClearStorage` across D3D12 `R32G32_UINT` and Vulkan `VK_FORMAT_R64_UINT`.

Extend `BackendFeature` ([`RenderBackendPolicy.hpp`](../../../Engine/Renderer/include/Kite/RenderBackendPolicy.hpp)):
- `SoftwareRasterizer64` — enabled when `SupportsComputeShaders && SupportsShaderInt64 && (SupportsImageInt64Atomics || SupportsBufferInt64Atomics)` and `SupportsVisibilityBufferFormats`.
- `VirtualGeometryStreaming` — enabled when `SupportsComputeShaders && SupportsVisibilityBufferFormats` and device supports `ByteAddressBuffer` arena (`>= 64 MB` VRAM pool).

### 2.3 D3D12 64-DWORD Root Signature & M28 Compatibility Contract

All M26 compute and graphics pipelines MUST preserve the M23/M28 **`space0`..`space9` register space table** and remain strictly below D3D12's **64-DWORD Root Signature** ceiling (`ValidateM23PipelineRootSignature` enforced in CTest):
- **`space0`:** Per-pass push/root constants & view CBVs (`<= 24` DWORDs).
- **`space2`:** Pass-local compute UAV/SRVs (`PageRequests`, `VisSwClusterQueue`, `VisHwClusterQueue`, `OutVisBuffer64` / `OutVisBuffer64Raw`, deferred compact GBuffer `u0..u4`, `VisMaterialEvaluate` transient SRVs). Preserves `VisBufferBinning`'s `u5..u7, space2` (`g_OutBinArgs`, `g_OutTileLists`, `g_OutBinTelemetry`), `u10, space2` (`out_WaveTelemetry`), and landed M28 **`u11..u12, space2`** (`out_ReflectionEnvironment`/`out_ReflectionResponse`) inside `VisDeferredLighting` cleanly.
- **`space3`:** Clustered Forward+ light grid (`ClusterLightConstants`, `ClusterOffsetsCounts`, `ClusterLightIndices`, `LightBuffer`) consumed exclusively by `VisDeferredLighting` (never by `VisMaterialEvaluate`).
- **`space4`:** Landed M28 probe/GI/DBuffer float SRV slots `t0..t15` (`t9..t12` octahedral probes, `t13..t15` DBuffer) — bound to 1×1 neutral fallbacks when inactive and fed by `DecalBufferPass`/`EnvironmentCoordinator` when active so M28 DBuffer/Octahedral probes compose directly inside `VisMaterialEvaluate` & `VisDeferredLighting` with zero Root Signature churn.
- **`space8`:** Global geometry & visibility domain (`GPUInstanceData`, `UnifiedGeometryArena` + `FixedSlotPagePool` SRVs, `ClusterBVHNodes`, `SelectedClusters`, `VisBuffer` `R32_UINT`, `t8` `u_DecalCorrespondenceHash`). Uses `DecalReceiverMask` at `GPUInstanceData::ClusterAndReserved.w` intact.
- **`space9`:** Persistent generation-safe `RHIBindlessRegistry` tables (`g_BindlessMaterials`, `g_BindlessTexturesCube`, `g_BindlessTextures2D[]`, `g_BindlessSamplers[]`, plus `ByteAddressBuffer g_MaterialGraphParamHeap` for per-instance `MaterialGraph` scalar/vector parameters and bindless texture/sampler index arrays within the `<= 64` DWORD / `<= 7` descriptor-set limit).

---

## 3. End-to-End Nanite Virtual Geometry Pipeline Data Flow

```mermaid
flowchart TD
    RW["RenderWorld (Instances, Persistent Bindless IDs, WPO MaxWPOExtent & Cutout Flags)"]
    STR["VirtualGeometryStreamer (Fixed-Slot 128KB Page Pool, Fixup Table, Weighted LRU)"]
    CULL["MultiPassBVHCull (DispatchIndirect NodeQueueA <-> B + 2-Phase max() Hi-Z + Page Feedback)"]
    QSW["SWClusterQueue (Sub-Pixel / <= Threshold px)"]
    QHW["HWClusterQueue (Large Screen Clusters)"]
    QPRG["ProgrammableQueue (Cutout / WPO Clusters)"]
    SWR["VisBufferSWRaster (64-bit InterlockedMin Standard-Z: R64_UINT or Tile-Swizzled Buffer)"]
    HWR["VisBufferMeshShader / Indirect (Shared <=64 Verts + Per-Tri Cull -> R32_UINT packedVisID)"]
    PRG["ProgrammableVisRaster (Cutout alpha-test / WPO VS/MS -> R32_UINT packedVisID)"]
    EXP["VisBufferDepthExport (Merge SW VisBuffer64 + HW Depth -> Unified R32_UINT VisBuffer & D32 SceneDepth)"]
    PRE["Stage1Extract + Forward Prepass + GTAO + DecalBufferPass (M28 DBuffer & GeomNormal)"]
    MAT["VisMaterialEvaluate (Binned Built-in + MaterialGraph ParamHeap + Dual-Time WPO + M28 DBuffer -> Extended GBuffer)"]
    LGT["VisDeferredLighting (space3 Clustered Lights + M23/M29 Shadows + IBL/M28 Probes/GI -> HDR)"]

    RW --> STR
    STR --> CULL
    CULL -->|"Missing Page"| STR
    CULL --> QSW --> SWR
    CULL --> QHW --> HWR
    CULL --> QPRG --> PRG
    SWR --> EXP
    HWR --> EXP
    PRG --> EXP
    EXP --> PRE --> MAT --> LGT
```

---

## 4. Subsystem Technical Contracts (`4.1`–`4.8`)

### 4.1 Persistent Bindless Material Cache & Zero-Churn Submission (`M26-A0`)
- Replace `VisibilityBufferScenePass.cpp`'s per-frame `RegisterMaterialRecord` / `FlushMaterialHeap` / `UnregisterMaterialRecord` pattern with a **persistent material registry cache** keyed by `(MaterialAssetKey, MaterialRevision, ShaderVariantHash)` owned across frames in `RHISceneRenderer` / `SceneFrameState`.
- Raise `RHIBindlessDesc::MaxMaterials` and update `RHIBindlessRegistry::EvaluateTierBudget` (`Engine/RHI/src/RHIBindless.cpp`) so `MaxMaterials >= 8192` is permitted on both **Tier 1** and **Tier 2** (since `g_BindlessMaterials` consumes only a single `t0, space9` `StructuredBuffer` descriptor, `8192 × 128 B = 1 MB` VRAM; update any M23 tier-cap unit tests accordingly), updating slots only on material dirty/create/destroy events with `RHICompletionToken`-gated retirement.
- **Single-Pass Opaque Batch Prep (No Double-Draw):** Classify VisBuffer eligibility (`HandledByVisibilityBuffer`) *before* `SceneFrameState` builds Forward opaque batches once—removing the duplicate `PrepareOpaqueBatches()` rebuild inside `VisBufferDAGSelect` while guaranteeing `ForwardOpaquePass` never double-draws VisBuffer-owned items.
- **Multi-Material / Multi-Submesh Instance Support:** Lift M23's single-material-per-instance `seenInstance[instIdx]` restriction by either emitting one `GPUInstanceData` per submesh/material slot or maintaining an `InstanceMaterialTable` mapping `(InstanceIndex, MaterialSlot) -> BindlessMaterialIndex` consumed consistently by `CDAG` v2 and `VisDrawRecord`—ensuring `1M+`-triangle multi-material assets resolve all material slots accurately.
- **Acceptance:** Cuts **isolated `VisibilityBufferScenePass` / `VisBufferDAGSelect` CPU time to `< 1.0–1.5 ms`** on M23 scorecard scenes (measured separately from shared scene-submission overhead).

### 4.2 Shared-Vertex Mesh Shader, Per-Triangle Culling & Unified 32-Bit `packedVisID` (`M26-A1`)
- Rewrite [`VisBufferMeshShader.hlsl`](../../../Engine/Resources/Shaders/VisBufferMeshShader.hlsl) to ingest cluster-local vertex indices directly once per vertex instead of 3× unshared vertex-per-triangle expansion:
  - One mesh workgroup (`[numthreads(128, 1, 1)]` or hardware-optimal `64`/`128` lanes) processes **one complete cluster** (`<= 64` unique vertices, `<= 126` triangles) cleanly in a single group without splitting clusters in half.
  - Phase A (threads `< vertCount`): fetch & transform each unique cluster vertex once into `groupshared float4 gs_ClipPos[64]` and screen-space XY.
  - Phase B (threads `< triCount`): read compressed 3×8-bit local triangle indices, run **per-triangle culling** (degenerate/zero-area, back-face determinant matching instance cull mode & winding, frustum all-out, and sub-pixel raster-grid miss test), compact surviving triangles via prefix sum / `WavePrefixCountBits`, and emit tight `SetMeshOutputCounts(vertCount, survivingTriCount)` preserving the original cluster triangle index.
- **Unified 32-Bit `packedVisID` (`R32_UINT`) & Cluster-Only VisBuffer Invariant:**
  - Encode visibility IDs identically across HW Mesh/Indexed/Programmable rasterizers, `VisBufferStage1Extract.hlsl`, and SW Compute rasterizer:
    `packedVisID = ((visibleClusterIdx + 1u) << 7u) | (localTriIdx & 0x7Fu)` (`0u` = cleared background; `7` bits index `0..127` local triangles (`<= 126` cluster max); `25` bits address up to `33,554,431` visible clusters per frame).
  - **Cluster-Only VisBuffer Invariant (Zero 7-bit Overflow):** Because `localTriIdx` is strictly `7` bits, **every** geometry draw writing `packedVisID`—including the **Indexed Indirect `VisBufferRaster.hlsl` fallback** when Mesh Shaders are unavailable—MUST execute at cluster granularity (`<= 128` triangles per `VisDrawRecord`). Meshes without cooked `MSHL`/`CDAG` clusters (or discrete LOD draws exceeding `128` triangles) are either chunked into `<= 128`-triangle cluster draw records or routed cleanly to `ForwardOpaquePass` via `ClassifyMaterialVisibilityEligibility`.
  - Shrinks the HW Visibility Buffer target from `RG32_UINT` (`8 B/px`) to **`R32_UINT` (`4 B/px`)**, cutting VisBuffer raster/resolve bandwidth by **50%** and eliminating any mismatch between HW `uint2` and SW 64-bit low-32-bit payloads.

### 4.3 Two-Stage Deferred Visibility Resolve & Full Material Coverage (`M26-B1`, `M26-B2`)
- Split the `VisBufferResolve.hlsl` mega-kernel into two lightweight passes connected by **transient aliased targets (`RenderTransientGraph`)** (migrating `GBuffer0..3`—and `VisBuffer64` in Wave 3—into `RenderTransientGraph` alongside M28 `DecalDBuffer` / `SSR` / `Bloom` / `SSS` instead of persistent `ViewVisibilityResources`):
  1. **`VisMaterialEvaluate`:** Binned compute pass (`8x8` tiles classified by `VisBufferBinning`) that decodes 32-bit `packedVisID`, evaluates clip-space homogeneous barycentrics + analytical partial derivatives, pulls attributes, samples bindless textures via `SampleGrad`, invokes landed M28 `KiteApplyDecalDBuffer` (`t13..t15, space4`), and writes an **Extended Compact Transient GBuffer** plus receiver outputs (`ReceiverNormal`, `ReceiverMaterial`, `ReceiverMotionValidity`, `CorrespondenceID`):
     - **`GBuffer0` (`RGBA8_UNORM`):** `BaseColor.rgb`, `AO`
     - **`GBuffer1` (`RGBA16_SFLOAT`):** `OctNormal.xy` (16-bit octahedral world normal), `Roughness`, `Metallic`
     - **`GBuffer2` (`RGBA16_FLOAT`):** `Emissive.rgb`, exact-integer-encoded `ShadingModelID` (`0 = Sky / Non-VisBuffer / Forward-owned`, `1 = StandardPBR`, `2 = ClearcoatAnisotropy`, `3 = Sheen`) + compact low-bit material flags strictly within fp16 exact integer range (`<= 2048`, or a companion `R8_UINT` target if wider flag masks are needed).
     - **`GBuffer3` (`RGBA16_SFLOAT`, transient-aliased):** Extended material lobe payload selected exclusively by `ShadingModelID` — Clearcoat/Anisotropy (`Clearcoat`, `CoatRoughness`, `Anisotropy`, encoded tangent angle + bitangent handedness sign) OR Sheen (`SheenColor.rgb`, `SheenRoughness`). Materials authoring both Clearcoat and Sheen simultaneously route cleanly to `ForwardOpaquePass` (with an `AssetLinter` diagnostic) so `U9_Materials` maintains full M15/M16 parity (`PSNR >= 45 dB`); `Subsurface` keeps its explicit M15/M28 `ForwardOpaquePass` route sharing `SceneDepth`.
  2. **`VisDeferredLighting`:** Reads the transient GBuffer + `SceneDepth` + `space3` clustered light grid + M23 (or M29 VSM) shadows + `space4` IBL/Probes/DDGI + `space5` Froxel Fog and writes linear HDR (`RGBA16_FLOAT`), reducing VGPR register pressure by >40% and lifting D3D12 1080p resolve performance past `GPUIndirectLOD`. **Forward-Pixel Preservation:** Skips pixels with `ShadingModelID == 0` so `ForwardOpaquePass`-owned pixels (Skeletal `space6`, SSS, CustomShader) and M28 **`u11..u12, space2`** (`out_ReflectionEnvironment`/`out_ReflectionResponse`) for SSR/Planar integration are never overwritten.
- **`MaterialGraph` Compute Bin Lowering (`M26-B1.2`):**
  - Replace the per-draw `cbuffer MaterialParameters : register(b2, space0)` and `cbuffer MaterialBindlessIndices : register(b3, space0)` pattern in [`MaterialGraphHLSL.cpp`](../../../Engine/Asset/src/MaterialGraphHLSL.cpp#L84-L114) with **`MaterialGraphHLSL::LowerBindlessCompute(...)`**, reading per-material-instance scalar/vector parameters and 8-slot texture/sampler bindless indices via `ParamByteOffset` from a persistent **`ByteAddressBuffer g_MaterialGraphParamHeap`** (`space9`) indexed by `rec.MaterialIndex` so a single compute bin dispatch (`VisMaterialGraphEvaluate_<LayoutHash>`) shades arbitrarily many distinct MaterialGraph instances in parallel.
  - Extend `Kite::MaterialGraphCompiler` + `ShaderPrewarmer` to emit and prewarm `VisMaterialGraphEvaluate_<LayoutHash>` into `.kiteshader`, and set `isSupportedBindlessGraph = true` for eligible graphs in `VisibilityBufferScenePass`.
- **Programmable `Cutout` (`M26-B2.1`) & `WorldPositionOffset` (`M26-B2.2a`, `M26-B2.2b`) VisBuffer Paths:**
  - `Cutout`: Dedicated alpha-tested VisBuffer raster PSOs (`VS`/`PS` and `MS`/`PS` with `clip(alpha - Cutoff)`) writing identical 32-bit `packedVisID`.
  - `WPO` (**`M26-B2.2a`**): Add optional `WorldPositionOffset` output pin to `MaterialGraph` IR / `SurfaceOutput` (`MaterialGraph.cpp` & `MaterialGraphHLSL.cpp`) with a shared WPO subgraph `KiteEvaluateWPO(WPOInput, time)` (rejecting implicit-derivative `Sample()` nodes in WPO in favor of `SampleLevel(..., 0)`), add M25 Tier-1 reflected **`MaxWPOExtent`** metadata on `MeshInstance3D` (`SceneComponentCodecs.cpp`) + materials inflating BVH/cluster bounding spheres and AABBs prior to Frustum/Hi-Z culling, and add programmable WPO VisBuffer raster PSOs (`u_Time`).
  - `Dual-Time WPO Resolve` (**`M26-B2.2b`**): Thread `(u_Time, u_PrevTime)` into scene/resolve constants and evaluate dual-time (`t` and `t-1`) WPO inside `VisMaterialEvaluate` to produce exact surface derivatives and temporal `ReceiverMotionValidity` motion vectors (`KiteM26ResolveAndMaterialsTests`).

### 4.4 Quantized Cluster Vertex Compression & N-ary Cluster BVH (`M26-C1`)
- Upgrade `KTDC` v3 `CDAG` to **Schema Version `2`** (retaining Schema v1 read fallback + base LOD0 fallback):
  - **Quantized Cluster Payload (`>= 3.5x` arena compression vs 64B `RHIVertex3D`):**
    - Per-cluster quantization origin `int32_t QuantizedOrigin[3]` + mesh-uniform power-of-two `QuantizeStepShift` across exterior boundary vertices so shared seam vertices quantize to **exact identical integer lattice coordinates**, preventing T-junction cracks across differing LOD levels.
    - Packed vertex attributes per unique vertex: quantized delta position (`3×16`-bit or packed bitfield relative to cluster origin = `6–12 B`), 32-bit octahedral normal (`2×16` SNORM = `4 B`), tangent angle + bitangent sign (`2 B`), quantized UV (`uint16_t2` / `fp16` = `4 B`), optional packed vertex color (`4 B`) -> **~16–22 bytes/vertex** + **3 bytes/triangle** (`uint8_t3` local indices) instead of `64 B/vertex + 12 B/tri`.
  - **Hierarchical N-ary Cluster BVH (`ClusterBVHNode`):** Replace flat root lists and 4,096-node arrays with a compact `4`-way or `8`-way BVH of bounding spheres + error bounds (`ParentMaxError`, `ChildMinError`, child pointers: inner BVH nodes or leaf cluster-group pointers) per mesh/streaming unit, scaling seamlessly to `1,000,000+` triangles per asset.

### 4.5 Deadlock-Free Multi-Pass `DispatchIndirect` BVH Traversal & Subtree Hi-Z (`M26-C2`)
- Replace instance-local lane-0 `ClusterDAGCutSelect.hlsl` AND avoid vendor-unsafe persistent global work-stealing spin-loops by implementing **Bounded Multi-Pass `DispatchIndirect` BVH Traversal (`BVHTraverseLevel.hlsl`)**:
  - Maintain ping-pong device queues **`NodeQueueA` <-> `NodeQueueB`** (with simple `DispatchIndirect` argument buffers generated after each level pass, `<= 10` bounded levels covering `4^10 = 1M+` clusters/mesh; `>= 65,536` scene instances, `>= 524,288` active clusters). Each thread processes one queued BVH node independently with zero cross-workgroup spin-waiting—**100% immune to GPU TDR/deadlock on all D3D12/Vulkan drivers**.
  - Tests Frustum AABB (inflated by `MaxWPOExtent`) + conservative Phase-1 previous-frame `max()` Hi-Z at inner-node granularity, checks LOD error criterion `projParentError > thresholdPx`, and either pushes children to the next level's queue OR emits leaf clusters whose `projSelfError <= thresholdPx` into candidate cluster buffers (if resident) or `PageRequests` (if unstreamed, automatically substituting the finest resident ancestor cluster).
  - Runs Phase 1/Phase 2 leaf normal-cone + Hi-Z filtering and classifies visible clusters into **`SWClusterQueue`**, **`HWClusterQueue`**, and **`ProgrammableQueue`** (`Cutout`/`WPO`), tracked via async readback telemetry.

### 4.6 Hybrid 64-Bit Atomic Compute Software Rasterizer — Standard-Z Safe (`M26-D1`, `M26-D2`)
- **Explicit Standard-Z Atomic Ordering (`InterlockedMin`):**
  - KiteEngine's entire renderer uses **Standard-Z** (`CompareOp::LESS`, `0.0` = near, `1.0` = far, cleared to `1.0`). Because IEEE-754 non-negative floats in `[0.0, 1.0]` preserve ascending unsigned integer ordering, `VisBufferSWRaster.hlsl` packs:
    `uint64_t packed = (uint64_t(asuint(depth)) << 32) | uint64_t(packedVisID);`
    and commits using **`InterlockedMin`** against a buffer/texture cleared to `0xFFFFFFFF00000000ull` (`depth > 1.0f` sentinel, `packedVisID = 0`). *(Using `InterlockedMax` on un-inverted Standard-Z depths is strictly forbidden as it would retain the farthest surface.)*
- **`CSClearVisBuffer64`, Pixel-Size Classifier & Dual Storage Paths:**
  - Clear `VisBuffer64` (`R64_UINT` or `RWByteAddressBuffer`) via `CSClearVisBuffer64` writing `0xFFFFFFFF00000000ull` (portable across D3D12 `R32G32_UINT` and Vulkan `VK_FORMAT_R64_UINT` without relying on `CmdClearStorage`), and alias `VisBuffer64` in `RenderTransientGraph` cleanly.
  - Clusters whose projected bounding box / average triangle edge is `<= NaniteSWThresholdPx` (outside near-plane clip and non-Cutout/non-WPO) dispatch to `VisBufferSWRaster.hlsl`; larger, near-clipped, or Cutout/WPO clusters dispatch to HW rasterizers.
  - **Primary Path (`SupportsImageInt64Atomics`):** `RWTexture2D<uint64_t>` backed by `RHITextureFormat::R64_UINT` / `nri::Format::R64_UINT` (`[[vk::image_format("r64ui")]]` on Vulkan, `DXGI_FORMAT_R32G32_UINT` + `AtomicInt64OnTypedResourceSupported` on D3D12).
  - **Fallback Path (`SupportsBufferInt64Atomics && !SupportsImageInt64Atomics`):** `RWByteAddressBuffer` / `RWStructuredBuffer<uint64_t>` addressed via `8×8` tile-swizzled coordinates (`InterlockedMin64`), guaranteeing identical pixels and cache locality without typed-image atomics.
  - Rasterizes with 8-bit sub-pixel fixed-point half-space edge equations matching DX12/Vulkan top-left fill conventions (`0` quad overshading).
- **`VisBufferDepthExport`, Post-M28 Pass Ordering & `VisBufferStage1Extract` Upgrade (`M26-D2`):**
  - Merges HW-rasterized VisBuffer (`R32_UINT` + hardware `D32_FLOAT` depth) and SW-rasterized `VisBuffer64` (`depth` + `packedVisID`) into unified `SceneDepth` (`D32_FLOAT` via depth-export PS `SV_Depth`) and unified `VisBuffer` (`R32_UINT`).
  - **Mandatory Post-M28 Schedule (`RHISceneRendererPasses.cpp`):** `VisBufferDepthExport` runs immediately after HW/SW/Programmable VisBuffer rasterization and **strictly BEFORE `VisBufferStage1Extract`, Forward Prepass, `GTAOPass`, and `DecalBufferPass`**, guaranteeing unified depth/VisID availability before decal projection, geometric-normal extraction, Forward/Skeletal `space6` depth arbitration, Cutout, Transparent, SSAO/GTAO, SSR, and future M29 VSM marking. Upgrade `VisBufferStage1Extract.hlsl` to decode unified `R32_UINT` `packedVisID` and quantized `CDAG` v2 clusters.

### 4.7 Virtual Geometry Fixed-Slot `VPAG` Page Streaming & Residency Feedback (`M26-E1`, `M26-E2`)
- **Dedicated Fixed-Slot VRAM Page Pool (Zero Fragmentation) & M24 Telemetry:**
  - Isolate streaming pages from [`UnifiedGeometryArena`](../../../Engine/SceneRendering/include/Kite/UnifiedGeometryArena.hpp) (which remains a 64B-aligned free-list for discrete fallback LODs and non-Nanite assets).
  - Introduce **`FixedSlotPagePool`** (`Default 256 MB`, configurable budget): fixed **`128 KB` physical slots** (`2,048` slots at `256 MB`) indexed by `uint16_t PhysicalPageID` with `O(1)` lock-free slot allocation/eviction and **zero external fragmentation**.
  - Register `FixedSlotPagePool` with M24's `MemoryTelemetryRegistry` (`PhysicalBacking` for the device pool buffer + `LogicalBreakdown` gauge for resident streaming page bytes).
- **Cooker `VPAG` Layout, Store-Only `KTPK` v2 & `O(1)` Range I/O (`M26-E1`):** Partition each `CDAG` v2 asset into:
  - Always-resident **Root Page** (`Page 0`: top BVH nodes + coarsest root clusters so every mesh draws immediately with zero pop-in).
  - **`64–128 KB` Streaming Pages (`1..N`):** Topologically grouped cluster subtrees + fixup metadata (`FixupDependencies`: child page IDs + parent group enable flags) individually compressed via LZ4 inside `KTDC` `VPAG`.
  - **Store-Only `KTPK` v2 + `TryReadEntryRange`:** `.kitebin` entries containing `VPAG` MUST be packaged with `PackageCompressionCodec::None` in `KTPK` v2 (eliminating double-LZ4 and whole-entry decompression). Expose `Package::TryReadEntryRange(...)` (`Engine/Core/include/Kite/Package.hpp`) and `FileSystem::ReadFileRange(...)` so `JobSystem` workers read exact `64–128 KB` page spans in `O(1)` I/O.
- **GPU Demand Feedback & Async `JobSystem` Upload (`M26-E2`):**
  - `MultiPassBVHCull` increments priority scores into a bounded GPU `PageRequest` hash/ring buffer (max `~4096` requests/frame) read back asynchronously with `N-frame` ring latency (zero GPU stalls).
  - CPU `VirtualGeometryStreamer` reads requested byte ranges via `Package::TryReadEntryRange` / `FileSystem::ReadFileRange`, LZ4-decodes pages on `JobSystem` worker threads, streams pages into `FixedSlotPagePool` via `NRIStreamer` (`RHICompletionToken`), applies atomic GPU `PageTable` + `HierarchyFixup` patches only after completion and dependency pages are resident, and evicts cold pages via weighted LRU while keeping parent clusters resident as fallback.

### 4.8 Visual Diagnostics, M24 Profiler Integration & `AssetLinter` `G001`–`G004` (`M26-F1`)
- **Nanite Visual Diagnostics & M24/M25 Wiring:** Add `NaniteVisualizeMode` (`None`, `Triangles`, `Clusters`, `DAGLevels`, `HWRasterVsSWRaster`, `OverdrawHeatmap`, `PageStreaming`) rendered via `NaniteVisualizePass` in `SceneRendering`, exposed via M25's decomposed Editor UI (`Editor/src/Services/ViewportSceneWindow.cpp`, `EditorMenuBar.cpp`) + `RenderDiagnostics` telemetry, and instrument every M26 pass with `KITE_PROFILE_SCOPE` + `RenderGraph` GPU timestamps for M24 `ProfilerPanel`.
- **`AssetLinter` Rules `G001`–`G004` (`Engine/Cooker/src/AssetLinter.cpp`):**
  - `G001`: Non-manifold / zero-area / degenerate cluster geometry error.
  - `G002`: Oversized static mesh without streaming `VPAG` / `CDAG` v2 warning.
  - `G003`: Invalid or under-provisioned Nanite `FixedSlotPagePool` budget diagnostic.
  - `G004`: Unsupported `MaterialGraph` node causing VisBuffer Forward fallback diagnostic.

---

## 5. Fallback Matrix & Platform Degradation Policy

| Hardware / Config Capability | Effective Geometry Route | Notes |
|---|---|---|
| D3D12 `SM 6.6` / Vulkan 1.3 (`SupportsImageInt64Atomics` + `MeshShaders` + `BindlessTier >= 1`) | **Full Nanite (`R64_UINT` Image SW Raster):** Quantized `CDAG` v2 + Fixed-Slot `VPAG` Streaming + Multi-Pass `DispatchIndirect` BVH Cull + **64-bit `R64_UINT` `InterlockedMin` SW Raster** + Shared-Vert Mesh Shader HW Raster (`R32_UINT` `packedVisID`) + Two-Stage Deferred VisResolve (`MaterialGraph`/Cutout/WPO) | Peak `10M+` triangle throughput; `0` quad overshading on sub-pixel clusters; requires bounded NRI `R64_UINT` patch |
| SM 6.5 / Vulkan (`MeshShaders` + `SupportsBufferInt64Atomics`, `!SupportsImageInt64Atomics`) | Same pipeline using **`RWByteAddressBuffer` 8×8 tile-swizzled 64-bit `InterlockedMin` SW Raster** + Depth Export | Identical visual output; buffer-atomic SW raster path verified cleanly |
| `SupportsMeshShaderInterface == false` or `SupportsShaderInt64 == false` | **Indexed Indirect VisBuffer (Cluster-Only `<= 128`-tri)** (`MSHL` / `CDAG` v2 via `RHIIndirectCommandBatch` + Hardware Indirect Count) + Two-Stage Deferred Resolve | Preserves full material & VisBuffer parity on older GPUs; unclustered discrete LOD meshes route to `GPUCulledIndexedIndirectLOD` / `ForwardOpaquePass` |
| `MSAA > 1`, `IsSubCapture`, or `SupportsVisibilityBufferFormats == false` | M23 **`GPUCulledIndexedIndirectLOD`** (`GPUIndirectLOD` + `space3` Clustered Forward+) | Preserved intact from M23 |
| `GeometryVisibilityMode::CPUForward` (or `BindlessTier == 0` on D3D12/Vulkan) | M23 **`CPUForward`** (`LODS` autoLOD + fixed-slot lighting + diagnostics) | Unchanged RHI compatibility path |
