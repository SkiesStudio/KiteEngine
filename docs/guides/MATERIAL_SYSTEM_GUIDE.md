# KiteEngine Material System 3.0 Architecture & Usage Guide

> **Status:** Active Baseline (Through **Milestone 51 — Material System 3.0**: [`PLAN.md`](../milestones/MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/PLAN.md) · [`M51_CLOSURE_REPORT.md`](../reviews/M51_CLOSURE_REPORT.md))
> **Scope:** Unified practical guide for Humans & AI covering `BaseMaterial3D`, `MaterialInstance`, `MaterialGraph`, surface depth (`POM` + Horizon Self-Shadow / `Displacement` / Nanite Tessellation), PBR import rules (`_H` + `--height-from-normal`), and live Terrain layer material synchronization.
> **Related Docs:** [`MATERIAL_SYSTEM.md`](../architecture/MATERIAL_SYSTEM.md) (deep rendering architecture) · [`MATERIAL_IMPORT_GUIDE.md`](MATERIAL_IMPORT_GUIDE.md) (CLI import options).

---

## 1. AI Fast Path (Non-Negotiable Invariants)

Read this section before scanning C++ headers or HLSL files:

1. **Both Meshes (`Plane`, `Sphere`, Static Meshes) and `Terrain` render 100% on GPU (`Direct3D 12` / `Vulkan 1.3`).** `Terrain` in `MeshLODOrNanite` mode uploads chunk grids via `ProceduralGeometryService` into the exact same GPU `Forward+` and Nanite `VisibilityBuffer` pipelines as `Plane` and `Sphere` — neither uses CPU rasterization.
2. **Import external PBR texture packs via `KiteCooker import-material`, not `import-model` or hand-written files.** See [`MATERIAL_IMPORT_GUIDE.md`](MATERIAL_IMPORT_GUIDE.md). Use `--max-res 2048` on 4K packs to prevent Development lint warnings. `KiteCooker import-material` automatically ingests `_H`/`_Disp`/`height`/`displacement`/`bump` maps into `heightMap` (or packs into `ORM.a` `[0..250]` when requested) and supports `--height-from-normal` Poisson normal-to-height synthesis ([`HeightFromNormalSolver.hpp`](../../Engine/Cooker/include/Kite/HeightFromNormalSolver.hpp)).
3. **Authoring & Runtime Surface Relief Contracts (Live in Material System 3.0):**
   - **Flat `BaseMaterial3D` (`Material` `.kiteasset` / [`Material.hpp`](../../Engine/Renderer/include/Kite/Material.hpp)):** Supports `12` map fields (`11` `RHITextureSlot` entries including `RHITextureSlot::Height` at slot `10`, plus `ORM`) and unified relief controls: `reliefMode` (`None`, `ParallaxOcclusion`, `NaniteTessellation`, `Auto`), `heightMap` (`useHeightMap`), `packORMHeightInAlpha`, `heightScale` (`[0, 0.25]`), `parallaxMinSteps`/`MaxSteps` (`1..64`), `parallaxReferencePlane` (`[0, 1]`), `pomSelfShadowStrength` (`[0, 1]`), `displacementMagnitude` (`[0, 2.0]` m), and `displacementCenter` (`[0, 1]`).
   - **Material Graphs (`MaterialGraph` / `MaterialGraphStudioPanel`):** `ParallaxOcclusionMapping` exposes `(uv, parallaxDepth, shadowFactor)` wired through [`SurfaceParallaxCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceParallaxCommon.hlsli), and `PBRMasterOutput::Displacement` + `DisplacementMagnitude` + `DisplacementCenter` drive Nanite GPU tessellation ([`VisBufferTessellateDice.hlsl`](../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl)). Note: pixel-only `ParallaxOcclusionMapping` cannot drive tessellation `Displacement` (`MG_DISP_PIXEL_ONLY`); use `SampleTexture2DLOD` for tessellation displacement and `ParallaxOcclusionMapping` for pixel relief/AO.
   - **Unified Terrain (`TerrainSplatBlend` / `TerrainVirtualSplatBlend` / `TerrainLayerInfo`):** `M_TerrainSplat` and `TerrainHeightfieldVis.hlsl` share `SurfaceParallaxCommon.hlsli` (`POM + Self-Shadow`) + `SurfaceNormalCommon.hlsli`, evaluate close-range `ORM.a` (`[0..250]` height vs `255` sentinel) and `TerrainTessHeightAtlas`, and `TerrainLayerInfo::MaterialPath` (`SyncFromMaterialAsset`) live-syncs maps, tiling, scalars, and relief parameters from `.kiteasset` materials into `MeshLODOrNanite`, `M49` Clipmaps, and `TERR` `M51L` containers.
   - **Asset Linter Rules (`M005`–`M008`):** `AssetLinter_M51` validates relief bounds (`M005`), Terrain linked material consistency (`M006`), `Transparent`/`Additive` or out-of-range displacement (`M007`), and Shipping M51 DXIL/SPIR-V/RayQuery shader audit (`M008`).
4. **Multiplier invariant on PBR textures:** `ForwardPBR.hlsl` multiplies `roughness * roughnessMap` (or `ORM.g`) and `metallic * ORM.b`. Set scalar `roughness: 1` when `RoughnessMap`/`PackedORM` is bound; set `metallic: 1` for `PackedORM` (`ORM.b == 0` keeps dielectrics non-metallic).
5. **Grazing normal rule in shaders:** Never negate perturbed surface normals unconditionally (`if (dot(N, V) < 0) N = -N;`) on opaque terrain/meshes—that flips upward normal-map bumps underground into pitch-black pixels. Always use `KiteClampShadingNormalToView(N, V, rawGeomN)` and `KiteEvaluateGrazingNormalFade` from [`SurfaceNormalCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceNormalCommon.hlsli).
6. **Byte-Locked Structs & Governance Ceilings:** `GPUBindlessMaterialRecord` is byte-locked at `128 B` (`t0, space9`), `GPUMaterialReliefRecord` is `32 B` (`t2, space9`), `GPUInstanceData` is byte-locked at `256 B`; graphics/compute Root Signatures stay `<= 64` DWORDs; `.cpp` files stay `<= 1,000` lines.

---

## 2. Blender & Unreal Engine 5 Concept Mapping

| Concept in Blender / UE5 | KiteEngine Material System 3.0 Implementation |
| :--- | :--- |
| **Principled BSDF / Standard PBR Material** | `BaseMaterial3D` (`Material` `.kiteasset`, `M_StandardPBR`) with Inspector **Height, POM & Displacement** foldout + one-click *Generate Height from Normal*. |
| **Material Instance Constant (`MIC`)** | `MaterialInstance` (`.kiteasset` w/ `Parent`, `StaticSwitch`, zero-recompile `space9` overrides) including grouped **Surface Relief & Displacement** overrides. |
| **Node Group / UE Material Function** | `MaterialFunction` (`MF_Triplanar`, `MF_DetailNormal`, `MF_WetnessPuddle`, `MF_WeatherSnow`, `MaterialLayerBlend`) IR-inlined with zero runtime call cost. |
| **Shader Graph Editor** | `MaterialGraphStudioPanel` (`70+` built-in nodes, `18` `PBRMasterOutput` signatures) + `Subdivided Plane` (`32×32`) & live `Tess` viewport toggle. |
| **Normal / Bump Node** | `NormalMap` + optional secondary `DetailNormalMap` & `DetailMaskMap` + Poisson `--height-from-normal` synthesis (`AO`-polarity checked). |
| **Parallax / UE BumpOffset** | Unified [`SurfaceParallaxCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceParallaxCommon.hlsli) (`POM` + directional horizon self-shadow + `shadowFactor` output) across `ForwardPBR`, `MaterialSurface`, `VisMaterialEvaluate`, `VisMaterialGraphEvaluate`, and `TerrainHeightfieldVis`. |
| **Adaptive Subdiv Displacement / UE5 Nanite Tessellation** | Generalized [`VisBufferTessellateDice.hlsl`](../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl) reading `GPUMaterialReliefRecord` (`HeightMap` / `ORM.a`) for `BaseMaterial3D`, `MaterialGraph` `Displacement`, and multi-layer `Terrain` with smooth distance fade. |
| **UE Landscape Material Layer Blend** | `M_TerrainSplat` / `TerrainVirtualSplatBlend` (`8` layers) with live `TerrainLayerInfo::MaterialPath` synchronization (`SyncFromMaterialAsset`, *Open Material Asset*, *Sync Now*, *Override Locally*). |

---

## 3. Authoritative Source Lookup Index

Jump straight to the relevant file instead of searching the whole codebase:

| Area | File Path | Key Symbols / Responsibility |
| :--- | :--- | :--- |
| **Flat Material Model** | [`Engine/Renderer/include/Kite/Material.hpp`](../../Engine/Renderer/include/Kite/Material.hpp) | `Material`, `MaterialReliefMode`, `HeightPath`, relief/displacement scalars, `15` presets |
| **Parameter Bounds & Relief Struct** | [`Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp`](../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp) & [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L53-L71) | `MaterialParameterBounds`, `GPUBindlessMaterialRecord` (`128 B`), `GPUMaterialReliefRecord` (`32 B`), `PackMaterialReliefMeta` |
| **Material Graph Schema & Instance** | [`MaterialGraph.hpp`](../../Engine/Asset/include/Kite/MaterialGraph.hpp), [`MaterialInstance.hpp`](../../Engine/Asset/include/Kite/MaterialInstance.hpp), [`MaterialFunction.hpp`](../../Engine/Asset/include/Kite/MaterialFunction.hpp) | `MaterialGraphDocument`, `StaticSwitch`, parent inheritance, reusable subgraphs |
| **Built-in Nodes & Master Graphs** | [`BuiltinMaterialNodes.cpp`](../../Engine/Asset/src/BuiltinMaterialNodes.cpp) & [`BuiltinMasterMaterials.cpp`](../../Engine/Asset/src/BuiltinMasterMaterials.cpp) | `ParallaxOcclusionMapping` (`shadowFactor`), `TerrainSplatBlend`, `PBRMasterOutput` (`18` sigs), `M_TerrainSplat` |
| **Parallax, Normal & Tessellation Shaders** | [`SurfaceParallaxCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceParallaxCommon.hlsli), [`SurfaceNormalCommon.hlsli`](../../Engine/Resources/Shaders/SurfaceNormalCommon.hlsli), [`VisBufferTessellateDice.hlsl`](../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl) | `KiteEvaluateParallaxOcclusion`, `KiteEvaluateParallaxSelfShadow`, `KiteClampShadingNormalToView`, Nanite displacement dicing |
| **Forward, VisBuffer & Clipmap Shaders** | [`ForwardPBR.hlsl`](../../Engine/Resources/Shaders/ForwardPBR.hlsl), [`VisMaterialEvaluate.hlsl`](../../Engine/Resources/Shaders/VisMaterialEvaluate.hlsl), [`VisMaterialGraphEvaluate.hlsl`](../../Engine/Resources/Shaders/VisMaterialGraphEvaluate.hlsl), [`TerrainHeightfieldVis.hlsl`](../../Engine/Resources/Shaders/TerrainHeightfieldVis.hlsl), [`RayTracingCommon.hlsli`](../../Engine/Resources/Shaders/RayTracingCommon.hlsli) | Unified PBR, relief, directional POM self-shadow, and inline `RayQuery` evaluation |
| **Editor UI & Studio Preview** | [`MaterialInspectorControls.cpp`](../../Editor/UI/src/MaterialInspectorControls.cpp), [`MaterialInstanceEditorPanel.cpp`](../../Editor/UI/src/MaterialInstanceEditorPanel.cpp), [`MaterialGraphStudioPanel_Viewport.cpp`](../../Editor/UI/src/MaterialGraphStudioPanel_Viewport.cpp) | **Height, POM & Displacement** UI, *Generate Height from Normal*, `SubdividedPlane`, `Tess` preview toggle |
| **CLI Material Importer & Height Synth** | [`MaterialImporter.hpp`](../../Engine/Cooker/include/Kite/MaterialImporter.hpp) & [`HeightFromNormalSolver.hpp`](../../Engine/Cooker/include/Kite/HeightFromNormalSolver.hpp) | `KiteCooker import-material` `_H`/`_Disp` auto-ingest & periodic multigrid Poisson `--height-from-normal` |
| **Cooker Audit & Lint (`M005`–`M008`)** | [`ShaderPrewarmer_M51.cpp`](../../Engine/Cooker/src/ShaderPrewarmer_M51.cpp), [`AssetLinter_M51.cpp`](../../Engine/Cooker/src/AssetLinter_M51.cpp), [`TerrainCooker.cpp`](../../Engine/Cooker/src/TerrainCooker.cpp) | `AuditM51MaterialShaders`, `M005`–`M008`, `M51L` `TERR` section, transitive `CookGraphBuilder` edges |
| **Terrain Linked Material Sync** | [`NativeTerrain.hpp`](../../Plugins/Terrain/Runtime/include/KiteTerrain/NativeTerrain.hpp), [`TerrainMaterialAssetSync.cpp`](../../Plugins/Terrain/Runtime/src/TerrainMaterialAssetSync.cpp), [`TerrainMaterialEditorPanel.cpp`](../../Plugins/Terrain/Editor/src/TerrainMaterialEditorPanel.cpp) | `MaterialPath`, `SyncFromMaterialAsset`, `.kiteasset` hot-reload detection, *Open Material Asset* / *Sync Now* / *Override Locally* |

---

## 4. Practical Authoring & Troubleshooting Workflows

### 4.1 Choosing the Right Material Type & Relief Mode
- **Standard Prop / Ground / Architecture (`BaseMaterial3D`):** Import with `KiteCooker import-material`. Expand **Height, POM & Displacement** in the Material Inspector:
  - Choose `ParallaxOcclusion` for fast parallax depth + horizon self-shadowing (`HeightScale` `0.02`–`0.06`).
  - Choose `NaniteTessellation` or `Auto` with `DisplacementMagnitude` (`0.05`–`0.25` m) + `DisplacementCenter` (`0.5`) for true displaced micro-silhouettes on eligible opaque Nanite meshes (`Subdivided Plane` / subdivided assets).
  - If your texture pack omitted a height map, click **Generate Height from Normal** in Inspector (or pass `--height-from-normal` in CLI) to synthesize a seamless tileable `*_H.png`.
- **Many Variations Sharing One Shader (`MaterialInstance`):** Pass `--parent <master.kiteasset>` or author a `MaterialInstance` to override scalar/relief/texture slots with **zero shader recompilation** (`space9`).
- **Custom Procedural Shaders (`MaterialGraph`):** Select any `.kiteasset` -> click **Open in Material Studio Tab (Convert to Graph)**. Use `PreviewMeshType::SubdividedPlane` (`32×32`) and enable **Tess** in the Studio viewport toolbar to inspect geometric displacement live.

### 4.2 Authoring Clean Terrain Materials Without Common Pitfalls
1. **Use Linked `.kiteasset` Materials Instead of Raw Copy-Paste:** Assign a `.kiteasset` material directly onto a Terrain layer in the **Terrain Material Editor** (`Linked: <name>.kiteasset`). Keep `SyncFromMaterialAsset` active (or click **Sync Now**) so updates to the material asset propagate live to terrain shading/displacement; click **Override Locally** (or edit a layer map directly) to detach that layer cleanly when local variation is desired.
2. **Why Terrain looks flat from ground level:** Even with POM shifting UVs, a flat heightfield (`Elevation = 0.0`, `Spacing = 2.0 m`) without sculpted hills or 3D `Plugins/Foliage` grass blades still has a flat horizon silhouette. Sculpt gentle undulations + paint scattered 3D foliage alongside surface relief/displacement.
3. **Matching Layer Exposure & Contrast:** Avoid mixing very bright bleached grass textures directly onto dark forest soil—Auto-Exposure calibrates around the dominant terrain surface and can blow out bright spots. Prefer balanced PBR sets (e.g., `Mossy_Ground` + `Grass_Wild`).
4. **Height-Driven Texture Blending (`ORM.a`):** Keep 4-channel Terrain ORM maps (`R = AO`, `G = Roughness`, `B = Metallic`, `A = Height` scaled to `[0..250]` while leaving `255` unused) so both height-contrast layer blending, POM self-shadowing, and Nanite Terrain displacement use genuine surface height rather than flat `1.0`.
5. **Splat Resolution vs. Brush Edges:** Terrain splat weights default to `32 px/chunk` over `64 m` chunks (`2 m/texel`). Raise `Splat Res` (`64` or `128 px/chunk`) in the **Terrain Grid Wizard** or use soft brush falloff for fine detail transitions.
