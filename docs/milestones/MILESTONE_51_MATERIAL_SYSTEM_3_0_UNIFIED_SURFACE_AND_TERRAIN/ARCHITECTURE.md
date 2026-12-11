# Milestone 51 — Material System 3.0: Unified Surface Depth, Nanite Displacement & Terrain Material Synchronization Architecture

- **Status:** **Completed & Verified** (`Phase 80.0`–`80.3` — `4` Release Waves / `8` Batches `M51-A0`..`M51-D2` / `16` Atomic Checkpoints `M51-A0.1`..`M51-D2.2`, covering `12` Canonical Requirements `C51-01`..`C51-12`).
- **Evidence:** [`M51_MATERIAL_SYSTEM_SCORECARD.md`](../../reviews/M51_MATERIAL_SYSTEM_SCORECARD.md) · [`M51_CLOSURE_REPORT.md`](../../reviews/M51_CLOSURE_REPORT.md)
- **Baseline:** Additive, non-breaking upgrade atop completed [**M33 Terrain & Spline**](../MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md), [**M36 Material System 2.0**](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md), [**M37/M37B Lighting & Tile Binning**](../MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/ARCHITECTURE.md), [**M44 Nanite 2.0 & Tessellation**](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/ARCHITECTURE.md), [**M47 Hardware Ray Tracing 2.0**](../MILESTONE_47_HARDWARE_RAY_TRACING/ARCHITECTURE.md), and [**M49 GPU Terrain Clipmap**](../MILESTONE_49_GPU_TERRAIN_CLIPMAP_AND_DEFORM/ARCHITECTURE.md), plus [`MATERIAL_SYSTEM.md`](../../architecture/MATERIAL_SYSTEM.md).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Architectural Motivation & Closing the 4 Material System Gaps

KiteEngine already executes all surfaces—standalone primitives (`Plane`, `Sphere`, static meshes), `MaterialGraph` assets, and `Terrain` chunks (`MeshLODOrNanite` proxies and `GPUHeightfieldClipmap`)—through the **same D3D12/Vulkan GPU rendering backends** (`ForwardPBR`, Two-Stage Nanite Visibility Buffer, and inline `RayQuery`), and already contains core building blocks for surface relief (`ParallaxOcclusionMapping` Material Graph node, `PBRMasterOutput::Displacement`, and [`VisBufferTessellateDice.hlsl`](../../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl)).

However, four architectural gaps prevent standard imported materials and multi-layer terrains from delivering cohesive Blender/UE5-grade physical surface depth out of the box:

| Gap | Current State in Codebase (Post-M49 Baseline) | M51 Architectural Resolution |
| :--- | :--- | :--- |
| **Gap A — Flat `Material` (`BaseMaterial3D`) & Importer Lack Height/Relief Contracts** | [`Material.hpp`](../../../Engine/Renderer/include/Kite/Material.hpp) exposes 11 map slots (`Albedo`, `Normal`, `ORM`, `Emissive`, `Clearcoat`, `AnisotropyFlow`, `DetailNormal`, `DetailMask`, etc.) with zero Height/POM/Displacement properties; [`GPUBindlessMaterialRecord`](../../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L52-L63) is byte-locked at `128 B`; [`MaterialImporter`](../../../Engine/Cooker/include/Kite/MaterialImporter.hpp) & [`MATERIAL_IMPORT_GUIDE.md`](../../guides/MATERIAL_IMPORT_GUIDE.md#L32) skip `_H`, `_Disp`, `height`, `displacement`, and `bump` as auxiliary files. | Add `HeightMap`, `ReliefMode`, `HeightScale`, `ParallaxReferencePlane`, `ParallaxMinSteps`/`MaxSteps`, `POMSelfShadowStrength`, `DisplacementMagnitude`, and `DisplacementCenter` to `Material`, `MaterialComponentCodec`, and `MaterialInstance`; add a parallel `32 B` `GPUMaterialReliefRecord` table on `space9` (`+0` Root DWORDs); auto-ingest `_H`/`_Disp` in `KiteCooker import-material` with optional Poisson normal-to-height synthesis (`--height-from-normal`). |
| **Gap B — Fragmented Parallax & Missing Micro Self-Shadowing** | `ParallaxOcclusionMapping` exists inside custom `MaterialGraph` shaders ([`BuiltinMaterialLowerings.cpp`](../../../Engine/Asset/src/BuiltinMaterialLowerings.cpp#L672-L726)) and as an inline path inside `TerrainSplatBlend`; `ForwardPBR` & `VisMaterialEvaluate` do not run POM for imported `.kiteasset` materials, and neither graph POM nor Terrain POM traces directional height self-shadowing (making close-up floors/ground look visually flat without ridge contrast). | Factor a shared `SurfaceParallaxCommon.hlsli` *(M51 new)* helper paired with [`SurfaceNormalCommon.hlsli`](../../../Engine/Resources/Shaders/SurfaceNormalCommon.hlsli) (`KiteClampShadingNormalToView`) across `ForwardPBR`, `MaterialSurface`, `VisMaterialEvaluate`, `VisMaterialGraphEvaluate`, `TerrainHeightfieldVis`, and `TerrainSplatBlend`, adding adaptive raymarch POM + directional heightfield self-shadowing (`Forward+` and `VisDeferredLighting` screen-space/GBuffer relief cues) and grazing-angle stabilization. |
| **Gap C — Ununified GPU Tessellation (`VisBufferTessellateDice`) Across Flat Materials & Multi-Layer Terrain** | `PBRMasterOutput` supports `Displacement` on bespoke graphs, and [`VisBufferTessellateDice.hlsl`](../../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl#L214-L296) samples only a single 2D bindless height index (`gs_MatTexFlags` bit 8) or deterministic sine fallback. Neither `BaseMaterial3D` (`M_StandardPBR`) nor multi-layer [`M_TerrainSplat`](../../../Engine/Asset/src/BuiltinMasterMaterials.cpp#L161-L194) feeds real displacement into adaptive micropolygon dicing. | Generalize [`VisBufferTessellateDice.hlsl`](../../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl) to read `GPUMaterialReliefRecord` height maps for `Material`/`MaterialInstance` and composite multi-layer terrain height (`ORM.a`) when `ReliefMode == NaniteTessellation`, with smooth distance fade-out, bounding inflation, and post-displacement normal preservation. |
| **Gap D — Terrain Layer Materials Decoupled from Engine `.kiteasset` Materials** | [`TerrainLayerInfo`](../../../Plugins/Terrain/Runtime/include/KiteTerrain/NativeTerrain.hpp#L18-L32) and [`TerrainMaterialAssetImport.cpp`](../../../Plugins/Terrain/Editor/src/TerrainMaterialAssetImport.cpp) copy raw `Albedo`/`Normal`/`ORM` string paths at drop time instead of maintaining a synchronized reference to Engine `Material` / `MaterialInstance` assets. | Add live `MaterialPath` ownership (`SyncFromMaterialAsset`) to `TerrainLayerInfo`, automatically propagating `Albedo`, `Normal`, `ORM+Height`, `HeightScale`, `DisplacementMagnitude`, `DetailNormal`, `TilingScale`, `RoughnessScale`, `MetallicScale`, and live `.kiteasset` hot-reloads into `TerrainMaterialSync`, `MeshLODOrNanite`, and `M49 GPUHeightfieldClipmap`. |

### Preserved Architectural Guarantees (Zero Regression)
1. **Byte-Locked Core GPU Records Preserved:** `sizeof(GPUBindlessMaterialRecord) == 128` (`t2560, space9`) and `sizeof(GPUInstanceData) == 256` remain invariant; relief metadata travels in a dedicated parallel `32 B` `GPUMaterialReliefRecord` SSBO on `space9` (`+0` Root Signature DWORDs).
2. **Legacy `.kiteasset` & `.kitescene` Compatibility:** Existing materials without a `HeightMap` default to `ReliefMode = None` (or safe packed `ORM.a` sentinel `255` detection for un-packed 3-channel RGB ORM textures), producing bit-identical shading to the M47/M49 baseline.
3. **Strict Layer Governance Preserved:** Zero upward includes or `<imgui.h>` leakage across Levels 0–4; every `.cpp` TU stays strictly `<= 1,000` lines; every graphics/compute Root Signature remains `<= 64` DWORDs (`scripts/check_architecture.py` `0` violations).

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json` v3.0.0)

| Layer | Module(s) | Owns in M51 | Must Exclude |
| :--- | :--- | :--- | :--- |
| **Level 0** | `Engine/Core`, `Engine/SceneData` | Packed `ORM.a` `[0..250]` Height + `255` sentinel contract; [`SceneData`](../../../Engine/SceneData/CMakeLists.txt) serialization compatibility. | `RHI`, `SceneRendering`, `Scene`, `Cooker`, `<imgui.h>` |
| **Level 1** | `Engine/RHI` | [`RHIMaterialConstants.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp) relief bounds (`HeightScale`, `ParallaxSteps`, `POMSelfShadowStrength`, `DisplacementMagnitude`, `DisplacementCenter`); `32 B` `GPUMaterialReliefRecord` declaration & `space9` table upload in [`RHIBindless.hpp`](../../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp); Height/Depth tex sampler & mip-clamped SRV support. | `Asset`, `Scene`, `SceneRendering`, `<imgui.h>` |
| **Level 2** | `Engine/Asset`, `Engine/Renderer`, `Engine/MaterialGraphCompiler` | `MaterialReliefMode` & relief properties on [`Material.hpp`](../../../Engine/Renderer/include/Kite/Material.hpp) and `.kiteasset` codec; Master Graph height/POM/tessellation unification (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_TerrainSplat`); `ParallaxOcclusionMapping` `shadowFactor` output & [`BuiltinMaterialLowerings.cpp`](../../../Engine/Asset/src/BuiltinMaterialLowerings.cpp); [`MaterialBindingPlan`](../../../Engine/Renderer/include/Kite/MaterialBindingPlan.hpp) & shader template assembly `<= 64` DWORDs. | `Scene`, `SceneRendering`, `Cooker`, `<imgui.h>` |
| **Level 3** | `Engine/Scene` | [`MaterialComponentCodec`](../../../Engine/Scene/include/Kite/MaterialComponentCodec.hpp) round-trip for per-instance relief/height overrides & `MaterialInstance` bounds inflation hints. | `RHI`, `SceneRendering`, `Cooker`, `<imgui.h>` |
| **Level 4** | `Engine/SceneRendering`, `Engine/Resources/Shaders` | Shared `SurfaceParallaxCommon.hlsli` *(M51 new)* & [`SurfaceNormalCommon.hlsli`](../../../Engine/Resources/Shaders/SurfaceNormalCommon.hlsli); POM + Self-Shadow integration across `ForwardPBR`, `MaterialSurface`, `VisMaterialEvaluate`, `VisMaterialGraphEvaluate`, `VisDeferredLighting`, `TerrainHeightfieldVis`, and [`RayTracingCommon.hlsli`](../../../Engine/Resources/Shaders/RayTracingCommon.hlsli); generalized `VisBufferTessellateDice.hlsl` evaluation & `GPUMaterialReliefRecord` streaming in `SceneExtraction_Materials`. | `<imgui.h>`, `Editor`, `Cooker` |
| **Level 5** | `Engine/Cooker`, `Editor`, `Plugins/Terrain`, `Tests` | [`MaterialImporter`](../../../Engine/Cooker/include/Kite/MaterialImporter.hpp) & [`AssetImportCommon`](../../../Engine/Cooker/include/Kite/AssetImportCommon.hpp) Height/`_H`/`_Disp` auto-ingest + Poisson `--height-from-normal` fallback; `ShaderPrewarmer::AuditM51MaterialShaders`; `AssetLinter` `M005`–`M008`; Inspector Height/POM/Displacement UI & Studio preview tessellation in [`MaterialInspectorControls.cpp`](../../../Editor/UI/src/MaterialInspectorControls.cpp); synchronized `TerrainLayerInfo::MaterialPath` binding in [`TerrainMaterialSync.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainMaterialSync.cpp) & [`TerrainMaterialEditorPanel.cpp`](../../../Plugins/Terrain/Editor/src/TerrainMaterialEditorPanel.cpp); `KiteM51*Tests`. | `Cooker` excludes `Scene`, `SceneRendering`, `Editor`; `Plugins/Terrain` accesses host strictly via `Kite::SDK` |

---

## 3. Unified Material & Terrain Data-Flow Diagram

```mermaid
flowchart LR
    subgraph Sources ["External PBR Sources and Authoring"]
        PACK["Quixel / Fab / Blender Packs (Albedo, Normal, ORM, _H / _Disp)"]
        MAT["BaseMaterial3D (.kiteasset) and MaterialInstance DAG"]
        GRAPH["MaterialGraph (.kiteasset): M_StandardPBR, M_TerrainSplat, Custom Graphs"]
        TER["TerrainLayerInfo (MaterialPath -> Synced Asset or Local Override)"]
    end

    subgraph CookerAndCPU ["Cooker and Pure-CPU Reflection (Levels 0-3, 5)"]
        IMP["MaterialImporter (_H / _Disp Ingest + Optional Poisson Normal-to-Height)"]
        ORM_PACK["ORM.a Packed Height [0..250] or Standalone HeightMap (255 = RGB Fallback)"]
        EXT_CPU["SceneExtraction + TerrainMaterialSync (Live Generation Watch)"]
    end

    subgraph GPUContracts ["GPU Bindless Tables (space9, +0 Root DWORDs)"]
        REC128["GPUBindlessMaterialRecord (128 B Byte-Locked)"]
        REC32["GPUMaterialReliefRecord (32 B: HeightIdx, ReliefMode, HeightScale, POMSteps, ShadowStrength, DispMag)"]
    end

    subgraph Pipelines ["Unified Shading, Depth and Geometry Execution (Level 4)"]
        TESS["VisBufferTessellateDice.hlsl (Close-Range Adaptive GPU Displacement)"]
        POM["SurfaceParallaxCommon.hlsli (Raymarch POM + Self-Shadow + Ridge Contrast)"]
        NRM["SurfaceNormalCommon.hlsli (KiteClampShadingNormalToView + Grazing Attenuation)"]
        OUT["Unified PBR Outputs: ForwardPBR, VisMaterialEvaluate, VisGraph, M49 Clipmap, M47 RayQuery"]
    end

    PACK --> IMP --> ORM_PACK
    ORM_PACK --> MAT
    MAT --> GRAPH
    MAT --> TER
    MAT --> EXT_CPU
    TER --> EXT_CPU
    GRAPH --> EXT_CPU
    EXT_CPU --> REC128
    EXT_CPU --> REC32
    REC128 --> OUT
    REC32 -->|"NaniteTessellation"| TESS --> NRM
    REC32 -->|"POM or Close-Up Hybrid"| POM --> NRM
    NRM --> OUT
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.5`)

### 4.1 `BaseMaterial3D`, `ORM.a` Packing & `GPUMaterialReliefRecord` (`M51-A0`–`A1`, `C51-01`..`C51-03`)
- **Material Schema Additions (`Material` & `MaterialComponent` & `MaterialInstance`):**
  - `std::string HeightMapPath;` (`useHeightMap: bool`) — optional explicit single-channel/linear height map when not already packed into `ORM.a`.
  - `MaterialReliefMode ReliefMode = MaterialReliefMode::Auto;` (`None = 0`, `ParallaxOcclusion = 1`, `NaniteTessellation = 2`, `Auto = 3` where `Auto` selects `NaniteTessellation` on eligible static meshes when `EnableNaniteTessellation` is active and `POM` otherwise/at fallback).
  - `float HeightScale = 0.04f;` (UV raymarch amplitude `[0.0, 0.25]`), `float ParallaxReferencePlane = 0.5f;` (`[0.0, 1.0]`), `uint32_t ParallaxMinSteps = 4u`, `uint32_t ParallaxMaxSteps = 16u`, `float POMSelfShadowStrength = 0.65f;` (`[0.0, 1.0]`).
  - `float DisplacementMagnitude = 0.0f;` (`[0.0, 2.0]` meters), `float DisplacementCenter = 0.5f;` (`[0.0, 1.0]`).
- **`32 B` `GPUMaterialReliefRecord` (`alignas(16)`, parallel to `128 B` `GPUBindlessMaterialRecord`):**
  - `uint32_t HeightTexIndex` (`0` = resolve from `ORM.a`, else bindless 2D texture slot), `uint32_t ReliefModeFlags` (bits `0..1`: `ReliefMode`, bit `2`: `UseORMAlphaHeight`, bit `3`: `EnablePOMSelfShadow`, bit `4`: `HeightFromNormalDerived`), `float HeightScale`, `float ParallaxReferencePlane`.
  - `float MinSteps`, `float MaxSteps`, `float SelfShadowStrength`, `float DisplacementMagnitude` (paired with packed `DisplacementCenter` / `TessFadeEnd` in reserved bits or packed half2 to remain `32 B` aligned).
- **Zero-Breakage `ORM.a` Height Convention:**
  - Any 4-channel ORM+Height texture encodes height in `[0..250]` (`[0.0, 0.98039]` normalized). Legacy 3-channel RGB ORM textures decode on GPU with `A = 255` (`1.0`). Endpoints checking `(s0.a + s1.a) < 1.992` deterministically select Alpha Height without per-pixel popping, cleanly falling back to explicit `HeightMap` or bounded `AO`-guided micro-bump when height data is absent.
- **`MaterialImporter` (`KiteCooker import-material`) Upgrades:**
  - Stop skipping `_H`, `_Disp`, `height`, `displacement`, `disp`, and `bump` tokens; map `_H`/`height`/`displacement` -> `heightMap` (or pack into `textures/.../*_ORM.png` `.a` when `--pack-orm-height` or Terrain usage is selected) and read glTF/Quixel `<id>.json` `displacementScale`/`displacementBias` hints into clamped `HeightScale` / `DisplacementMagnitude`.
  - Add `--height-from-normal` invoking a pure-CPU periodic multigrid Poisson normal-to-height solver (`ThirdParty/stb` / `DecodedImage16`) auto-correlated against `AO` sign so OpenGL (`+Y`) and DirectX (`-Y`) normal maps never invert peaks into pits.

### 4.2 Unified Surface Relief Shader Kernel (`M51-B1`–`B2`, `C51-04`..`C51-05`)
- **Canonical Header `SurfaceParallaxCommon.hlsli` *(M51 new)*:**
  - Supplies `KiteEvaluateParallaxOcclusion(...)` (adaptive linear raymarch between `minSteps` and `maxSteps` + secant refinement using screen-space `SampleGrad` derivatives to prevent mip aliasing) and `KiteEvaluateParallaxSelfShadow(...)` (4-tap height raymarch toward primary directional light `sunDir` computing soft micro-horizon occlusion + local height-ridge contrast factor when deferred).
  - Supplies `KiteEvaluateGrazingNormalFade(...)` paired with [`SurfaceNormalCommon.hlsli`](../../../Engine/Resources/Shaders/SurfaceNormalCommon.hlsli) (`KiteClampShadingNormalToView`) across **all** opaque/cutout surface entry points (`ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `VisMaterialEvaluate.hlsl`, `VisMaterialGraphEvaluate.hlsl`, `TerrainHeightfieldVis.hlsl`) so grazing normal-map bumps never flip upside-down (`N = -N` black pixel / horizon band defect).
- **Deferred vs. Forward Self-Shadow Parity:**
  - In Forward+ passes (`ForwardPBR.hlsl`, `MaterialSurface.hlsl`), directional `sunDir` is already in view scope so POM self-shadow runs directly in tangent space.
  - In Two-Stage Deferred VisBuffer passes (`VisMaterialEvaluate.hlsl` / `VisMaterialGraphEvaluate.hlsl`), the resolve pass packs an optional local height/cavity micro-shadow scale into surface `AO` (already consumed by `ComputeSpecularOcclusion` & `ComputeMultiBounceAO`), or optionally writes a tangent height slope gradient in deferred tile shading (`CSMainFullExtended` under M37B's `VisDeferredTileClassify`) where `u_SunLight` is available!

### 4.3 Generalized Nanite Adaptive Tessellation (`M51-C1`, `C51-06`)
- **Material-Driven Micro-Polygon Displacement in [`VisBufferTessellateDice.hlsl`](../../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl):**
  - Replace the single texture fallback (`gs_MatTexFlags & 8u`) with `TessEvaluateReliefDisplacement(GPUBindlessMaterialRecord mat, GPUMaterialReliefRecord relief, float2 rawUV, float3 worldPos)` covering:
    1. Flat `BaseMaterial3D` & `MaterialInstance` (`HeightTexIndex` or `ORM.a`).
    2. Custom `MaterialGraph` `Displacement` subgraphs.
    3. Terrain chunks / heightfields (evaluating `TerrainLayer` top splat weights or heightfield array `ORM.a`).
  - Enforce smooth camera distance fade (`DisplacementFadeStart` -> `DisplacementFadeEnd`, e.g., `12 m` -> `24 m`) before cluster handoff back to standard `ClusterDAG` triangles so distant terrain/meshes spend zero tessellation dice budget, and smoothly adjust post-displacement normals (`TessComputeDisplacedNormal`) via finite-difference tangent slopes in register!

### 4.4 Terrain ↔ Engine Material Synchronization (`M51-C2`, `C51-07`..`C51-08`)
- **Single-Source `MaterialPath` Binding on [`TerrainLayerInfo`](../../../Plugins/Terrain/Runtime/include/KiteTerrain/NativeTerrain.hpp#L18-L32):**
  - Extend `TerrainLayerInfo` with `std::string MaterialPath;` and `bool SyncFromMaterialAsset = true;`.
  - When `SyncFromMaterialAsset` is true, [`TerrainMaterialSync.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainMaterialSync.cpp) and `TerrainMaterialAssetImport.cpp` treat the referenced `.kiteasset` (`Material` or `MaterialInstance`) as authoritative for textures (`Albedo`, `Normal`, `ORM`+`Height`), scalar multipliers (`Roughness`, `Metallic`, `NormalStrength`, `HeightScale`, `DisplacementMagnitude`), and UV tiling—while keeping backward-compatible fallback for legacy scenes that only serialized raw 3-texture paths (`MaterialPath.empty()`).
  - Live `MaterialCache` generation tracking automatically triggers `MaterialArraysDirty = true` on `NativeTerrain` whenever a linked `.kiteasset` is saved or hot-reloaded in Editor, syncing seamlessly across both `MeshLODOrNanite` chunks (`TerrainSplatBlend`) and `M49` `GPUHeightfieldClipmap` (`TerrainHeightfieldVis.hlsl`).
- **Splat Height Blend & Tessellation Parity:**
  - Add a `height` output pin to `TerrainSplatBlend` / `TerrainVirtualSplatBlend` and connect it to `PBRMasterOutput::Displacement` in [`M_TerrainSplat`](../../../Engine/Asset/src/BuiltinMasterMaterials.cpp#L161-L194) so close-range Nanite Terrain clusters (`M44`) displace true geometric micro-relief matching the texture relief.

### 4.5 Authoring UX, Prewarming, Linting (`M005`–`M008`) & Multi-Backend Parity (`M51-D1`–`D2`, `C51-09`..`C51-12`)
- **Inspector & Studio Parity:** [`MaterialInspectorControls.cpp`](../../../Editor/UI/src/MaterialInspectorControls.cpp) gains a dedicated **Height, POM & Displacement** foldout (slot picker, depth mode dropdown, sliders, one-click *Generate Height from Normal* button). [`TerrainMaterialEditorPanel.cpp`](../../../Plugins/Terrain/Editor/src/TerrainMaterialEditorPanel.cpp) clearly shows `Linked: materials/<Name>.kiteasset` with *Open in Material Inspector / Convert to Graph* and *Override Locally* actions. Material Studio preview exposes `Subdivided Plane` + live Tessellation toggle alongside the preview sphere.
- **Validation Gates (`M005`–`M008`):** Register M51 shaders in `ShaderPrewarmer::AuditM51MaterialShaders` (`<= 64` DWORDs, DXIL + SPIR-V + M47 `RayQuery`); enforce `AssetLinter` `M005` (displacement bounds sanity), `M006` (Height/`ORM.a` encoding check), `M007` (broken Terrain `MaterialPath` ref), `M008` (`M51` root-signature & compile gate); qualify `KiteM51MaterialScorecardTests` across D3D12 & Vulkan (`PSNR >= 45 dB`, `0` `[NRI Error]`, `0 B` VRAM delta over `1,000` frames).

---

## 5. Governance Ceilings (`M51-D1`–`D2`)

- **File Size:** Every `.cpp` translation unit strictly `<= 1,000` lines (decompose if approaching limit).
- **Shader Root ABI:** All graphics & compute passes strictly `<= 64` DWORDs; `GPUBindlessMaterialRecord` strictly `128 B`; `GPUInstanceData` strictly `256 B`.
- **Dual-Backend Parity:** Bitwise-clean compilation and `PSNR >= 45 dB` visual parity across Direct3D 12 and Vulkan 1.3 (and `RayQuery` hit evaluation when M47 is active).
- **Verification Discipline:** Wrap builds/CTests in `scripts/run_with_watchdog.py`, run `scripts/check_architecture.py` (`0` violations), validate Strict VFS `verify_runtime_export.py`, and explicitly record interactive GUI editor viewport checks as `NOT RUN` when automated headless runs are used.
