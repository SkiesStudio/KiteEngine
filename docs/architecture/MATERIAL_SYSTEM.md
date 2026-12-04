# KiteEngine Material System Architecture

This document provides the complete technical reference for **KiteEngine's current Material System** across the `Direct3D 12` and `Vulkan 1.3` RHI backends (post-M16 Material Studio, M20 VFX, M21 Cooker, M23/M26 Nanite Visibility Buffer, M24 RHI-Only Core Refactor, M25 Reflection, and M32 Unified Wind).

---

## 1. Overview & Layered Module Architecture

KiteEngine currently supports **three material authoring paths** converging onto **one shared physically based shading model (`PBRCommon.hlsli` / `SurfaceLightingCommon.hlsli`)** across Forward+, Two-Stage Visibility Buffer, Skeletal, VFX Vertex-Pulling, and Projected Decal pipelines:

1. **Flat PBR `Material` ([`Material.hpp`](../../Engine/Renderer/include/Kite/Material.hpp)):** Fixed-parameter PBR asset (`.kiteasset` / legacy `.kitemat`) driving `ForwardPBR.hlsl` and `GPUBindlessMaterialRecord` (`space9`).
2. **Programmable `MaterialGraph` ([`MaterialGraph.hpp`](../../Engine/Asset/include/Kite/MaterialGraph.hpp)):** Node-based material & WPO/VFX graph compiled from pure-CPU IR into DXIL/SPIR-V across Forward+, `space9` Bindless, Two-Stage Compute VisBuffer (`VisMaterialGraphEvaluate`), WPO Vertex/Mesh Shaders, and `space7` VFX Particles.
3. **Custom HLSL Shaders ([`CustomMaterialProgram.hpp`](../../Engine/SceneRendering/include/Kite/CustomMaterialProgram.hpp)):** Authored HLSL surface shaders integrated via DXC reflection and [`ShaderPropertyReflection.hpp`](../../Engine/Renderer/include/Kite/ShaderPropertyReflection.hpp).

All modules strictly follow [`scripts/architecture_rules.json`](../../scripts/architecture_rules.json) (`0` baseline allowances), enforcing pure-CPU separation in Levels 0–2 from GPU resource ownership in `RHI` / `SceneRendering`.

```mermaid
flowchart LR
    subgraph Authoring["Authoring and Pure-CPU Layer (Levels 2 and 5)"]
        UI["MaterialGraphStudioPanel and MaterialInspectorControls"] --> Session["MaterialGraphSession and MaterialGraphHistory"]
        Flat["Flat Material (.kiteasset / .kitemat)"] --> RenderMat["RenderMaterialData and GraphOverrides"]
        Session --> Doc["MaterialGraphDocument (.kiteasset)"]
        Doc --> IR["MaterialGraphIR (Topological Sort, Type Check, WPO Rules)"]
        IR --> Lower["MaterialGraphHLSL::Lower (Declarations + KiteEvaluateMaterial + WPO)"]
    end

    subgraph Compile["Shader Assembly and DXIL / SPIR-V Compilation (Level 2)"]
        Lower --> Templates["MaterialSurfaceShader Templates (Forward, VisEval, WPO)"]
        Templates --> Compiler["MaterialGraphProgram::Compile (DXC -> DXIL and SPIR-V)"]
        Compiler --> Plan["MaterialBindingPlan Reflection and <= 64-DWORD Root Check"]
    end

    subgraph RuntimeAndCook["Runtime Execution, Caching and Offline Cooking (Levels 1, 4, 5)"]
        Plan --> Runtime["MaterialGraphRuntime and MaterialGraphCompileQueue"]
        RenderMat --> Runtime
        Runtime -->|"Opaque Graph (<= 8 Textures, No SSS/Dual-Lobe)"| Vis["M26 VisMaterialEvaluate / VisMaterialGraphEvaluate + VisDeferredLighting"]
        Runtime -->|"Cutout, SSS, Dual-Lobe, Skeletal, Fallback"| Fwd["ForwardOpaquePass (Shared SceneDepth)"]
        Runtime -->|"Transparent and Refractive"| Trans["TransparentAndRefractionPass"]
        Runtime -->|"VFX Emitters"| VFX["VFXTranslucentPass (space7 Vertex-Pulling)"]
        Lower -->|"ExtractDecalMaterialRecord"| Decal["M28 DecalBufferPass (space9 DBuffer)"]
        Cooker["Cooker (TextureCooker + ShaderPrewarmer + CookGraphBuilder)"] -->|"KTPK v2 Strict VFS (.kitetex + .kiteshader)"| Runtime
    end
```

### 1.1 Module Ownership & File Catalog

| Layer | Module | Key Files | Responsibilities |
| :--- | :--- | :--- | :--- |
| **Level 0** | `Engine/Core` | [`CookedTexture.hpp`](../../Engine/Core/include/Kite/CookedTexture.hpp), [`FileSystem.hpp`](../../Engine/Core/include/Kite/FileSystem.hpp), [`MemoryTelemetry.hpp`](../../Engine/Core/include/Kite/MemoryTelemetry.hpp) | `.kitetex` `KTDC` `TEX2` container codec (`CookedTextureCodec`), `KTPK` v2 Strict VFS I/O, VRAM/memory domain tracking. |
| **Level 1** | `Engine/RHI` | [`RHIMaterialConstants.hpp`](../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp), [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp), [`RHIShader.hpp`](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp) | `MaterialParameterBounds`, `256`-byte `RHIMaterialConstants` (`b3, space0`), generation-safe `RHIBindlessRegistry` (`space9` material/param/texture tables), DXIL/SPIR-V reflection & shader VFS compilation. |
| **Level 2** | `Engine/Asset` | [`MaterialGraph.hpp`](../../Engine/Asset/include/Kite/MaterialGraph.hpp), [`MaterialGraphHLSL.hpp`](../../Engine/Asset/include/Kite/MaterialGraphHLSL.hpp), [`MaterialGraphResources.hpp`](../../Engine/Asset/include/Kite/MaterialGraphResources.hpp), [`MaterialGraphSession.hpp`](../../Engine/Asset/include/Kite/MaterialGraphSession.hpp), [`BuiltinMaterialNodes.cpp`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp), [`BuiltinMaterialLowerings.cpp`](../../Engine/Asset/src/BuiltinMaterialLowerings.cpp), [`MaterialGraphHLSL.cpp`](../../Engine/Asset/src/MaterialGraphHLSL.cpp) | Pure-CPU graph schema, node/lowering registries, IR validation, HLSL code generation, bindless/VisBuffer/Decal eligibility checks, transactional Undo/Redo session, CPU image/texture dependency resolution. |
| **Level 2** | `Engine/Renderer` | [`Material.hpp`](../../Engine/Renderer/include/Kite/Material.hpp), [`MaterialBindingPlan.hpp`](../../Engine/Renderer/include/Kite/MaterialBindingPlan.hpp), [`MaterialSurfaceShader.hpp`](../../Engine/Renderer/include/Kite/MaterialSurfaceShader.hpp), [`RenderWorld.hpp`](../../Engine/Renderer/include/Kite/RenderWorld.hpp), [`MaterialCache.hpp`](../../Engine/Renderer/include/Kite/MaterialCache.hpp), [`ShaderPropertyReflection.hpp`](../../Engine/Renderer/include/Kite/ShaderPropertyReflection.hpp), [`ShaderSurface.hpp`](../../Engine/Renderer/include/Kite/ShaderSurface.hpp) | Flat `Material` data class & presets, `RenderMaterialData` & `RenderGraphOverride` extraction structs, shader template assembly (`Assemble*Shader`), backend-agnostic `MaterialBindingPlan` & root-DWORD check. |
| **Level 2** | `Engine/MaterialGraphCompiler` | [`MaterialGraphProgram.hpp`](../../Engine/MaterialGraphCompiler/include/Kite/MaterialGraphProgram.hpp) | Pure CPU/DXC compilation of graphs into DXIL/SPIR-V bytecodes across all passes, binding plan validation, `EnumerateCompileDescs`, `ValidatePrewarmedReflections`, and `ExtractDecalMaterialRecord`. |
| **Level 4** | `Engine/SceneRendering` | [`MaterialGraphRuntime.hpp`](../../Engine/SceneRendering/include/Kite/MaterialGraphRuntime.hpp), [`MaterialGraphCompileQueue.hpp`](../../Engine/SceneRendering/include/Kite/MaterialGraphCompileQueue.hpp), [`CustomMaterialProgram.hpp`](../../Engine/SceneRendering/include/Kite/CustomMaterialProgram.hpp), [`MaterialTextureCache.hpp`](../../Engine/SceneRendering/include/Kite/MaterialTextureCache.hpp), [`MaterialGraphResources.cpp`](../../Engine/SceneRendering/src/MaterialGraphResources.cpp), [`VFXMaterialBinding.hpp`](../../Engine/SceneRendering/include/Kite/VFXMaterialBinding.hpp) | Ready-generation shader/layout/descriptor cache, immutable snapshot async compile queue, GPU texture upload (`ImageTextureCache`), custom HLSL compilation, and pass consumption (`ForwardOpaquePass`, `VisibilityBufferScenePass`, `TransparentAndRefractionPass`, `DecalBufferPass`, `VFXTranslucentPass`). |
| **Level 5** | `Engine/Cooker` & `Engine/UI` | [`TextureCooker.hpp`](../../Engine/Cooker/include/Kite/TextureCooker.hpp), [`ShaderPrewarmer.hpp`](../../Engine/Cooker/include/Kite/ShaderPrewarmer.hpp), [`CookGraphBuilder.cpp`](../../Engine/Cooker/src/CookGraphBuilder.cpp), [`AssetLinter.cpp`](../../Engine/Cooker/src/AssetLinter.cpp), [`MaterialGraphStudioPanel.hpp`](../../Engine/UI/include/Kite/MaterialGraphStudioPanel.hpp), [`MaterialInspectorControls.hpp`](../../Engine/UI/include/Kite/MaterialInspectorControls.hpp) | Offline BC1–BC7/RGBA16F texture cooking, `.kiteshader` bytecode/reflection prewarm, transitive cook dependency graph, linting, and Editor Material Graph Studio / Inspector UI. |

---

## 2. Authoring Formats & Data Models

### 2.1 Flat PBR `Material` (`Material.hpp`)

[`Material`](../../Engine/Renderer/include/Kite/Material.hpp#L15-L437) represents the classical parameter-driven PBR asset (`MaterialAssetFormat::Flat`), sharing its lighting math with `MaterialGraph` via [`SurfaceLightingCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceLightingCommon.hlsli) and uploading GPU parameters through the `256`-byte [`RHIMaterialConstants`](../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp#L116-L130) buffer at `b3, space0` (or [`GPUBindlessMaterialRecord`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L53-L63) in `space9`).

- **Render State Controls:**
  - `SurfaceType`: `Opaque`, `Cutout` (uses `AlphaCutoff` clamped `[0.0..1.0]`, default `0.5`), `Transparent` (`DepthWrite = false`), `Additive` (`DepthWrite = false`).
  - `CullMode`, `DepthWrite`, `RenderQueue` (`1000..5000`, default `2000`), `EnableSpecularHighlights`, `EnableEnvironmentReflections`.
- **Texture Modes & Slots (`11` Total Map Slots):**
  - `TextureMode::SeparateMaps` vs packed `ORM` (`m_ORMPath`).
  - **Core PBR:** `Albedo`, `Normal` (`NormalStrength` `[0..5]`), `Roughness`, `Metallic`, `AO`, `ORM`, `Emissive` (`EmissionIntensity` `[0..10000]`), plus `UVScale` and `UVOffset`.
  - **Advanced Surface & Optical:** `Clearcoat` (`Strength` `[0..1]`, `Roughness` `[0.001..1]`), `AnisotropyFlow` (`Strength` `[-1..1]`, `Rotation` `[0..1]` turns), `DetailNormal` + `DetailMask` (`DetailNormalStrength` `[0..4]`, `DetailUVScale`, `DetailUVOffset`), `Sheen` (`Color`, `Roughness` `[0.01..1]`), `Subsurface` (`Color`, `Radius` `[0..16]`), `Refraction` (`Enabled`, `Strength` `[0..1]`, `IOR` `[1..3]`, `Thickness` `[0..100]`, `Tint`), `Absorption` (`Color`), and `Dispersion` (`[0..1]`).
- **Built-in Presets (`15` Presets):** `CarPaintRed`, `CarPaintBlue`, `CarPaintSilver`, `Chrome`, `Gold`, `Copper`, `Rubber`, `Aluminum`, `Obsidian`, `Plastic`, `CastIron`, `HeadlightLED`, `TaillightLED`, `Glass`, and `Foliage`.
- **Custom Shader Mode:** `UseCustomShader` + `CustomShaderPath` + reflected `ShaderPropertyInstance` overrides (`GetCustomFloat`/`SetCustomFloat`, `Vec4`, `Texture`).

### 2.2 Programmable `MaterialGraph` (`MaterialGraph.hpp` & `MaterialGraphSession.hpp`)

Material Graphs are authored as `.kiteasset` files (`AssetKind::Material`, `type = graph`, identified by [`MaterialGraphSession::InspectMaterialAssetSource`](../../Engine/Asset/include/Kite/MaterialGraphSession.hpp#L96)) and compiled strictly from immutable CPU snapshots:

- **`MaterialGraphDocument`:** Authored state storing `Identity`, `SchemaVersion`, `ShadingModel` (`"DefaultLit"`), `SurfaceType` (`"Opaque"`, `"Cutout"`, `"AlphaCutout"`, `"Transparent"`, `"Additive"`), `CullMode`, `DepthWrite`, `Parameters`, `Nodes` (including editor layout coordinates), and `Connections`. Saving never strips unused nodes or editor defaults.
- **`MaterialValueType`:** `Float`, `Float2`, `Float3`, `Float4` (supporting `Exact` and `ScalarSplat` pin conversions).
- **`MaterialGraphIR`:** Deterministic pure-CPU compiler input produced after validation—containing only reachable nodes in **topological order**, sorted used `Parameters`, and a canonical `SemanticKey` (excluding editor layout and unused nodes).
- **`MaterialGraphSession` & `MaterialGraphHistory`:** Transaction-safe editor backing session providing `BeginTransaction` / `CommitTransaction` / `CancelTransaction`, full `Undo`/`Redo` snapshots, dirty tracking, and atomic `.kiteasset` saving.

### 2.3 Per-Entity Overrides (`RenderGraphOverride` in `RenderWorld.hpp`)

At extraction time, [`RenderMaterialData`](../../Engine/Renderer/include/Kite/RenderWorld.hpp#L61-L99) carries:
- `GraphOverrides` (`std::vector<RenderGraphOverride>`): allows per-entity override of authored Material Graph **scalar/vector parameters** (`Float`, `Float2`, `Float3`, `Float4`) without duplicating the `.kiteasset` file.
- `ContentRevision`: incremented when runtime owners modify underlying resources in place.
- *(Note: Per-instance Texture slot overrides and multi-level `MaterialInstance` assets are scheduled in [M36 Material System 2.0](../milestones/MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md); M33 Wave 0 adds `RenderProceduralTextureOverride` for procedural Terrain `Texture2DArray` overrides.)*

---

## 3. Built-in Material Graph Node Reference (`BuiltinMaterialNodes.cpp`)

[`MaterialNodeRegistry::Builtins()`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp#L302-L309) currently registers **32 built-in node types** (paired with HLSL emitters in [`BuiltinMaterialLowerings.cpp`](../../Engine/Asset/src/BuiltinMaterialLowerings.cpp)):

### 3.1 Inputs (`6` Nodes)

| Node Type | Outputs | Notes |
| :--- | :--- | :--- |
| `InputUV` | `uv` (`Float2`) | Primary `TEXCOORD0` UV coordinate. |
| `InputTime` | `time` (`Float`) | Engine frame time (`u_Time`). |
| `InputWorldPosition` | `position` (`Float3`) | Fragment/vertex world-space position. |
| `SceneWind` | `windDirection` (`Float3`), `windSpeed` (`Float`), `windVector` (`Float3`) | Samples M32 deterministic `EngineWind` (`cbuffer EngineWind : register(b12, space0)` via `WindCommon.hlsli`) across Forward+ and all 3 M26 WPO shaders. |
| `ParameterRef` | `value` (bound to parameter type) | References a graph `MaterialGraphParameter` via attribute `parameter`; overridable at runtime via `RenderGraphOverride` and `space9` param heap. |
| `Constant` | `value` (`Float`..`Float4`) | Compile-time literal constant. |

### 3.2 Arithmetic & Math (`9` Nodes)

| Node Type | Inputs & Supported Signatures | Output |
| :--- | :--- | :--- |
| `Add`, `Subtract`, `Multiply` | `a`, `b` (`Float`..`Float4`; mixed `Float` + `FloatN` broadcast supported) | Widest input type (`Float`..`Float4`) |
| `OneMinus` | `x` (`Float`..`Float4`) | Same width (`1.0 - x`) |
| `Clamp` | `x`, `min`, `max` (`Float`..`Float4`) | Same width |
| `Power` | `base`, `exponent` (`Float`..`Float4`) | Same width |
| `Lerp` | `a`, `b` (`Float`..`Float4`), `alpha` (`Float`) | Same as `a`/`b` |
| `Sin`, `Cos` | `x` (`Float`..`Float4`) | Same width |

### 3.3 Channel Operations (`2` Nodes)

| Node Type | Inputs | Outputs |
| :--- | :--- | :--- |
| `Split` | `in` (`Float2` / `Float3` / `Float4`) | `r`, `g`, (`b`), (`a`) (`Float`) |
| `Combine` | `r`, `g`, `b`, `a` (`Float`) | `rgba` (`Float4`), `rgb` (`Float3`), `rg` (`Float2`) |

### 3.4 Texture & Surface Utilities (`6` Nodes)

| Node Type | Properties & Inputs | Outputs & Notes |
| :--- | :--- | :--- |
| `SampleTexture2D` *(rev 2)* | Props: `texturePath`, `colorSpace` (`sRGB`/`Linear`), `sampler` (`LinearRepeat`/`LinearClamp`/`PointRepeat`/`PointClamp`), `fallback` (`Error`/`White`/`FlatNormal`/`Magenta`). Input: `uv` (`Float2`). | `rgba` (`Float4`), `rgb` (`Float3`), `a` (`Float`). **Rejected inside `WorldPositionOffset`** (`MG_WPO_IMPLICIT_SAMPLE`). |
| `SampleTexture2DLOD` *(rev 1)* | Same props as `SampleTexture2D`. Inputs: `uv` (`Float2`), `lod` (`Float`). | `rgba`, `rgb`, `a`. Explicit `SampleLevel(..., lod)`—safe inside `WorldPositionOffset` and compute shaders. |
| `UnpackNormal` | Input: `rgb` (`Float3`, default `(0.5, 0.5, 1)`). | `normal` (`Float3` tangent-space). |
| `TilingAndOffset` | Inputs: `uv` (`Float2`), `tiling` (`Float2`), `offset` (`Float2`). | `uv` (`Float2`). |
| `BlendNormal` | Inputs: `base` (`Float3`), `detail` (`Float3`), `strength` (`Float`). | `normal` (`Float3`). |
| `Fresnel` | Inputs: `normal` (`Float3`), `power` (`Float`, default `5.0`). | `result` (`Float`). **Rejected inside `WorldPositionOffset`** (`MG_WPO_UNSUPPORTED_NODE`). |

### 3.5 VFX Particle Nodes (`8` Nodes)

Particle nodes read `g_KiteParticleContext` populated on [`VFXParticleUber.hlsl`](../../Engine/Resources/Shaders/VFXParticleUber.hlsl) / [`MaterialSurface.hlsl`](../../Engine/Resources/Shaders/MaterialSurface.hlsl#L123-L193) under `KITE_PARTICLE_VERTEX`. Any graph containing a particle-only node is **ineligible for `space9` bindless mesh rendering** (`MG_BINDLESS_PARTICLE_NODE`) and **rejected inside `WorldPositionOffset`** (`MG_WPO_UNSUPPORTED_NODE`):

- `ParticleColor` (`rgba`, `rgb`, `a`)
- `ParticleAge` (`age`, `normalized`, `seconds`)
- `ParticleVelocity` (`velocity`, `xyz`, `speed`)
- `ParticleRandom` (`random` `Float4`)
- `ParticleCustomData` (`data` `Float4`)
- `FlipbookUV` (`uv0`, `uv1`, `blend`)
- `SoftParticleFade` (`depthDistance` -> `fade`)
- `CameraDistanceFade` (`nearStart`, `nearEnd`, `farStart`, `farEnd` -> `fade`)

### 3.6 Surface Master Output (`PBRMasterOutput`, `10` Signatures)

[`PBRMasterOutput`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp#L225-L299) (`MaterialNodeRole::SurfaceOutput`) exposes **5 base signatures** plus **5 matching `+ WorldPositionOffset` variants**:

1. **Core Signature (`6` pins):** `BaseColor` (`Float3`), `Metallic` (`Float`), `Roughness` (`Float`), `Normal` (`Float3`, default `(0,0,1)`), `Emission` (`Float3`), `AO` (`Float`).
2. **Core + Sheen/SSS/Optical (`13` pins):** adds `SheenColor`, `SheenRoughness` (default `-1.0` = disabled), `SubsurfaceColor`, `SubsurfaceRadius`, `AbsorptionColor`, `IOR` (`1.5`), `Dispersion`.
3. **Core + Clearcoat/Anisotropy (`10` pins):** adds `Clearcoat`, `ClearcoatRoughness`, `Anisotropy`, `AnisotropyRotation`.
4. **Extended (`17` pins):** Core + Clearcoat/Anisotropy + Sheen/SSS/Optical.
5. **Optical Translucent (`21` pins):** Extended + `Opacity`, `RefractionStrength`, `Thickness`, `RefractionTint`.
6. **`+ WPO` variants:** Each of the 5 signatures above has an overload appending `WorldPositionOffset` (`Float3`, default `0`).

---

## 4. Compilation, Shader Assembly & Runtime Lifecycle

### 4.1 Compilation Pipeline & Strict Safety Invariants

1. **IR Validation & Lowering ([`MaterialGraphHLSL.cpp`](../../Engine/Asset/src/MaterialGraphHLSL.cpp)):**
   - Re-validates the `MaterialGraphDocument` from scratch (authored parameter names are mapped to sanitized compiler symbols `mg_pN`, never emitted raw into HLSL identifiers or directives).
   - Evaluates `CollectWPONodeIds` to split `KiteEvaluateWPO(...)` from `KiteEvaluateMaterial(...)`, enforcing `MG_WPO_IMPLICIT_SAMPLE` and `MG_WPO_UNSUPPORTED_NODE`.
   - Generates [`MaterialHLSLSource`](../../Engine/Asset/include/Kite/MaterialGraphHLSL.hpp#L46-L69) tracking `UsesRefraction`, `UsesSubsurface`, `UsesAbsorptionOrDispersion`, `UsesDualCoatAndSheen`, `UsesWPO`, `UsesBindlessSpace9`, `UsesBindlessCompute`, plus the byte-locked `ComputeParamLayout` (`ComputeLayoutHash`) used by `VisMaterialGraphEvaluate`.
2. **Template Assembly ([`MaterialSurfaceShader.hpp`](../../Engine/Renderer/include/Kite/MaterialSurfaceShader.hpp)):**
   - `AssembleMaterialSurfaceShader` → Forward+, Skinned, Reflection, SSS, Stage-1 Receiver Prep, Particle, and Bindless Forward variants.
   - `AssembleVisMaterialGraphEvaluateShader` → M26 Compute Visibility Buffer material evaluation (`VisMaterialGraphEvaluate.hlsl`).
   - `AssembleVisBufferWPORasterShader`, `AssembleVisBufferWPOMeshShader`, `AssembleVisBufferStage1ExtractWPOShader` → Vertex/Mesh/Stage-1 Compute WPO shaders.
   - Strips engine-reserved buffers/resources (`StripMaterialSurfaceEngineBindings`) and verifies D3D12 Root Signatures stay **`<= 64` DWORDs** (`ComputeAutoPipelineLayoutRootDwords`).
3. **DXC Compilation & Binding Plan ([`MaterialGraphProgram.hpp`](../../Engine/MaterialGraphCompiler/include/Kite/MaterialGraphProgram.hpp)):**
   - `MaterialGraphProgram::Compile` invokes DXC explicitly for `RHIShaderFormat::DXIL` (Direct3D 12) or `RHIShaderFormat::SPIRV` (Vulkan 1.3). Legacy OpenGL / DXBC fallbacks are rejected.
   - Outputs [`CompiledMaterialGraphProgram`](../../Engine/MaterialGraphCompiler/include/Kite/MaterialGraphProgram.hpp#L15-L80) containing up to **20+ specialized bytecode blobs** (Forward `VS`/`SkinnedVS`/`PS`/`NormalPS`/`ReflectionPS`/`SSSPS`/`ReflectionSSSPS`/`ReceiverPrepPS`, Particle `Billboard`/`Ribbon`/`Mesh` `VS` + `PS`/`ReactivePS`/`NormalPS`, `BindlessFragment`/`BindlessReceiverPrepFragment`, `VisMaterialEvalCS`, and `VisWPORasterVS`/`VisWPOMeshMS`/`VisStage1ExtractWPOCS`).

### 4.2 Runtime Execution, Caching & Async Compile Queue

- **`MaterialGraphResources::Resolve` ([`MaterialGraphResources.hpp`](../../Engine/Asset/include/Kite/MaterialGraphResources.hpp)) & [`MaterialGraphResources.cpp`](../../Engine/SceneRendering/src/MaterialGraphResources.cpp):** Resolves texture dependencies strictly via project-root/VFS paths (`liveSymbols` controls partial vs full texture resolution), uploads via `ImageTextureCache`, and respects `sRGB` vs `Linear` color spaces.
- **`MaterialGraphRuntime` ([`MaterialGraphRuntime.hpp`](../../Engine/SceneRendering/include/Kite/MaterialGraphRuntime.hpp)):**
  - Holds immutable [`MaterialGraphReadyGeneration`](../../Engine/SceneRendering/include/Kite/MaterialGraphRuntime.hpp#L39-L49) snapshots tagged with `DeviceEpoch` and cached in an LRU shader map (`m_Shaders`, default capacity `16`).
  - Uses `RHIResourceLease` / `RHICompletionToken` so in-flight GPU work never references destroyed buffers or textures; failed reloads preserve the prior `m_Ready` generation cleanly.
- **`MaterialGraphCompileQueue` ([`MaterialGraphCompileQueue.hpp`](../../Engine/SceneRendering/include/Kite/MaterialGraphCompileQueue.hpp)):**
  - Background worker thread used by `MaterialGraphStudioPanel` to compile immutable document snapshots (`Enqueue`, `CancelAll`) without touching GPU resources, followed by `FinalizeGeneration` on the RHI owner thread.

---

## 5. Shading Model, Execution Routes & Register Space ABI

### 5.1 Shared Physically Based BRDF Kernel

Both `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, and `VisDeferredLighting.hlsl` invoke [`PBRCommon.hlsli`](../../Engine/Resources/Shaders/PBRCommon.hlsli) and [`SurfaceLightingCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceLightingCommon.hlsli):

- **Core Specular & Diffuse:** Trowbridge-Reitz `DistributionGGX`, `GeometrySmith` (Schlick-GGX), `FresnelSchlick` / `FresnelSchlickRoughness`, **Kulla-Conty / Filament GGX multi-scattering energy compensation**, `ComputeSpecularOcclusion`, and `ComputeMultiBounceAO`.
- **Multi-Lobe & Optical Features:**
  - **Clearcoat** (`ApplyClearcoatSplit`) and **Anisotropy** (`KiteRotateAnisotropicBasis`, `MaterialDistribution`/`MaterialGeometry`).
  - **Charlie Sheen** (Estevez & Kulla 2017 `D_Charlie` / `V_Charlie` + `9×9` `kCharlieDirectionalAlbedo` LUT for fabric energy conservation).
  - **Subsurface Scattering:** Wrapped direct diffuse + view-aligned transmission (`EvaluateDirectSubsurfaceDiffuse`) paired with screen-space `SubsurfaceScatteringPass` (`SSS.hlsl`).
  - **Refraction, Absorption & Dispersion:** Snell refracted screen-space UV projection (`ProjectSnellRefractedUV`), `EvaluateBeerLambertTransmittance`, and `EvaluateCauchyIORs`.
  - **Area Lights:** Analytic **Linearly Transformed Cosines (`LTC`)** via `u_AreaLightLTC` (`t6, space4`) for both **Rectangular** and **32-vertex Elliptical Disk** emitters (`TwoSided` supported).

### 5.2 Execution Route Matrix

| Route | Trigger / Eligibility | Passes & Shaders | Notes |
| :--- | :--- | :--- | :--- |
| **M26 Two-Stage VisBuffer** | `GeometryVisibilityMode::Auto` / `Visibility*`, `SurfaceType == "Opaque"`, `<= 8` Tier-2 (`<= 4` Tier-1) textures, no SSS, no Dual-Lobe (`Clearcoat`/`Anisotropy` + `Sheen`), no particle nodes, `BindlessTier >= 1`. | `VisibilityBufferScenePass` (`VisBufferRaster*` / `VisBufferMeshShader*`) → `VisMaterialEvaluate` (flat) & `VisMaterialGraphEvaluate` (graphs) → Extended GBuffer (`u0..u3, space2`, shading models `0..3` in `VisGBufferCommon.hlsli`) → `VisDeferredLighting`. | Supports WPO (`VisBufferRasterWPO`, `VisBufferMeshShaderWPO`) and M28 `t13..t15, space4` decals. |
| **Forward+ Shared Depth** | Skeletal meshes (`space6`), `Cutout` MaterialGraphs, `Subsurface`, Dual-Lobe (`Clearcoat`/`Anisotropy` + `Sheen`), `> 8` textures, or `CPUForward` / `BindlessTier == 0`. | `ForwardOpaquePass` (`DepthFunc::Equal` / `DepthWrite::Off` after Stage 1 prepass) running `ForwardPBR.hlsl` or `MaterialSurface.hlsl`. | Shares `SceneDepth`, `ClusterLightCulling` (`space3`), probes, DDGI, shadows, and decals with VisBuffer. |
| **Transparent & Refractive** | `SurfaceType == "Transparent"` or `"Additive"` (including `RefractionEnabled`). | `TransparentAndRefractionPass` reading `u_OpaqueSceneColor` (`t5, space2`) & `u_OpaqueSceneDepth` (`t6, space2`). | Applies Beer-Lambert absorption & Cauchy dispersion. |
| **VFX Particle Pipeline** | `ParticleEmitter` materials & `VFXGraph` outputs. | `VFXTranslucentPass` running `VFXParticleUber.hlsl` or `MaterialSurface.hlsl` (`KITE_PARTICLE_VERTEX`) with `space7` vertex-pulling. | Supports `SoftParticleFade`, `FlipbookUV`, `CameraDistanceFade`, and M32 wind. |
| **Projected Decals (M28)** | [`MaterialGraphHLSL::ValidateDecalMaterialEligibility`](../../Engine/Asset/src/MaterialGraphHLSL.cpp#L1479) + [`MaterialGraphProgram::ExtractDecalMaterialRecord`](../../Engine/MaterialGraphCompiler/include/Kite/MaterialGraphProgram.hpp#L134). | `DecalBufferPass` (`DecalTileCullCS` + `DecalProjectCS`) writing `DBuffer` (`t13..t15, space4`). | Maps static/graph decals into `GPUBindlessMaterialRecord` (`6` texture slots). |

### 5.3 Register Space Contract (`space0`–`space9`) & `RHIBindlessRegistry`

- **`space0`:** Root CBVs & static samplers (`b0` Object / VisResolve, `b1` SceneConstants, `b2` MaterialGraph Parameters / MultiLightBuffer, `b3` `RHIMaterialConstants`, `b4` CascadeReceiver, `b6` ReflectionProbes, `b7` FroxelFog, `b8` DDGI, `b9` BatchInstances / DecalReceiver / Refraction / VisBinPush, `b10`/`b9` SkinnedDrawConstants, `b11` VFXDrawConstants, `b12` `EngineWind`).
- **`space1`:** Per-material fixed-slot (`ForwardPBR` `t0..t15`) or MaterialGraph authored `Texture2D` & `SamplerState` bindings.
- **`space2`:** Shared IBL/Shadow SRVs (`Forward` / `VisDeferredLighting`), `u_OpaqueSceneColor`/`Depth`, or compute outputs (`out_GBuffer0..3`, `out_Receiver*`, `out_HDRColor`, `out_ReflectionEnvironment`/`Response`).
- **`space3`:** Clustered Forward+ light buffers (`ClusterLightHeader` / `ClusteredLightRecord` / grid cells, `b0, space3` in `MaterialSurface.hlsl`).
- **`space4`:** Reflection Probe cubes (`t2..t5`), LTC Area Light LUT (`t6`), DDGI Atlases (`t7..t8`), Octahedral probes (`t9..t12`), M28 DBuffer (`t13..t15`).
- **`space5`:** Froxel Volumetric Fog `Texture3D` (`t0..t1`).
- **`space6`:** Skeletal bone matrix palette (`StructuredBuffer<float4> g_SkinBonePalette : register(t0, space6)`).
- **`space7`:** VFX Vertex-Pulling buffers (`VFXVertexPullCommon.hlsli`).
- **`space8`:** Nanite Visibility Buffer, Scene Depth, `UnifiedGeometryArena`, `GPUInstanceData`, `VisDrawRecord`, `DecalCorrespondenceHash`.
- **`space9` ([`RHIBindlessRegistry`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L22-L63)):**
  - `t0, space9`: `StructuredBuffer<GPUBindlessMaterialRecord>` (`128 B` per material, default `8,192`, max `16,384`).
  - `t1, space9`: `ByteAddressBuffer` persistent `MaterialGraph` parameter heap (`1 MB` default).
  - `t16, space9`: `TextureCube` array (`64` slots).
  - `t2048, space9`: `Texture2D` unbounded table (`2,048` slots; pre-allocated fallback slots: `0 = White`, `1 = FlatNormal`, `2 = HalfRoughness`, `3 = Black`).
  - `s2600, space9`: `SamplerState` table (`0 = Aniso16x`, `1 = LinearClamp`, `2 = LinearRepeat`, `3 = PointClamp`, `4 = PointRepeat`).

---

## 6. Editor Tooling, Cooking & Packaging

- **Editor Authoring (`Engine/UI`):**
  - [`MaterialGraphStudioPanel`](../../Engine/UI/include/Kite/MaterialGraphStudioPanel.hpp) provides the node canvas (`NodeCanvasWidget`), blackboard parameter list, palette, diagnostic list, floating 3D `RenderService` preview viewport, and live background compilation (`MaterialGraphCompileQueue`).
  - [`MaterialInspectorControls`](../../Engine/UI/include/Kite/MaterialInspectorControls.hpp) renders flat `MaterialComponent` properties and texture pickers.
- **Offline Cooking & Strict VFS (`Engine/Cooker`):**
  - [`TextureCooker`](../../Engine/Cooker/include/Kite/TextureCooker.hpp): Compresses source textures (`Color_sRGB`, `NormalMap`, `Data_Linear`, `HDR`, `UI`) via `ThirdParty/bc7enc_rdo` into `KTDC` `TEX2` (`.kitetex`) payloads with generated mipmaps.
  - [`ShaderPrewarmer`](../../Engine/Cooker/include/Kite/ShaderPrewarmer.hpp): Pre-compiles both D3D12 DXIL and Vulkan SPIR-V `.kiteshader` blobs + reflections (`EnumerateCompileDescs` / `ValidatePrewarmedReflections`) for Shipping `KTPK` v2 packages, ensuring **zero runtime DXC compilation** inside `KiteRuntime.exe`.
  - [`CookGraphBuilder.cpp`](../../Engine/Cooker/src/CookGraphBuilder.cpp) & [`AssetLinter.cpp`](../../Engine/Cooker/src/AssetLinter.cpp): Validate material, texture, and decal dependencies prior to packaging.

---

## 7. Current Limitations & Planned Roadmap Evolution

| Area | Current Behavior | Owning Milestone |
| :--- | :--- | :--- |
| **`Texture2DArray` & Procedural Texture Overrides** | `RenderGraphOverride` supports only `Float`–`Float4`; `RHIShader` reflects `Texture2D`/`TextureCube`. | [**M33 (Wave 0 & 2)**](../milestones/MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md) adds `Texture2DArray` reflection, `(MaterialGen, TextureOverrideKey)` descriptor caching, and `TerrainSplatBlend`. |
| **World & Vegetation Material Nodes** | Only general + VFX + `SceneWind` nodes exist. | [**M34**](../milestones/MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/ARCHITECTURE.md) adds `WaterRibbonSurface`; [**M35**](../milestones/MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) adds `FoliageWindBend`. |
| **Built-in Node Library (~32 nodes)** | Missing `VertexColor`, `WorldNormal`, `ViewDirection`, `InstanceRandom`, `Divide`, `Smoothstep`, `TriplanarSample`, `POM`, `Noise`. | [**M36 Wave 0**](../milestones/MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) expands built-in nodes to **70+** across D3D12 & Vulkan. |
| **Material Instancing & Subgraphs** | Changing a texture requires duplicating the `.kiteasset` MaterialGraph (triggering full shader/PSO compile); no reusable subgraphs. | [**M36 Waves 1–2**](../milestones/MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) adds hierarchical `AssetKind::MaterialInstance` (zero-recompile `space9` texture/param overrides + `StaticSwitch`) and compile-time inlined `AssetKind::MaterialFunction`. |
| **`Cutout` VisBuffer & Pipeline Unification** | `Cutout` graphs route to `ForwardOpaquePass`; flat `Material` (`ForwardPBR.hlsl`) runs alongside `MaterialGraph` (`MaterialSurface.hlsl`). | [**M36 Wave 2**](../milestones/MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) enables `Cutout` in `VisMaterialGraphEvaluate` and consolidates flat `Material` onto Built-in Master Graph templates. |
| **Texture Mip Streaming & Async PSOs** | All texture mips upload synchronously on asset load. | [**M36 Wave 3**](../milestones/MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) adds `enkiTS` mip-level `.kitetex` streaming over store-only `KTPK` v2 + placeholder async PSO compilation. |
| **Hardware Ray Tracing Hit Shaders** | Deferred (`RT Off + raster fallback`). | **Deferred M16 Ray Tracing** (`RT-01`..`RT-09`, see [`ROADMAP.md`](../../ROADMAP.md)). |
