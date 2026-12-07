# Milestone 39 — Visual FX 2.0: Full GPU Parity, Depth Collision, Half-Res & AAA Effects Architecture

- **Status:** Proposed (`Phase 68.0`–`68.3` — `4` Release Waves / `8` Batches `M39-A0`..`M39-D2` / `16` Atomic Checkpoints `M39-A0.1`..`M39-D2.2`, covering `12` Canonical Requirements `C39-01`..`C39-12`).
- **Baseline:** Post-M20 (pure-CPU `Kite::VFX`, `VFXGpuUberCS`, `VFXProgramIR`, `space7` vertex-pulling), [M28](../MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md) (`DecalBufferPass`), [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md) (`AsyncComputeQueue` & Unified RDG Physical Transient Aliasing), [M29E](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/ARCHITECTURE.md) (stage-batched GPU sim, live `ExposedParam` CBV, `128K` GPU Radix Sort, `space3` clustered VFX), [M30](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) (Rollout baselines), [M32](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) (`WindField` parity), [M36B](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md) (Reversed-Z `KiteDepthCommon.hlsli` & `RenderFrameBlackboard`), [M37](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md) (Froxel Fog & Atmosphere), [M37B](../MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/ARCHITECTURE.md) (live `RenderWorker` & `8×8` tile-binned `VisDeferredLighting`), [M40](../MILESTONE_40_EDITOR_UI_ARCHITECTURE_AND_REDESIGN/ARCHITECTURE.md) (`Editor/UI/` `KiteEditorUI`), [M43](../MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/ARCHITECTURE.md) & [M44](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/ARCHITECTURE.md) (Camera-Relative LWC `ViewOriginD` & Nanite 2.0 `VisBufferDepthExport` / `TransientDeformedArena`), and optional [M38](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md) (`space6` deformed skeletal mesh emission).
- **Scheduling & Handoffs:** Executes in **Era 6** alongside [`M36 Material System 2.0`](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md), [`M37 Open-World Lighting, Atmosphere & Color Pipeline 2.0`](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md), and [`M38 Character Animation & Deformation 2.0`](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md). Officially adopts M30's deferred GPU VFX parity candidates (`CurlNoise`, `DepthCollision`, `ForceFields`) and scales KiteEngine VFX to full AAA fidelity atop M29E's hardened compute/clustered architecture and M36B/M44's Reversed-Z LWC Nanite pipeline under strict `<= 64`-DWORD Root Signatures (`VFXParticleUber` currently uses `17/64` DWORDs) and zero `Engine/VFX` RHI/Physics coupling.
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 6 Resolved AAA VFX Feature Gaps

Building atop M29E's parallel CPU/Radix-Sort/Clustered foundation, **Milestone 39** closes all 6 AAA simulation-parity, fillrate, and visual output gaps while obeying [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json):

1. **Full GPU Simulation Parity — 1D Curve/Gradient LUTs, `CurlNoise`, `ForceFields`, `RateOverDistance` & `Prewarm` (`C39-01`–`C39-03`):**
   - [`VFXRoutePolicy.cpp`](../../../Engine/VFX/src/VFXRoutePolicy.cpp#L12-L70) currently forces complex emitters onto CPU whenever they use `CurlNoise`, `ForceFields`, `RateOverDistance`, `PrewarmTime`, or non-linear curves/gradients (`VFXGpuUberCS.hlsl` only supports linear `lerp(Start, End)`), while [`VFXGraphNodeKind::SampleCurve`](../../../Engine/VFX/include/Kite/VFXGraph.hpp#L63) and `SampleGradient` fall into `default: "false"` in [`VFXHlslGenerator.cpp`](../../../Engine/VFX/src/VFXHlslGenerator.cpp#L179-L182).
   - *Resolution:* Bake 1D sampled Curves & Color Gradients into a packed **`RGBA16F` Curve/Gradient LUT Atlas** uploaded cleanly for GPU simulation & shading, implement full lowering of `SampleCurve`/`SampleGradient` in `VFXProgramIR` + `VFXHlslGenerator`, port M20 [`CurlNoise`](../../../Engine/VFX/include/Kite/CurlNoise.hpp) & bounded GPU `ForceFields` (`<= 32` Attractors/Vortexes/DragZones matching [`ParticleForceField.hpp`](../../../Engine/VFX/include/Kite/ParticleForceField.hpp)) into [`VFXGpuUberCS.hlsl`](../../../Engine/Resources/Shaders/VFXGpuUberCS.hlsl) and generated compute shaders (keeping strict ABI/layout parity + `ShaderPrewarmer.cpp`), add GPU `RateOverDistance` sub-step interpolation, bounded tick GPU `Prewarm`, and M44 LWC `ViewOriginD` tile-shift compensation in `UpdateAndCompactCS`, and flip `SupportsGpuCurlNoise = true`.

2. **GPU Depth-Buffer & Analytic Collision + GPU-to-GPU Sub-Emitters & GPU Ribbons (`C39-04`–`C39-06`):**
   - [`ParticleCollision.hpp`](../../../Engine/VFX/include/Kite/ParticleCollision.hpp) executes only CPU analytic planes/boxes/spheres or budgeted Jolt raycasts, while Sub-Emitters (`SupportsGpuSubEmitterSource = false`) and Ribbons (`SupportsGpuRibbon = false`) require CPU execution or round-trip stalls.
   - *Resolution:* Add **GPU Scene Depth-Buffer Collision** on `AsyncComputeQueue` (sampling persistent prior-frame Scene Depth from `RenderFrameBlackboard` — including Nanite `VisBufferDepthExport` — linearized via Reversed-Z [`KiteDepthCommon.hlsli`](../../../Engine/Resources/Shaders/KiteDepthCommon.hlsli) + 3-tap minimum-`|Δz|` reconstructed normals with configurable thickness, bounce, friction, and kill-on-hit for `100K+` rain/sparks/debris particles) plus **GPU Analytic Collision Primitives** (`SupportsGpuAnalyticCollision = true`); implement a bounded **GPU Event Ring Buffer** enabling zero-readback **GPU-to-GPU Sub-Emitters** (`Birth`/`Death`/`Collision`, `SupportsGpuSubEmitterSource = true`); and implement **GPU Compute Ribbon Topology Generation** building `VFXRibbonNode` strips directly in VRAM (`SupportsGpuRibbon = true`).

3. **Half-Res / Quarter-Res Offscreen Particle Pass & Bilateral Upsample (`C39-07`):**
   - Full-resolution smoke, volumetric dust, and explosions create extreme pixel overdraw even with clustered lighting.
   - *Resolution:* Add opt-in per-emitter/effect `VFXOffscreenResolution::{Full, Half, Quarter}` rendering heavy low-frequency transparent emitters into M29B Unified RDG transient aliased `RGBA16F` targets sized to **`InternalRenderExtent`** (DRS-aware, storing premultiplied RGB + remaining transmittance `1 - alpha` so `AlphaBlend` and `Additive` emitters composite together) with Reversed-Z linear min/max downsampled depth and depth-aware bilateral upsampling (**`4×–16×` pixel fillrate savings**) composited cleanly before final Full-Res transparents.

4. **Dynamic Particle Lights (`C39-08`):**
   - High-impact sparks, muzzle flashes, magic bolts, and explosions currently cannot dynamically illuminate surrounding opaque geometry without spawning heavy Scene Entity `PointLightComponent`s.
   - *Resolution:* Add `VFXParticleLightConfig` allowing a bounded subset of particles (per emitter cap `<= 16` lights, lifetime intensity & radius curves) to emit transient point lights directly into M23/M29B `ClusterLightCull` before scene lighting (`<= 64` total frame budget) via dual-source collection: CPU emitters gather into `RenderWorld`, while GPU emitters append directly into a GPU Particle-Light UAV on `AsyncComputeQueue` with `0` CPU readback—illuminating both Nanite `VisDeferredLighting` and Forward+ surfaces via `space3`.

5. **Motion-Vector Flipbooks & Cooked 3D Vector Fields (`.fga` / `VFLD`, `C39-09`):**
   - Slow-motion smoke/fire sprite sheets step visibly between frames under linear blending, and authored fluid-sim swirl fields lack 3D volumetric lookup.
   - *Resolution:* Support **Optical-Flow / Motion-Vector Flipbook Blending** in [`VFXParticleUber.hlsl`](../../../Engine/Resources/Shaders/VFXParticleUber.hlsl) and VFX MaterialGraph nodes (`Texture2D` `RG` flowmap distortion between frame `f0`/`f1`); add cooked `KTDC` `VFLD` 3D Vector Field volumes (`.fga` ingestion in `Engine/Cooker` + trilinear `Texture3D` advection in CPU `ParticleSystem` & `VFXGpuUberCS`).

6. **GPU Mesh/Skeletal Surface Sampling, Beam & Decal Outputs, Studio Tooling & `AssetLinter` `V001`–`V004` (`C39-10`–`C39-12`):**
   - `MeshSurface` emitters only sample static meshes on CPU, and `VFXOutputKind` ([`VFXSchemaTypes.hpp`](../../../Engine/VFX/include/Kite/VFXSchemaTypes.hpp#L51-L55)) supports `Billboard`, `Ribbon`, and `Mesh` only.
   - *Resolution:* Cook **Alias-Method / CDF Triangle Area Tables** into GPU SRVs for `O(1)` GPU `MeshSurface` emission (`SupportsGpuMeshSurfaceShape = true`) and add dual-path skeletal surface emission (direct `ComputeSkinningArena` `TransientDeformedArena` `64 B/vert` reads for Skeletal Nanite characters, or `space6` on-the-fly skinning/morphs for Forward+ characters); add **`VFXOutputKind::Beam`** (procedural segmented arcs/lightning/lasers with noise displacement) and **`VFXOutputKind::Decal`** (spawning transient/deferred blast/scorch decals into M28 [`DecalBufferPass`](../../../Engine/SceneRendering/src/Passes/DecalBufferPass.cpp) across Nanite VisBuffer GBuffer & Forward+ without stalling M37B `RenderWorker`); upgrade [`VFXEditorPanel.hpp`](../../../Editor/UI/include/Kite/VFXEditorPanel.hpp) / [`VFXStudioPanel.hpp`](../../../Editor/UI/include/Kite/VFXStudioPanel.hpp) (`Editor/UI/`); and add Cooker [`AssetLinter`](../../../Engine/Cooker/include/Kite/AssetLinter.hpp) rules **`V001`–`V004`**.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 39 additions strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` allowances):

| Layer | Module(s) | Owns in M39 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `Asset` (`OBJECT`) | `SectionedBinaryContainer` `VFLD` (Vector Field) & `VCRV` (Curve LUT) sections; `MemoryTelemetryRegistry` `VFXVectorFields` & `VFXCurveLUTs` domains. | `RHI`, `Renderer`, `VFX`, `Scene` |
| **Level 2** | `VFX`, `Renderer` (`OBJECT`) | **Pure-CPU `Engine/VFX`:** Curve/Gradient LUT baker, `SampleCurve`/`SampleGradient` IR lowering, `ParticleVectorField` CPU evaluator (`<= 1,000`L/TU), `VFXBeamConfig`/`DecalConfig`/`ParticleLightConfig`, updated `VFXRoutePolicy` capability flags (**zero RHI/Scene/Jolt links**). **`Renderer`:** `VFXOffscreenResolution`, GPU Curve/Force/Event/Triangle-CDF packet descriptors. | `RHI`, `Scene`, `SceneRendering`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | CPU Dynamic Particle Light gathering into `RenderWorld`, Skeletal/Mesh surface emitter transforms & M28 transient Decal emission bridge in [`SceneVFXSystem`](../../../Engine/Scene/include/Kite/SceneVFXSystem.hpp) (new features split into `<= 1,000`L TUs around `998`L `VFXSimulationDriver.cpp`). | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering` (`Engine/SceneRendering`) | [`VFXGpuUberCS.hlsl`](../../../Engine/Resources/Shaders/VFXGpuUberCS.hlsl) + `VFXHlslGenerator` ABI parity (Curve LUT / CurlNoise / ForceFields / `VFLD` / Reversed-Z Depth Collision / LWC `ViewOriginD` rebase / Event Ring / GPU Ribbon & Beam / GPU Particle-Light UAV / Triangle CDF + `TransientDeformedArena` or `space6` skeletal sampling); Unified RDG `InternalRenderExtent` Half/Quarter-Res Offscreen Pass + Bilateral Upsample via `RenderFrameBlackboard`; Optical-Flow Flipbooks in `VFXParticleUber.hlsl`. | `<imgui.h>`, `Editor` |
| **Level 5** | `Cooker`, `Editor/UI` (`KiteEditorUI`), `Editor`, `Runtime`, `Tests` | `.fga` -> `KTDC VFLD` cooker, Mesh CDF & Curve LUT pre-baking, `ShaderPrewarmer.cpp`, `AssetLinter` rules **`V001`–`V004`**, [`VFXEditorPanel`](../../../Editor/UI/include/Kite/VFXEditorPanel.hpp) / `VFXStudioPanel` Curve/LUT/VectorField/HalfRes/Beam/Decal/DepthCollision inspector & gizmos, Strict VFS `verify_runtime_export.py` `5/5`, and `KiteM39*` suites. | Direct bypass of `AssetSerializer` / Cooker VFS |

---

## 3. Data-Flow Pipeline

```mermaid
flowchart LR
    subgraph AuthorCook ["M21/M39 Cooking & Graph IR (CPU)"]
        Curves["Curves, Gradients & .fga Vector Fields"] -->|"Bake"| LUTs["RGBA16F Curve/Gradient Atlas + 3D Texture3D VFLD"]
        Graph["VFXGraph SampleCurve / CurlNoise / ForceFields"] -->|"M29E Exposed CBV"| HLSL["Generated VFXGpuCustomGraphCS"]
    end

    subgraph GPUSim2 ["Full-Parity GPU Simulation (AsyncComputeQueue + LWC ViewOriginD)"]
        LUTs --> Sim["VFXGpuUberCS: CurlNoise, ForceFields, VFLD, Reversed-Z Depth Collision"]
        MeshCDF["Triangle CDF + TransientDeformedArena / space6 Skinned"] --> Sim
        Sim -->|"GPU Event Ring"| Sub["GPU-to-GPU Sub-Emitters & GPU Ribbons / Beams"]
    end

    subgraph Shading2 ["Adaptive Shading & Nanite Co-Design"]
        Sub -->|"CPU + GPU Light Append UAV"| Cluster["space3 Clustered Light Cull (Nanite + Forward+)"]
        Sub -->|"Heavy Smoke/Fire (DRS InternalRenderExtent)"| HalfRes["Half/Quarter-Res Transient RDG + Bilateral Upsample"]
        Sub -->|"Full-Res / FlowMap Flipbook"| Trans["Full-Res VFXTranslucentPass"]
        Sub -->|"VFXOutputKind::Decal"| Decal["M28 DecalBufferPass (VisBuffer GBuffer + Forward+)"]
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.4`) & Explicit Non-Goals

### 4.1 Curve/Gradient LUT, `SampleCurve`/`SampleGradient` & GPU Parity (`M39-A0`..`A1`)
- **Curve/Gradient LUT Atlas & Dual Shader Sync (`M39-A0.1`):** Pack scalar curves and `LinearColorGradient` ramps into immutable `RGBA16F` horizontal strip atlases (`128` samples/row); `VFXHlslGenerator` lowers `VFXGraphNodeKind::SampleCurve` & `VFXGraphNodeKind::SampleGradient` into indexed bilinear `Texture2D.SampleLevel` lookups without falling back to `"false"`. All new bindings live inside `VFXGpuUberParams::u_ReservedPad[15]` and `space1`/`space2` descriptor tables (`0` extra Root DWORDs), maintaining strict ABI/layout parity across `VFXGpuUberCS.hlsl`, `VFXHlslGenerator.cpp`, `VFXSimulationPass`, and `ShaderPrewarmer.cpp`.
- **Full GPU Simulation Parity & LWC Rebase (`M39-A1.1`):** Align GPU `VFXSampleCurlNoise3D` and `KiteEvalForceField()` equations directly against pure-CPU [`CurlNoise.hpp`](../../../Engine/VFX/include/Kite/CurlNoise.hpp) & [`ParticleForceField.hpp`](../../../Engine/VFX/include/Kite/ParticleForceField.hpp), support `RateOverDistance` continuous spawn interpolation from previous/current `u_LocalToWorld`, implement bounded `<= 600`-step GPU prewarm dispatches on pool initialization, and apply `-(ViewOriginD - PrevViewOriginD)` LWC tile-shift compensation to live World-Space GPU particles in `UpdateAndCompactCS` whenever `ViewOriginD` crosses an M44 LWC tile boundary.

### 4.2 Reversed-Z Depth Collision, Event Ring Sub-Emitters & GPU Ribbons (`M39-B1`..`B2`)
- **Reversed-Z Depth-Buffer Collision on `AsyncComputeQueue`:** Sample persistent prior-frame Scene Depth (including Nanite `VisBufferDepthExport` / Forward depth, published on `RenderFrameBlackboard` to avoid RDG transient aliasing across `EarlyVFXCompute` async compute) + LWC-rebased `PrevViewProjection`; linearize depth via [`KiteDepthCommon.hlsli`](../../../Engine/Resources/Shaders/KiteDepthCommon.hlsli) (`KiteLinearizeSceneDepth` + `KiteIsValidSceneDepth` sky rejection) so penetration tests `(particleLinearZ - sceneLinearZ) ∈ [0, thickness]` are exact under M36B Reversed-Z, reconstruct surface normals via 3-tap depth choosing the minimum-`|Δz|` neighbor at silhouettes, reflect velocity by `(normal, restitution, friction)`, trigger GPU Event Ring collision records, and honor `KillOnCollision` at zero CPU/Jolt cost for `100K+` particles.
- **GPU Event Ring Buffer:** Allocate bounded per-effect `VFXGpuEventRecord` ring UAVs populated atomically during `UpdateAndCompactCS`/`SpawnCS` (`Death`, `Collision`, `Birth`) and consumed directly by child GPU emitter `ReserveSpawnCS`/`SpawnCS` in the same simulation frame with `0` CPU readback.
- **GPU Ribbon Strip Builder:** Compute per-trail ring history and camera/axial quad strip indices in VRAM feeding M20 `g_VFXRibbonNodes` (`space7`), lifting `SupportsGpuRibbon` restriction.

### 4.3 Half-Res Offscreen Particle Compositing, Particle Lights, Vector Fields & Nanite Co-Design (`M39-C1`..`D1`)
- **Half/Quarter-Res RDG Path (DRS + Premultiplied Transmittance):** Render emitters flagged `Half`/`Quarter` into `InternalRenderExtent`-sized (`max(1, w/2)` or `w/4`, respecting M29B DRS) `RGBA16F` transient aliased RDG targets (`allowAlias = true` via `VFXFeature` & `RenderFrameBlackboard`) against linear-depth min/max downsampled `R32_FLOAT` depth, storing premultiplied RGB + remaining transmittance `(1 - alpha)` so `AlphaBlend` and `Additive` emitters composite cleanly together via Reversed-Z-aware bilateral edge-aware depth weights.
- **Zero-Readback Dual-Source Dynamic Particle Lights:** `u32 MaxLightsPerEmitter <= 16` (`<= 64`/frame total) injects CPU emitter lights via `RenderWorld` and GPU emitter lights via a bounded GPU Particle-Light Append UAV written on `AsyncComputeQueue` directly ahead of `ClusterLightCullPass` (`0` CPU readback), illuminating both Nanite `VisDeferredLighting` and Forward+ surfaces via `space3`.
- **Optical-Flow Flipbooks & `KTDC` `VFLD`:** Decode motion-vector flowmap frames blending UV offsets scaled by `SubFrameBlend` (`FlowStrength`), and cook Unreal/EmberGen `.fga` ASCII grids into `KTDC VFLD` `RGBA16F` `Texture3D` payloads sampled identically on CPU & GPU (in dedicated `<= 1,000`-line TUs outside `998`-line `VFXSimulationDriver.cpp` / `930`-line `ParticleSystem.cpp`).
- **Nanite 2.0 Co-Design & Boundaries:** Transparent VFX (`Billboard`, `Ribbon`, `Beam`, `Half/Quarter-Res`) composites post-VisBuffer against Nanite's `VisBufferDepthExport` rather than rasterizing into `R32_UINT` VisBuffer; `VFXOutputKind::Decal` composites natively onto Nanite VisBuffer GBuffer & Forward+ inside M28 `DecalBufferPass` (via CPU/event-bridge or bounded indirect buffers without stalling M37B `RenderWorker`); `M39-D1.1` skinned emission reads `ComputeSkinningArena` `TransientDeformedArena` directly for Skeletal Nanite characters (`EnableNaniteDeformation = true`) or `space6` on-the-fly skinning/morphs for Forward+ characters; and `VFXOutputKind::Mesh` opaque/cutout particles remain on Forward+ `VFXTranslucentPass::RecordOpaqueMeshDraws` (deferring optional Nanite `InstancedBatches` mesh-particle routing and VSM shadow injection).

### 4.4 Cooker Validation (`V001`–`V004`) & Explicit Non-Goals (`M39-D1`..`D2`)
- **Cooker `AssetLinter` `V001`–`V004`:**
  - `V001`: GPU emitter pool capacity × emitter count exceeding project VRAM budget cap or missing required fallback bounds.
  - `V002`: `SampleCurve`/`SampleGradient` or `ExposedParam` referencing missing/type-mismatched blackboard ID.
  - `V003`: `.fga` Vector Field dimensions/stride invalid, empty `MeshSurface` reference, or `HalfRes` active without premultiplied/soft alpha safety.
  - `V004`: GPU Sub-Emitter cycle / missing target emitter ID or `ParticleLight` cap exceeding frame light budget.
- **Explicit Non-Goals:** Real-time 3D Eulerian Grid Fluid / FLIP Smoke Solvers, full cloth/hair strand grooming physics, hardware Ray-Traced Refraction through transparent particles, rasterizing transparent particles into `R32_UINT` VisBuffer, and routing `VFXOutputKind::Mesh` particles into Nanite `InstancedBatches` / VSM shadow casters remain out of scope for Milestone 39 (`Engine/VFX` remains strictly free of `RHI` and `Jolt/` dependencies).
