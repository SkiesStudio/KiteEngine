# Milestone 36B — Pre-M37 Render Hardening, VSM/Vulkan Optimization, Reversed-Z & RDG Blackboard Architecture

**Status:** Proposed (`Phase 65B.0`–`65B.2` — `3` Release Waves / `6` Batches `M36B-A0`..`M36B-C2` / `12` Atomic Checkpoints `M36B-A0.1`..`M36B-C2.2`, covering `10` Canonical Requirements `C36B-01`..`C36B-10`).  
**Baseline:** Post-[M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) (Virtual Shadow Maps & Compute Skeletal Nanite), [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md) (`IRenderFeature` facade, Unified RDG + Physical Transient VRAM Aliasing, Multi-Queue), [M30](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) (Production Quality Preset Defaults & Benchmark Rollout), and [M36](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) (`KiteDepthCommon.hlsli` linearization hook & VSM WPO Shadow Parity).  
**Scheduling & Handoffs:** Executes sequentially after **M30** and **M36** and strictly **before [M37 Open-World Lighting, Atmosphere & Color Pipeline 2.0](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md)** (`M30 -> M36 -> M36B -> M37 -> M37B`). Resolving the VSM GPU bottleneck, Vulkan ~2x gap, Standard-Z precision limit, and `FrameRecordState` coupling **ahead of M37** eliminates high-rework-multiplier debt before M37 adds 5–6 new depth-, shadow-, and RDG-coupled passes.  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 3 Structural Remediation Pillars

Auditing the live post-M30/pre-M37 rendering pipeline (`Engine/RHI`, `Engine/Renderer`, `Engine/SceneRendering`, and `Engine/Resources/Shaders`) exposes **3 high-leverage bottlenecks** that compound sharply if left until after M37:

1. **VSM GPU Bottleneck Remediation (`12–23 ms` -> `<= 4.0 ms`) & Vulkan ~2x Parity (`C36B-01`..`C36B-04`):**
   - *Observed Root Causes:* Under `KiteM29ScorecardTests` (`RTX 3070`, `1080p`, `--no-validation`), `VSM Total` measures `16.45 ms` on D3D12 and `30.70 ms` on Vulkan (`VSMRaster` = `12.17 ms` / `23.13 ms`) despite a `98.39%` physical page cache hit rate, while `M30-D1` promotes `EnableVirtualShadowMaps = true` on `High`. Five concrete defects drive this cost:
     1. [`VSMRenderPass.cpp`](../../../Engine/SceneRendering/src/Passes/VSMRenderPass.cpp), [`VSMClusterCull.cpp`](../../../Engine/SceneRendering/src/Passes/VSMClusterCull.cpp), and [`VSMShadowRaster.cpp`](../../../Engine/SceneRendering/src/Passes/VSMShadowRaster.cpp) execute `VSMDirtyPyramid`, 8-level `VSMClusterCull`, and `VSMShadowRaster` even when `mgr->GetDirtyTileCount() == 0`; `VSMShadowRaster.cpp` also repopulates `space9` bindless descriptors every frame even when no `Cutout` shadow casters are present.
     2. `VSMClusterCull.cpp` issues 32+ per-level `AddGlobal` UAV barriers + `TransitionBuffer` splits across a fixed `kVSMMaxBVHDepth = 8` loop, starving command overlap and causing heavy L2 flushes on Vulkan (`vkCmdPipelineBarrier2`).
     3. [`VSMClusterCull.hlsl`](../../../Engine/Resources/Shaders/VSMClusterCull.hlsl) computes `AllocateSelectedCluster`, `PushTraverseNode`, and `BinClusterToDirtyTiles` via per-thread global `InterlockedAdd` without wave compaction, and routes clusters up to `64` texels (`swThresh * 16`) into the compute SW rasterizer instead of restricting SW raster to true micro-clusters (`<= 8–12` texels).
     4. [`VSMClusterRasterSW.hlsl`](../../../Engine/Resources/Shaders/VSMClusterRasterSW.hlsl) uses `64`-thread groups, recomputes all 3 edge equations from scratch per pixel without incremental stepping, flips `area < 0` instead of culling backfaces on 1-sided casters, and performs `InterlockedMin` without an early-Z pre-check.
     5. [`VSMClusterRasterHW.hlsl`](../../../Engine/Resources/Shaders/VSMClusterRasterHW.hlsl) submits unclipped triangles across a full `4096x4096` attachmentless viewport, discarding out-of-tile fragments only in `PSMain` after rasterization.
   - *Resolution:* Short-circuit clean frames, coalesce buffer-scoped barriers by active BVH depth, add SM 6.0 Wave Prefix Sum compaction + strict `<= 8–12` texel SW threshold, rewrite SW raster (`128` threads, incremental edge stepping, 1-sided backface cull, early-Z guard), add per-tile bounds culling in `MSMain` + early-Z guard in `PSMain`, and eliminate redundant `ALLOW_UPDATE_AFTER_SET` descriptor churn so Vulkan tracks within `<= 1.25x` of D3D12.

2. **Main-View Reversed-Z Depth Cutover (`1.0` Near -> `0.0` Far, `C36B-05`..`C36B-07`):**
   - *Observed Root Causes:* All 48 depth-touching shaders, [`PerspectiveCamera.cpp`](../../../Engine/Renderer/src/PerspectiveCamera.cpp), `RHIPipeline` defaults, `VisBuffer64Common.hlsli`, `HiZ.hlsl`, `TAA.hlsl`, `SSR.hlsl`, `GTAO.hlsl`, and `AtmosphericSkybox.hlsl` currently use Standard-Z (`0 -> 1`). Over `4km–16km+` open-world vistas (M34/M35) and M37 volumetric/SSR/DOF passes, Standard-Z exhausts `D32_FLOAT` mantissa resolution beyond a few hundred meters and degrades 64-bit `VisBufferSWRaster` precision.
   - *Resolution:* Centralize depth conventions in a new canonical shader header `Engine/Resources/Shaders/KiteDepthCommon.hlsli` (`KITE_REVERSED_Z`), flip main-view projection (`PerspectiveCamera::SetPerspective`), depth clears (`0.0f`), PSO depth tests (`CompareFunc::Greater` / `GreaterEqual`), 64-bit Visibility Buffer (`CSClearVisBuffer64` clear `0` + `InterlockedMax`), conservative Hi-Z (`min` pyramid + `boxMaxZ >= hizMinZ`), and all 48 depth-consuming shaders before M37 adds new depth-dependent pipelines. Directional Ortho CSM/VSM linear depth and receiver bias stay explicitly isolated via `kShadowNearDepth` / `kShadowFarDepth` to preserve calibrated shadow stability.

3. **RDG Resource Blackboard, Autonomous `IRenderFeature` & Zero-Alloc Frame Hot Path (`C36B-08`..`C36B-10`):**
   - *Observed Root Causes:* M29B's mechanical TU split left a ~140-field central [`FrameRecordState`](../../../Engine/SceneRendering/src/RHISceneRendererPasses.cpp) unpacked via `const auto&` bindings across [`RHISceneRendererPasses_ExecuteAndFinalize.cpp`](../../../Engine/SceneRendering/src/RHISceneRendererPasses_ExecuteAndFinalize.cpp), while [`RenderFeature.hpp`](../../../Engine/SceneRendering/include/Kite/RenderFeature.hpp) casts an opaque `void* FrameState` to [`RHISceneRendererFeatureFrameState`](../../../Engine/SceneRendering/src/RHISceneRendererFrameState.hpp). Meanwhile [`RenderGraph::Compile()`](../../../Engine/Renderer/src/RenderGraph.cpp) allocates `std::unordered_map<std::string, uint32_t>` and scans buffers linearly, and pass `Prepare()` methods build temporary `std::vector<nri::Descriptor*>` allocations every frame.
   - *Resolution:* Replace `FrameRecordState` / `void* FrameState` with a typed, frame-arena-backed `RenderFrameBlackboard` (`BlackboardBaseTargets`, `BlackboardVisibility`, `BlackboardShadow`, `BlackboardLighting`, `BlackboardPostProcess`), make the 6 built-in `IRenderFeature` classes own their own transient resource declarations, replace string hashmaps/vectors in `RenderGraph::Compile()` with `PassNameHash` + reusable scratch buffers, and convert per-frame descriptor range updates to stack `std::array` / `std::span` (`0` steady-state heap allocations).

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 36B changes strictly enforce [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` baseline allowances):

| Layer | Module(s) | Owns in M36B | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core` (`OBJECT`) | Reuses `TrackedTempAllocator` linear frame arena and M24 `MemoryTelemetryRegistry` / `Profiler` recording metrics. | `RHI`, `Renderer`, `Scene`, `SceneRendering`, `Editor` |
| **Level 1** | `RHI` (`OBJECT`) | Main-view `Greater`/`GreaterEqual` PSO defaults ([`RHIPipeline.cpp`](../../../Engine/RHI/src/RHIPipeline.cpp)), `RHIDevice` / Vulkan descriptor & barrier hygiene, `std::span`-friendly descriptor updates. | `Scene`, `Asset`, `SceneRendering`, `Editor` |
| **Level 2** | `Renderer` (`OBJECT`) | `RenderFrameBlackboard` typed RDG blackboard, Reversed-Z `perspectiveRH_ZO` in [`PerspectiveCamera.cpp`](../../../Engine/Renderer/src/PerspectiveCamera.cpp), zero-alloc `PassNameHash` + `m_CompileScratch` in [`RenderGraph.cpp`](../../../Engine/Renderer/src/RenderGraph.cpp). | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | Unchanged (`0` RHI/Renderer leakage). | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering`, `Resources/Shaders` | VSM short-circuit & barrier batching (`VSMRenderPass`, `VSMClusterCull`, `VSMShadowRaster`), rewritten SW/HW VSM shaders, `KiteDepthCommon.hlsli` + 48-shader Reversed-Z migration, autonomous `IRenderFeature` Blackboard wiring, stack `std::array`/`std::span` pass descriptors. | `<imgui.h>`, `Editor` headers |
| **Level 5** | `Cooker`, `Tests`, `Editor` | `ShaderPrewarmer` parity for any updated VSM/VisBuffer/depth shaders, `KiteM36BVSMAndVulkanPerfTests`, `KiteReversedZPrecisionTests`, `KiteM36BBlackboardAndZeroAllocTests`. | Bypassing `RenderService` |

---

## 3. Architecture & Execution Flow

```mermaid
flowchart LR
    subgraph PreM37 ["M36B Hardening Track (Post-M30 & M36, Strictly Pre-M37)"]
        W0["Wave 0: VSM Short-Circuit, Wave Cull, SW/HW Raster Rewrite & Vulkan Parity"]
        W1["Wave 1: KiteDepthCommon.hlsli, PerspectiveCamera, VisBuffer64 Max-Z, Hi-Z & 48 Shaders"]
        W2["Wave 2: RenderFrameBlackboard, Autonomous IRenderFeature & Zero-Alloc RenderGraph"]
    end

    subgraph Downstream ["Clean Era 6 Foundation for M37"]
        M37["M37 Lighting 2.0: Atmosphere, Clouds, 3-Cascade DDGI, Area VSM, Stochastic SSR & Lens"]
    end

    W0 -->|"VSM <= 4.0 ms D3D12 / <= 5.5 ms Vulkan"| M37
    W1 -->|"Reversed-Z 16 km Precision"| M37
    W2 -->|"0 Heap Allocs & Modular RDG Blackboard"| M37
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.3`) & Explicit Non-Goals

### 4.1 VSM Optimization & Vulkan Parity Contract (`C36B-01`..`C36B-04`)
- **Clean-Frame Short-Circuit:** When `VirtualShadowMapManager::GetDirtyTileCount() == 0`, `VSMDirtyPyramid`, `VSMClusterCull`, and `VSMShadowRaster` return `RenderPassStatus::Disabled` during `Configure()` (or record `0` dispatches when active views are empty), keeping only `VSMMarkPages` active to detect newly requested shadow tiles.
- **Batched Barriers & Wave Compaction:** `VSMClusterCull` replaces per-level `AddGlobal` barriers with buffer-scoped transitions batched into 1 `RHIBarrierGroup` per active BVH level, stops traversal early once the ping-pong queue is empty, and uses SM 6.0 `WavePrefixCountBits`/`WaveActiveSum` to compact cluster and tile-bin writes.
- **Strict SW/HW Routing & Raster Efficiency:** `IsSWClusterCandidate` admits only true micro-clusters (`extentTexels <= 12.0` texels). `VSMClusterRasterSW.hlsl` executes at `128` threads/group with incremental edge stepping, 1-sided backface culling (`KITE_VIS_MAT_FLAG_TWO_SIDED`), and early-Z depth pre-check before `InterlockedMin`. `VSMClusterRasterHW.hlsl` performs per-tile bounds culling in `MSMain` prior to `SetMeshOutputCounts` and early-Z load checks in `PSMain`. `VSMShadowRaster.cpp` binds `space9` only when `Cutout` shadow casters exist in the active frame and caches generation checks to avoid redundant `2,048`-descriptor copies.

### 4.2 Main-View Reversed-Z Depth Contract (`C36B-05`..`C36B-07`)
- **Canonical Header (`KiteDepthCommon.hlsli`):** Defines `KITE_REVERSED_Z 1`, `KiteNearDepth = 1.0`, `KiteFarDepth = 0.0`, `KiteDepthCloser(a, b)`, `KiteIsSkyDepth(d)` (`d <= 1e-6`), and `KiteLinearizeSceneDepth(rawDepth, nearClip, farClip)`.
- **Shadow Isolation:** Directional Ortho CSM and Directional VSM clipmaps preserve calibrated linear ortho depth (`kShadowNearDepth`, `kShadowFarDepth`) so existing receiver-plane bias and PCF/PCSS filters remain deterministic without re-tuning shadow biases.
- **Visibility Buffer & Hi-Z Flip:** `VisBuffer64Common.hlsli`, `CSClearVisBuffer64.hlsl`, and `VisBufferSWRaster.hlsl` clear to `0ull` and pack depth into the upper 32 bits for `InterlockedMax`. `HiZ.hlsl` computes conservative furthest-depth `min` reductions, and `GPUClusterCull.hlsl` tests `boxMaxZ >= hizMinZ`.

### 4.3 `RenderFrameBlackboard` & Zero-Alloc Frame Contract (`C36B-08`..`C36B-10`)
- **`RenderFrameBlackboard`:** Fixed-capacity type-indexed table allocated from the view's `TrackedTempAllocator` scratch arena (`Engine/Renderer/include/Kite/RenderFrameBlackboard.hpp`), exposing domain structs (`BlackboardBaseTargets`, `BlackboardVisibility`, `BlackboardShadow`, `BlackboardLighting`, `BlackboardPostProcess`).
- **Feature Autonomy:** `RenderFeatureContext` replaces `void* FrameState` with `RenderFrameBlackboard* Blackboard`. Each `IRenderFeature` declares its own transient resources in `Setup()` and binds passes via typed Blackboard lookups, retiring the monolithic `FrameRecordState` unpack lists in `RHISceneRendererPasses*.cpp`.
- **Zero-Alloc Hot Path:** `RenderGraph::Compile()` replaces string hash maps with `uint64_t` `PassNameHash` + dense vector scratch (`m_CompileScratch.clear()` retaining capacity), and hot pass `Prepare()`/`Record()` methods pass stack `std::array` / `std::span<nri::Descriptor* const>` descriptors (`0` Debug CRT allocations per steady-state frame).

### 4.4 Explicit Non-Goals
- `VisDeferredLighting` shading-tile classification (`SimplePBR` vs `FullExtended`), live `RenderWorker` adoption in `KiteRuntime`/`KiteEditor`, and splitting the 4 remaining `> 1,000`-line `RHI`/`Renderer` TUs (`RHIShader.cpp`, `RenderContracts.cpp`, `RenderGraph.cpp`, `RHIResource.cpp`) remain cleanly scheduled in [**M37B**](../MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/ARCHITECTURE.md) after M37 finalizes all Era 6 lighting inputs.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Adapter/driver lacks SM 6.0 Wave Ops (`SupportsWaveOpsCompute == false`) | `VSMClusterCull.hlsl` falls back via compile-time macro to group/scalar `InterlockedAdd` compaction without validation errors. |
| Adapter/driver lacks Mesh Shaders (`SupportsMeshShaderInterface == false`) | `VSMShadowRaster` cleanly uses `VSMClusterRasterHW` Vertex Fallback (`VSFallbackMain`) with early-Z `PSMain` guard and `<= 64`-DWORD parity. |
| `VSM` disabled or exhausted (`ForceM23Shadows` / `ExhaustionFallback`) | `VirtualShadowFeature` skips VSM passes cleanly and M23 CSM/Local shadows remain unaffected by main-view Reversed-Z cutover. |
| Secondary preview / PiP view requests subset of passes | `RenderFrameBlackboard` tracks optional domain entries safely (`Find<T>() == nullptr` when unused) and `RenderGraph` Dead-Pass Culling skips unreferenced producers cleanly. |
