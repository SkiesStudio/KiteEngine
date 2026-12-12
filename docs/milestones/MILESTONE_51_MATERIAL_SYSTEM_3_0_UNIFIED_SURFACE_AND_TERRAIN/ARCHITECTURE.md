# Milestone 51 — Material System 3.0: Unified Surface Depth, Nanite Displacement, UE5 PBR Fidelity & Terrain Material Synchronization Architecture

- **Status:**
  - **Part I (`Phase 80.0`–`80.3`, `M51-A0.1`..`M51-D2.2`, `C51-01`..`C51-12`):** **Completed & Verified** ([`M51_MATERIAL_SYSTEM_SCORECARD.md`](../../reviews/M51_MATERIAL_SYSTEM_SCORECARD.md) · [`M51_CLOSURE_REPORT.md`](../../reviews/M51_CLOSURE_REPORT.md)).
  - **Part II (`Phase 80.4`–`80.9`, `M51-E0.1`..`M51-J1.2`, `C51-13`..`C51-30`):** **Planned / Active Next** (Complete UE5-Grade Material System: PBR Fidelity, Live Nanite Silhouette Tessellation, Studio HDRI Look-Dev Preview, Master Materials & `MaterialAttributes`, Calibrated Fab/Megascans Ingest, Runtime `MID`/`MPC` & Studio Power Tools — detailed in §6 below).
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

## 5. Governance Ceilings (`M51-D1`–`D2` & `M51-E0`–`J1`)

- **File Size:** Every `.cpp` translation unit strictly `<= 1,000` lines (decompose `AssetPreviewPanel.cpp` from `1,484` lines in `M51-G0.1` and split any TU approaching `1,000` lines).
- **Shader Root ABI:** All graphics & compute passes strictly `<= 64` DWORDs; `GPUBindlessMaterialRecord` strictly `128 B`; `GPUMaterialReliefRecord` strictly `32 B`; `RHIMaterialConstants` strictly `256 B`; `GPUInstanceData` strictly `256 B`.
- **Dual-Backend Parity:** Bitwise-clean compilation and `PSNR >= 45 dB` visual parity across Direct3D 12 and Vulkan 1.3 (and `RayQuery` hit evaluation when M47 is active).
- **Verification Discipline:** Wrap builds/CTests in `scripts/run_with_watchdog.py`, run `scripts/check_architecture.py` (`0` violations), validate Strict VFS `verify_runtime_export.py`, and explicitly record unrun manual GUI interactions as `NOT RUN` while using headless `--verify-material-preview` PNG captures for automated visual verification.

---

## 6. Part II Architecture — Complete UE5-Grade Material System (`Waves 4–9`, Phases `80.4`–`80.9`, `C51-13`..`C51-30`)

A direct visual and source audit comparing real Quixel Fab / Unreal Engine 5 Megascans packs (`D:\WorkSpace\SkiesStudio\Grass-b955074d\gltf`: `T_pcciV0_4K_B/N/ORM/H.png`, `pcciV0.json`, `pcciV0_tier_1.gltf`) and Unreal Engine 5's Material System against KiteEngine post-M51 Part I identified **9 concrete gaps** across shading, displacement, previewing, importing, runtime scripting, and editor UX:

| Gap | Observed Defect in Post-M51 Part I Codebase | Part II Architectural Resolution |
| :--- | :--- | :--- |
| **Gap E — Missing UE5 Direct-Light Micro-Shadowing, Specular AA, Dielectric `Specular` & `FlipNormalY`** | `SurfaceLightingCommon.hlsli:813, 1095` applies `surface.AO` exclusively to indirect/IBL ambient, leaving crevices brightly lit under direct sunlight; dielectric `F0` is hardcoded to `0.04`; `ForwardPBR.hlsl:391` & `VisMaterialEvaluate.hlsl:195` decode only OpenGL `+Y` normals; normal-variance Specular AA is absent; `ForwardPBR.hlsl:605-614` reads wrong registers (`u_DetailUV.z`/`u_MaterialUV.z`) in the height-only normal branch. | Fix `ForwardPBR.hlsl:605-614`; pack `FlipNormalY`, `Specular`, `MicroShadowStrength`, `SpecularAAStrength`, `PDO`, `TwoSidedFoliage`, and `HasFidelityParams` into free bits `23..29` of `HeightMapAndMeta.z` + `HeightMapAndMeta.w` (`PackedFidelityParams`) of `32 B` `GPUMaterialReliefRecord` (migrating `KITE_RELIEF_EXTRA_TERRAIN_ATLAS_BIT` to `HeightMapAndMeta.z` bit `28`) and offset `124` (`PackedFidelityParams`) of `256 B` `RHIMaterialConstants`; share `KiteComputeMicroShadowing`, `KiteApplyGeometricSpecularAA`, and `KiteDecodeTangentNormal` across Forward+, VisBuffer (preserving `CSMainSimplePBR` fast-path), Terrain, and RayQuery (`Wave 4`). |
| **Gap F — No Builtin Nanite Payloads on Preview Primitives & Displaced Silhouette Shading Defect** | `RHIMeshRegistry.cpp:66-78` creates `builtin://sphere` & `subdivided_plane` without `DerivedClusterDAG` / `DerivedMeshlets`; `AssetPreviewPanel` & `MaterialGraphStudioPanel` default to `MSAASamples = 4`, so `GeometryVisibilityPolicy.cpp:427-450` always downgrades previews to `GPUCulledIndexedIndirectLOD` (Forward) even when `Tess` is enabled. Furthermore, `VisMaterialEvaluate.hlsl:711-754` computes barycentrics against the *undisplaced* parent triangle (causing negative-barycentric stretching on displaced silhouettes) and skips height-slope normals whenever `HAS_NORMAL` is set, while `VSMClusterRasterSW.hlsl` does not displace shadow geometry. | Cook cached `RHIMeshNanitePayload` for built-in primitives in `RHIMeshRegistry::Init()`; reconstruct displaced `worldPos` from `g_SceneDepth` + displaced-plane barycentrics in `VisMaterialEvaluate`/`VisMaterialGraphEvaluate`; blend displaced macro-slope normals with `NormalMap` via Reoriented Normal Mapping (`KiteBlendNormalsRNM`); add close-range displacement + bounds inflation to `VSMClusterRasterSW` (`Wave 5`). |
| **Gap G — Washed-Out Studio Preview Lighting & Lack of Studio HDRI IBL** | `AssetPreviewPanel.cpp:710-731, 864-890` and `MaterialGraphStudioPanel_Viewport.cpp:246-270` set `AmbientIntensity = 0.65`, add a bright `-90°` bottom fill directional light (`Intensity = 1.0`, `Color = 0.7`), disable `EnableSkybox`/`EnableShadows`/`EnableGTAO`/`EnableContactShadows`, fall back to flat `u_SunLight.AmbientColor` (`useIBL = false`), and draw a bright checkerboard behind opaque materials. | Extract shared `MaterialPreviewEnvironment` (`Editor/UI/`) with calibrated 3-point look-dev lighting (`Ambient = 0.08`, grazing key light w/ shadows, subtle cool rim, zero `-90°` fill), built-in zero-disk Procedural Studio Softbox HDRI IBL (`useIBL = true`), `#14161A` Dark Studio default backdrop, automatic `MSAASamples = 1` + `VisibilityBuffer` + `GTAO` + `ContactShadows` when `Tess` is active, and `AssetPreviewPanel.cpp` decomposition `<= 1,000`L/TU (`Wave 6`). |
| **Gap H — Incomplete `M_StandardPBR`, Missing `MaterialAttributes` Bus & Megascans `cm -> m` Importer Bug** | `BuiltinMasterMaterials.cpp:48-122` builds `M_StandardPBR` with scalar parameters only (mismatching `MaterialImporter.cpp:83-91`'s `MaterialInstance` override keys); multi-layer blends lack UE5's `MaterialAttributes` struct bus; and `HeightFromNormalSolver.cpp:483` + `MaterialImporter.cpp:344` read Megascans `"displacementScale": 3.093897` (**centimeters**) raw without converting to meters or normalizing by `"physicalSize": "0.85x0.85"`, clamping it to `2.0 m` displacement / `0.25` UV parallax! | Upgrade `M_StandardPBR` (+ `M_Foliage`, `M_Decal`, `MF_WorldAlignedTexture`, `MF_MacroVariation`, `MF_DetailTexturing`) to full `StaticSwitch`-gated Master Materials; add zero-overhead `MaterialAttributes` struct nodes (`Make`/`Break`/`Blend`/`Set`); fix Megascans `cm -> m` & `physicalSize` calibration + glTF `HeightTexture` extras + auto Normal-Y detection + `--auto-relief` (`Wave 7`). |
| **Gap I — Missing Runtime `DynamicMaterialInstance` (`MID`) Scripting & Global `MaterialParameterCollection` (`MPC`)** | `ScriptableEntity.hpp` has VFX/Spline/Wind APIs but zero runtime Material parameter APIs, and there is no global `MaterialParameterCollection` asset allowing Weather/Time-of-Day/Gameplay to drive wetness, snow, or tint across all materials in O(1). | Add `AssetKind::MaterialParameterCollection` (`32` Scalar + `32` Vector4) + `CollectionParameter` node uploaded once/frame with **`+0` Root DWORDs** (`g_MaterialGraphParamHeap` header in VisBuffer + existing `EngineWind`/`EngineScene` block in Forward+); add additive `KITE_API` `DynamicMaterialInstance` & `MPC` APIs on `ScriptableEntity` (`Wave 8`). |
| **Gap J — Missing UE5 Graph Debugging Power Tools & Embedded Instance Preview** | `MaterialGraphStudioPanel` lacks intermediate node solo preview ("Start Previewing Node"), live shader instruction/sampler/Root-DWORD stats, Comment Boxes, and Named Reroutes; `MaterialInstanceEditorPanel` has no embedded 3D preview or UE5 parameter grouping / Reset-to-Parent hierarchy controls. | Add Start/Stop Previewing Node, Live Shader Stats Panel (`N/64` DWORDs), Comment Boxes & Named Reroutes in `MaterialGraphStudioPanel`; embed `MaterialPreviewEnvironment` 3D preview + grouped overrides + Reset-to-Parent + Parent Breadcrumb in `MaterialInstanceEditorPanel`; add `AssetLinter` `M009`–`M012` & full Fab visual scorecard (`Wave 9`). |

### 6.1 Zero-Bloat GPU Bit Packing (`32 B` `GPUMaterialReliefRecord` & `256 B` `RHIMaterialConstants`)

No existing GPU struct grows in size and zero Root Signature DWORDs are added:

1. **`GPUMaterialReliefRecord` (`Engine/RHI/include/Kite/RHI/RHIBindless.hpp`, byte-locked `32 B`):**
   - `ReliefParams` (`float4`): `.x = HeightScale`, `.y = ParallaxReferencePlane`, `.z = POMSelfShadowStrength`, `.w = DisplacementMagnitude` *(unchanged)*.
   - `HeightMapAndMeta.x`: `HeightMapTexIdx` in `space9` *(unchanged)*.
   - `HeightMapAndMeta.y`: `asuint(DisplacementCenter)` *(unchanged)*.
   - `HeightMapAndMeta.z` (`PackedReliefMeta` — bits `0..22` preserved from Part I; bits `23..31` assigned in Part II):
     - `bit 23` (`0x00800000u`): `KITE_RELIEF_META_FLAG_FLIP_NORMAL_Y` (DirectX `-Y` normal map convention).
     - `bit 24` (`0x01000000u`): `KITE_RELIEF_META_FLAG_ENABLE_POM_PDO` (Reversed-Z conservative `PixelDepthOffset`).
     - `bit 25` (`0x02000000u`): `KITE_RELIEF_META_FLAG_ENABLE_MICRO_SHADOW` (UE5 direct-light AO micro-shadowing).
     - `bit 26` (`0x04000000u`): `KITE_RELIEF_META_FLAG_ENABLE_SPECULAR_AA` (normal-variance roughness filtering).
     - `bit 27` (`0x08000000u`): `KITE_RELIEF_META_FLAG_TWO_SIDED_FOLIAGE` (wrapped back-lit foliage subsurface transmission).
     - `bit 28` (`0x10000000u`): `KITE_RELIEF_META_FLAG_TERRAIN_ATLAS` (migrated from `HeightMapAndMeta.w` `1u` to avoid colliding with `PackedFidelityParams`).
     - `bit 29` (`0x20000000u`): `KITE_RELIEF_META_FLAG_HAS_FIDELITY_PARAMS` (distinguishes zero-initialized legacy records from explicit `Specular = 0.0`).
     - `bits 30..31`: reserved (`0`).
   - `HeightMapAndMeta.w` (`PackedFidelityParams` — `unorm8` x 4):
     - `bits 0..7`: `unorm8(Specular)` (UE5 dielectric specular `[0..1]`; decodes as `0.5` → `F0 = 0.04` when `HAS_FIDELITY_PARAMS` bit `29` is `0`).
     - `bits 8..15`: `unorm8(MicroShadowStrength)` (defaults to `0.75` when `ENABLE_MICRO_SHADOW` bit is set and bit `29` is `0`, `0.0` when disabled).
     - `bits 16..23`: `unorm8(SpecularAAStrength)` (defaults to `0.50` when `ENABLE_SPECULAR_AA` bit is set and bit `29` is `0`, `0.0` when disabled).
     - `bits 24..31`: `unorm8(PixelDepthOffsetScale / 4.0)` (defaults to `1.0` when bit `29` is `0`).
2. **`RHIMaterialConstants` (`Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp` & `ForwardPBR.hlsl:52-66`, byte-locked `256 B`):**
   - `u_MaterialFlags.z` carries the exact same `PackedReliefMeta` (`bits 0..29`) and `u_MaterialFlags.w` carries `asuint(DisplacementMagnitude)` (fixing `ForwardPBR.hlsl:605` & `614` to read `u_MaterialFlags.z` and `asfloat(u_MaterialFlags.w)`).
   - `u_RefractionTint` (`vec4` at offset `112`) splits into `float3 u_RefractionTint; uint u_MaterialFidelityParams;` (`offset 124`), carrying the exact `PackedFidelityParams` word without disturbing `u_MaterialReserved[0..3]` (which remain owned by LOD dithering, decal receiver masks, and indirect material overrides in `SceneDrawListBuilder_SortAndPrepare.cpp`).

### 6.2 UE5 Shading Equations & `CSMainSimplePBR` Preservation (`PBRCommon.hlsli`, `SurfaceNormalCommon.hlsli`, `SurfaceLightingCommon.hlsli`, `VisGBufferCommon.hlsli`, `VisDeferredLighting.hlsl`)

- **Direct-Light Micro-Shadowing (Lagarde / UE5):**
  - `float aperture = 2.0 * ao * ao;`
  - `float microShadow = smoothstep(0.0, 1.0, saturate(NdotL + aperture - 1.0));`
  - `float directAO = lerp(1.0, microShadow, saturate(microShadowStrength));`
  - Applied to primary sun and clustered local light diffuse + specular contributions so Megascans crevices retain deep shadow contrast even under direct frontal illumination.
- **VisBuffer GBuffer Encoding (`M37B` `CSMainSimplePBR` Fast-Path Preserved):**
  - `VisGBufferCommon.hlsli` keeps `KITE_VIS_SHADING_MODEL_STANDARD_PBR = 1u` for standard dielectric/metallic materials with default `Specular == 0.5` and `MicroShadowStrength == 0.75` (or `0.0` via `KITE_VIS_GBUFFER_FLAG_DISABLE_MICRO_SHADOW = 32u` inside `VisGBuffer2.w` meta mask `0x38u`). `CSMainSimplePBR` evaluates micro-shadowing directly from `GBuffer0.a` with **zero extra GBuffer/VisBuffer reads**.
  - Only pixels with `ShadingModel == TwoSidedFoliage` (`modelID = 4u`, `GBuffer3 = float4(subsurfaceColor.rgb, specular)`) or non-default `Specular` / custom `MicroShadowStrength` (`KITE_VIS_SHADING_MODEL_EXTENDED_PBR = 5u`, `GBuffer3 = float4(specular, microShadowStrength, 0.0, 0.0)`) route through `VisDeferredTileClassify` to `CSMainFullExtended`.
- **Dielectric Specular (`F0`):**
  - `float3 F0 = lerp(float3(0.08 * specular), albedo.rgb, metallic);` (`specular = 0.5` reproduces legacy `0.04` identically; soil/grass/fabric can drop to `0.2–0.35` to remove plastic sheen).
- **Geometric / Normal-Variance Specular AA (Kaplanyan / Toksvig):**
  - Compute normal screen-space variance `v = max(dot(ddx(N), ddx(N)), dot(ddy(N), ddy(N)))` (or analytical/quad normal variance in `VisMaterialEvaluate`), clamp `kernelRoughness2 = min(2.0 * v * strength, 0.18)`, and update `roughness = sqrt(saturate(roughness * roughness + kernelRoughness2))`.
- **Reoriented Normal Mapping (`KiteBlendNormalsRNM`):**
  - Combine macro displaced heightfield normal `t = float3(macroN.xy, macroN.z + 1.0)` with micro normal map `u = float3(-detailN.xy, detailN.z)` via `normalize(t * dot(t, u) - u * t.z)` so displaced silhouettes preserve both macro ridge lighting and crisp micro blade/grain normals.
- **Conservative Reversed-Z POM `PixelDepthOffset`:**
  - World-space ray march depth `outWorldDepthOffset >= 0` pushes fragment depth strictly *farther* along view ray (`newDepth <= sv_pos.z` under Reversed-Z), allowing `SV_DepthLessEqual` in Forward+ PSO variants so hardware early-Z / Hi-Z remains intact on non-PDO opaque draws.
- **`TwoSidedFoliage` Subsurface Transmission:**
  - Adds wrapped diffuse back-scatter `saturate((dot(-L, N) + 0.35) / 1.35) * subsurfaceColor * albedo` + view-aligned forward-scatter lobe `pow(saturate(dot(V, -L)), 4.0)` across `SurfaceLightingCommon.hlsli` and `VisDeferredLighting.hlsl`.

### 6.3 Nanite Tessellation Silhouette Shading & Builtin Primitive Payloads (`Wave 5`)

```mermaid
flowchart LR
    PRIM["RHIMeshRegistry::Init()\nbuiltin://sphere, subdivided_plane, cube, cylinder"] -->|"Build DerivedMeshlets + DerivedClusterDAG"| PAY["RHIMeshNanitePayload (CBVHBlob + Meshlets)"]
    PAY -->|"MSAASamples = 1 + VisBuffer Route"| DICE["VisBufferTessellateDice.hlsl\nWatertight Barycentric Micro-Tris + Pole Damping"]
    PAY -->|"Close-Range Clipmap 0"| VSM["VSMClusterRasterSW.hlsl\nDisplaced Self-Shadow Depth"]
    DICE -->|"Displaced Depth + VisID"| VIS64["VisBuffer64 + Reversed-Z SceneDepth"]
    VIS64 -->|"Reconstruct Displaced WorldPos from SceneDepth\n+ Displaced-Plane Barycentric Projection"| EVAL["VisMaterialEvaluate / VisMaterialGraphEvaluate\nRNM(MacroHeightNormal, MicroNormalMap)"]
    EVAL --> LIT["VisDeferredLighting\nMicroShadow + SpecularAA + Studio HDRI IBL"]
    VSM --> LIT
```

- **Displaced Silhouette & VSM Shadow Contract:** Instead of projecting pixel coordinates onto the undisplaced parent triangle `(c0, c1, c2)` alone (which fails or stretches when displaced vertices move past the parent silhouette), `VisMaterialEvaluate` reconstructs exact displaced world position `P_disp` from `(pixelCoord, g_SceneDepth)` via `u_ResolveInvViewProjection`, finds closest-plane barycentrics against the parent triangle expanded along vertex normals by `(h - dispCenter) * dispMag` (with 2-step secant/projection refinement and safe `[0, 1]` simplex clamping), and computes quad-safe `dUVdx`/`dUVdy` for mip selection. Close-range Clipmap-0 clusters with active displacement route to `VSMClusterRasterSW` (or matching `HW` displacement) so large triangles still cast displaced shadows.

### 6.4 Shared Studio Look-Dev Environment (`Wave 6`)

- **`MaterialPreviewEnvironment` (`Editor/UI/`):** Single source of truth for `AssetPreviewPanel` and `MaterialGraphStudioPanel`:
  - **Studio Lighting Presets:** `Dark Studio (Default)` (`ClearColor = #14161A`, Key `Az 38° / El 32° / Int 2.6 / Amb 0.08 / CastShadows = true`, Cool Rim `Az -140° / El 18° / Int 0.35 / Amb 0.0`, Procedural Studio Softbox HDRI IBL `useIBL = true`), `Neutral Grey`, `Outdoor Sky` (`PhysicalAtmosphere`), `Match Active Scene`, and `Checkerboard` (auto-selected only for `Transparent` / refractive materials).
  - **Tessellation Auto-Route Policy:** When the previewed material has `ReliefMode == NaniteTessellation` (or `Auto` with height data) OR the user toggles `Tess` on, preview settings switch `MSAASamples = 1` + `EnableFXAA = true` + `EnableShadows = true` + `EnableGTAO = true` + `EnableContactShadows = true` + `EnableNaniteTessellation = true`, guaranteeing `VisibilityBuffer` execution on `builtin://sphere` & `builtin://subdivided_plane`.
  - **TU Hygiene:** Split `AssetPreviewPanel.cpp` (`1,484` lines) into `AssetPreviewPanel.cpp` (`<= 700`L) + `AssetPreviewPanel_Render.cpp` (`<= 600`L) + shared `MaterialPreviewEnvironment.cpp` (`<= 450`L).

### 6.5 UE5 Master Material & Smart Importer Contract (`Wave 7`)

- **`builtin://M_StandardPBR` Canonical Parameters (1-to-1 with `MaterialImporter`):**
  - `StaticSwitch` booleans: `UseAlbedoMap`, `UseNormalMap`, `UseORMMap`, `UseEmissiveMap`, `EnableParallaxOcclusion`, `EnableDisplacement`, `EnableDetailNormal`, `FlipNormalY`.
  - `TextureParameter2D` slots: `AlbedoMap`, `NormalMap`, `ORMMap`, `EmissiveMap`, `HeightMap`, `DetailNormalMap`.
  - Scalar/Vector parameters (organized into UE5 `Group` metadata for `MaterialInstanceEditorPanel`): `BaseColorTint`, `UVTiling`, `UVOffset`, `Roughness`, `Metallic`, `Specular`, `AOStrength`, `NormalStrength`, `MicroShadowStrength`, `SpecularAAStrength`, `HeightScale`, `ParallaxReferencePlane`, `POMSelfShadowStrength`, `DisplacementMagnitude`, `DisplacementCenter`, `EmissiveColor`, `EmissiveIntensity`.
- **Smart Importer Auto-Defaults & Megascans Physical Calibration (`KiteCooker import-material`):**
  - **Megascans Unit Calibration Fix (`HeightFromNormalSolver.cpp:457-495` & `MaterialImporter.cpp:344-354`):** Quixel Megascans JSON (`pcciV0.json`) records `"displacementScale"` in **centimeters** (e.g., `3.093897` = `3.09 cm`) and `"physicalSize"` in **meters** (e.g., `"0.85x0.85"`). Convert Megascans scale via `dispMeters = (isMegascansJson || rawScale > 0.5f) ? rawScale * 0.01f : rawScale`, set `DisplacementMagnitude = clamp(dispMeters, 0.0f, 2.0f)` (`~0.031 m` for `pcciV0`), and compute physically calibrated UV parallax scale `HeightScale = clamp(dispMeters / physicalSizeMeters, 0.005f, 0.12f)` (`~0.036` for `0.85 m` tile) alongside `DisplacementCenter = ParallaxReferencePlane = displacementBias` (`0.5068`).
  - **glTF `extras` Slot Discovery:** Parse `images[].extras.textureSlot == "HeightTexture"` / `compression == "displacement"` in `.gltf` manifests (like `pcciV0_tier_1.gltf`) so non-standard filenames still map reliably to `Height`.
  - **Normal-Y Convention Priority:** explicit `--flip-normal-y` / `--normal-convention` > Fab/Quixel JSON metadata > filename tokens (`_DX`/`_DirectX` vs `_GL`/`_OpenGL`) > direct normal-vs-height gradient correlation (`dot(ny, dH/dy_img) > 0` ⇒ OpenGL `+Y`, `< 0` ⇒ DirectX `-Y`, verified `+1203.06` on `T_pcciV0_4K_N.png` vs `T_pcciV0_4K_H.png`) or AO-gradient sign fallback.
  - **Relief Resolution:** explicit `_H`/`_Disp` maps auto-enable `ReliefMode = Auto`; packs with `Normal` + `ORM` but no height file support `--auto-relief` to synthesize `*_H.png` via `HeightFromNormalSolver` and enable `ReliefMode = Auto` automatically.

### 6.6 Zero-Overhead `MaterialAttributes` Layer Bus (`Wave 7`, `C51-23`)

- Introduce `MaterialValueType::MaterialAttributes` in [`MaterialGraph.hpp`](../../../Engine/Asset/include/Kite/MaterialGraph.hpp) backed by a compile-time HLSL struct `KiteMaterialAttributes` containing `{ BaseColor, Metallic, Specular, Roughness, NormalTS, Emissive, AO, Opacity, SubsurfaceColor, SubsurfaceRadius, Clearcoat, ClearcoatRoughness, Displacement, PixelDepthOffset }`.
- Nodes `MakeMaterialAttributes`, `BreakMaterialAttributes`, `SetMaterialAttributes`, and `BlendMaterialAttributes` (linear alpha or height-weighted blend) lower purely into register-level HLSL structs inside `MaterialGraphHLSL.cpp` with **zero runtime buffer or Root Signature overhead**, unlocking clean UE5-style multi-layer material graphs (e.g., Mud + Grass + Moss + Wetness + Snow) and `MaterialFunction` layer composition.

### 6.7 Global `MaterialParameterCollection` (`MPC`) & Runtime `DynamicMaterialInstance` (`MID`) (`Wave 8`, `C51-25`..`C51-27`)

- **`AssetKind::MaterialParameterCollection` (`.kiteasset`):** Declares up to `32` named `Scalar` floats (`float4[8]`) and `32` named `Vector4` values (`float4[32]`) = `640 B` payload (`alignas(16)`, zero dynamic allocations at runtime).
- **Multi-Slot `MPC` & Zero-Root-DWORD GPU Transport (`<= 64`-DWORD Ceiling Preserved):**
  - Support up to **`4` concurrent active `MaterialParameterCollection` slots** (`4 × 640 B = 2560 B` total) resolved at extraction time via `mpcIndex`, so Weather, Time-of-Day, Foliage, and Gameplay collections can run simultaneously.
  - **VisBuffer / Bindless (`space9`):** Reserve bytes `[0..2560)` (`4 × 640 B`) at the head of `g_MaterialGraphParamHeap` (`t1, space9`) for active `MPC` slots (`per-material graph param blocks` start at offset `>= 2560 B`).
  - **Forward+ (`MaterialSurface.hlsl` / `ForwardPBR.hlsl`):** Upload the `2560 B` `MPC` block into the existing `EngineWind` (`b12, space0`, M32) / `EngineScene` constant block (`+0` Root Signature DWORDs, `+0` descriptor sets — preserving `ForwardOpaquePass`'s `58/64` DWORD ceiling).
- **Runtime `DynamicMaterialInstance` (`MID`) Scripting API (`ScriptableEntity`):**
  - Non-virtual additive `KITE_API` methods on `ScriptableEntity`: `CreateDynamicMaterialInstance(uint32_t slot)`, `SetMaterialScalar(name, value)`, `SetMaterialVector(name, value)`, `SetMaterialTexture(name, vfsPath)`, `SetMaterialCollectionScalar(mpcRef, name, value)`, `SetMaterialCollectionVector(mpcRef, name, value)`.
  - Per-entity dynamic overrides mutate `MaterialComponent::GraphInstance` / `MaterialComponent` dirty generation only — **zero DXC shader recompiles**, deterministic Play-Mode restore on Stop, and explicit slot reclamation in `RHIBindlessRegistry` / `g_MaterialGraphParamHeap` on teardown to avoid heap fragmentation.

### 6.8 UE5 Material Studio Power Tools & Embedded Instance Preview (`Wave 9`, `C51-28`..`C51-30`)

- **Start/Stop Previewing Node (`MaterialGraphStudioPanel`):** Right-click any node → *Start Previewing Node* synthesizes an ephemeral unlit preview compilation routing that node's primary output pin (converted `float`/`float2`/`float3`/`float4` → RGBA) straight into `PBRMasterOutput::Emission` on the private `__studio_private_preview__` generation without dirtying or modifying the authored graph.
- **Live Shader Stats Panel:** Displays DXC reflection & compiled shader metrics (`InstructionEstimate`, `Texture2DSamplers`, `Interpolators`, `RootSignatureDWORDs / 64`, `StaticSwitchPermutations`, `EffectiveGeometryRoute` & `VisBufferEligibility`).
- **Graph Organization & Instance UX:** Add persisted `CommentBox` regions + `NamedRerouteDeclaration`/`NamedRerouteUsage` nodes in `.kiteasset`; embed the shared `MaterialPreviewEnvironment` 3D preview viewport directly beside the parameter-grouped Details panel in `MaterialInstanceEditorPanel` (with override checkboxes, yellow Reset-to-Parent buttons, and clickable Parent Hierarchy Breadcrumb).
