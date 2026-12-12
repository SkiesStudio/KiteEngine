# KiteEngine Material System Architecture

This document provides the complete technical reference for **KiteEngine's Material System 3.0** across `Direct3D 12` and `Vulkan 1.3` (through **Milestone 51**: M26/M36B/M37B/M44 Nanite 2.0 & Tessellation, M28 Projected Decals, M29/M36B VSM WPO/Cutout Parity, M32 Unified Wind, M33–M35/M45 Terrain/Water/Foliage `t11`, M36 `MaterialInstance` / `MaterialFunction` / Mip Streaming, M37 Cinema/Area/IES/Cookie Lighting, M46 Physical Sky, M47 Inline `RayQuery` Material Evaluation, M48 Physical Water, M49 GPU Terrain Clipmap, and **M51 Unified Surface Depth, Nanite Displacement & Terrain Material Synchronization**).

---

## 1. Overview & Layered Module Architecture

KiteEngine converges **authoring paths** onto **one shared physically based shading model (`PBRCommon.hlsli` / `SurfaceLightingCommon.hlsli`)** across Forward+, Two-Stage M26/M37B/M44 Visibility Buffer (`Opaque`, `Cutout`, `WPO`, `Displacement`), Skeletal `48 B` Vertex / Compute VisBuffer, VFX `space7` Vertex-Pulling, Projected `DBuffer` Decals, and M47 Inline `RayQuery` Hit Evaluation:

1. **Flat PBR `Material` ([`Material.hpp`](../../Engine/Renderer/include/Kite/Material.hpp)) & Built-in Master Graphs:** Fixed-parameter PBR asset (`.kiteasset` / legacy `.kitemat`, plus lossless migration onto Master Graph templates `M_StandardPBR`, `M_Foliage`, `M_Decal`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`) driving `ForwardPBR.hlsl`, `GPUBindlessMaterialRecord` (`space9`), and [`DynamicMaterialInstance`](../../Engine/Scene/include/Kite/DynamicMaterialInstance.hpp) runtime overrides.
2. **Programmable `MaterialGraph` ([`MaterialGraph.hpp`](../../Engine/Asset/include/Kite/MaterialGraph.hpp)):** Node-based surface, WPO, Displacement & VFX graph (`100` built-in nodes, `18` `PBRMasterOutput` signatures including `CoreCutout`, WPO, and `+ Displacement` variants, zero-overhead `MaterialAttributes` layer bus, and `CollectionParameter` reading [`MaterialParameterCollection`](../../Engine/Asset/include/Kite/MaterialParameterCollection.hpp)) compiled from pure-CPU IR into DXIL/SPIR-V across Forward+, `space9` Bindless, Compute VisBuffer (`VisMaterialGraphEvaluate`), WPO/Tessellation/VSM Shaders, and `space7` VFX Particles.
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
        IR --> Lower["MaterialGraphHLSL::Lower (KiteEvaluateMaterial + WPO + Displacement)"]
    end

    subgraph Compile["Shader Assembly and DXIL / SPIR-V Compilation (Level 2)"]
        Lower --> Templates["MaterialSurfaceShader Templates (Forward, VisEval, WPO, Tess, VSM)"]
        Templates --> Compiler["MaterialGraphProgram::Compile (DXC -> DXIL and SPIR-V)"]
        Compiler --> Plan["MaterialBindingPlan Reflection and <= 64-DWORD Root Check"]
    end

    subgraph RuntimeAndCook["Runtime Execution, Streaming, RT & Offline Cooking (Levels 1, 4, 5)"]
        Plan --> Runtime["MaterialGraphRuntime and MaterialGraphCompileQueue (Async Placeholder Fallback)"]
        RenderMat --> Runtime
        Runtime -->|"Opaque or Cutout Graph (<= 8 Textures, No SSS/Dual-Lobe)"| Vis["M26/M44 VisMaterialGraphEvaluate + M37B VisDeferredTileClassify + Tess"]
        Runtime -->|"Skeletal, SSS, Dual-Lobe, Fallback"| Fwd["ForwardOpaquePass (Shared Reversed-Z SceneDepth)"]
        Runtime -->|"Transparent and Refractive"| Trans["TransparentAndRefractionPass"]
        Runtime -->|"VFX Emitters"| VFX["VFXTranslucentPass (space7 Vertex-Pulling)"]
        Runtime -->|"M47 ActiveM16RT"| RT["RayTracingCommon.hlsli (Inline RayQuery + space9 LUT)"]
        Lower -->|"ExtractDecalMaterialRecord"| Decal["M28 DecalBufferPass (space9 DBuffer)"]
        Cooker["Cooker (TextureCooker, ShaderPrewarmer, CookGraphBuilder, AssetLinter)"] -->|"KTPK v2 Strict VFS (.kitetex + .kiteshader)"| TexStream["TextureStreamingManager (Mip-Clamped SRVs -> space9)"]
        TexStream --> Runtime
    end
```

### 1.1 Module Ownership & File Catalog

| Layer | Module | Key Files | Responsibilities |
| :--- | :--- | :--- | :--- |
| **Level 0** | `Engine/Core` | [`CookedTexture.hpp`](../../Engine/Core/include/Kite/CookedTexture.hpp), [`FileSystem.hpp`](../../Engine/Core/include/Kite/FileSystem.hpp), [`MemoryTelemetry.hpp`](../../Engine/Core/include/Kite/MemoryTelemetry.hpp) | `.kitetex` `KTDC` `TEX2` container + `CookedTextureStreamHeader`, `KTPK` v2 Strict VFS `ReadFileRange` slice I/O, `"TextureStreamingPool"` telemetry. |
| **Level 1** | `Engine/RHI` | [`RHIMaterialConstants.hpp`](../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp), [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp), [`RHITexture.hpp`](../../Engine/RHI/include/Kite/RHI/RHITexture.hpp), [`RHIShader.hpp`](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp) | `MaterialParameterBounds` (PBR + Relief/Displacement), `256`-byte `RHIMaterialConstants` (`b3, space0`), generation-safe `RHIBindlessRegistry` (`space9` `128 B` `GPUBindlessMaterialRecord` + parallel `32 B` `GPUMaterialReliefRecord` + param/texture/RT LUT tables + `UpdateTextureSRV`), mip-clamped SRVs (`GetOrCreateMipClampedSRV`), `RHITextureSlot::Height`, DXIL/SPIR-V reflection & shader VFS compilation (`lib_6_6` / `SPV_KHR_ray_query`). |
| **Level 2** | `Engine/Asset` | [`MaterialGraph.hpp`](../../Engine/Asset/include/Kite/MaterialGraph.hpp), [`MaterialInstance.hpp`](../../Engine/Asset/include/Kite/MaterialInstance.hpp), [`MaterialFunction.hpp`](../../Engine/Asset/include/Kite/MaterialFunction.hpp), [`MaterialParameterCollection.hpp`](../../Engine/Asset/include/Kite/MaterialParameterCollection.hpp), [`MaterialGraphHLSL.hpp`](../../Engine/Asset/include/Kite/MaterialGraphHLSL.hpp), [`MaterialGraphResources.hpp`](../../Engine/Asset/include/Kite/MaterialGraphResources.hpp), [`MaterialGraphSession.hpp`](../../Engine/Asset/include/Kite/MaterialGraphSession.hpp), [`BuiltinMaterialNodes.cpp`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp), [`BuiltinMaterialLowerings.cpp`](../../Engine/Asset/src/BuiltinMaterialLowerings.cpp), [`MaterialGraphHLSL.cpp`](../../Engine/Asset/src/MaterialGraphHLSL.cpp) | Pure-CPU graph/instance/function/MPC schema, `100` built-in nodes (`18` `PBRMasterOutput` signatures, `MaterialAttributes`, `CollectionParameter`, `CommentBox`, `NamedReroute`) + Master templates (`M_StandardPBR`, `M_Foliage`, `M_Decal`), DAG cycle detection, `StaticSwitch` folding, function IR inlining, HLSL lowering (`WPO` & `Displacement`), bindless/VisBuffer/Cutout/Decal eligibility checks, transactional Undo/Redo session, and CPU texture dependency resolution. |
| **Level 2** | `Engine/Renderer` | [`Material.hpp`](../../Engine/Renderer/include/Kite/Material.hpp), [`MaterialBindingPlan.hpp`](../../Engine/Renderer/include/Kite/MaterialBindingPlan.hpp), [`MaterialSurfaceShader.hpp`](../../Engine/Renderer/include/Kite/MaterialSurfaceShader.hpp), [`RenderWorld.hpp`](../../Engine/Renderer/include/Kite/RenderWorld.hpp), [`MaterialCache.hpp`](../../Engine/Renderer/include/Kite/MaterialCache.hpp), [`ShaderPropertyReflection.hpp`](../../Engine/Renderer/include/Kite/ShaderPropertyReflection.hpp), [`ShaderSurface.hpp`](../../Engine/Renderer/include/Kite/ShaderSurface.hpp) | Flat `Material` data class & `15` presets, `RenderMaterialData` (`GraphOverrides`, `TextureOverrideKey`), shader template assembly (`Assemble*Shader` + VSM WPO shaders), backend-agnostic `MaterialBindingPlan` & `<= 64`-DWORD root check. |
| **Level 2** | `Engine/MaterialGraphCompiler` | [`MaterialGraphProgram.hpp`](../../Engine/MaterialGraphCompiler/include/Kite/MaterialGraphProgram.hpp) | Pure CPU/DXC compilation of flattened graph permutations into DXIL/SPIR-V bytecodes across all passes, `StaticSwitch` enumeration, `ValidatePrewarmedReflections`, and `ExtractDecalMaterialRecord`. |
| **Level 4** | `Engine/SceneRendering` | [`MaterialGraphRuntime.hpp`](../../Engine/SceneRendering/include/Kite/MaterialGraphRuntime.hpp), [`MaterialGraphCompileQueue.hpp`](../../Engine/SceneRendering/include/Kite/MaterialGraphCompileQueue.hpp), [`TextureStreamingManager.hpp`](../../Engine/SceneRendering/include/Kite/TextureStreamingManager.hpp), [`CustomMaterialProgram.hpp`](../../Engine/SceneRendering/include/Kite/CustomMaterialProgram.hpp), [`MaterialTextureCache.hpp`](../../Engine/SceneRendering/include/Kite/MaterialTextureCache.hpp), [`MaterialGraphResources.cpp`](../../Engine/SceneRendering/src/MaterialGraphResources.cpp), [`VFXMaterialBinding.hpp`](../../Engine/SceneRendering/include/Kite/VFXMaterialBinding.hpp) | Ready-generation shader/layout/descriptor cache, non-blocking async compile queue with placeholder fallback (`CompileProgramForAsync`/`CommitAsyncProgram`), `enkiTS` mip-level `.kitetex` streamer, custom HLSL compilation, and pass/RT consumption. |
| **Level 5** | `Engine/Cooker` & `Editor/UI` & `Plugins/Terrain` | [`TextureCooker.hpp`](../../Engine/Cooker/include/Kite/TextureCooker.hpp), [`MaterialImporter.hpp`](../../Engine/Cooker/include/Kite/MaterialImporter.hpp), [`HeightFromNormalSolver.hpp`](../../Engine/Cooker/include/Kite/HeightFromNormalSolver.hpp), [`ShaderPrewarmer.hpp`](../../Engine/Cooker/include/Kite/ShaderPrewarmer.hpp), [`ShaderPrewarmer_Material.cpp`](../../Engine/Cooker/src/ShaderPrewarmer_Material.cpp), [`CookGraphBuilder.cpp`](../../Engine/Cooker/src/CookGraphBuilder.cpp), [`AssetLinter.cpp`](../../Engine/Cooker/src/AssetLinter.cpp), [`AssetLinter_Material.cpp`](../../Engine/Cooker/src/AssetLinter_Material.cpp), [`MaterialPreviewEnvironment.hpp`](../../Editor/UI/include/Kite/MaterialPreviewEnvironment.hpp), [`MaterialGraphStudioPanel.hpp`](../../Editor/UI/include/Kite/MaterialGraphStudioPanel.hpp), [`MaterialInstanceEditorPanel.cpp`](../../Editor/UI/src/MaterialInstanceEditorPanel.cpp), [`MaterialInspectorControls.hpp`](../../Editor/UI/include/Kite/MaterialInspectorControls.hpp), [`DynamicMaterialInstance.hpp`](../../Engine/Scene/include/Kite/DynamicMaterialInstance.hpp), [`TerrainMaterialAssetSync.hpp`](../../Plugins/Terrain/Runtime/include/KiteTerrain/TerrainMaterialAssetSync.hpp), [`TerrainMaterialEditorPanel.cpp`](../../Plugins/Terrain/Editor/src/TerrainMaterialEditorPanel.cpp) | Offline BC1–BC7/RGBA16F texture & `.ies`/`.cube` cooking, `_H`/`_Disp` + `--height-from-normal` ingestion + Megascans unit calibration, `.kiteshader` + `StaticSwitch` + `AuditM47RTShaders` + `AuditM51MaterialShaders` (`ForwardPBR` PDO, `VSMClusterRasterSW`, Builtin Masters) prewarming, transitive `MaterialInstance`/`MaterialFunction`/`MPC`/`Terrain->MaterialPath->HeightMap` cook graph, `M001`–`M012`/`L`/`G`/`F`/`R` lint rules, live Terrain material sync, Inspector Height/POM/Displacement UI, `MaterialPreviewEnvironment` HDRI/Tessellation previews (Studio & Instance 3D Preview), Studio Solo Node Preview + Shader Stats, and runtime `DynamicMaterialInstance` (`MID`). |

---

## 2. Authoring Formats & Data Models

### 2.1 Flat PBR `Material` (`Material.hpp`) & Built-in Master Templates

[`Material`](../../Engine/Renderer/include/Kite/Material.hpp) supports parameter-driven PBR assets (`MaterialAssetFormat::Flat`, sharing `SurfaceLightingCommon.hlsli` and `256`-byte [`RHIMaterialConstants`](../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp) / [`GPUBindlessMaterialRecord`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp)) as well as lossless migration onto Built-in Master Graph templates (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`):

- **Render State & Relief Controls (M51):** `SurfaceType` (`Opaque`, `Cutout` with `AlphaCutoff` `[0..1]`, `Transparent`, `Additive`), `CullMode`, `DepthWrite`, `RenderQueue` (`1000..5000`), `EnableSpecularHighlights`, `EnableEnvironmentReflections`, plus unified surface relief: `ReliefMode` (`None`, `ParallaxOcclusion`, `NaniteTessellation`, `Auto`), `HeightPath` / `UseHeightMap`, `PackORMHeightInAlpha` (`ORM.a` `[0..250]` height vs `255` un-packed sentinel), `HeightScale` (`[0..0.25]`), `ParallaxMinSteps`/`MaxSteps` (`1..64`), `ParallaxReferencePlane` (`[0..1]`), `POMSelfShadowStrength` (`[0..1]`), `DisplacementMagnitude` (`[0..2.0] m`), and `DisplacementCenter` (`[0..1]`).
- **Texture Modes & Slots (`11` Slots, `RHITextureSlot::Count == 11`):** `SeparateMaps` or packed `ORM` (`Albedo`, `Normal`, `Roughness`, `Metallic`, `AO`, `ORM`, `Emissive`, `Clearcoat`, `AnisotropyFlow`, `DetailNormal`, `DetailMask`, `Height` [`slot 10`], plus scalar/color `Sheen`, `Subsurface`, `Refraction`, and `Absorption`).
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
- **`MaterialFunction` ([`MaterialFunction.hpp`](../../Engine/Asset/include/Kite/MaterialFunction.hpp)):** Reusable subgraphs (`FunctionInput`, `FunctionOutput`) inlined directly into the caller `MaterialGraphIR` with namespace-prefixed node IDs (`0` runtime call cost, recursion/cycle rejection). Built-in library includes `MF_WorldAlignedTexture`, `MF_MacroVariation`, `MF_DetailTexturing`, `MF_ParallaxOcclusion`, `MF_Triplanar`, `MF_DetailNormal`, `MF_WetnessPuddle`, and `MF_WeatherSnow`, paired with `MaterialLayerBlend` and zero-overhead `MaterialAttributes` (`MakeMaterialAttributes` / `BreakMaterialAttributes` / `BlendMaterialAttributes` / `SetMaterialAttributes`).
- **Per-Entity Runtime Overrides (`DynamicMaterialInstance`, `RenderGraphOverride` & `MaterialParameterCollection`):** Global [`MaterialParameterCollection`](../../Engine/Asset/include/Kite/MaterialParameterCollection.hpp) (`32` Scalar + `32` Vector4, `CollectionParameter` node, `+0` Root DWORDs), [`DynamicMaterialInstance`](../../Engine/Scene/include/Kite/DynamicMaterialInstance.hpp) (`MID`) `ScriptableEntity` APIs with zero shader recompiles, and M33/M44 procedural `Texture2DArray` / `VirtualSplatPagePool` terrain splat overrides without duplicating assets.

---

## 3. Built-in Material Graph Node Reference (`BuiltinMaterialNodes.cpp`)

[`MaterialNodeRegistry::Builtins()`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp) registers **`100` built-in node types** (paired with HLSL emitters in [`BuiltinMaterialLowerings.cpp`](../../Engine/Asset/src/BuiltinMaterialLowerings.cpp)) across M16/M32/M33/M34/M35/M36/M44/M51 (including `MakeMaterialAttributes`/`BreakMaterialAttributes`/`BlendMaterialAttributes`/`SetMaterialAttributes`, `CollectionParameter`, `CommentBox`, and `NamedRerouteDeclaration`/`NamedRerouteUsage`):

### 3.1 Inputs

| Node Type | Outputs / Contract | Notes |
| :--- | :--- | :--- |
| `InputUV` / `UV1` | `uv` (`Float2`) | `TEXCOORD0` and secondary UV channels (`48 B` M29C skeletal vertex preserves `UV1`). |
| `InputTime` | `time` (`Float`) | Engine frame time (`u_Time`). |
| `InputWorldPosition` | `position` (`Float3`) | Fragment/vertex world-space position. |
| `VertexColor`, `WorldNormal`, `WorldTangent`, `ViewDirection`, `CameraPosition`, `ObjectPosition`, `ObjectBounds`, `InstanceRandom`, `ScreenPosition`, `IsFrontFace` | Mesh, Camera & Per-Instance attributes | Evaluated consistently across Forward+ and Compute `VisMaterialGraphEvaluate` (incl. `t11` `FoliageInstanceMeta` `PerInstanceRandom` / `GroundColorTint` on M45 foliage). |
| `SceneDepth`, `PixelDepth` | Depth helpers (`Float`) | Routed through shared [`KiteDepthCommon.hlsli`](../../Engine/Resources/Shaders/KiteDepthCommon.hlsli) for Reversed-Z parity. |
| `SceneWind` | `windDirection`, `windSpeed`, `windVector` | Samples M32 `EngineWind` (`cbuffer EngineWind : register(b12, space0)` via `WindCommon.hlsli`) across Forward+ and M26/M29 WPO shaders. |
| `ParameterRef`, `Constant`, `StaticSwitch` | Parameter / literal / compile-time branch | `ParameterRef` overridable via `MaterialInstance` / `RenderGraphOverride`; `StaticSwitch` folded at IR time. |

### 3.2 Arithmetic, Math, Vector, Utility & Procedural Nodes

- **Arithmetic & Math:** `Add`, `Subtract`, `Multiply`, `Divide`, `OneMinus`, `Abs`, `Floor`, `Frac`, `Mod`, `Min`, `Max`, `Saturate`, `Clamp`, `Power`, `Sqrt`, `Lerp`, `Smoothstep`, `Step`, `Sin`, `Cos`, `Atan2`, `Dot`, `Cross`, `Normalize`, `Length`, `Distance`, `Reflect`, `Refract`, `TransformVector`, `Remap`, `Branch`, `DitherTemporalAA`.
- **Channel & UV/Procedural:** `Split`, `Combine`, `Swizzle`, `RotateUV`, `Panner`, `TilingAndOffset`, `ParallaxOcclusionMapping` (`uv`, `parallaxDepth`, and `shadowFactor` routing through [`SurfaceParallaxCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceParallaxCommon.hlsli)), `TriplanarSample`, `SimplexNoise`, `VoronoiNoise`, `FBM`.
- **World, Terrain, Water & Foliage Nodes:** `TerrainSplatBlend` (`M33`/`M51` height-pin & relief parity), `TerrainVirtualSplatBlend` (`M44`/`M51` `space9` `VirtualSplatPagePool` w/ `height` output for displacement), `WaterRibbonSurface` (`M34`), `FoliageWindBend` (`M35`/`M45` w/ global `GrassBendMap`), `MaterialLayerBlend` (`M36`).
- **Functions:** `MaterialFunctionCall` (compile-time IR inlined), plus `FunctionInput` / `FunctionOutput` inside `MaterialFunction` graphs.

### 3.3 Texture & Surface Utilities

`SampleTexture2D` *(rejected in WPO with `MG_WPO_IMPLICIT_SAMPLE`)*, `SampleTexture2DLOD` *(WPO/compute-safe)*, `TextureParameter2D`, `UnpackNormal`, `BlendNormal`, `Fresnel` *(rejected in WPO with `MG_WPO_UNSUPPORTED_NODE`)*.

### 3.4 VFX Particle Nodes (`8` Nodes)

Particle nodes read `g_KiteParticleContext` populated on [`VFXParticleUber.hlsl`](../../Engine/Resources/Shaders/VFXParticleUber.hlsl) / [`MaterialSurface.hlsl`](../../Engine/Resources/Shaders/MaterialSurface.hlsl) under `KITE_PARTICLE_VERTEX` (rejected for `space9` mesh rendering via `MG_BINDLESS_PARTICLE_NODE` and WPO via `MG_WPO_UNSUPPORTED_NODE`): `ParticleColor`, `ParticleAge`, `ParticleVelocity`, `ParticleRandom`, `ParticleCustomData`, `FlipbookUV`, `SoftParticleFade`, `CameraDistanceFade`.

### 3.5 Surface Master Output (`PBRMasterOutput`, `18` Signatures)

[`PBRMasterOutput`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp#L664-L760) (`MaterialNodeRole::SurfaceOutput`) exposes **6 base signatures** (`Core`, `CoreCutout`, `Core + Sheen/SSS/Optical`, `Core + Clearcoat/Anisotropy`, `Extended`, `OpticalTranslucent`), **6 matching `+ WorldPositionOffset` variants**, and **6 M44 `+ Displacement` / `+ WPO + Displacement` variants** (`18` signatures total feeding `VisBufferTessellateDice.hlsl`).

---

## 4. Compilation, Async Queue, Mip Streaming & Runtime Lifecycle

### 4.1 Compilation Pipeline & Strict Safety Invariants

1. **IR Validation, Function Inlining & Switch Folding ([`MaterialGraphHLSL.cpp`](../../Engine/Asset/src/MaterialGraphHLSL.cpp)):** Inlines `MaterialFunctionCall` subgraphs, evaluates `StaticSwitch` selections, sanitizes parameter symbols (`mg_pN`), splits `KiteEvaluateWPO(...)` / `Displacement` from `KiteEvaluateMaterial(...)`, and emits `ComputeParamLayout` (`ComputeLayoutHash`) for `VisMaterialGraphEvaluate`.
2. **Template Assembly ([`MaterialSurfaceShader.hpp`](../../Engine/Renderer/include/Kite/MaterialSurfaceShader.hpp)):** Generates Forward+, Skinned, Reflection, SSS, Receiver Prep, Particle, Bindless Forward, Two-Stage Compute `VisMaterialGraphEvaluate`, Reversed-Z VisBuffer WPO (`VisBufferRasterWPO`, `VisBufferWPOMeshMS`, `VisStage1ExtractWPO`), and VSM WPO shaders, enforcing `<= 64` DWORDs (`ComputeAutoPipelineLayoutRootDwords`).
3. **DXC Compilation & Binding Plan ([`MaterialGraphProgram.hpp`](../../Engine/MaterialGraphCompiler/include/Kite/MaterialGraphProgram.hpp)):** Compiles explicit `RHIShaderFormat::DXIL` (D3D12) or `RHIShaderFormat::SPIRV` (Vulkan 1.3) permutations (`StaticSwitch` combinations enumerated offline by [`ShaderPrewarmer`](../../Engine/Cooker/include/Kite/ShaderPrewarmer.hpp)).

### 4.2 Non-Blocking Async Material Compilation & Mip Streaming

- **`MaterialGraphRuntime` & Opt-in Async Compile (`CompileProgramForAsync` / `CommitAsyncProgram`):** [`MaterialGraphRuntime`](../../Engine/SceneRendering/include/Kite/MaterialGraphRuntime.hpp) caches `MaterialGraphReadyGeneration` snapshots tagged with `DeviceEpoch` (`RHIResourceLease` / `RHICompletionToken`). When async compilation is enabled (`SetAsyncMaterialGraphCompilation(true)`), background DXC/PSO compilation renders missing shaders with a neutral placeholder material without stalling frames, while live-edit compile errors preserve the previous `m_Ready` generation cleanly.
- **`TextureStreamingManager` ([`TextureStreamingManager.hpp`](../../Engine/SceneRendering/include/Kite/TextureStreamingManager.hpp)):** Streams uncompressed/store-only `.kitetex` entries from `KTPK` v2 packages using `enkiTS` + `FileSystem::ReadFileRange` slice I/O and [`RHICommandBuffer::SubmitAsync`](../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp), keeping `<= 64×64` mip tails resident, updating mip-clamped SRVs (`GetOrCreateMipClampedSRV` + `RHIBindless::UpdateTextureSRV`) strictly behind `RHICompletionToken` retirement, enforcing LRU eviction against VRAM budgets (`"TextureStreamingPool"`), and gating overlay instrumentation behind the default-off `TextureMipStreaming` debug channel.

---

## 5. Shading Model, Execution Routes & Hardware RT Evaluation

### 5.1 Shared Physically Based BRDF Kernel

`ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `VisMaterialEvaluate.hlsl`, `VisMaterialGraphEvaluate.hlsl`, `VisDeferredLighting.hlsl`, `TerrainHeightfieldVis.hlsl`, and M47's [`RayTracingCommon.hlsli`](../../Engine/Resources/Shaders/RayTracingCommon.hlsli) share [`PBRCommon.hlsli`](../../Engine/Resources/Shaders/PBRCommon.hlsli), [`SurfaceNormalCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceNormalCommon.hlsli), [`SurfaceParallaxCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceParallaxCommon.hlsli) *(M51 unified POM + Horizon Self-Shadowing)*, and [`SurfaceLightingCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceLightingCommon.hlsli):
- Trowbridge-Reitz GGX + Smith-GGX + Kulla-Conty / Filament multi-scattering energy compensation + `ComputeSpecularOcclusion` + `ComputeMultiBounceAO`, plus UE5 shading fidelity controls (`FlipNormalY`, `0.08 * Specular` dielectric F0, Lagarde direct-light `MicroShadowStrength`, Kaplanyan/Toksvig `SpecularAA`, `TwoSidedFoliage` transmission, and Reversed-Z POM `PixelDepthOffset` `SV_DepthLessEqual`).
- **Clearcoat** (`ApplyClearcoatSplit`), **Anisotropy** (`KiteRotateAnisotropicBasis`), **Charlie Sheen** (`9×9` `kCharlieDirectionalAlbedo` LUT), **Subsurface Scattering**, **Snell Refraction / Beer-Lambert Absorption / Cauchy Dispersion**, **Analytic LTC Area Lights** (`u_AreaLightLTC` `t6, space4`) with M37 `VSMSoftArea` / M47 `AreaLightRTShadow`, `.ies` photometric weights, cookies, 3-cascade DDGI / `RT-DDGI` + M46 Physical Atmosphere sky/fog integration, built-in primitive Nanite payloads (`ClusterDAG`/Meshlets), depth-driven displaced silhouette shading + RNM normals in `VisMaterialEvaluate`, and close-range VSM shadow displacement (`VSMClusterRasterSW`).

### 5.2 Execution Route Matrix (Post-M47)

| Route | Trigger / Eligibility | Passes & Shaders | Notes |
| :--- | :--- | :--- | :--- |
| **M26/M44 Two-Stage VisBuffer + M37B Tile Binning** | `Opaque` or `Cutout` (`Material` or `MaterialGraph`, Nanite Foliage, Terrain), `<= 8` Tier-2 (`<= 4` Tier-1) textures, no SSS, no Dual-Lobe, no particle nodes, `BindlessTier >= 1`. | `VisibilityBufferScenePass` (+ `VisBufferTessellateDice` when displaced) -> `VisMaterialEvaluate` / `VisMaterialGraphEvaluate` -> Extended GBuffer -> [`VisDeferredTileClassify`](../../Engine/Resources/Shaders/VisDeferredTileClassify.hlsl) (`Empty/Sky` skip vs. `CSMainSimplePBR` vs. `CSMainFullExtended`). | Supports Reversed-Z WPO, `Cutout` VisBuffer graphs, M44 Terrain virtual splats (`TerrainVirtualSplatBlend`), M45 `t11` `FoliageInstanceMeta`, VSM WPO shadow parity, and M28 `t13..t15, space4` decals. |
| **Forward+ Shared Reversed-Z Depth** | Skeletal meshes (`space6`), `Subsurface`, Dual-Lobe, `> 8` textures, non-Nanite Foliage (`EnableNanite = false`), or `CPUForward` fallback. | `ForwardOpaquePass` (`DepthFunc::Equal` / `DepthWrite::Off` over shared `SceneDepth`) running `ForwardPBR.hlsl` or `MaterialSurface.hlsl`. | Shares clustered lights (`space3`), probes, 3-cascade DDGI, VSM/RT shadows, and decals seamlessly. |
| **Transparent & Refractive** | `SurfaceType == "Transparent"` or `"Additive"` (including `RefractionEnabled`). | `TransparentAndRefractionPass` reading `u_OpaqueSceneColor` & `u_OpaqueSceneDepth`. | Beer-Lambert absorption, Cauchy dispersion, volumetric clouds, and M46 RGB `AerialPerspectiveLUT` parity. |
| **VFX Particle Pipeline** | `ParticleEmitter` & `VFXGraph` outputs. | `VFXTranslucentPass` (`VFXParticleUber.hlsl` / `MaterialSurface.hlsl`) with `space7` vertex-pulling. | Supports `SoftParticleFade`, `FlipbookUV`, optical flow, `CameraDistanceFade`, and M32 wind. |
| **Projected Decals (M28)** | `ValidateDecalMaterialEligibility` + `ExtractDecalMaterialRecord`. | `DecalBufferPass` (`DecalTileCullCS` + `DecalProjectCS`) writing `DBuffer` (`t13..t15, space4`). | Supports Flat & `MaterialGraph` decal projection onto static and skeletal geometry. |
| **M47 Hardware `RayQuery` Material LUT** | Active `RayTracingQualityPreset` on capable hardware (`RayTracingIntegrationMode::ActiveM16RT`). | `RayTracedShadows.hlsl`, `RayTracedReflections.hlsl`, `DDGIRayTrace.hlsl` via [`RayTracingCommon.hlsli`](../../Engine/Resources/Shaders/RayTracingCommon.hlsli). | Reads `g_RTInstanceMeta` & `space9` bindless materials/textures, evaluates inline `Cutout` opacity testing, honors `DecalRayTracingHitPolicy`, and evaluates M46 `SkyViewLUT` miss radiance. |

---

## 6. Editor Tooling, Cooking & Strict VFS Packaging

- **Editor Authoring (`Editor/UI`):** [`MaterialGraphStudioPanel`](../../Editor/UI/include/Kite/MaterialGraphStudioPanel.hpp) (node canvas, blackboard, palette, Start/Stop Solo Node Preview, Live Shader Stats `N/64` DWORDs, Comment Boxes, Named Reroutes, live 3D [`MaterialPreviewEnvironment`](../../Editor/UI/include/Kite/MaterialPreviewEnvironment.hpp) Softbox IBL + live `VisibilityBuffer` Nanite Tessellation preview, background `MaterialGraphCompileQueue`) and [`MaterialInspectorControls`](../../Editor/UI/include/Kite/MaterialInspectorControls.hpp) / [`MaterialInstanceEditorPanel`](../../Editor/UI/src/MaterialInstanceEditorPanel.cpp) (`Material`, hierarchical `MaterialInstance` overrides + embedded 3D Look-Dev Preview, parent/static-switch inheritance controls, and Undo/Redo).
- **Offline Cooking & Strict VFS (`Engine/Cooker`):**
  - [`TextureCooker`](../../Engine/Cooker/include/Kite/TextureCooker.hpp): Encodes `.kitetex` `KTDC` `TEX2` (BC1–BC7 via `ThirdParty/bc7enc_rdo`, RGBA16F, M37 `.ies` `128×32×1` RGBA16F and `.cube` `32×32×32` RGBA16F LUTs); `ProjectCooker` packages streamed `.kitetex` uncompressed/store-only in `KTPK` v2 for direct range streaming.
  - [`ShaderPrewarmer`](../../Engine/Cooker/include/Kite/ShaderPrewarmer.hpp) & [`ShaderPrewarmer_Material.cpp`](../../Engine/Cooker/src/ShaderPrewarmer_Material.cpp): Pre-compiles DXIL & SPIR-V `.kiteshader` blobs + reflections across core, `StaticSwitch`, M37, M37B (`VisDeferredTileClassify`, `CSMainSimplePBR`, `CSMainFullExtended`), M39, M44–M46, M47 (`AuditM47RTShaders` SM `6_6` `<= 64`-DWORD `RayQuery`), M48, M49, and M51 (`ForwardPBR` PDO permutations + `AuditM51MaterialShaders` cover `ForwardPBR` PDO, `VisMaterialEvaluate`, `VisDeferredLighting`, `VisBufferTessellateDice`, `VSMClusterRasterSW`, `TerrainHeightfieldVis`, `RayTracedShadows`, Builtin Master templates `M_StandardPBR`/`M_Foliage`/`M_Decal`, and canonical `MaterialAttributes` + `MPC` / POM+Displacement `VisMaterialGraphEvaluate`), enforcing **zero runtime DXC compilation** in `KiteRuntime.exe`.
  - [`CookGraphBuilder.cpp`](../../Engine/Cooker/src/CookGraphBuilder.cpp), [`AssetLinter.cpp`](../../Engine/Cooker/src/AssetLinter.cpp) & [`AssetLinter_Material.cpp`](../../Engine/Cooker/src/AssetLinter_Material.cpp): Resolves transitive `MaterialInstance` -> parent -> master -> `MaterialFunction` -> `MaterialParameterCollection` -> texture dependencies plus `Terrain -> MaterialPath -> HeightMap` edges (`M51L`), and validates material/geometry/atmosphere/RT/relief lint rules (`M001`–`M012`, `L001`–`L006`, `G001`–`G010`, `F001`–`F007`, `R001`–`R002`, `W007`–`W010`, `T005`–`T008`) prior to packaging.

---

## 7. Authoring Guide & Completed M51 Reference

- **Human & AI Usage Guide:** See [`MATERIAL_SYSTEM_GUIDE.md`](../guides/MATERIAL_SYSTEM_GUIDE.md) for AI Fast Path invariants, Blender/UE5 workflow equivalents, and practical recipes for `POM` / Nanite `Displacement` / Terrain material synchronization.
- **Milestone 51 (`Material System 3.0`) Specs & Verification Reports:** See [`ARCHITECTURE.md`](../milestones/MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/ARCHITECTURE.md), [`PLAN.md`](../milestones/MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/PLAN.md), [`M51_MATERIAL_SYSTEM_SCORECARD.md`](../reviews/M51_MATERIAL_SYSTEM_SCORECARD.md), and [`M51_CLOSURE_REPORT.md`](../reviews/M51_CLOSURE_REPORT.md).
