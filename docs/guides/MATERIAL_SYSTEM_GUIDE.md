# KiteEngine Material System Architecture & Usage Guide

> **Status:** Active Baseline (Through **M47/M49**, plus M51 Proposed Roadmap [`MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN`](../milestones/MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/PLAN.md))
> **Scope:** Unified practical guide for Humans & AI covering `BaseMaterial3D`, `MaterialInstance`, `MaterialGraph`, surface depth (`POM` / `Displacement` / Nanite Tessellation), PBR import rules, and Terrain layer material alignment.
> **Related Docs:** [`MATERIAL_SYSTEM.md`](../architecture/MATERIAL_SYSTEM.md) (deep rendering architecture) · [`MATERIAL_IMPORT_GUIDE.md`](MATERIAL_IMPORT_GUIDE.md) (CLI import options).

---

## 1. AI Fast Path (Non-Negotiable Invariants)

Read this section before scanning C++ headers or HLSL files:

1. **Both Meshes (`Plane`, `Sphere`, Static Meshes) and `Terrain` render 100% on GPU (`Direct3D 12` / `Vulkan 1.3`).** `Terrain` in `MeshLODOrNanite` mode uploads chunk grids via `ProceduralGeometryService` into the exact same GPU `Forward+` and Nanite `VisibilityBuffer` pipelines as `Plane` and `Sphere` — neither uses CPU rasterization.
2. **Import external PBR texture packs via `KiteCooker import-material`, not `import-model` or hand-written files.** See [`MATERIAL_IMPORT_GUIDE.md`](MATERIAL_IMPORT_GUIDE.md). Use `--max-res 2048` on 4K packs to prevent Development lint warnings.
3. **Know what is LIVE today vs. PROPOSED in Milestone 51 (do NOT invent unimplemented `.kiteasset` keys):**
   - **Live today (`Material.hpp` / `.kiteasset` flat `BaseMaterial3D`):** Supports 11 texture maps (`albedoMap`, `normalMap`, `roughnessMap`, `metallicMap`, `occlusionMap`, `ormMap`, `emissiveMap`, `clearcoatMap`, `anisotropyFlowMap`, `detailNormalMap`, `detailMaskMap`) and scalars (`albedoColor`, `roughness`, `metallic`, `normalStrength`, `detailNormalStrength`, `uvTiling`, etc.). Flat `BaseMaterial3D` currently has **no** standalone `heightMap` or `displacementMagnitude` fields.
   - **Live today in Material Graphs (`MaterialGraph` / `MaterialGraphStudioPanel`):** Has both **`ParallaxOcclusionMapping`** (node outputting parallaxed `uv` and `parallaxDepth`) and **`PBRMasterOutput::Displacement` + `DisplacementMagnitude` + `DisplacementCenter`** driving Nanite GPU tessellation ([`VisBufferTessellateDice.hlsl`](../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl)).
   - **Live today on Terrain (`TerrainSplatBlend`):** Uses built-in [`M_TerrainSplat`](../../Engine/Asset/src/BuiltinMasterMaterials.cpp#L161-L194) with 3-tap simplex stochastic anti-tiling, `Anisotropic16x` sampling, grazing-angle normal clamping ([`SurfaceNormalCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceNormalCommon.hlsli)), grazing normal attenuation, and close-range POM (`camDist < 22 m`) sampling `ORM.a` (`[0..250]` packed height, falling back to `ORM.r` AO when un-packed `A == 255`).
   - **Proposed in M51 (NOT implemented yet):** `BaseMaterial3D::HeightMap` / `ReliefMode` / `DisplacementMagnitude`, POM directional self-shadowing across `ForwardPBR`/`VisMaterialEvaluate`, generalized Terrain Nanite Tessellation, and automatic live `TerrainLayerInfo::MaterialPath` synchronization.
4. **Multiplier invariant on PBR textures:** `ForwardPBR.hlsl` multiplies `roughness * roughnessMap` (or `ORM.g`) and `metallic * ORM.b`. Set scalar `roughness: 1` when `RoughnessMap`/`PackedORM` is bound; set `metallic: 1` for `PackedORM` (`ORM.b == 0` keeps dielectrics non-metallic).
5. **Grazing normal rule in shaders:** Never negate perturbed surface normals unconditionally (`if (dot(N, V) < 0) N = -N;`) on opaque terrain/meshes—that flips upward normal-map bumps underground into pitch-black pixels. Use `KiteClampShadingNormalToView(N, V, rawGeomN)` from [`SurfaceNormalCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceNormalCommon.hlsli).
6. **File boundaries:** `GPUBindlessMaterialRecord` is byte-locked at `128 B` (`space9`); `GPUInstanceData` is byte-locked at `256 B`; graphics/compute Root Signatures stay `<= 64` DWORDs; `.cpp` files stay `<= 1,000` lines.

---

## 2. Blender & Unreal Engine 5 Concept Mapping

| Concept in Blender / UE5 | KiteEngine Equivalent (Live Today) | M51 Planned Upgrade (`Proposed`) |
| :--- | :--- | :--- |
| **Principled BSDF / Standard PBR Material** | `BaseMaterial3D` (`Material` `.kiteasset`, `M_StandardPBR`) | Gains `HeightMap`, `HeightScale`, `POM`, and `DisplacementMagnitude` controls directly in Inspector. |
| **Material Instance Constant (`MIC`)** | `MaterialInstance` (`.kiteasset` w/ `Parent`, `StaticSwitch`, zero-recompile `space9` overrides) | Inherits relief/height/displacement parameter overrides cleanly. |
| **Node Group / UE Material Function** | `MaterialFunction` (`MF_Triplanar`, `MF_DetailNormal`, `MF_WetnessPuddle`, `MF_WeatherSnow`, `MaterialLayerBlend`) | Same IR-inlined subgraph architecture. |
| **Shader Graph Editor** | `MaterialGraphStudioPanel` (`70+` built-in nodes, `18` `PBRMasterOutput` signatures) | Adds `Subdivided Plane` + live Tessellation toggle in Studio preview viewport. |
| **Normal / Bump Node** | `NormalMap` + optional secondary `DetailNormalMap` & `DetailMaskMap` | Same (plus optional normal-to-height Poisson generator for missing height maps). |
| **Parallax / UE BumpOffset** | `ParallaxOcclusionMapping` Material Graph node + close-range `TerrainSplatBlend` POM | Shared `SurfaceParallaxCommon.hlsli` with **Directional Self-Shadowing** across `BaseMaterial3D`, Graphs & Terrain. |
| **Adaptive Subdiv Displacement / UE5 Nanite Tessellation** | `PBRMasterOutput::Displacement` + [`VisBufferTessellateDice.hlsl`](../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl) (`EnableNaniteTessellation = true`, `~2 px` target edge, `MaxSubdiv = 4`) | Unified `GPUMaterialReliefRecord` sampling for both flat `.kiteasset` materials and multi-layer `Terrain`. |
| **UE Landscape Material Layer Blend** | `M_TerrainSplat` (`TerrainSplatBlend`) / `M44 TerrainVirtualSplatBlend` (up to 8 layers, drag-drop `.kiteasset` copies maps) | Live `TerrainLayerInfo::MaterialPath` sync (`SyncFromMaterialAsset`) so edits to `.kiteasset` update Terrain live. |

---

## 3. Authoritative Source Lookup Index

Jump straight to the relevant file instead of searching the whole codebase:

| Area | File Path | Key Symbols / Responsibility |
| :--- | :--- | :--- |
| **Flat Material Model** | [`Engine/Renderer/include/Kite/Material.hpp`](../../Engine/Renderer/include/Kite/Material.hpp) | `Material`, `TextureMode` (`SeparateMaps`, `PackedORM`), 11 texture slots, 15 presets |
| **Parameter Bounds** | [`Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp`](../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp) | `MaterialParameterBounds` clamping & validation constants |
| **Bindless GPU Table** | [`Engine/RHI/include/Kite/RHI/RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L52-L71) | `GPUBindlessMaterialRecord` (`128 B` at `t2560, space9`) & `PackBindlessMaterialMeta` |
| **Material Graph Schema** | [`Engine/Asset/include/Kite/MaterialGraph.hpp`](../../Engine/Asset/include/Kite/MaterialGraph.hpp) | `MaterialGraphDocument`, `MaterialValueType`, `StaticSwitch` |
| **Instance & Function** | [`Engine/Asset/include/Kite/MaterialInstance.hpp`](../../Engine/Asset/include/Kite/MaterialInstance.hpp) & [`MaterialFunction.hpp`](../../Engine/Asset/include/Kite/MaterialFunction.hpp) | Parent inheritance, parameter/texture overrides, reusable subgraphs |
| **Built-in Nodes & Master** | [`Engine/Asset/src/BuiltinMaterialNodes.cpp`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp) | `70+` nodes (`ParallaxOcclusionMapping` L426, `TerrainSplatBlend` L508, `PBRMasterOutput` L723) |
| **HLSL Node Lowering** | [`Engine/Asset/src/BuiltinMaterialLowerings.cpp`](../../Engine/Asset/src/BuiltinMaterialLowerings.cpp) | `ParallaxOcclusionMappingNode` (L672), `TerrainSplatBlend` w/ stochastic POM & grazing fade (L777) |
| **Master Templates** | [`Engine/Asset/src/BuiltinMasterMaterials.cpp`](../../Engine/Asset/src/BuiltinMasterMaterials.cpp) | `M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`, `M_TerrainSplat` (L161) |
| **Normal & Surface Shaders** | [`SurfaceNormalCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceNormalCommon.hlsli), [`ForwardPBR.hlsl`](../../Engine/Resources/Shaders/ForwardPBR.hlsl), [`MaterialSurface.hlsl`](../../Engine/Resources/Shaders/MaterialSurface.hlsl) | `KiteClampShadingNormalToView` + Forward+/Particle shading templates |
| **Nanite Vis & Tess Shaders** | [`VisMaterialEvaluate.hlsl`](../../Engine/Resources/Shaders/VisMaterialEvaluate.hlsl), [`VisMaterialGraphEvaluate.hlsl`](../../Engine/Resources/Shaders/VisMaterialGraphEvaluate.hlsl), [`VisBufferTessellateDice.hlsl`](../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl) | Two-stage VisBuffer resolve + SM 6.6 micropolygon GPU tessellation/displacement |
| **Material Inspector UI** | [`Editor/UI/src/MaterialInspectorControls.cpp`](../../Editor/UI/src/MaterialInspectorControls.cpp) & [`MaterialGraphStudioPanel.hpp`](../../Editor/UI/include/Kite/MaterialGraphStudioPanel.hpp) | Inspector fields (`BaseMaterial3D`) & Visual Node Studio |
| **CLI Material Importer** | [`Engine/Cooker/include/Kite/MaterialImporter.hpp`](../../Engine/Cooker/include/Kite/MaterialImporter.hpp) | `KiteCooker import-material` automation (`MaterialImportRequest`) |
| **Terrain Material Sync** | [`NativeTerrain.hpp`](../../Plugins/Terrain/Runtime/include/KiteTerrain/NativeTerrain.hpp), [`TerrainMaterialSync.cpp`](../../Plugins/Terrain/Runtime/src/TerrainMaterialSync.cpp), [`TerrainMaterialAssetImport.cpp`](../../Plugins/Terrain/Editor/src/TerrainMaterialAssetImport.cpp) | `TerrainLayerInfo`, `Texture2DArray` upload, `.kiteasset` drag-drop & ORM packing |

---

## 4. Current vs. Target Capability Matrix (`M47/M49` vs. `M51 Proposed`)

| Feature | Live Today (`M47/M49` Baseline) | Upgraded Target ([`M51 Plan`](../milestones/MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/PLAN.md)) |
| :--- | :--- | :--- |
| **Flat Material (`.kiteasset`) Relief** | Normal Map + Detail Normal + AO only (`BaseMaterial3D`) | Adds `HeightMap`, `ReliefMode`, `HeightScale`, `POMSelfShadowStrength`, `DisplacementMagnitude` |
| **Material Graph POM** | `ParallaxOcclusionMapping` node (`uv`, `parallaxDepth`) | Adds directional `shadowFactor` output & master graph integration |
| **Import `_H` / `_Displacement`** | Skipped by default unless copied manually (`--copy-all-textures`) | Auto-mapped into `heightMap` (plus `--height-from-normal` Poisson fallback) |
| **Terrain Surface Relief** | Stochastic 3-tap close-range POM reading `ORM.a` (`[0..250]`) / AO fallback | Unified `SurfaceParallaxCommon` POM + Self-Shadow + Nanite Tessellation wired in `M_TerrainSplat` |
| **Nanite GPU Tessellation** | Active for custom Material Graphs using `PBRMasterOutput::Displacement` | Active for `BaseMaterial3D`, `MaterialInstance`, and Multi-Layer Terrain |
| **Terrain ↔ Material Sync** | Drag-drop copies texture paths once (`SeparateMaps` packs `_ORM.png`) | Live `MaterialPath` reference syncs maps, scalars, relief & hot-reloads |

---

## 5. Practical Authoring & Troubleshooting Workflows

### 5.1 Choosing the Right Material Type
- **Standard Prop / Ground / Metal / Glass (`BaseMaterial3D`):** Use `KiteCooker import-material` to generate `materials/<Name>.kiteasset`. Tweak tint, roughness, metallic, UV tiling, and detail normals directly in Inspector.
- **Many Color/Texture Variations Sharing One Shader (`MaterialInstance`):** Pass `--parent <master.kiteasset>` or create a `MaterialInstance` in Content Browser to override textures/parameters with **zero shader recompilation** (`space9`).
- **Custom Procedural Shaders, Animated WPO, POM & True Displacement Today (`MaterialGraph`):** Select any `Material` `.kiteasset` -> click **Open in Material Studio Tab (Convert to Graph)**. Wire `ParallaxOcclusionMapping` for UV depth or connect a height texture to `PBRMasterOutput::Displacement` + `DisplacementMagnitude` (`0.05`–`0.20` m) + `DisplacementCenter` (`0.5`).

### 5.2 Creating Real 3D Surface Depth on Meshes Today (Blender-style)
Until M51 lands unified Inspector relief controls on `BaseMaterial3D`, follow this clean Material Studio graph workflow:
1. Import your texture set (`BaseColor`, `Normal`, `ORM`, and copy height/displacement texture manually or via `--copy-all-textures`).
2. Convert the material to a **Material Graph** in Material Studio.
3. **Option A — Parallax Depth (`POM`, fast across any mesh):**
   - Place `InputUV` -> `Multiply` (by UV Tiling) -> **`ParallaxOcclusionMapping`** (assign Height/Displacement texture, `heightScale = 0.04`, `minSteps = 6`, `maxSteps = 16`, `referencePlane = 0.5`).
   - Feed the node's `uv` output into your `SampleTexture2D` nodes (`Albedo`, `Normal`, `ORM`).
4. **Option B — Real Geometric Displacement (Nanite Tessellation, closest to Blender Adaptive Subdiv):**
   - On `PBRMasterOutput`, switch signature to include **`Displacement`**, **`DisplacementMagnitude`**, **`DisplacementCenter`**.
   - Feed `InputUV` -> `SampleTexture2DLOD` *(compute-safe LOD sample)* of the Height map -> `Displacement` (channel `.r`), set `DisplacementMagnitude` (e.g., `0.08`–`0.15` meters), and `DisplacementCenter = 0.5`.
   - Ensure `RenderQuality` / Nanite is enabled so [`VisBufferTessellateDice.hlsl`](../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl) dices close triangles automatically.

### 5.3 Authoring Clean Terrain Materials Without Common Pitfalls
1. **Why Terrain looks flat from ground level:** Even with POM shifting UVs, a flat heightfield (`Elevation = 0.0`, `Spacing = 2.0 m`) without sculpted hills or 3D `Plugins/Foliage` grass blades still has a flat horizon silhouette. Sculpt gentle undulations + paint scattered 3D foliage alongside surface materials.
2. **Matching Layer Exposure & Contrast:** Avoid mixing very bright bleached grass textures directly onto dark forest soil—Auto-Exposure calibrates around the dominant terrain surface and can blow out bright spots. Prefer balanced PBR sets (e.g., `Mossy_Ground` + `Grass_Wild`) or tune per-layer albedo/material assets consistently.
3. **Height-Driven Texture Blending (`ORM.a`):** Keep 4-channel Terrain ORM maps (`R = AO`, `G = Roughness`, `B = Metallic`, `A = Height` scaled to `[0..250]` while leaving `255` unused) so both height-contrast layer blending and close-range POM use genuine surface height rather than flat `1.0`.
4. **Splat Resolution vs. Brush Edges:** Terrain splat weights default to `32 px/chunk` over `64 m` chunks (`2 m/texel`). For crisp small-area material painting without boxy edges, raise `Splat Res` (`64` or `128 px/chunk`) in the **Terrain Grid Wizard** or use soft brush falloff.
