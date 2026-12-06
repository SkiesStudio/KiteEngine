# KiteEngine Material System Architecture

This document provides the complete technical reference for **KiteEngine's current Material System 2.0** across the `Direct3D 12` and `Vulkan 1.3` RHI backends (post-M26/M28/M29 Nanite & VSM, M32 Unified Wind, M33–M35 Terrain/Water/Foliage, M36 Material System 2.0, M36B Reversed-Z, M37 Cinema Color & Area/IES/Cookie Lighting, and M37B Deferred Shading-Tile Binning & TU Hygiene).

---

## 1. Overview & Layered Module Architecture

KiteEngine converges **authoring paths** onto **one shared physically based shading model (`PBRCommon.hlsli` / `SurfaceLightingCommon.hlsli`)** across Forward+, Two-Stage M26/M37B Visibility Buffer (`Opaque` and `Cutout`), Skeletal `48 B` Vertex / Compute VisBuffer, VFX `space7` Vertex-Pulling, and Projected `DBuffer` Decals:

1. **Flat PBR `Material` ([`Material.hpp`](../../Engine/Renderer/include/Kite/Material.hpp)) & Built-in Master Graphs:** Fixed-parameter PBR asset (`.kiteasset` / legacy `.kitemat`, plus lossless migration onto Master Graph templates `M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`) driving `ForwardPBR.hlsl` and `GPUBindlessMaterialRecord` (`space9`).
2. **Programmable `MaterialGraph` ([`MaterialGraph.hpp`](../../Engine/Asset/include/Kite/MaterialGraph.hpp)):** Node-based surface & WPO/VFX graph (`70+` built-in nodes, `12` `PBRMasterOutput` signatures including `CoreCutout` / `CoreCutoutWPO`) compiled from pure-CPU IR into DXIL/SPIR-V across Forward+, `space9` Bindless, Compute VisBuffer (`VisMaterialGraphEvaluate`), WPO Vertex/Mesh/VSM Shaders, and `space7` VFX Particles.
3. **Hierarchical `MaterialInstance` ([`MaterialInstance.hpp`](../../Engine/Asset/include/Kite/MaterialInstance.hpp)):** Multi-level inheritance (`Parent` chain with DAG cycle detection) sharing the parent compiled PSO via zero-recompile `space9` parameter & `(MaterialGen, TextureOverrideKey)` texture overrides, plus compile-time `StaticSwitch` IR permutation folding.
4. **Reusable `MaterialFunction` ([`MaterialFunction.hpp`](../../Engine/Asset/include/Kite/MaterialFunction.hpp)):** Versioned subgraphs inlined deterministically into caller IR before HLSL lowering (`0` runtime call overhead, cycle/depth checked), paired with built-in functions (`MF_Triplanar`, `MF_DetailNormal`, `MF_WetnessPuddle`, `MF_WeatherSnow`) and `MaterialLayerBlend`.
5. **Custom HLSL Shaders ([`CustomMaterialProgram.hpp`](../../Engine/SceneRendering/include/Kite/CustomMaterialProgram.hpp)):** Authored HLSL surface shaders integrated via DXC reflection and [`ShaderPropertyReflection.hpp`](../../Engine/Renderer/include/Kite/ShaderPropertyReflection.hpp).

All modules strictly follow [`scripts/architecture_rules.json`](../../scripts/architecture_rules.json) (`0` baseline allowances), separating pure-CPU authoring/IR/DXC compilation (Levels 0–2) from GPU resource ownership in `Engine/RHI` and `Engine/SceneRendering` (Levels 1 and 4).

```mermaid
flowchart LR
    subgraph Authoring["Authoring and Pure-CPU Layer (Levels 2 and 5)"]
        UI["MaterialGraphStudioPanel and MaterialInspectorControls"] --> Session["MaterialGraphSession and MaterialGraphHistory"]
        Instance["MaterialInstance (.kiteasset DAG, StaticSwitch)"] --> IR["MaterialGraphIR (Topological Sort, Function Inline, Switch Fold)"]
        Fn["MaterialFunction (.kiteasset Subgraphs)"] --> IR
        Session --> Doc["MaterialGraphDocument (.kiteasset)"]
        Doc --> IR
        Flat["Flat Material and Built-in Master Graphs"] --> RenderMat["RenderMaterialData, GraphOverrides and TextureOverrides"]
        IR --> Lower["MaterialGraphHLSL::Lower (KiteEvaluateMaterial + WPO)"]
    end

    subgraph Compile["Shader Assembly and DXIL / SPIR-V Compilation (Level 2)"]
        Lower --> Templates["MaterialSurfaceShader Templates (Forward, VisEval, WPO, VSM)"]
        Templates --> Compiler["MaterialGraphProgram::Compile (DXC -> DXIL and SPIR-V)"]
        Compiler --> Plan["MaterialBindingPlan Reflection and <= 64-DWORD Root Check"]
    end

    subgraph RuntimeAndCook["Runtime Execution, Streaming and Offline Cooking (Levels 1, 4, 5)"]
        Plan --> Runtime["MaterialGraphRuntime and MaterialGraphCompileQueue (Async Placeholder Fallback)"]
        RenderMat --> Runtime
        Runtime -->|"Opaque or Cutout Graph (<= 8 Textures, No SSS/Dual-Lobe)"| Vis["M26 VisMaterialGraphEvaluate + M37B VisDeferredTileClassify"]
        Runtime -->|"Skeletal, SSS, Dual-Lobe, Fallback"| Fwd["ForwardOpaquePass (Shared Reversed-Z SceneDepth)"]
        Runtime -->|"Transparent and Refractive"| Trans["TransparentAndRefractionPass"]
        Runtime -->|"VFX Emitters"| VFX["VFXTranslucentPass (space7 Vertex-Pulling)"]
        Lower -->|"ExtractDecalMaterialRecord"| Decal["M28 DecalBufferPass (space9 DBuffer)"]
        Cooker["Cooker (TextureCooker, ShaderPrewarmer, CookGraphBuilder, AssetLinter)"] -->|"KTPK v2 Strict VFS (.kitetex + .kiteshader)"| TexStream["TextureStreamingManager (Mip-Clamped SRVs -> space9)"]
        TexStream --> Runtime
    end
```

### 1.1 Module Ownership & File Catalog

| Layer | Module | Key Files | Responsibilities |
| :--- | :--- | :--- | :--- |
| **Level 0** | `Engine/Core` | [`CookedTexture.hpp`](../../Engine/Core/include/Kite/CookedTexture.hpp), [`FileSystem.hpp`](../../Engine/Core/include/Kite/FileSystem.hpp), [`MemoryTelemetry.hpp`](../../Engine/Core/include/Kite/MemoryTelemetry.hpp) | `.kitetex` `KTDC` `TEX2` container + `CookedTextureStreamHeader`, `KTPK` v2 Strict VFS `ReadFileRange` slice I/O, `"TextureStreamingPool"` telemetry. |
| **Level 1** | `Engine/RHI` | [`RHIMaterialConstants.hpp`](../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp), [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp), [`RHITexture.hpp`](../../Engine/RHI/include/Kite/RHI/RHITexture.hpp), [`RHIShader.hpp`](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp) | `MaterialParameterBounds`, `256`-byte `RHIMaterialConstants` (`b3, space0`), generation-safe `RHIBindlessRegistry` (`space9` material/param/texture tables + `UpdateTextureSRV`), mip-clamped SRVs (`GetOrCreateMipClampedSRV`), DXIL/SPIR-V reflection & shader VFS compilation. |
| **Level 2** | `Engine/Asset` | [`MaterialGraph.hpp`](../../Engine/Asset/include/Kite/MaterialGraph.hpp), [`MaterialInstance.hpp`](../../Engine/Asset/include/Kite/MaterialInstance.hpp), [`MaterialFunction.hpp`](../../Engine/Asset/include/Kite/MaterialFunction.hpp), [`MaterialGraphHLSL.hpp`](../../Engine/Asset/include/Kite/MaterialGraphHLSL.hpp), [`MaterialGraphResources.hpp`](../../Engine/Asset/include/Kite/MaterialGraphResources.hpp), [`MaterialGraphSession.hpp`](../../Engine/Asset/include/Kite/MaterialGraphSession.hpp), [`BuiltinMaterialNodes.cpp`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp), [`BuiltinMaterialLowerings.cpp`](../../Engine/Asset/src/BuiltinMaterialLowerings.cpp), [`MaterialGraphHLSL.cpp`](../../Engine/Asset/src/MaterialGraphHLSL.cpp) | Pure-CPU graph/instance/function schema, `70+` built-in nodes + Master templates, DAG cycle detection, `StaticSwitch` folding, function IR inlining, HLSL lowering, bindless/VisBuffer/Cutout/Decal eligibility checks, transactional Undo/Redo session, CPU image/texture dependency resolution. |
| **Level 2** | `Engine/Renderer` | [`Material.hpp`](../../Engine/Renderer/include/Kite/Material.hpp), [`MaterialBindingPlan.hpp`](../../Engine/Renderer/include/Kite/MaterialBindingPlan.hpp), [`MaterialSurfaceShader.hpp`](../../Engine/Renderer/include/Kite/MaterialSurfaceShader.hpp), [`RenderWorld.hpp`](../../Engine/Renderer/include/Kite/RenderWorld.hpp), [`MaterialCache.hpp`](../../Engine/Renderer/include/Kite/MaterialCache.hpp), [`ShaderPropertyReflection.hpp`](../../Engine/Renderer/include/Kite/ShaderPropertyReflection.hpp), [`ShaderSurface.hpp`](../../Engine/Renderer/include/Kite/ShaderSurface.hpp) | Flat `Material` data class & `15` presets, `RenderMaterialData` (`GraphOverrides`, `TextureOverrideKey`), shader template assembly (`Assemble*Shader` + VSM WPO shaders), backend-agnostic `MaterialBindingPlan` & `<= 64`-DWORD root check. |
| **Level 2** | `Engine/MaterialGraphCompiler` | [`MaterialGraphProgram.hpp`](../../Engine/MaterialGraphCompiler/include/Kite/MaterialGraphProgram.hpp) | Pure CPU/DXC compilation of flattened graph permutations into DXIL/SPIR-V bytecodes across all passes, `StaticSwitch` enumeration, `ValidatePrewarmedReflections`, and `ExtractDecalMaterialRecord`. |
| **Level 4** | `Engine/SceneRendering` | [`MaterialGraphRuntime.hpp`](../../Engine/SceneRendering/include/Kite/MaterialGraphRuntime.hpp), [`MaterialGraphCompileQueue.hpp`](../../Engine/SceneRendering/include/Kite/MaterialGraphCompileQueue.hpp), [`TextureStreamingManager.hpp`](../../Engine/SceneRendering/include/Kite/TextureStreamingManager.hpp), [`CustomMaterialProgram.hpp`](../../Engine/SceneRendering/include/Kite/CustomMaterialProgram.hpp), [`MaterialTextureCache.hpp`](../../Engine/SceneRendering/include/Kite/MaterialTextureCache.hpp), [`MaterialGraphResources.cpp`](../../Engine/SceneRendering/src/MaterialGraphResources.cpp), [`VFXMaterialBinding.hpp`](../../Engine/SceneRendering/include/Kite/VFXMaterialBinding.hpp) | Ready-generation shader/layout/descriptor cache, non-blocking async compile queue with placeholder fallback (`CompileProgramForAsync`/`CommitAsyncProgram`), `enkiTS` mip-level `.kitetex` streamer, custom HLSL compilation, and pass consumption. |
| **Level 5** | `Engine/Cooker` & `Editor/UI` | [`TextureCooker.hpp`](../../Engine/Cooker/include/Kite/TextureCooker.hpp), [`ShaderPrewarmer.hpp`](../../Engine/Cooker/include/Kite/ShaderPrewarmer.hpp), [`CookGraphBuilder.cpp`](../../Engine/Cooker/src/CookGraphBuilder.cpp), [`AssetLinter.cpp`](../../Engine/Cooker/src/AssetLinter.cpp), [`MaterialGraphStudioPanel.hpp`](../../Editor/UI/include/Kite/MaterialGraphStudioPanel.hpp), [`MaterialInspectorControls.hpp`](../../Editor/UI/include/Kite/MaterialInspectorControls.hpp) | Offline BC1–BC7/RGBA16F texture & `.ies`/`.cube` cooking, `.kiteshader` + `StaticSwitch` prewarming, transitive `MaterialInstance`/`MaterialFunction` cook graph, `M001`–`M004` / `L001`–`L004` linting, and Material Studio / `MaterialInstance` Inspector UI. |

---

## 2. Authoring Formats & Data Models

### 2.1 Flat PBR `Material` (`Material.hpp`) & Built-in Master Templates

[`Material`](../../Engine/Renderer/include/Kite/Material.hpp) supports parameter-driven PBR assets (`MaterialAssetFormat::Flat`, sharing `SurfaceLightingCommon.hlsli` and `256`-byte [`RHIMaterialConstants`](../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp) / [`GPUBindlessMaterialRecord`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp)) as well as lossless migration onto Built-in Master Graph templates (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`):

- **Render State Controls:** `SurfaceType` (`Opaque`, `Cutout` with `AlphaCutoff` `[0..1]`, `Transparent`, `Additive`), `CullMode`, `DepthWrite`, `RenderQueue` (`1000..5000`), `EnableSpecularHighlights`, `EnableEnvironmentReflections`.
- **Texture Modes & Slots (`11` Total Map Slots):** `SeparateMaps` or packed `ORM` (`Albedo`, `Normal`, `Roughness`, `Metallic`, `AO`, `ORM`, `Emissive`, `Clearcoat`, `AnisotropyFlow`, `DetailNormal` + `DetailMask`, `Sheen`, `Subsurface`, `Refraction`, `Absorption`).
- **Built-in Presets (`15` Presets):** `CarPaintRed`, `CarPaintBlue`, `CarPaintSilver`, `Chrome`, `Gold`, `Copper`, `Rubber`, `Aluminum`, `Obsidian`, `Plastic`, `CastIron`, `HeadlightLED`, `TaillightLED`, `Glass`, and `Foliage`.
- **Custom Shader Mode:** `UseCustomShader` + `CustomShaderPath` + reflected `ShaderPropertyInstance` overrides.

### 2.2 Programmable `MaterialGraph` (`MaterialGraph.hpp` & `MaterialGraphSession.hpp`)

Material Graphs are authored as `.kiteasset` files (`AssetKind::Material`, identified by [`MaterialGraphSession`](../../Engine/Asset/include/Kite/MaterialGraphSession.hpp)):

- **`MaterialGraphDocument`:** Authored state storing `Identity`, `SchemaVersion`, `ShadingModel` (`"DefaultLit"`), `SurfaceType` (`"Opaque"`, `"Cutout"`, `"AlphaCutout"`, `"Transparent"`, `"Additive"`), `CullMode`, `DepthWrite`, `Parameters`, `Nodes`, `StaticSwitches`, and `Connections`.
- **`MaterialValueType`:** `Float`, `Float2`, `Float3`, `Float4` (supporting `Exact` and `ScalarSplat` pin conversions).
- **`MaterialGraphIR`:** Deterministic pure-CPU compiler input produced after function inlining, `StaticSwitch` folding, and reachability pruning—containing topological nodes, sorted active `Parameters`, and a canonical `SemanticKey`.
- **`MaterialGraphSession` & `MaterialGraphHistory`:** Transaction-safe editor session (`BeginTransaction` / `CommitTransaction` / `CancelTransaction`), Undo/Redo, dirty tracking, and atomic `.kiteasset` serialization.

### 2.3 `MaterialInstance` Inheritance, `StaticSwitch` & `MaterialFunction` Subgraphs

- **`MaterialInstance` ([`MaterialInstance.hpp`](../../Engine/Asset/include/Kite/MaterialInstance.hpp)):** Supports multi-level parent inheritance (`MaterialInstance` -> parent -> root `MaterialGraph`, DAG cycle detection with neutral magenta fallback on error). Overrides for scalar/vector `Parameters` and `Texture2D`/`Texture2DArray` slots (`(MaterialGen, TextureOverrideKey)` descriptor caching) update `space9` tables with **zero shader recompilation** (`compiles = 1` across `50+` varied instances). Overriding a `StaticSwitch` boolean parameter selects a folded IR permutation keyed by `StaticSwitchKey` and compiled via the standard program cache.
- **`MaterialFunction` ([`MaterialFunction.hpp`](../../Engine/Asset/include/Kite/MaterialFunction.hpp)):** Reusable subgraphs (`FunctionInput`, `FunctionOutput`) inlined directly into the caller `MaterialGraphIR` with namespace-prefixed node IDs (`0` runtime call cost, recursion/cycle rejection). Built-in library includes `MF_Triplanar`, `MF_DetailNormal`, `MF_WetnessPuddle`, and `MF_WeatherSnow`, paired with `MaterialLayerBlend`.
- **Per-Entity Runtime Overrides (`RenderGraphOverride` & `RenderProceduralTextureOverride`):** Per-entity scalar/vector overrides (`Float`..`Float4`) and M33 procedural `Texture2DArray` terrain splat overrides without duplicating assets.

---

## 3. Built-in Material Graph Node Reference (`BuiltinMaterialNodes.cpp`)

[`MaterialNodeRegistry::Builtins()`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp) registers **72 built-in node entries** (paired with HLSL emitters in [`BuiltinMaterialLowerings.cpp`](../../Engine/Asset/src/BuiltinMaterialLowerings.cpp)) across M16/M32/M33/M34/M35/M36:

### 3.1 Inputs (`12`+ Nodes)

| Node Type | Outputs / Contract | Notes |
| :--- | :--- | :--- |
| `InputUV` | `uv` (`Float2`) | Primary `TEXCOORD0` UV coordinate (multi-channel `uv1` where provided). |
| `InputTime` | `time` (`Float`) | Engine frame time (`u_Time`). |
| `InputWorldPosition` | `position` (`Float3`) | Fragment/vertex world-space position. |
| `VertexColor`, `WorldNormal`, `WorldTangent`, `ViewDirection`, `ObjectPosition`, `InstanceRandom` | Mesh & Per-Instance attributes | Evaluated consistently across Forward+ and Compute `VisMaterialGraphEvaluate`. |
| `SceneDepth`, `PixelDepth` | Depth helpers (`Float`) | Routed through shared [`KiteDepthCommon.hlsli`](../../Engine/Resources/Shaders/KiteDepthCommon.hlsli) for Reversed-Z parity. |
| `SceneWind` | `windDirection`, `windSpeed`, `windVector` | Samples M32 `EngineWind` (`cbuffer EngineWind : register(b12, space0)` via `WindCommon.hlsli`) across Forward+ and M26/M29 WPO shaders. |
| `ParameterRef`, `Constant`, `StaticSwitch` | Parameter / literal / compile-time branch | `ParameterRef` overridable via `MaterialInstance` / `RenderGraphOverride`; `StaticSwitch` folded at IR time. |

### 3.2 Arithmetic, Math, Vector, Utility & Procedural Nodes

- **Arithmetic & Math:** `Add`, `Subtract`, `Multiply`, `Divide`, `OneMinus`, `Abs`, `Floor`, `Frac`, `Mod`, `Min`, `Max`, `Saturate`, `Clamp`, `Power`, `Sqrt`, `Lerp`, `Smoothstep`, `Step`, `Sin`, `Cos`, `Dot`, `Cross`, `Normalize`, `Length`, `Reflect`.
- **Channel & UV/Procedural:** `Split`, `Combine`, `Swizzle`, `RotateUV`, `Panner`, `TilingAndOffset`, `ParallaxOcclusionMapping` (`POM` with clamped step limits), `TriplanarSample`, `SimplexNoise`, `VoronoiNoise`, `FBM`.
- **World, Terrain, Water & Foliage Nodes:** `TerrainSplatBlend` (`M33`), `WaterRibbonSurface` (`M34`), `FoliageWindBend` (`M35`), `MaterialLayerBlend` (`M36`).
- **Functions:** `MaterialFunctionCall` (compile-time IR inlined), plus `FunctionInput` / `FunctionOutput` inside `MaterialFunction` graphs.

### 3.3 Texture & Surface Utilities

`SampleTexture2D` *(rejected in WPO with `MG_WPO_IMPLICIT_SAMPLE`)*, `SampleTexture2DLOD` *(WPO/compute-safe)*, `SampleTexture2DArray`, `UnpackNormal`, `BlendNormal`, `Fresnel` *(rejected in WPO with `MG_WPO_UNSUPPORTED_NODE`)*.

### 3.4 VFX Particle Nodes (`8` Nodes)

Particle nodes read `g_KiteParticleContext` populated on [`VFXParticleUber.hlsl`](../../Engine/Resources/Shaders/VFXParticleUber.hlsl) / [`MaterialSurface.hlsl`](../../Engine/Resources/Shaders/MaterialSurface.hlsl) under `KITE_PARTICLE_VERTEX` (rejected for `space9` mesh rendering via `MG_BINDLESS_PARTICLE_NODE` and WPO via `MG_WPO_UNSUPPORTED_NODE`): `ParticleColor`, `ParticleAge`, `ParticleVelocity`, `ParticleRandom`, `ParticleCustomData`, `FlipbookUV`, `SoftParticleFade`, `CameraDistanceFade`.

### 3.5 Surface Master Output (`PBRMasterOutput`, `12` Signatures)

[`PBRMasterOutput`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp#L687-L700) (`MaterialNodeRole::SurfaceOutput`) exposes **6 base signatures** (`Core`, `CoreCutout`, `Core + Sheen/SSS/Optical`, `Core + Clearcoat/Anisotropy`, `Extended`, `OpticalTranslucent`) plus **6 matching `+ WorldPositionOffset` variants** (`12` signatures total).

---

## 4. Compilation, Async Queue, Mip Streaming & Runtime Lifecycle

### 4.1 Compilation Pipeline & Strict Safety Invariants

1. **IR Validation, Function Inlining & Switch Folding ([`MaterialGraphHLSL.cpp`](../../Engine/Asset/src/MaterialGraphHLSL.cpp)):** Inlines `MaterialFunctionCall` subgraphs, evaluates `StaticSwitch` selections, sanitizes parameter symbols (`mg_pN`), splits `KiteEvaluateWPO(...)` from `KiteEvaluateMaterial(...)`, and emits `ComputeParamLayout` (`ComputeLayoutHash`) for `VisMaterialGraphEvaluate`.
2. **Template Assembly ([`MaterialSurfaceShader.hpp`](../../Engine/Renderer/include/Kite/MaterialSurfaceShader.hpp)):** Generates Forward+, Skinned, Reflection, SSS, Receiver Prep, Particle, Bindless Forward, Two-Stage Compute `VisMaterialGraphEvaluate`, Reversed-Z VisBuffer WPO (`VisBufferRasterWPO`, `VisBufferWPOMeshMS`, `VisStage1ExtractWPO`), and VSM WPO shaders, enforcing `<= 64` DWORDs (`ComputeAutoPipelineLayoutRootDwords`).
3. **DXC Compilation & Binding Plan ([`MaterialGraphProgram.hpp`](../../Engine/MaterialGraphCompiler/include/Kite/MaterialGraphProgram.hpp)):** Compiles explicit `RHIShaderFormat::DXIL` (D3D12) or `RHIShaderFormat::SPIRV` (Vulkan 1.3) permutations (`StaticSwitch` combinations enumerated offline by [`ShaderPrewarmer`](../../Engine/Cooker/include/Kite/ShaderPrewarmer.hpp)).

### 4.2 Non-Blocking Async Material Compilation & Mip Streaming

- **`MaterialGraphRuntime` & Opt-in Async Compile (`CompileProgramForAsync` / `CommitAsyncProgram`):** [`MaterialGraphRuntime`](../../Engine/SceneRendering/include/Kite/MaterialGraphRuntime.hpp) caches `MaterialGraphReadyGeneration` snapshots tagged with `DeviceEpoch` (`RHIResourceLease` / `RHICompletionToken`). When async compilation is enabled (`SetAsyncMaterialGraphCompilation(true)`), background DXC/PSO compilation renders missing shaders with a neutral placeholder material without stalling frames, while live-edit compile errors preserve the previous `m_Ready` generation cleanly.
- **`TextureStreamingManager` ([`TextureStreamingManager.hpp`](../../Engine/SceneRendering/include/Kite/TextureStreamingManager.hpp)):** Streams uncompressed/store-only `.kitetex` entries from `KTPK` v2 packages using `enkiTS` + `FileSystem::ReadFileRange` slice I/O and [`RHICommandBuffer::SubmitAsync`](../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp), keeping `<= 64×64` mip tails resident, updating mip-clamped SRVs (`GetOrCreateMipClampedSRV` + `RHIBindless::UpdateTextureSRV`) strictly behind `RHICompletionToken` retirement, enforcing LRU eviction against VRAM budgets (`"TextureStreamingPool"`), and gating overlay instrumentation behind the default-off `TextureMipStreaming` debug channel.

---

## 5. Shading Model, Execution Routes & Register Space ABI

### 5.1 Shared Physically Based BRDF Kernel

`ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `VisMaterialEvaluate.hlsl`, `VisMaterialGraphEvaluate.hlsl`, and `VisDeferredLighting.hlsl` share [`PBRCommon.hlsli`](../../Engine/Resources/Shaders/PBRCommon.hlsli) and [`SurfaceLightingCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceLightingCommon.hlsli):
- Trowbridge-Reitz GGX + Smith-GGX + Kulla-Conty / Filament multi-scattering energy compensation + `ComputeSpecularOcclusion` + `ComputeMultiBounceAO`.
- **Clearcoat** (`ApplyClearcoatSplit`), **Anisotropy** (`KiteRotateAnisotropicBasis`), **Charlie Sheen** (`9×9` `kCharlieDirectionalAlbedo` LUT), **Subsurface Scattering**, **Snell Refraction / Beer-Lambert Absorption / Cauchy Dispersion**, and **Analytic LTC Area Lights** (`u_AreaLightLTC` `t6, space4`) with M37 `VSMSoftArea`, `.ies` photometric weights, cookies, and 3-cascade DDGI 2.0 + Physical Atmosphere sky/fog integration.

### 5.2 Execution Route Matrix (Post-M37B)

| Route | Trigger / Eligibility | Passes & Shaders | Notes |
| :--- | :--- | :--- | :--- |
| **M26 Two-Stage VisBuffer + M37B Tile Binning** | `Opaque` or `Cutout` (`Material` or `MaterialGraph`), `<= 8` Tier-2 (`<= 4` Tier-1) textures, no SSS, no Dual-Lobe, no particle nodes, `BindlessTier >= 1`. | `VisibilityBufferScenePass` -> `VisMaterialEvaluate` / `VisMaterialGraphEvaluate` -> Extended GBuffer -> [`VisDeferredTileClassify`](../../Engine/Resources/Shaders/VisDeferredTileClassify.hlsl) (`Empty/Sky` skip vs `CSMainSimplePBR` vs `CSMainFullExtended`). | Supports Reversed-Z WPO, `Cutout` VisBuffer graphs (`EvaluateBindlessComputeEligibilityFromIR`), VSM WPO shadow parity, and M28 `t13..t15, space4` decals. |
| **Forward+ Shared Reversed-Z Depth** | Skeletal meshes (`space6`), `Subsurface`, Dual-Lobe, `> 8` textures, or `CPUForward` fallback. | `ForwardOpaquePass` (`DepthFunc::Equal` / `DepthWrite::Off` over shared `SceneDepth`) running `ForwardPBR.hlsl` or `MaterialSurface.hlsl`. | Shares clustered lights (`space3`), probes, 3-cascade DDGI, VSM shadows, and decals seamlessly. |
| **Transparent & Refractive** | `SurfaceType == "Transparent"` or `"Additive"` (including `RefractionEnabled`). | `TransparentAndRefractionPass` reading `u_OpaqueSceneColor` & `u_OpaqueSceneDepth`. | Beer-Lambert absorption, Cauchy dispersion, volumetric clouds/fog integration. |
| **VFX Particle Pipeline** | `ParticleEmitter` & `VFXGraph` outputs. | `VFXTranslucentPass` (`VFXParticleUber.hlsl` / `MaterialSurface.hlsl`) with `space7` vertex-pulling. | Supports `SoftParticleFade`, `FlipbookUV`, `CameraDistanceFade`, and M32 wind. |
| **Projected Decals (M28)** | `ValidateDecalMaterialEligibility` + `ExtractDecalMaterialRecord`. | `DecalBufferPass` (`DecalTileCullCS` + `DecalProjectCS`) writing `DBuffer` (`t13..t15, space4`). | Supports Flat & `MaterialGraph` decal projection onto static and skeletal geometry. |

---

## 6. Editor Tooling, Cooking & Strict VFS Packaging

- **Editor Authoring (`Editor/UI`):** [`MaterialGraphStudioPanel`](../../Editor/UI/include/Kite/MaterialGraphStudioPanel.hpp) (node canvas, blackboard, palette, live 3D `RenderService` preview, background `MaterialGraphCompileQueue`) and [`MaterialInspectorControls`](../../Editor/UI/include/Kite/MaterialInspectorControls.hpp) (`Material`, hierarchical `MaterialInstance` overrides, parent/static-switch inheritance controls, and Undo/Redo).
- **Offline Cooking & Strict VFS (`Engine/Cooker`):**
  - [`TextureCooker`](../../Engine/Cooker/include/Kite/TextureCooker.hpp): Encodes `.kitetex` `KTDC` `TEX2` (BC1–BC7 via `ThirdParty/bc7enc_rdo`, RGBA16F, M37 `.ies` `128×32×1` RGBA16F and `.cube` `32×32×32` RGBA16F LUTs); `ProjectCooker` packages streamed `.kitetex` uncompressed/store-only in `KTPK` v2 for direct range streaming.
  - [`ShaderPrewarmer`](../../Engine/Cooker/include/Kite/ShaderPrewarmer.hpp): Pre-compiles DXIL & SPIR-V `.kiteshader` blobs + reflections across core, `StaticSwitch`, M37, and M37B (`VisDeferredTileClassify`, `CSMainSimplePBR`, `CSMainFullExtended`) shaders, enforcing **zero runtime DXC compilation** in `KiteRuntime.exe`.
  - [`CookGraphBuilder.cpp`](../../Engine/Cooker/src/CookGraphBuilder.cpp) & [`AssetLinter.cpp`](../../Engine/Cooker/src/AssetLinter.cpp): Resolves transitive `MaterialInstance` -> parent -> master -> `MaterialFunction` -> texture dependencies and validates lint rules `M001`–`M004` / `L001`–`L004` prior to packaging.
- **Deferred Future Scope:** Only hardware Ray Tracing Hit Shaders (`RT-01`..`RT-09`, deferred M16 Ray Tracing per [`ROADMAP.md`](../../ROADMAP.md)) remain unactivated (raster fallbacks active cleanly across D3D12 & Vulkan 1.3).
