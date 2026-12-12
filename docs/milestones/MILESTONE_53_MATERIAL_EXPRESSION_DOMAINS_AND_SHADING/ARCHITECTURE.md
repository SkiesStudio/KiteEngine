# M53 · Material expression, domains and shading fidelity architecture

**Phase 82 · Proposed** · [Implementation plan](PLAN.md) · [M52 architecture](../MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/ARCHITECTURE.md) · [M51 gap review](../../reviews/M51_MATERIAL_GAP_REVIEW.md) · [Roadmap](../../../ROADMAP.md)

M52 makes the existing surface material correct, calibrated and affordable. M53 widens what an artist can express and what the renderer can shade, so that a reviewed hero set reaches the look of comparable Unreal Engine 5 content. It keeps every M52 gate and data limit. It never claims full UE5 parity. A comparison with UE5 counts only when it follows the matched-capture protocol in [M52 §4](../MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/ARCHITECTURE.md#4-appearance-and-interaction).

## 1. Baseline and dependencies

### Observed baseline at `dcbb32a9`

| Area | Current state | Source |
|---|---|---|
| Graph document | `ShadingModel`, `SurfaceType`, `CullMode` and `DepthWrite` only. No domain or usage fields. | [MaterialGraph.hpp](../../../Engine/Asset/include/Kite/MaterialGraph.hpp#L130-L142) |
| Value types | `Float`–`Float4` and `MaterialAttributes`. No texture object, sampler or boolean values. | [MaterialGraph.hpp](../../../Engine/Asset/include/Kite/MaterialGraph.hpp#L16) |
| Texture budget | Eight bindless textures per graph on both tiers. `Texture2DArray` exists only through terrain nodes. | [MaterialGraphHLSL.hpp](../../../Engine/Asset/include/Kite/MaterialGraphHLSL.hpp#L11-L12) |
| Shading models | `DefaultLit`, `TwoSidedFoliage`, `Subsurface`, `ClearCoat`, `Cloth`, `Unlit`. | [Types.hpp](../../../Engine/Core/include/Kite/Types.hpp#L117-L124) |
| Blend modes | `Opaque`, `Cutout`, `Transparent`, `Additive`. | [Types.hpp](../../../Engine/Core/include/Kite/Types.hpp#L20) |
| GBuffer meta | `GBuffer2.w` in `RGBA16_FLOAT`. Bits 0–2 hold six model IDs, bits 3–5 hold flags. IDs 6 and 7 are free. | [VisGBufferCommon.hlsli](../../../Engine/Resources/Shaders/VisGBufferCommon.hlsli#L6-L11), [VisibilityBufferData.hpp](../../../Engine/Renderer/include/Kite/VisibilityBufferData.hpp#L12-L15) |
| Decals | Graphs are reduced to a fixed record of constants and six texture paths. Arbitrary graph logic cannot run inside a decal. | [MaterialGraphProgram.hpp](../../../Engine/MaterialGraphCompiler/include/Kite/MaterialGraphProgram.hpp#L96-L107) |
| Subsurface | A screen-space separable filter without a profile asset. | [SSS.hlsl](../../../Engine/Resources/Shaders/SSS.hlsl#L86) |
| Specular | Split-sum DFG lookup and specular occlusion exist. No multiscatter energy compensation. | [SurfaceLightingCommon.hlsli](../../../Engine/Resources/Shaders/SurfaceLightingCommon.hlsli#L1087) |
| Precedents to reuse | Parallel instance SSBO (`GPUInstanceCullMeta`), light cookies through a profile resolver, RGBA16F curve atlas (`VCRV`), `RenderQualityPreset`. | [GPUInstanceCommon.hlsli](../../../Engine/Resources/Shaders/GPUInstanceCommon.hlsli#L37), [ClusteredLightData.hpp](../../../Engine/Renderer/include/Kite/ClusteredLightData.hpp#L384) |

A static search found no post-process material, light function, UI or volume domain, custom HLSL node, scene-texture node, quality switch, custom depth buffer, local fog volume, Hair, Eye, Thin Translucent or Single Layer Water model, shader-complexity view, or node search and clipboard support in Material Studio. S01 confirms each item at runtime before work starts.

### Dependencies on M52

| M53 scope | Requires | Reason |
|---|---|---|
| S01–S03 contracts and baselines | Nothing beyond the current mainline | Documents, schema tests and measurements only |
| S04–S09 compiler work | M52 R17 merged, or explicit coordination on shared files | Both change graph lowering. S06 may move into M52 if R17 layer stacks need more than eight textures. Record the decision. |
| Any visual acceptance | M52 R10 calibration and R12 gallery tooling | A beauty claim on an uncalibrated rig cannot be reviewed |
| Every timing gate | M52 R02 instrumentation and §2 protocol | One measurement method across milestones |
| S26 shader complexity | M52 R19 compiler reflection | Cost must come from reflection, never from estimates |

Passing M53 cannot clear an M52 or M50 release blocker.

## 2. Ownership and boundaries

| Owner | Responsibility | Constraint |
|---|---|---|
| Engine/Core and Engine/Asset | Schema v2, value types, node registry, new asset kinds, lowering | v1 documents load and save byte for byte when no new field is used. No implicit asset rewrite. |
| Engine/MaterialGraphCompiler | Domain entry points, permutation enumeration, layout validation | Keep the 128 B base record, 32 B relief record, 256 B constants, 256 B instance data and the 64-DWORD root limit |
| Engine/Scene and SceneData | New components, extraction of volumes, custom data and custom depth flags | M25 reflected codecs. No UI state in extraction. |
| Engine/SceneRendering and shaders | Shading models, post-process and decal passes, light function atlas, froxel injection | New passes are `IRenderFeature` or `RenderGraph` passes using `RenderFrameBlackboard`. One shared BRDF source for forward, deferred and ray-query hits. |
| Engine/Renderer (`CanvasRenderer`) | UI domain batching | No dependency from Engine/UI2D on SceneRendering |
| Engine/Cooker | Usage-driven permutations, lint `M013`–`M020`, `ShaderPrewarmer::AuditM53MaterialShaders` | Shipping uses cooked bytecode only. No runtime compilation of custom code. |
| Editor and Editor/UI | Studio UX, view modes, analyzer, volume and profile editors | Preview overrides never mutate assets |
| Plugins | Unchanged consumers | Terrain, Foliage, Water and Spline materials keep working through the SDK with no plugin edits required |

```mermaid
flowchart LR
  D[Schema v2 document] --> V[Validate domain, blend, usage]
  V --> L[Lower nodes and custom code]
  L --> P[Enumerate permutations by domain, usage, quality]
  P --> C[DXC to DXIL and SPIR-V]
  C --> S[Surface: forward, VisBuffer, RT hit]
  C --> DE[Deferred decal]
  C --> PP[Post process]
  C --> LF[Light function atlas]
  C --> UI[Canvas UI]
  C --> VO[Froxel volume]
  S --> G[GBuffer meta v2 and shading models]
```

## 3. Document schema v2 · S02

| Field | Values | Legacy mapping |
|---|---|---|
| `Domain` | `Surface`, `DeferredDecal`, `PostProcess`, `LightFunction`, `UI`, `Volume` | Absent means `Surface` |
| `BlendMode` | `Opaque`, `Masked`, `Translucent`, `Additive`, `Modulate`, `AlphaComposite`, `AlphaHoldout` | Derived from `SurfaceType`: Cutout → Masked, Transparent → Translucent |
| `ShadingModel` | Existing six plus `SubsurfaceProfile`, `Eye`, `Hair`, `ThinTranslucent`, `SingleLayerWater`, `FromExpression` | Unchanged string values |
| `Usage` | `StaticMesh`, `SkeletalMesh`, `Nanite`, `Particles`, `Terrain`, `InstancedFoliage`, `SplineMesh`, `Decal` | Absent means the set inferred from existing references at load. The editor records it on first save. |
| `TranslucencyLighting` | `SurfaceForward`, `VolumetricNonDirectional` | `SurfaceForward` |
| `SortPriority`, `RenderAfterDOF` | int16, bool | 0, false |
| `PostProcess` | `Location` (`BeforeTranslucency`, `BeforeBloom`, `ReplacingTonemapper`, `AfterTonemapping`), `Priority` | Domain-specific block |
| `Decal` | Output mask (`Color`, `Normal`, `RoughnessMetallicSpecular`, `Emissive`), `SortPriority` | Domain-specific block |

Rules:
- The serializer writes `SchemaVersion = 1` and omits new keys when every new field holds its default. Existing assets stay unchanged in Git after open and save.
- Each domain declares legal outputs and legal input nodes. Validation rejects a mismatch with `MG_DOMAIN_*` before lowering, for example `SceneTexture` in a Surface graph or `WorldPositionOffset` in a post-process graph.
- Instances inherit the domain from their parent and cannot change it.

## 4. Expression coverage · S04–S09

### Object types and sampling

- Add `Texture2D`, `Texture2DArray`, `TextureCube` and `Texture3D` object value types. Object values exist only at compile time. After function inlining every object pin must resolve to one texture parameter or asset. `Branch`, `Lerp` and arithmetic reject object inputs.
- `TextureObjectParameter` nodes are overridable in instances, exactly like `TextureParameter2D`. Material functions accept texture objects as inputs.
- Sampling nodes: `SampleTextureCube`, `SampleTexture2DArray` with a slice input, `SampleTexture3D`, `SampleTextureGrad`. Each sampling node has a `SamplerSource`: `FromAsset`, `Wrap`, `Clamp`, `Mirror`, or `SharedWrap` and `SharedClamp` to save sampler slots.
- Budget: raise the per-graph bindless limit from 8 to 16 by storing texture indices in the existing parameter heap. Root DWORDs stay unchanged. Fixed-slot forward pipelines either fit within their measured root budget or reject the graph with `M016`. Report the count per route in Studio.

### Custom HLSL node

| Contract | Rule |
|---|---|
| Shape | Typed inputs, a typed primary output and up to four extra outputs. The compiler wraps the body in a generated function named from a content hash. |
| Rejected tokens | `register`, `cbuffer`, `tbuffer`, resource declarations, `RW*`, `groupshared`, `numthreads`, `#pragma`, `#include` outside the property allowlist |
| Includes | Only `engine://Shaders/MaterialCustom/*.hlsli` |
| Textures | Only through texture object input pins. Sample with `KITE_SAMPLE(tex, uv)` or `KITE_SAMPLE_LEVEL`. The macro becomes `Sample` in pixel stages and `SampleGrad` with reconstructed gradients in the compute VisBuffer route. A raw `.Sample(` makes the graph forward-only and reports why. |
| Diagnostics | `#line` mapping returns DXC errors to the node and line in Studio |
| Keys | Code text and allowlisted include hashes enter `CompilerKey` |
| Shipping | Cook-time only. Lint `M014` fails cooking on a rejected construct. |

### Switches, derivatives and per-instance data

- `QualitySwitch` maps `Default`, `Low`, `Medium`, `High` and `Ultra` to `RenderQualityPreset`. `Custom` uses a project material-quality setting. `ShadingPathSwitch` selects `Forward`, `Visibility`, `Decal` or `Preview`. Both are static and enter the permutation key.
- `DDX` and `DDY` are native in pixel stages. In the compute VisBuffer route the compiler evaluates the subgraph at the reconstructed attributes of the neighboring pixel in x or y and takes the difference. S08 measures the cost and states it in Studio.
- `CustomizedUV0`–`3`: vertex-legal subgraphs (no implicit-gradient sampling). Forward evaluates them in the vertex shader. The VisBuffer route evaluates them at the three triangle vertices and interpolates with the existing barycentrics.
- `PerInstanceCustomData`: eight floats per instance in a parallel SSBO in `space8`, indexed like `GPUInstanceCullMeta`. Authored through a reflected `MaterialCustomDataComponent`. `GPUInstanceData` stays 256 B.

## 5. Shading models · S10–S15

### GBuffer meta v2

```text
GBuffer2.w (fp16, exact integers up to 2048)
bits 0–2  model ID low   (unchanged)
bits 3–5  flags          (unchanged)
bits 6–7  model ID high  (new)  → 5-bit model ID, 32 values
```

Values below 64 decode exactly as today, so legacy pixels are unchanged. New IDs: 6 `SubsurfaceProfile`, 7 `Eye`, 8 `Hair`. `ThinTranslucent` and `SingleLayerWater` render in forward passes and never write the GBuffer. `GBuffer3` remains the per-model payload:

| Model | GBuffer3 payload |
|---|---|
| SubsurfaceProfile | Profile index, opacity, dual-specular blend, curvature |
| Eye | Iris normal (oct, 2 channels), iris mask, iris distance |
| Hair | Tangent angle (existing aniso encoding), scatter, backlit, specular |

`VisDeferredTileClassify` routes the new IDs to a separate character queue. Tiles with only `SimpleStandardPBR` keep their current path, guarded by the 2% budget in §9.

### Shared BRDF source

All models live in one `ShadingModels.hlsli` consumed by `ForwardPBR`, `MaterialSurface`, `VisDeferredLighting` and `RayTracingCommon`. Ray-query hits may use documented simplifications, for example anisotropic GGX for hair in reflections. Each simplification is listed in the model's test.

| Model | Method | Asset or master |
|---|---|---|
| Energy compensation (S11) | Multiscatter GGX compensation from the existing split-sum DFG lookup for DefaultLit, ClearCoat and Subsurface | Quality preset toggle |
| `FromExpression` (S11) | Per-pixel model chosen from a declared static set of at most four models | Any graph |
| SubsurfaceProfile (S12) | Burley normalized diffusion in `SubsurfaceScatteringPass`, dual-lobe skin specular, thickness-based transmission | `AssetKind::SubsurfaceProfile`, profile atlas up to 64 entries, `M_Skin` |
| Eye (S13) | Separate iris normal for diffuse, cornea refraction and iris parallax, limbus darkening, caustic approximation | `M_Eye`, `MF_EyeRefraction` |
| Hair (S14) | Marschner R, TT and TRT lobes with a dual-scattering approximation for hair cards. Strands are out of scope. | `M_Hair` |
| SingleLayerWater (S15) | Absorption, scattering, phase function and refraction against scene color and depth in a pass after opaque. Optics shared with `WaterSurface.hlsl`. | `M_SingleLayerWater` |

## 6. Translucency · S16–S18

- Blend modes add `Modulate` (multiply, no lighting), `AlphaComposite` (premultiplied) and `AlphaHoldout`. Sort by `SortPriority`, then distance. Two-sided translucency renders back faces first.
- `VolumetricNonDirectional` lighting samples ambient SH and froxel light at the pixel, intended for particles. `SurfaceForward` keeps clustered lights and VSM.
- `RenderAfterDOF` draws in a separate translucency target composited after depth of field.
- `ThinTranslucent` shades a top specular surface and a colored transmittance in a single premultiplied pass in `TransparentAndRefractionPass`. Master `M_ThinGlass`.

## 7. Material domains · S19–S24

| Domain | Execution | Inputs and outputs | Fallback |
|---|---|---|---|
| Custom depth and stencil (S19) | Depth-only pass for primitives with `RenderCustomDepth` and a stencil value, reusing depth-only pipelines. Nanite meshes rasterize through the indexed LOD path into the separate target. | `SceneTexture:CustomDepth`, `CustomStencil` | Absent target reads far depth and stencil 0, with a warning |
| Post process (S20) | Full-screen pass per location in the `PostProcessPass` chain. Locations before TAA run at `InternalRenderExtent`, later ones at `OutputDisplayExtent`. | `SceneTexture` (`PostProcessInput0`, `SceneColor`, `SceneDepth`, `WorldNormal`, `BaseColor`, `Roughness`, `Metallic`, `ShadingModel`, `Velocity`, `CustomDepth`, `CustomStencil`). Output `EmissiveColor` and `Opacity`. | A GBuffer input is unavailable on the forward route. Validation fails or substitutes a constant, as declared by the graph. |
| Post-process volume (S20) | `PostProcessVolumeComponent`: unbound, box or sphere, blend radius, priority, weight, up to 8 blendables per location | Each blendable lerps between input and output by weight, in priority order | Weight 0 skips the pass |
| Deferred decal (S21) | Full graph compiled to a decal fragment entry in `DecalBufferPass` writing the existing DBuffer targets. Emissive is added to HDR after lighting. | Surface outputs restricted by the decal output mask | Graphs matching the current fixed record keep the extracted fast path |
| Light function (S22) | Material rendered into a slot of a dynamic light-function atlas, once for static graphs or per frame for time-varying graphs. Spot uses projective UVs, directional uses tiled world-plane UVs, point uses an octahedral slot. Sampled through the existing cookie path. | `LightVector`, world position, time. Output RGB attenuation. | At most 8 animated functions per frame. Others update round-robin. |
| UI (S23) | `CanvasRenderer` batches by material. Unlit, premultiplied. | UV, vertex color, time, parameters, textures. Output `FinalColor` and `Opacity`. | Missing material draws the default sprite path |
| Volume (S24) | `LocalFogVolumeComponent` (box or sphere). Graph evaluated per froxel in `FroxelFogPass` compute. | World position, time, `Texture3D`. Output albedo, extinction, emissive. | At most 4 volumes per froxel tile. Excess volumes are skipped and counted. |

## 8. Usage, permutations and tooling · S25–S27

- **Usage flags.** The editor sets a flag when a material is first assigned to a new primitive kind and marks the asset dirty. The cooker builds only flagged permutations. At runtime a missing flag draws the default material and logs once. Lint `M013`.
- **Permutation ledger.** `EnumerateCompileDescs` counts compile descriptors per material by domain, usage, quality and static switches. S03 records the baseline. CI fails a hero material or the project total above its frozen budget (`M019`).
- **View modes.** `MaterialDebugViewMode`: `Lit`, `BaseColor`, `LightingOnly`, `DetailLighting`, `WorldNormal`, `Roughness`, `Metallic`, `Specular`, `AO`, `ShadingModel`, `MaterialID`, `ShaderComplexity`, `QuadOverdraw` (forward only), `CustomDepth`, `CustomStencil`. Shader complexity uses M52 R19 reflection and labels the source per backend. An unavailable count shows as unavailable, never as zero.
- **Studio.** Searchable node palette by category and keyword, copy and paste of subgraphs as serialized text, find-in-graph, parameter groups with sort priority, pin hover value preview, and a Material Analyzer listing where-used, duplicate or unused parameters, unused textures, usage flags and permutation count.

Lint codes: `M013` missing usage, `M014` custom code violation, `M015` domain or output mismatch, `M016` texture budget, `M017` invalid subsurface profile, `M018` scene texture unavailable at location, `M019` permutation budget, `M020` light function, UI or volume misuse.

## 9. Performance budgets

Measure with the [M52 protocol](../MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/ARCHITECTURE.md#2-reproducible-measurement): RTX 3070 reference, Release, 1920×1080, D3D12 and Vulkan, three runs of 1,000 frames after warm-up, worst p95. S03 freezes these targets after the baseline. A later change needs a revision and a comparison with the original value.

| Workload | Target |
|---|---|
| Legacy scene with only existing models | GPU p95 within 2% of the pre-M53 baseline, and identical GBuffer contents |
| SubsurfaceProfile, 30% screen coverage | ≤ 0.8 ms for the scattering pass |
| Hair cards, hero head at 50% screen | ≤ 1.5 ms extra shading over DefaultLit |
| Eye | ≤ 0.1 ms extra over DefaultLit at hero framing |
| Single Layer Water, full screen | ≤ 0.7 ms |
| Thin Translucent | Within 10% of an equivalent `Translucent` material |
| Post-process material, 5-node graph | ≤ 0.15 ms per active location |
| Custom depth, 50 primitives | ≤ 0.3 ms |
| 100 graph decals | ≤ 0.5 ms, and ≤ 1.2× the fast path for equivalent content |
| Animated light function, 512² slot | ≤ 0.1 ms each |
| 200 UI elements with 4 materials | ≤ 0.2 ms |
| 4 local fog volumes | ≤ 0.3 ms |
| Custom node and DDX/DDY in VisBuffer compute | Cost reported per graph. No regression for graphs that do not use them. |

## 10. Appearance acceptance

| Gate | Measurement | Failure condition |
|---|---|---|
| White furnace | Each model under uniform white environment, albedo 1, roughness sweep 0–1 | Energy above 1.0, or below 0.97 for DefaultLit and ClearCoat with compensation on |
| Subsurface radius | Step-lit slab with a known profile | Measured bleed distance off the authored radius by more than 10% |
| Hair lobes | Shader output against a CPU reference of the same Marschner formulation | Lobe peak angle error above 1°, or energy error above 5% |
| Legacy parity | Existing scenes before and after M53 | Any GBuffer difference for models 0–5, or PSNR below 60 dB in final color |
| Cross-backend | Same route, flags and mask | PSNR below 45 dB or SSIM below 0.99, as in M52 |
| Hero review | Each hero asset in Studio, Scene and the relevant domain, both backends, M52 calibrated rig | Failed artist review, or a missing capture |
| UE5 comparison | Optional per hero asset. Matched setup per M52 §4. | Report as unavailable when the setup cannot be reproduced. Never substitute a storefront image. |

Hero set: skin head, eye, hair cards, car paint with flakes from a custom node, thin glass bottle, wet asphalt with graph decals, layered rock and moss using 16 textures, single-layer-water pool, velvet cloth, and a scene combining a stencil outline post-process with a projected window light function. Licensed sources stay outside version control, as in M52.

## 11. Compatibility and rollback

- Every feature is opt-in per material, component or project setting. Disabling it restores the previous path.
- v1 assets, readers and the decal fast path remain. New asset kinds and components are additive.
- GBuffer meta v2 decodes legacy values identically, so a rollback of shading models leaves stored data valid.
- Plugins keep compiling without source changes. A failing plugin material blocks release.
- A broken legacy scene, a shared ABI change, a lost override, a missed budget without explanation, or missing mandatory evidence blocks release.
