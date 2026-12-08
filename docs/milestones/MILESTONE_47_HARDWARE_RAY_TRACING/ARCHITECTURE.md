# Milestone 47 — Hardware Ray Tracing 2.0 Architecture

- **Status:** **Completed & Verified (`e6d48109`)** (`Phase 76.0`–`76.3` — `4` Release Waves / `8` Batches `M47-A0`..`M47-D2` / `16` Atomic Checkpoints `M47-A0.1`..`M47-D2.2`, covering `12` Canonical Requirements `C47-01`..`C47-12`).
- **Scorecard & Closure:** [`M47_RAY_TRACING_SCORECARD.md`](../../reviews/M47_RAY_TRACING_SCORECARD.md) · [`M47_CLOSURE_REPORT.md`](../../reviews/M47_CLOSURE_REPORT.md).
- **Baseline:** Reopens and modernizes the deferred **`RT-01`..`RT-09`** objectives from frozen [**M16**](../../ROADMAP.md#1-master-milestones-directory) (`6b189a10`) directly onto KiteEngine's post-M46 modern renderer stack: [**M29B RenderGraph v2 & AsyncCompute**](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md), [**M36 Material System 2.0**](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) (`space9` bindless), [**M36B Reversed-Z & Blackboard**](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md), [**M37 DDGI & Stochastic Hi-Z SSR**](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md), [**M38 Skeletal/Morph Arena**](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md), [**M43–M45 LWC Terrain, Nanite `RTPR` Proxy & Foliage**](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/ARCHITECTURE.md), and [**M46 Sunlight & SkyAtmosphere 2.0**](../MILESTONE_46_SUNLIGHT_AND_SKY_ATMOSPHERE_2_0/ARCHITECTURE.md).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Source-Grounded Readiness Audit & Gap Summary

Auditing KiteEngine against `ThirdParty/NRI` ([`NRIRayTracing.h`](../../../ThirdParty/NRI/Include/Extensions/NRIRayTracing.h)), `Engine/RHI`, `Engine/Renderer`, `Engine/Cooker`, and `Engine/SceneRendering` confirms the codebase is structurally ready for hardware ray tracing, with **5 existing seams** and **5 missing implementation layers**:

### Existing Seams Ready to Wire
1. **NRI & Hardware Support Verified (`RTX 3070` = `Tier 3`):** Both Direct3D 12 (`ID3D12Device14`) and Vulkan `1.3` (`VK_KHR_acceleration_structure`, `VK_KHR_ray_query`, `VK_KHR_ray_tracing_pipeline`, `VK_EXT_opacity_micromap`) report **`Hardware Ray Tracing: YES (Tier 3)`** (`DXR 1.2` / Inline RayQuery `>= 2`), mapped via [`RHIDevice.cpp`](../../../Engine/RHI/src/RHIDevice.cpp#L446-L447). [`RHICommandBuffer.cpp`](../../../Engine/RHI/src/RHICommandBuffer.cpp#L306-L319) already handles `StageBits::ACCELERATION_STRUCTURE` and `ACCELERATION_STRUCTURE_READ/WRITE` barriers, and [`RHIShaderReflection.cpp`](../../../Engine/RHI/src/RHIShaderReflection.cpp#L536-L537) recognizes `D3D_SIT_RTACCELERATIONSTRUCTURE`.
2. **M44 `"RTPR"` Proxy Cook Seam:** [`StaticRTFallbackProxy.hpp`](../../../Engine/Asset/include/Kite/StaticRTFallbackProxy.hpp) + [`AssetSerializer.cpp`](../../../Engine/Asset/src/AssetSerializer.cpp#L768-L781) already cook and deserialize coarse triangle proxies (`<= 2,048` tris/mesh) inside `.kitemesh` packages so static BLAS construction avoids dense Nanite CDAG cluster geometry.
3. **Renderer Policy & Effect Fallback Seams:** [`SceneRenderSettings.hpp`](../../../Engine/Renderer/include/Kite/SceneRenderSettings.hpp#L29-L37) (`DDGIBackendMode::RTDDGI`, `SSRBackendMode::RTReflection`, `EnableRayTracing`), [`GeometryVisibilityPolicy.hpp`](../../../Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp#L106-L138) (`RayTracingIntegrationMode::DeferredPendingM16RT -> ActiveM16RT`, `DecalRayTracingHitPolicy`), [`ScreenSpaceReflectionPass.hpp`](../../../Engine/SceneRendering/src/Passes/ScreenSpaceReflectionPass.hpp#L131-L133), and [`GIService.hpp`](../../../Engine/Renderer/include/Kite/GIService.hpp) (`DDGIBackendMode::RTDDGI`) provide typed route arbitration and clean non-RT fallback behavior.

### Missing Layers Owned by M47
1. **RHI Interface & Resource Layer (`C47-01`–`C47-03`):** [`RHIDevice.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIDevice.hpp#L27-L34) `NRIInterfaces` does not yet query `nri::RayTracingInterface`; [`RHIShaderDxcCompile.cpp`](../../../Engine/RHI/src/RHIShaderDxcCompile.cpp#L158-L186) needs `-fspv-extension=SPV_KHR_ray_query` (and `SPV_KHR_ray_tracing` + optional `-E` omission for `lib_6_6`); and `Engine/RHI` lacks `RHIAccelerationStructure` (BLAS/TLAS wrappers, scratch ring, compaction, and completion-token deferred retirement).
2. **RenderGraph Acceleration Structure Tracking (`C47-02`):** [`RenderGraph.hpp`](../../../Engine/Renderer/include/Kite/RenderGraph.hpp) tracks textures and buffers (`BufferResource`), not opaque AS build/read/compaction barrier transitions across Graphics and `AsyncComputeQueue`.
3. **Scene AS Manager & Dynamic LWC Refit (`C47-04`–`C47-06`):** No runtime component or pass builds cached static `"RTPR"` BLASes, refits M38 deformed skeletal/morph BLASes (`ComputeDeformedArena`), filters radius-bounded M43 Terrain/M45 Foliage instances, or packs LWC (`ViewOriginD`)-rebased `nri::TopLevelInstance` buffers.
4. **Effect Bodies & Shared SVGF Denoiser (`C47-07`–`C47-09`):** Directional/Local Ray-Traced Shadows (coupled to `M46` `SolarAngularRadius`), Ray-Traced GGX Reflections (`SSRBackendMode::RTReflection`), and `RT-DDGI` ray-marcher (`DDGIBackendMode::RTDDGI` sampling `M46 SkyViewLUT`/`TransmittanceLUT` on sky miss) do not yet exist in `Engine/SceneRendering`.
5. **Tooling, Presets, Prewarmer & Linter (`C47-10`–`C47-12`):** Viewport RT debug views, Quality Preset toggles, `ShaderPrewarmer` RayQuery SPIR-V/DXIL variants, and `AssetLinter` `R001`–`R002` checks are pending.

---

## 2. Strategic Backend Architecture: `RayQuery` Compute-First + Tiered Fallback

To harmonize cleanly with M29B's `RenderGraph`, M36's `space9` bindless materials (`BindlessTier 2` D3D12 / `Tier 1` Vulkan), M46's `SkyViewLUT`, and the strict **`<= 64`-DWORD D3D12 Root Signature ceiling**:

- **Primary Path (`RayTracingTier >= 2`, DXR 1.1 / `VK_KHR_ray_query`):**
  All Wave 2 effects (**RT Shadows**, **RT Reflections**, and **RT-DDGI**) execute as **SM `6_6` Compute Shaders using Inline `RayQuery<RAY_FLAG_...>`** (`CSMain`).
  - Zero complex Shader Binding Table (SBT) combinatorial bloat per material graph.
  - Direct access to existing `space9` bindless textures/samplers/materials and M44 `space8` geometry metadata inside `<= 64` DWORDs.
  - Eligible for `AsyncComputeQueue` scheduling where barriers allow.
- **Wave 0 Experimental `RayTracingPipeline` Seam (`Tier >= 1`):** `Engine/RHI` cleanly exposes `CreateRayTracingPipeline` + SBT allocation for `Tier == 1` compatibility fixtures and optional future multi-bounce/callable work without forcing Wave 2 production passes through SBT marshaling.
- **Zero-Regression Non-RT Fallback (`Tier < 2` or `EnableRayTracing = false`):** Every view falls back seamlessly to VSM/CSM shadows (`M29`), Stochastic Hi-Z SSR (`M37`), and Raster-Capture DDGI (`M37`), with zero console/validation errors.

---

## 3. Layered Module Ownership (`scripts/architecture_rules.json` v3.0.0)

| Layer | Module(s) | Owns in M47 | Must Exclude |
|---|---|---|---|
| **Level 1** | `RHI`, `Core` | Query `nri::RayTracingInterface` & tiers (`SupportsRayQuery`, `SupportsRayTracingPipeline`, `SupportsOpacityMicromap`), add `RHIAccelerationStructure` (BLAS/TLAS + scratch allocator + compaction + `RHICompletionToken` retirement), update `RHIShaderDxcCompile` (`SPV_KHR_ray_query`/`SPV_KHR_ray_tracing`, `lib_6_6`), and support `AccelerationStructure` descriptors. | `Renderer`, `Scene`, `SceneRendering`, `<imgui.h>` |
| **Level 2** | `Renderer`, `Asset` | Extend `RenderCapabilities`, `RenderDiagnostics` (AS build ms, BLAS/TLAS memory, active instance count, coverage/fallback reason), `SceneRenderSettings` (`RayTracingOptions`, `RTDebugViewMode`, `SSRBackendMode`, `DDGIBackendMode`), `RenderGraph` AS barrier states, and `GeometryVisibilityPolicy` (`ActiveM16RT`). | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor` |
| **Level 3** | `Scene` | Add optional per-entity RT flags (`VisibleInRayTracing`, `CastRayTracedShadows`, `UseRTProxyIfAvailable`) on mesh/light components & codecs with backward-compatible defaults. | `SceneRendering`, `<imgui.h>`, `Editor`, `Plugins/*` |
| **Level 4** | `SceneRendering`, `Engine/Resources/Shaders` | Implement `RayTracingASFeature` + `RayTracingSceneBuilder` (static `"RTPR"` BLAS cache, M38 skeletal BLAS refit, LWC `ViewOriginD` TLAS compaction/budgeting), shared SVGF spatiotemporal denoiser, `RayTracedShadowPass`, `RayTracedReflectionPass`, `RT-DDGI` `DDGIPass` backend (wired to M46 `SkyViewLUT`/`TransmittanceLUT`), `Cutout` inline alpha testing via `space9`, and RT debug visualizations (`<= 1,000`L/TU, `<= 64` DWORDs). | Direct `<imgui.h>` / `Editor` headers |
| **Level 5** | `Cooker`, `EditorUI`, `Editor`, `Tests` | **`Cooker`:** `ShaderPrewarmer` RayQuery SPIR-V/DXIL parity & `AssetLinter` `R001`–`R002`. **`EditorUI`/`Editor`:** Render FX RT toggles, RT preset tiers, Inspector RT properties, Viewport `RTDebugViewMode` overlays & `ProfilerPanel` AS/RT VRAM metrics. **`Tests`:** `KiteM47*Tests` CPU + D3D12/Vulkan GPU suites & `verify_runtime_export.py`. | `Cooker` excludes `Scene`, `SceneRendering`, `Editor` |

---

## 4. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph GeometrySources ["Geometry & LWC Extraction (Wave 1)"]
        STATIC["Static Meshes (.kitemesh RTPR Proxy / Base)"]
        SKEL["M38 Skeletal / Morph ComputeDeformedArena"]
        WORLD["M43 Terrain Tiles & M45 Foliage (Radius-Culled)"]
        RES["SceneExtraction + ViewOriginD LWC Rebase"]
    end

    subgraph ASBuilder ["RHI Acceleration Structure Pipeline (Waves 0–1)"]
        BLAS["BLAS Cache (Static Compacted + Dynamic Refit)"]
        TLAS["Per-Frame TLAS Builder + Coverage/Budget Guard"]
        RGLUT["g_RTInstanceMeta & space9 Material LUT"]
    end

    subgraph RayQueryEffects ["SM 6.6 Inline RayQuery Effects & Denoise (Wave 2)"]
        RTSHAD["RayTracedShadowPass (M46 SolarAngularRadius Cone)"]
        RTREFL["RayTracedReflectionPass (GGX + space9 Material + SVGF)"]
        RTDDGI["DDGIPass (DDGIBackendMode::RTDDGI 3-Cascade Clipmap)"]
        SKY["M46 SkyViewLUT / TransmittanceLUT (Sky Miss Radiance)"]
    end

    subgraph ResolveAndFallback ["Deferred/Forward Resolve & Fallback (Wave 2–3)"]
        LIT["VisDeferredLighting / ForwardPBR / Specular Resolve"]
        FB["Raster Fallback (M29 VSM / Hi-Z SSR / Raster DDGI)"]
        DBG["PostProcess LUT/RT Debug Overlays & ProfilerPanel"]
    end

    STATIC --> BLAS
    SKEL --> BLAS
    WORLD --> RES --> TLAS
    BLAS --> TLAS
    TLAS --> RGLUT
    TLAS --> RTSHAD
    TLAS --> RTREFL
    TLAS --> RTDDGI
    RGLUT --> RTSHAD
    RGLUT --> RTREFL
    RGLUT --> RTDDGI
    SKY -->|"Miss Radiance"| RTREFL
    SKY -->|"Miss Radiance"| RTDDGI
    RTSHAD --> LIT
    RTREFL --> LIT
    RTDDGI --> LIT
    FB -.->|"Tier < 2 or RT Off"| LIT
    RTSHAD --> DBG
    RTREFL --> DBG
```

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Adapter reports `RayTracingTier < 2` (`SupportsRayQuery == false`) or `VK_KHR_ray_query` disabled | Route arbitration keeps `RayTracingIntegrationMode::OffRasterFallback`; passes cleanly fall back to VSM (`M29`), Stochastic Hi-Z SSR (`M37`), and Raster-Capture DDGI (`M37`) with structured diagnostic status. |
| Cooked `.kitemesh` lacks `"RTPR"` section or `"RTPR"` fails `SourceGeometryHash` check | `RayTracingSceneBuilder` falls back transparently to base LOD `Positions`/`Indices` (respecting mesh vertex budget) and surfaces a cooker warning via `AssetLinter R001`. |
| Dense open-world scene (`M43`/`M44`/`M45`) exceeds `MaxRTInstances` or `MaxASMemoryMB` budget | Enforce distance-sorted priority (camera frustum + local lights + large occluders first), clamp TLAS population within budget, set `CoverageIncomplete = true` on `RenderDiagnostics`, and blend VSM beyond RT distance. |
| Dynamic entity destroyed or window resized mid-flight during AS build | Defer BLAS/TLAS/Scratch destruction strictly behind `RHICompletionToken` / `Epoch`; reset temporal SVGF history cleanly on camera cut or resolution change. |
| Unbuilt AS resource read or missing barrier inside `RenderGraph` | Graph validation rejects unbuilt AS reads or invalid `ACCELERATION_STRUCTURE_READ`/`WRITE` transitions before submission in Debug & GPU validation tests. |
