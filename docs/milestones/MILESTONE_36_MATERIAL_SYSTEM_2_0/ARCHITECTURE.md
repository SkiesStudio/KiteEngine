# Milestone 36 — Material System 2.0: Hierarchical MaterialInstance, MaterialFunction, Expanded Node Library, Cutout VisBuffer & Mip Texture Streaming Architecture

**Status:** Proposed (`Phase 65.0`–`65.3` — `4` Release Waves / `8` Batches `M36-A0`..`M36-D2` / `16` Atomic Checkpoints `M36-A0.1`..`M36-D2.2`, covering `12` Canonical Requirements `C36-01`..`C36-12`).  
**Baseline:** Post-M26 (two-stage `VisMaterialEvaluate` + [`VisMaterialGraphEvaluate`](../../../Engine/Resources/Shaders/VisMaterialGraphEvaluate.hlsl) + [`VisDeferredLighting`](../../../Engine/Resources/Shaders/VisDeferredLighting.hlsl), persistent [`RHIBindlessRegistry`](../../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp) `space9`), [M28](../MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md) (Decal/Probe route unification), [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md) (`RenderMaterialTable` zero-string snapshots, `AsyncCopyQueue` DMA uploads, and hitch-free Async PSO workers with clean graphics-queue fallback), [M33 Wave 0](../MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md) (`RenderProceduralTextureOverride`, `(MaterialGen, TextureOverrideKey)` descriptor caching, `Texture2DArray` DXIL/SPIR-V reflection), M24 ([`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) & [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp)), and M21 (`KTDC`/`KTPK` v2, [`.kitetex`](../../../Engine/Core/include/Kite/CookedTexture.hpp), `.kiteshader`, [`CookGraphBuilder`](../../../Engine/Cooker/src/CookGraphBuilder.cpp)). Zero hard dependency on deferred M16 RT; runs parallel or post-M34/M35.  
**Scheduling & Handoffs:** Scheduled in Era 6 atop **M26/M28/M33 Wave 0** (and merged with **M30** ahead of [**M36B Pre-M37 Render Hardening**](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md) and [**M37**](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md)) to deliver an AAA production Material Authoring, Instancing, `Cutout` VisBuffer, VSM WPO Shadow Parity, and Mip Texture Streaming stack while keeping `<= 64` DWORD D3D12 Root Signatures and strict D3D12/Vulkan 1.3 parity. Shares canonical `VertexColor` and `InstanceRandom` Material Graph schemas with [Milestone 35 (`Plugins/Foliage`)](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md).  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & Resolved Material Gaps

Upgrading KiteEngine's Material compiler, authoring workflow, VisBuffer coverage, and texture streaming while strictly preserving [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and D3D12 `<= 64`-DWORD Root Signatures resolves **6 structural gaps**:

1. **Expanded Production Material Graph Node Library (`70+` Built-in Nodes, `C36-01`–`C36-02`):**
   - [`BuiltinMaterialNodes.cpp`](../../../Engine/Asset/src/BuiltinMaterialNodes.cpp) and [`BuiltinMaterialLowerings.cpp`](../../../Engine/Asset/src/BuiltinMaterialLowerings.cpp) currently provide ~28 nodes, lacking essential geometric, math, and procedural authoring primitives (`VertexColor`, `ViewDirection`, `WorldNormal`, `Divide`, `Smoothstep`, `TriplanarSample`, `ParallaxOcclusionMapping`, `Noise`).
   - *Resolution:* Expand the pure-CPU built-in node & HLSL lowering registries from ~28 to **70+ canonical nodes** across three groups:
     - **Mesh & Scene Inputs:** `VertexColor` (matching M35 `FoliageWindBend` vertex channel schema), `UV1`, `WorldNormal`, `WorldTangent`, `ViewDirection`, `CameraPosition`, `ObjectPosition`, `ObjectBounds`, `InstanceRandom` (matching M35 per-instance seed schema), `ScreenPosition`, `SceneDepth`, `PixelDepth`, `IsFrontFace`.
     - **Math & Control Ops:** `Divide`, `Modulo`, `Abs`, `Sign`, `Floor`, `Ceil`, `Round`, `Frac`, `Min`, `Max`, `Saturate`, `Step`, `Smoothstep`, `Remap`, `Dot`, `Cross`, `Normalize`, `Length`, `Distance`, `Reflect`, `Refract`, `Sqrt`, `Exp`, `Log`, `Atan2`, `TransformVector` (`Tangent`/`Object`/`World`/`View`), `Branch`, `StaticSwitch`, and `DitherTemporalAA`.
     - **Texture & Procedural Nodes:** `TextureParameter2D` (instance-overridable slot), `TriplanarSample`, `ParallaxOcclusionMapping` (`POM` with deterministic silhouette/step-count caps), `SimplexNoise`, `VoronoiNoise`, `FBM`, `RotateUV`, `Panner`, and `Swizzle`.
   - Preserve strict WPO subgraph validation in [`MaterialGraphHLSL.cpp`](../../../Engine/Asset/src/MaterialGraphHLSL.cpp) (rejecting implicit-derivative texture nodes or fragment-only inputs inside `WorldPositionOffset`).

2. **Hierarchical `MaterialInstance` (`AssetKind::MaterialInstance`) with Zero-Recompile Overrides (`C36-03`–`C36-05`):**
   - Currently [`RenderGraphOverride`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L46-L59) only overrides `Float`–`Float4` scalars/vectors per instance, forcing artists to duplicate entire `MaterialGraph` assets (triggering full shader + PSO recompilation) whenever only albedo, normal, ORM, or roughness maps change across props.
   - *Resolution:* Add `AssetKind::MaterialInstance` ([`AssetDSL.hpp`](../../../Engine/Asset/include/Kite/AssetDSL.hpp)) and `AssetType::MaterialInstance` ([`AssetTypes.hpp`](../../../Engine/Asset/include/Kite/AssetTypes.hpp)) supporting multi-level inheritance (`Parent Master MaterialGraph` → `Child MaterialInstance` → `Sub-Instance`) with deterministic DAG cycle detection:
     - **Scalar/Vector Parameter Overrides:** Resolved down the parent chain and packed into GPU parameter blocks (`space9` ByteAddress param heap / instance CBV) with **0 shader recompiles and 0 new PSOs**.
     - **Texture Parameter Overrides (`TextureParameter2D`):** Remap `RHIBindlessRegistry` `space9` texture indices in VisBuffer (`GPUBindlessMaterialRecord`) and reuse M33 Wave 0's `(MaterialGen, TextureOverrideKey)` descriptor set caching on Forward+ with **0 shader recompiles and 0 new PSOs**.
     - **`StaticSwitch` Overrides:** Folded at `MaterialGraphIR` compilation time, deduplicated by canonical `SemanticKey`, and prewarmed into `.kiteshader` for zero runtime DXC compilation in Shipping builds.

3. **Reusable `MaterialFunction` Subgraphs (`AssetKind::MaterialFunction`) & Material Layer Blending (`C36-06`–`C36-07`):**
   - Artists currently cannot factor repeated node subgraphs (detail normals, triplanar blending, wetness/snow overlays) across multiple materials.
   - *Resolution:* Add `AssetKind::MaterialFunction` (`.kiteasset` typed input/output subgraphs) expanded/inlined directly during `MaterialGraphIR` lowering (**0 runtime GPU call overhead**, deterministic DAG cycle checks, and transitive dependency tracking in [`CookGraphBuilder.cpp`](../../../Engine/Cooker/src/CookGraphBuilder.cpp)). Ship canonical built-in functions (`MF_Triplanar`, `MF_DetailNormal`, `MF_WetnessPuddle`, `MF_WeatherSnow`) and `MaterialLayerBlend` integrating with M32 `SceneWind` / `Plugins/Weather` and `VertexColor`.

4. **`Cutout` VisBuffer Compute Parity & Built-in Master Graph Consolidation (`C36-08`–`C36-09`):**
   - [`EvaluateBindlessComputeEligibilityFromIR`](../../../Engine/Asset/src/MaterialGraphHLSL.cpp#L157-L205) currently restricts `VisMaterialGraphEvaluate` to `Opaque` graphs (`Cutout` graphs drop back to `ForwardOpaquePass`), and fixed-function [`Material.hpp`](../../../Engine/Renderer/include/Kite/Material.hpp) maintains parallel `ForwardPBR.hlsl` shaders.
   - *Resolution:* Extend `EvaluateBindlessComputeEligibilityFromIR` and [`VisMaterialGraphEvaluate.hlsl`](../../../Engine/Resources/Shaders/VisMaterialGraphEvaluate.hlsl) to evaluate `Cutout` MaterialGraphs directly in M26 Two-Stage VisBuffer (while keeping `Subsurface`, `Dual-Lobe`, `Transparent`, and `Texture2DArray` Terrain graphs cleanly routed to `ForwardOpaquePass` / `TransparentAndRefractionPass` sharing `SceneDepth`). Provide canonical Built-in Master `MaterialGraph` + `MaterialInstance` templates (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`) unifying fixed `Material` authoring onto one canonical shader pipeline with 100% lossless migration of existing `.kitemat`/`.kiteasset` assets.

5. **Camera-Distance Mip-Level `.kitetex` Streaming & Async Background Shader/PSO Compilation (`C36-10`–`C36-11`):**
   - [`MaterialGraphResources.cpp`](../../../Engine/SceneRendering/src/MaterialGraphResources.cpp#L30-L53) currently uploads all mip levels synchronously at asset load, risking VRAM spikes on 2K/4K PBR sets and stalls when editing graphs or loading large scenes.
   - *Resolution:* Stream high-resolution BCn top mips asynchronously over `enkiTS` + store-only `KTPK` v2 / `DerivedCacheStore` via [`FileSystem::ReadFileRange`](../../../Engine/Core/include/Kite/FileSystem.hpp#L48-L53) while keeping low tail mips (`<= 64×64`) permanently resident so surfaces never flash blank; enforce configurable VRAM pool caps tracked in M24 `MemoryTelemetryRegistry::RegisterCustomDomain("TextureStreamingPool", MemoryDomainKind::PhysicalBacking)` with LRU mip demotion and default-off `TextureMipStreaming` debug visualization on [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp). Harden [`MaterialGraphCompileQueue`](../../../Engine/SceneRendering/include/Kite/MaterialGraphCompileQueue.hpp) + PSO pipeline compilation so cold loads and live edits compile asynchronously off the render thread while rendering a deterministic placeholder fallback material (zero frame hitches).

6. **Headless Cooking, Transitive Dependency Graph & `AssetLinter` `M001`–`M004` (`C36-12`):**
   - Extend `CookGraphBuilder`, [`ShaderPrewarmer`](../../../Engine/Cooker/include/Kite/ShaderPrewarmer.hpp), [`TextureCooker`](../../../Engine/Cooker/include/Kite/TextureCooker.hpp) (mip-streamable `.kitetex` layout preserving `CookedTextureCodec` `TEX2` compatibility), and [`AssetLinter`](../../../Engine/Cooker/src/AssetLinter.cpp) with rules `M001`–`M004`.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M36 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | Reuses [`CookedTextureCodec`](../../../Engine/Core/include/Kite/CookedTexture.hpp) (`KTDC` `TEX2`), [`FileSystem::ReadFileRange`](../../../Engine/Core/include/Kite/FileSystem.hpp#L49), `enkiTS`, M24 [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp). | `RHI`, `Renderer`, `Physics`, `Scene`, `Editor`, `SceneRendering` |
| **Level 1** | `RHI` (`OBJECT`) | [`RHIBindlessRegistry`](../../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp) `space9` dynamic texture/param re-indexing, mip-tail-resident partial mip upload + safe `RHICompletionToken` residency swap, async PSO worker helpers. | `Scene`, `Asset`, `SceneRendering`, `Editor` |
| **Level 2** | `Asset`, `Renderer`, `MaterialGraphCompiler` (`OBJECT`) | **`Asset`:** `AssetKind::{MaterialInstance, MaterialFunction}`, `MaterialInstance` / `MaterialFunction` pure-CPU documents & resolvers, 70+ built-in nodes/lowerings (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Cutout` compute eligibility in `MaterialGraphHLSL.cpp`, legacy `Material` -> Master Graph migration. **`MaterialGraphCompiler`:** `StaticSwitch` folding, `MaterialFunction` inlining, `<= 64`-DWORD validation. **`Renderer`:** `TextureMipStreaming` default-off channel on `ViewportDebugDrawSettings`, `RenderMaterialData` instance key parity. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | `MaterialInstance` / legacy `Material` component reference codecs (`SceneComponentCodecs`), zero-disk Undo/Redo deltas. | `SceneRendering`, `<imgui.h>`, `Editor`, `Plugins/*` |
| **Level 4** | `SceneRendering`, `EngineBundle` | `MaterialGraphRuntime` / `MaterialGraphResources` `(MaterialGen, TextureOverrideKey)` & `space9` zero-recompile instance binding, `VisMaterialGraphEvaluate` `Cutout` support, async [`MaterialGraphCompileQueue`](../../../Engine/SceneRendering/include/Kite/MaterialGraphCompileQueue.hpp) placeholder swap, `TextureStreamingManager` mip pager (`"TextureStreamingPool"`). | Direct `<imgui.h>` / `Editor` headers |
| **Level 5** | `Cooker`, `UI`, `Editor`, `Runtime` | **`Cooker`:** `CookGraphBuilder` transitive `MaterialInstance`/`MaterialFunction` edges, `ShaderPrewarmer` `StaticSwitch` permutation prewarm, `TextureCooker` streamable mip layout, `AssetLinter` `M001`–`M004`. **`UI`/`Editor`:** `MaterialInstanceEditorPanel`, `MaterialFunction` graph editor, override reset/inheritance UI. **`Runtime`:** Strict VFS `KTPK` v2 zero-DXC streaming execution. | `Cooker` excludes `Scene`, `SceneRendering`, `Editor` |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph Authoring ["Pure-CPU Asset & Compiler Layer (Engine/Asset + Engine/MaterialGraphCompiler)"]
        Nodes["70+ Built-in Nodes (VertexColor, Math, Triplanar, POM, Noise)"] --> IR["MaterialGraphIR (MaterialFunction Inlining + StaticSwitch Folding)"]
        MatFunc["AssetKind::MaterialFunction (.kiteasset Subgraphs)"] --> IR
        MatInst["AssetKind::MaterialInstance (Scalar, Vector, Texture & Switch Overrides)"] -->|"Parent Chain Resolve (Cycle-Checked)"| IR
        IR -->|"Canonical SemanticKey"| Compiler["MaterialGraphCompiler (DXIL + SPIR-V, <= 64 DWORDs)"]
    end

    subgraph Runtime ["Zero-Recompile GPU Binding, Streaming & Prewarm (SceneRendering + Cooker)"]
        Compiler -->|"CompileQueue Async + Placeholder Fallback"| RuntimeRes["MaterialGraphRuntime (space9 Bindless + TextureOverrideKey Cache)"]
        MatInst -->|"Texture & Param Index Remap (0 Recompiles)"| RuntimeRes
        RuntimeRes -->|"Opaque & Cutout"| VisBuf["M26 VisMaterialGraphEvaluate + VisDeferredLighting"]
        RuntimeRes -->|"SSS / Dual-Lobe / Translucent / Texture2DArray"| Fwd["ForwardOpaquePass / TransparentAndRefractionPass"]
        TexPager["TextureStreamingManager (enkiTS + ReadFileRange + TextureStreamingPool)"] -->|"Resident Tail + Top Mip Swap"| RuntimeRes
        Cooker["Engine/Cooker (CookGraph + ShaderPrewarmer + TextureCooker + AssetLinter M001-M004)"] -->|"Strict VFS KTPK v2 (.kiteshader + .kitetex)"| TexPager
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.4`)

### 4.1 Expanded Built-in Node Library (`C36-01`–`C36-02`)
- **Cross-Milestone Schema Parity (`M35` Alignment):** `VertexColor` (`float4` RGBA vertex attribute) and `InstanceRandom` (`float` deterministic per-instance seed in `[0, 1)`) use the exact vertex/instance semantic contract consumed by [M35 Foliage](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) `FoliageWindBend` (`R` = trunk, `G` = branch, `B` = leaf, `InstanceSeed`).
- **Node Budget & Safety Guards:**
  - `ParallaxOcclusionMapping` (`POM`) enforces clamped step counts (`4..32` steps), optional distance fade, and explicit `SampleTexture2DGrad` / `SampleLevel` emission so derivatives stay well-defined on both D3D12 DXIL and Vulkan SPIR-V.
  - `TextureParameter2D` declares an overridable parameter name, default `.kiteasset` texture path, color space (`sRGB`/`Linear`), and sampler policy without generating duplicate HLSL bindings across `MaterialInstance` children.
  - Implicit-derivative nodes (`SampleTexture2D`, `SceneDepth` screen derivatives) remain rejected in `WorldPositionOffset` subgraphs during pure-CPU IR validation.
  - `SceneDepth` and `PixelDepth` route depth linearization through a single shared helper (`KiteLinearizeSceneDepth` in `Engine/Resources/Shaders/KiteDepthCommon.hlsli`) so M36B's Reversed-Z cutover applies automatically with zero node rework.

### 4.2 Hierarchical `MaterialInstance` & `MaterialFunction` Contracts (`C36-03`–`C36-07`)
- **Multi-Level Inheritance & Cycle Rejection:** `MaterialInstanceResolver` resolves `ParentMaterialUUID` chains iteratively (`maxDepth = 16`, immediately returning `MG_INSTANCE_CYCLE` on loop or `MG_INSTANCE_MISSING_PARENT` on dangling UUID).
- **Zero-Recompile Override Routing:**
  - Scalar/Vector overrides update only the instance's slice in `RHIBindlessRegistry` `MaterialGraphParamHeapBuffer` (`t1, space9`) or scalar `RenderGraphOverride` buffer.
  - Texture overrides update `RHIBindlessRegistry` `Texture2D` handle indices in the instance param block (for VisBuffer `space9` graphs) or lookup cached Forward+ descriptor sets keyed by `(MaterialGen, TextureOverrideKey)` (extending M33 Wave 0's cache in `MaterialGraphRuntime`) — **zero shader recompile, zero PSO stall**.
  - Only `StaticSwitch` boolean overrides alter the resolved `MaterialGraphIR` and spawn a distinct `SemanticKey` shader permutation (prewarmed into `.kiteshader`).
- **`MaterialFunction` Inlining:** `MaterialFunction` assets store typed input/output pins and an internal node graph (nesting allowed up to `maxDepth = 8` with DAG cycle rejection). `MaterialGraphIR` inlines function subgraphs prior to dead-code elimination and HLSL lowering so generated shaders incur zero function-call overhead.

### 4.3 `Cutout` VisBuffer Compute Parity, VSM WPO Shadow Parity & Legacy `Material` Unification (`C36-08`–`C36-09`)
- **`Cutout` VisBuffer Route:** `EvaluateBindlessComputeEligibilityFromIR` accepts `SurfaceType == "Opaque"` and `"Cutout"` / `"AlphaCutout"` when `TextureCount <= kMaxMaterialGraphBindlessTexturesTier2`, emitting alpha-mask discard parity inside `VisBufferRaster`/`VisBufferMeshShader` alpha-test paths and `VisMaterialGraphEvaluate.hlsl` while preserving M26 `<= 64`-DWORD Root Signatures and M28 `t9..t15, space4` ABI slots.
- **VSM WPO Shadow Parity:** Replaces the hardcoded sinusoidal `VSMApplyOptionalWPO` stub in [`VSMClusterRasterHW.hlsl`](../../../Engine/Resources/Shaders/VSMClusterRasterHW.hlsl#L91-L101) with genuine `KiteEvaluateWPO` / M32 `EngineWind` (`b12, space0`) / M35 `FoliageWindBend` shadow evaluation (`<= 64` DWORDs) so animated foliage and Material Graph WPO casters match main-view silhouettes in Virtual Shadow Maps.
- **Built-in Master Material Consolidation:** Introduce `M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, and `M_GlassRefraction` built-in Master `MaterialGraph` assets paired with `MaterialInstance` deserialization shims so legacy fixed-function [`Material`](../../../Engine/Renderer/include/Kite/Material.hpp) properties migrate losslessly onto one unified shader compiler and rendering path.

### 4.4 Mip-Level `.kitetex` Streaming, Async PSOs & `AssetLinter` `M001`–`M004` (`C36-10`–`C36-12`)
- **Mip-Level Texture Streaming (`TextureStreamingManager`):**
  - Extends `TextureCooker` / `CookedTextureCodec` (`KTDC` `TEX2`) so cooked `.kitetex` entries packed as **store-only `KTPK` v2** allow O(1) `FileSystem::ReadFileRange` reads of individual high-res mips (`Mip 0..K`) while keeping the mip tail (`<= 64×64`) permanently resident in `RHITexture`.
  - Camera projected texel density drives priority queues on `enkiTS` worker threads; mip promotion/eviction consumes [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md)'s `AsyncCopyQueue` DMA uploads when available (falling back cleanly to graphics-queue upload), allocates/retires RHI resources via `RHICompletionToken`, and reports resident VRAM to `MemoryTelemetryRegistry::RegisterCustomDomain("TextureStreamingPool", MemoryDomainKind::PhysicalBacking)`.
  - Exposes default-off `TextureMipStreaming` debug tint channel on [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp).
- **Non-Blocking Async Shader/PSO Compilation:** Scene loading and live Material Graph edits submit immutable snapshots to [`MaterialGraphCompileQueue`](../../../Engine/SceneRendering/include/Kite/MaterialGraphCompileQueue.hpp) and M29B-aligned `enkiTS` background PSO compilation tasks, rendering an animated neutral placeholder material until `FinalizeGeneration` succeeds on the RHI owner thread. Zero-recompile `MaterialInstance` overrides index directly into M29B's `RenderMaterialTable` without inflating per-instance CPU snapshot size.
- **`AssetLinter` Rules (`M001`–`M004`):**
  - `M001` *(Error)*: Broken or cyclic `MaterialInstance` parent chain or missing/cyclic `MaterialFunction` reference.
  - `M002` *(Error)*: `MaterialInstance` scalar/vector/texture override type, slot name, or color-space (`sRGB` vs `Linear`) mismatch against its resolved Master Graph.
  - `M003` *(Error)*: Unprewarmed `StaticSwitch` permutation or D3D12 `> 64`-DWORD Root Signature violation in Shipping cook.
  - `M004` *(Warning)*: Streamed `.kitetex` missing resident mip tail, non-BCn format on `2D` world texture, or `TextureStreamingPool` VRAM budget oversubscribed.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| `MaterialInstance` has cyclic `ParentMaterialUUID` or missing parent asset | `MaterialInstanceResolver` rejects the chain with `MG_INSTANCE_CYCLE` / `MG_INSTANCE_MISSING_PARENT`, binds deterministic magenta error fallback material, and `AssetLinter` emits `M001`. |
| `MaterialInstance` references a missing or corrupt texture override path | Falls back to parent Master Graph default texture (or `RHIBindlessRegistry` `FallbackWhiteIndex`/`FallbackFlatNormalIndex`) without crashing or dropping the entire draw call. |
| Async shader or PSO compilation fails during live graph edit | Previous ready generation (`previousReady`) remains active in viewport (`0` blink/crash) while `MaterialGraphStudioPanel` displays structured `MaterialGraphDiagnostic`. |
| `TextureStreamingPool` VRAM budget saturated under dense `4K` scenes | LRU demotes farthest unreferenced top mips down to resident `<= 64×64` tail cleanly, keeping `TextureStreamingPool` inside budget without blank textures or `Out-Of-Memory` errors. |
| Strict VFS `KiteRuntime` encounters missing `.kiteshader` for a `StaticSwitch` permutation | Shipping `AssetLinter` `M003` prevents exporting unprewarmed permutations; runtime logs structured error and swaps to safe fallback shader without invoking DXC in Shipping builds. |
