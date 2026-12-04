# Milestone 39 — Visual FX 2.0: Full GPU Parity, Depth Collision, Half-Res & AAA Effects Plan

- **Status:** Proposed — scheduled in Era 6 alongside [M36 Material System 2.0](../MILESTONE_36_MATERIAL_SYSTEM_2_0/PLAN.md), [M37 Lighting & Atmosphere 2.0](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/PLAN.md), and [M38 Character Animation 2.0](../MILESTONE_38_ANIMATION_SYSTEM_2_0/PLAN.md), building atop [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md), [M29E](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/PLAN.md), [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), and [M32](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md); execution starts only when explicitly released.
- **Execution Structure:** **4 Release Waves / 8 Batches (`M39-A0`..`M39-D2`) / 16 Atomic Checkpoints (`M39-A0.1` → `M39-D2.2`)** across Phases `68.0`–`68.3`, covering all **12 canonical requirements (`C39-01`..`C39-12`)**.
- **Baseline:** Post-M20 (pure-CPU `Kite::VFX`, `space7` vertex-pulling, `VFXGpuUberCS`, `VFXProgramIR`), [M28](../MILESTONE_28_SCENE_RENDERING/PLAN.md) (`DecalBufferPass`), [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md) (`AsyncComputeQueue` & Unified RDG Transient Aliasing), [M29E](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/PLAN.md) (Stage-Batched GPU Sim, GPU Radix Sort, Live `ExposedParam` CBV, `space3` Clustered VFX), [M30](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), and [M32](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md).
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Watchdog Governance:** Wrap every multi-second build, CTest, capture, soak, and export command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & `-L cpu` tests, and keep `-L gpu` tests sequential (`-j 1`) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves & Non-Goals

1. **Wave 0 (`M39-A0`–`A1`, Phase `68.0`) — Full GPU Simulation Parity (`Curve LUT`, `CurlNoise`, `ForceFields`, `RateOverDistance` & `Prewarm`):** Bake 1D Curve/Gradient LUT `RGBA16F` atlases; implement `VFXGraphNodeKind::SampleCurve` & `SampleGradient` lowering in `VFXProgramIR`/`VFXHlslGenerator`; port `CurlNoise`, bounded `ForceFields`, `RateOverDistance`, and GPU `Prewarm` into `VFXGpuUberCS.hlsl` & unlock `VFXRoutePolicy` GPU routing flags.
2. **Wave 1 (`M39-B1`–`B2`, Phase `68.1`) — GPU Depth Collision, Analytic Colliders, GPU-to-GPU Sub-Emitters & GPU Ribbons:** Add prior-frame Depth-Buffer + normal GPU particle collision and GPU Analytic Primitives (`SupportsGpuAnalyticCollision = true`); implement zero-readback GPU Event Ring Sub-Emitters (`SupportsGpuSubEmitterSource = true`) and VRAM GPU Ribbon strip construction (`SupportsGpuRibbon = true`).
3. **Wave 2 (`M39-C1`–`C2`, Phase `68.2`) — Half-Res Offscreen Particles, Dynamic Particle Lights, FlowMap Flipbooks & `.fga` Vector Fields:** Implement Half/Quarter-Res Unified RDG transient offscreen pass with depth-aware bilateral upsampling (`4×–16×` fillrate savings); wire Dynamic Particle Lights into M23/M29B `space3` Clustered Lighting; add optical-flow flipbook distortion in `VFXParticleUber.hlsl` and `.fga` -> `KTDC VFLD` 3D Vector Fields.
4. **Wave 3 (`M39-D1`–`D2`, Phase `68.3`) — GPU Mesh/Skeletal Sampling, `Beam` & `Decal` Outputs, Studio Tooling & `AssetLinter` `V001`–`V004`:** Add CDF triangle-area GPU `MeshSurface` + optional M38 `space6` skinned surface emission (`SupportsGpuMeshSurfaceShape = true`), `VFXOutputKind::Beam`, and `VFXOutputKind::Decal` -> M28 `DecalBufferPass`; upgrade `VFXEditorPanel` / `VFXStudioPanel`; add Cooker `AssetLinter` rules **`V001`–`V004`**; verify D3D12/Vulkan Debug+Release (`verify_runtime_export.py` `5/5`, `check_architecture.py` `0` violations); and archive `docs/reviews/M39_CLOSURE_REPORT.md`.

**Explicit Non-Goals:** 3D Eulerian Grid Fluid / FLIP Smoke simulation, groom physics strands, and ray-traced transparent particle refraction remain out of scope for M39; `Engine/VFX` remains strictly RHI-free and Physics-free (`scripts/architecture_rules.json` `0` allowances).

---

## 2. Atomic Checkpoint Schedule (`M39-A0.1`..`M39-D2.2`)

### Wave 0 — Full GPU Simulation Parity (`M39-A0.1`..`M39-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M39-A0.1** | `C39-01` | `Engine/VFX/` (`VFXProgramIR.*`, `VFXHlslGenerator.cpp`, `VFXParameterDistribution.*`), `Engine/Core/` (`SectionedBinaryContainer.hpp`) | Build 1D `RGBA16F` Curve & Gradient LUT baker (`VCRV`), implement `SampleCurve` & `SampleGradient` IR/HLSL lowering (replacing M20 `"false"` stub in `VFXHlslGenerator.cpp`), and integrate Curve/Gradient LUT sampling into `VFXGpuUberCS.hlsl`. |
| **M39-A0.2** | `C39-02` | `Engine/VFX/` (`CurlNoise.*`, `ParticleForceField.*`, `VFXRoutePolicy.*`), `Engine/Resources/Shaders/` (`VFXGpuUberCS.hlsl`, `VFXParticleUber.hlsl`) | Port deterministic `CurlNoise` turbulence and bounded GPU `ForceFields` (`<= 32` Attractors/Vortexes/DragZones) into `VFXGpuUberCS.hlsl` & generated compute shaders matching CPU kinematics. |
| **M39-A1.1** | `C39-03` | `Engine/VFX/` (`VFXRoutePolicy.cpp`), `Engine/SceneRendering/` (`Passes/VFXSimulationPass.*`), `Engine/Resources/Shaders/` (`VFXGpuUberCS.hlsl`) | Implement GPU `RateOverDistance` interpolated spawn positions & bounded GPU `Prewarm` (`<= 600` fixed ticks) on pool initialization; unlock `SupportsGpuCurlNoise` and parity flags in `VFXRoutePolicy`. |
| **M39-A1.2** | `C39-01`..`C39-03` | `Tests/` (`Test_M39GpuParityAndCurves.cpp`, `Tests/CMakeLists.txt`) | Add `KiteM39GpuParityAndCurvesTests` verifying CPU-vs-GPU parity for Curve/Gradient LUTs, `SampleCurve`/`SampleGradient` graphs, `CurlNoise`, `ForceFields`, `RateOverDistance`, and `Prewarm` across D3D12 & Vulkan (`0` validation errors). |

### Wave 1 — GPU Depth Collision, GPU Sub-Emitters & GPU Ribbons (`M39-B1.1`..`M39-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M39-B1.1** | `C39-04` | `Engine/SceneRendering/` (`Passes/VFXSimulationPass.*`, `VFXSimulationDriver.cpp`), `Engine/Resources/Shaders/` (`VFXGpuUberCS.hlsl`), `Engine/VFX/` (`VFXRoutePolicy.*`) | Implement **GPU Depth-Buffer Collision** against prior-frame Scene Depth + reconstructed/normal buffer (`Bounce`/`Friction`/`Kill`/thickness) and bounded **GPU Analytic Collision Primitives** (`SupportsGpuAnalyticCollision = true`). |
| **M39-B1.2** | `C39-05` | `Engine/SceneRendering/` (`Passes/VFXSimulationPass.*`), `Engine/Resources/Shaders/` (`VFXGpuUberCS.hlsl`), `Engine/VFX/` (`VFXRoutePolicy.*`) | Implement lock-free **GPU Event Ring Buffer** (`Birth`, `Death`, `Collision`) enabling zero-CPU-readback **GPU-to-GPU Sub-Emitters** (`SupportsGpuSubEmitterSource = true`, bounded per-tick cap). |
| **M39-B2.1** | `C39-06` | `Engine/SceneRendering/` (`Passes/VFXSimulationPass.*`, `Passes/VFXTranslucentPass.cpp`), `Engine/Resources/Shaders/` (`VFXGpuUberCS.hlsl`, `VFXParticleUber.hlsl`) | Add GPU compute **Ribbon Topology Generation** populating `g_VFXRibbonNodes` (`space7`) directly in VRAM with camera/axial alignment and tail taper (`SupportsGpuRibbon = true`). |
| **M39-B2.2** | `C39-04`..`C39-06` | `Tests/` (`Test_M39DepthCollisionSubEmittersRibbons.cpp`, `Tests/CMakeLists.txt`) | Add `KiteM39DepthCollisionSubEmittersRibbonsTests` verifying `50K`-particle depth bounce & collision death, GPU-to-GPU child bursts without CPU readback, and GPU ribbon triangle strip accuracy across D3D12 & Vulkan. |

### Wave 2 — Half-Res Particles, Particle Lights, FlowMap Flipbooks & 3D Vector Fields (`M39-C1.1`..`M39-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M39-C1.1** | `C39-07` | `Engine/Renderer/` (`VFXRenderTypes.hpp`), `Engine/SceneRendering/` (`Passes/VFXTranslucentPass.*`), new `VFXOffscreenComposite.hlsl` | Add `VFXOffscreenResolution::{Full, Half, Quarter}` routing heavy transparent effects into M29B Unified RDG transient aliased `RGBA16F` targets with depth-aware **Bilateral Upsampling** (`4×–16×` fillrate reduction). |
| **M39-C1.2** | `C39-08` | `Engine/VFX/` (`ParticleEmitter.hpp`), `Engine/Scene/` (`SceneVFXSystem`), `Engine/SceneRendering/` (`Passes/ClusterLightCullPass.*`) | Implement **Dynamic Particle Lights** (`VFXParticleLightConfig`, per-emitter cap `<= 16`, lifetime curves) pushing transient point lights directly into `space3` Clustered Lighting (`PSNR` & cull correctness). |
| **M39-C2.1** | `C39-09` | `Engine/Resources/Shaders/` (`VFXParticleUber.hlsl`, `VFXGpuUberCS.hlsl`), `Engine/VFX/` (`ParticleVectorField.*`), `Engine/Cooker/` (new `VectorFieldCooker.*`) | Add **Motion-Vector / Optical-Flow Flipbook Blending** (`RG` flowmap distortion) and cooked `.fga` -> **`KTDC` `VFLD`** 3D Vector Field `Texture3D` advection shared by CPU `ParticleSystem` and `VFXGpuUberCS`. |
| **M39-C2.2** | `C39-07`..`C39-09` | `Tests/` (`Test_M39HalfResLightsVectorFields.cpp`, `Tests/CMakeLists.txt`) | Add `KiteM39HalfResLightsVectorFieldsTests` measuring `>= 2.5×` Half-Res overdraw GPU speedup + clean bilateral silhouettes, Dynamic Particle Light cluster injection, FlowMap smooth frame blends, and `.fga` `VFLD` parity. |

### Wave 3 — GPU Mesh/Skeletal Sampling, `Beam` & `Decal` Outputs, Tooling & `AssetLinter` `V001`–`V004` (`M39-D1.1`..`M39-D2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M39-D1.1** | `C39-10` | `Engine/Cooker/` (`Mesh*`), `Engine/Scene/` (`SceneVFXSystem`), `Engine/SceneRendering/`, `Engine/Resources/Shaders/` (`VFXGpuUberCS.hlsl`) | Add `O(1)` alias/CDF triangle-area table SRVs for **GPU `MeshSurface` Sampling** (`SupportsGpuMeshSurfaceShape = true`) + optional binding to `space6` M38 deformed skeletal vertex buffers for live character emission. |
| **M39-D1.2** | `C39-11` | `Engine/VFX/` (`VFXSchemaTypes.hpp`, `ParticleEffectDefinition.*`), `Engine/Scene/`, `Engine/SceneRendering/` (`Passes/DecalBufferPass.cpp`, `VFXTranslucentPass.cpp`) | Add **`VFXOutputKind::Beam`** (procedural dynamic lightning/laser strips with jitter/noise) and **`VFXOutputKind::Decal`** emitting bounded transient decals cleanly into M28 `DecalBufferPass`. |
| **M39-D2.1** | `C39-12` | [`Engine/UI/include/Kite/VFXEditorPanel.hpp`](../../../Engine/UI/include/Kite/VFXEditorPanel.hpp), [`Engine/UI/include/Kite/VFXStudioPanel.hpp`](../../../Engine/UI/include/Kite/VFXStudioPanel.hpp), [`Engine/Cooker/src/AssetLinter.cpp`](../../../Engine/Cooker/src/AssetLinter.cpp) | Upgrade `VFXEditorPanel` / `VFXStudioPanel` with Curve/Gradient LUT preview, Vector Field / Half-Res / Depth Collision / Beam / Decal authoring & diagnostics; implement `AssetLinter` rules **`V001`–`V004`**. |
| **M39-D2.2** | `C39-01`..`C39-12` | `Tests/` (`Test_M39MeshSurfaceBeamDecal.cpp`), `docs/reviews/M39_CLOSURE_REPORT.md`, [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py) | Add `KiteM39MeshSurfaceBeamDecalTests`; run full D3D12 & Vulkan Debug/Release regression, `check_architecture.py` (`0` violations), `verify_runtime_export.py` (`5/5` Strict VFS w/ `VFLD`/`VCRV`), and archive `docs/reviews/M39_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C39-01`..`C39-12`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C39-01` | `RGBA16F` 1D Curve/Gradient LUT baker (`VCRV`) & full `SampleCurve`/`SampleGradient` IR/HLSL lowering | `M39-A0.1`, `M39-A1.2` | §1.1, §4.1 | `KiteM39GpuParityAndCurvesTests` | Pending |
| `C39-02` | CPU-parity GPU `CurlNoise` & bounded GPU `ForceFields` (`<= 32` Attractors/Vortexes/DragZones) | `M39-A0.2`, `M39-A1.2` | §1.1, §4.1 | `KiteM39GpuParityAndCurvesTests` | Pending |
| `C39-03` | GPU `RateOverDistance` interpolation, bounded GPU `Prewarm` & `VFXRoutePolicy` unlock | `M39-A1.1`, `M39-A1.2` | §1.1, §4.1 | `KiteM39GpuParityAndCurvesTests` | Pending |
| `C39-04` | GPU Scene Depth-Buffer + normal collision (`Bounce`/`Friction`/`Kill`) & GPU Analytic Collision primitives | `M39-B1.1`, `M39-B2.2` | §1.2, §4.2 | `KiteM39DepthCollisionSubEmittersRibbonsTests` | Pending |
| `C39-05` | Lock-free **GPU Event Ring Buffer** for zero-readback GPU-to-GPU Sub-Emitters (`Birth`/`Death`/`Collision`) | `M39-B1.2`, `M39-B2.2` | §1.2, §4.2 | `KiteM39DepthCollisionSubEmittersRibbonsTests` | Pending |
| `C39-06` | GPU compute Ribbon strip builder (`space7` `g_VFXRibbonNodes`, `SupportsGpuRibbon = true`) | `M39-B2.1`, `M39-B2.2` | §1.2, §4.2 | `KiteM39DepthCollisionSubEmittersRibbonsTests` | Pending |
| `C39-07` | Opt-in `Half`/`Quarter`-Res offscreen RDG particle pass + depth-aware Bilateral Upsampling (`4×–16×` fillrate) | `M39-C1.1`, `M39-C2.2` | §1.3, §4.3 | `KiteM39HalfResLightsVectorFieldsTests` | Pending |
| `C39-08` | **Dynamic Particle Lights** feeding M23/M29B `space3` Clustered Lighting within bounded per-frame caps | `M39-C1.2`, `M39-C2.2` | §1.4, §4.3 | `KiteM39HalfResLightsVectorFieldsTests` | Pending |
| `C39-09` | Optical-flow **Motion-Vector Flipbooks** & `.fga` -> `KTDC VFLD` 3D Vector Field CPU/GPU advection | `M39-C2.1`, `M39-C2.2` | §1.5, §4.3 | `KiteM39HalfResLightsVectorFieldsTests` | Pending |
| `C39-10` | GPU `O(1)` CDF `MeshSurface` + optional M38 `space6` deformed skeletal surface emission | `M39-D1.1`, `M39-D2.2` | §1.6 | `KiteM39MeshSurfaceBeamDecalTests` | Pending |
| `C39-11` | `VFXOutputKind::Beam` procedural strips & `VFXOutputKind::Decal` routed into M28 `DecalBufferPass` | `M39-D1.2`, `M39-D2.2` | §1.6 | `KiteM39MeshSurfaceBeamDecalTests` | Pending |
| `C39-12` | `VFXEditorPanel`/`VFXStudioPanel` tooling upgrades, `AssetLinter` `V001`–`V004` & Strict VFS `5/5` | `M39-D2.1`, `M39-D2.2` | §1.6, §4.4 | `KiteM39*`, `verify_runtime_export.py` | Pending |

---

## 4. Verification & Acceptance Gates

1. **Zero Layer Violations:** `python scripts/check_architecture.py --root .` passes with **0 allowances** (`Engine/VFX` remains pure CPU, `0` RHI/Physics links; shaders stay `<= 64` Root DWORDs & `0` push constants).
2. **GPU Parity & Collision Gate:** CPU-vs-GPU parity verified for Curves/Gradients, `SampleCurve`/`SampleGradient`, `CurlNoise`, `ForceFields`, `RateOverDistance`, `Prewarm`, and `VFLD` Vector Fields; `50K`-particle Depth Collision + GPU Sub-Emitters + GPU Ribbons run cleanly with `0` CPU readback stalls and `0` validation errors on D3D12 & Vulkan.
3. **Half-Res Fillrate, Particle Lights & Outputs:** Half-Res Bilateral Upsample cuts heavy smoke/fire GPU pass time by `>= 2.5×` with edge-clean foreground silhouettes; Dynamic Particle Lights illuminate geometry via `space3` clusters; `Beam` & `Decal` (`DecalBufferPass`) outputs pass multi-backend `PSNR >= 40 dB`.
4. **Shipping Runtime Export & Linter:** `AssetLinter` `V001`–`V004` diagnostics pass unit checks, and `python scripts/verify_runtime_export.py` passes **5/5** Strict VFS checks loading cooked `VCRV` + `VFLD` payloads.
