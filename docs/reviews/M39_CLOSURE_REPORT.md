# Milestone 39 Closure Report — Visual FX 2.0: Full GPU Parity, Depth Collision, Half-Res & AAA Effects

**Branch:** `main`  
**Phase:** `68.0`–`68.3` (`4` Release Waves / `8` Batches / `16` Atomic Checkpoints `M39-A0.1`..`M39-D2.2`, landed across commits `0ad611fb`..`HEAD`)  
**Status:** **Completed & Verified** (`C39-01`..`C39-12`; interactive Editor GUI interaction explicitly marked `NOT RUN`)  
**Specification:** [`PLAN.md`](../milestones/MILESTONE_39_VFX_SYSTEM_2_0/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md)

---

## 1. Commit Summary (`M39-A0.1`..`M39-D2.2`)

| Commit SHA | Scope / Checkpoints | Summary |
|---|---|---|
| `0ad611fb` | `M39-A0.1` (Wave 0) | Added `VCRV` 1D `RGBA16F` Curve/Gradient LUT atlas baker and `SampleCurve`/`SampleGradient` GPU IR & HLSL lowering (`VFXProgramIR`, `VFXHlslGenerator`, `VFXCompileQueue`, `VFXSimulationPass`, `VFXGpuUberCS.hlsl`). |
| `4723b389` | `M39-A0.2` (Wave 0) | Added CPU-parity GPU `CurlNoise`, bounded `ForceFields` (`<= 32`), `Buoyancy`, and `OrbitalVelocity`. |
| `e0817ba2` | `M39-A1.1` (Wave 0) | Added GPU `RateOverDistance`, bounded GPU `Prewarm` (`<= 600` ticks), M44 LWC `ViewOriginD` origin rebase in `UpdateAndCompactCS`, and unlocked `VFXRoutePolicy` GPU flags. |
| `6d91c463` | `M39-A1.2` (Wave 0) | Added [`Test_M39GpuParityAndCurves.cpp`](../../Tests/src/Test_M39GpuParityAndCurves.cpp) (`KiteM39GpuParityAndCurvesTests` + `_GPU`) verifying Wave 0 CPU/GPU parity across D3D12 & Vulkan. |
| `5b373177` | `M39-B1.1` (Wave 1) | Implemented GPU Reversed-Z scene depth collision (`KiteDepthCommon.hlsli` + `RenderFrameBlackboard` prior-frame depth incl. Nanite `VisBufferDepthExport`) and bounded GPU analytic colliders. |
| `696b2475` | `M39-B1.2` (Wave 1) | Implemented lock-free double-buffered GPU event ring sub-emitters (`Birth`/`Death`/`Collision`, zero CPU readback). |
| `fc9931f3` | `M39-B2.1` (Wave 1) | Implemented GPU compute ribbon topology synthesis (`VFXGpuRibbonCS.hlsl`, `space7` `g_VFXRibbonNodes`, `SupportsGpuRibbon = true`). |
| `36376a6e` | `M39-B2.2` (Wave 1) | Added [`Test_M39DepthCollisionSubEmittersRibbons.cpp`](../../Tests/src/Test_M39DepthCollisionSubEmittersRibbons.cpp) (`KiteM39DepthCollisionSubEmittersRibbonsTests` + `_GPU`) verifying depth collision, GPU event ring sub-emitters, and GPU ribbons. |
| `b2ba986f` | `M39-C1.1` (Wave 2) | Implemented opt-in DRS `InternalRenderExtent` `Half`/`Quarter`-Res offscreen VFX RDG pass (`VFXOffscreenComposite.hlsl`) and depth-aware bilateral upsampling. |
| `f7704ba0` | `M39-C1.2` (Wave 2) | Implemented dual-source dynamic particle lights (`VFXParticleLightPass`, `VFXMergeParticleLights.hlsl`) merging into `g_ClusteredLights` (`space3`) for Forward+ & Nanite. |
| `5ff5f8eb` | `M39-C2.1` (Wave 2) | Implemented optical-flow motion-vector flipbooks and `AssetKind::VectorField` (`.fga` -> `KTDC VFLD`) advection. |
| `a3488530` | `M39-C2.2` (Wave 2) | Added [`Test_M39HalfResLightsVectorFields.cpp`](../../Tests/src/Test_M39HalfResLightsVectorFields.cpp) (`KiteM39HalfResLightsVectorFieldsTests` + `_GPU`) verifying Half-Res, Particle Lights, FlowMap, and `VFLD`. |
| `09771ead` | `M39-D1.1` (Wave 3) | Implemented GPU `O(1)` `MeshSurface` alias table (`register(t13..t15, space2)`) and Phase-0 `space6` skinned surface emission at 0-frame lag. |
| `2db2019a` | `M39-D1.2` (Wave 3) | Implemented `VFXOutputKind::Beam` procedural builder ([`VFXBeamBuilder.hpp`](../../Engine/VFX/include/Kite/VFXBeamBuilder.hpp)) and `VFXOutputKind::Decal` `DecalBufferPass` routing. |
| `2791697d` | `M39-D2.1` (Wave 3) | Upgraded [`VFXEditorPanel_Inspector.cpp`](../../Editor/UI/src/VFXEditorPanel_Inspector.cpp) / [`VFXEditorPanel_NodeGraph.cpp`](../../Editor/UI/src/VFXEditorPanel_NodeGraph.cpp) with M39 authoring controls; implemented [`AssetLinter`](../../Engine/Cooker/src/AssetLinter_VFX.cpp) rules `V001`–`V004`. |
| `HEAD` | `M39-D2.2` (Wave 3) | Deduplicated `VFXSimulation` RenderGraph texture/buffer declarations ([`VFXSimulationPass_RecordAndReadback.cpp`](../../Engine/SceneRendering/src/Passes/VFXSimulationPass_RecordAndReadback.cpp)); registered `PrepareEventRingCS`, `VFXGpuRibbonCS.hlsl`, `VFXOffscreenComposite.hlsl`, and `VFXMergeParticleLights.hlsl` in [`ShaderPrewarmer.cpp`](../../Engine/Cooker/src/ShaderPrewarmer.cpp); added [`Test_M39MeshSurfaceBeamDecal.cpp`](../../Tests/src/Test_M39MeshSurfaceBeamDecal.cpp) (`KiteM39MeshSurfaceBeamDecalTests` + `_GPU`); verified Debug/Release CPU+GPU regressions, `check_architecture.py` (`0` violations), and `verify_runtime_export.py` (`5/5`); archived this closure report. |

---

## 2. Canonical Requirement Traceability (`C39-01`..`C39-12`)

| Req ID | Owning Checkpoints | Verification Evidence | Result |
|---|---|---|---|
| `C39-01` | `M39-A0.1`, `M39-A1.2` | `KiteM39GpuParityAndCurvesTests` + `_GPU` (Debug & Release CPU + D3D12/Vulkan) + Strict VFS `VCRV` test | **Verified** |
| `C39-02` | `M39-A0.2`, `M39-A1.2` | `KiteM39GpuParityAndCurvesTests` + `_GPU` (`CurlNoise` & bounded `ForceFields`) | **Verified** |
| `C39-03` | `M39-A1.1`, `M39-A1.2` | `KiteM39GpuParityAndCurvesTests` + `_GPU` (`RateOverDistance`, `Prewarm`, `ViewOriginD`, `VFXRoutePolicy`) | **Verified** |
| `C39-04` | `M39-B1.1`, `M39-B2.2` | `KiteM39DepthCollisionSubEmittersRibbonsTests` + `_GPU` (Reversed-Z scene depth & analytic colliders) | **Verified** |
| `C39-05` | `M39-B1.2`, `M39-B2.2` | `KiteM39DepthCollisionSubEmittersRibbonsTests` + `_GPU` (double-buffered GPU event ring) | **Verified** |
| `C39-06` | `M39-B2.1`, `M39-B2.2` | `KiteM39DepthCollisionSubEmittersRibbonsTests` + `_GPU` (`space7` GPU compute ribbons) | **Verified** |
| `C39-07` | `M39-C1.1`, `M39-C2.2` | `KiteM39HalfResLightsVectorFieldsTests` + `_GPU` (`Half`/`Quarter`-Res bilateral upsample) | **Verified** |
| `C39-08` | `M39-C1.2`, `M39-C2.2` | `KiteM39HalfResLightsVectorFieldsTests` + `_GPU` (`VFXMergeParticleLightsCS` + `space3` Forward+/Nanite) | **Verified** |
| `C39-09` | `M39-C2.1`, `M39-C2.2` | `KiteM39HalfResLightsVectorFieldsTests` + `_GPU` (Optical-Flow Flipbooks + `KTDC VFLD`) | **Verified** |
| `C39-10` | `M39-D1.1`, `M39-D2.2` | `KiteM39MeshSurfaceBeamDecalTests` + `_GPU` (Static `MeshSurface` + `space6` Skinned `MeshSurface` 0-frame lag + steady-state `<= 4` barriers) | **Verified** |
| `C39-11` | `M39-D1.2`, `M39-D2.2` | `KiteM39MeshSurfaceBeamDecalTests` + `_GPU` + `KiteM28DecalBufferTests` (Beam PSNR `99 dB`, Decal Forward+ PSNR `99 dB`, Decal VisBuffer PSNR `99 dB`) | **Verified** |
| `C39-12` | `M39-D2.1`, `M39-D2.2` | `KiteM39MeshSurfaceBeamDecalTests` (`V001`–`V004` + Strict VFS `VFLD`/`VCRV`), `KiteCookerLintTests`, `check_architecture.py` (`0` violations), and Release `verify_runtime_export.py` (`5/5`); manual interactive Editor GUI `NOT RUN` | **Verified** (interactive GUI: `NOT RUN`) |

---

## 3. Directly Observed Verification Results (`M39-D2.2`)

### 3.1 Debug & Release Builds (`-j 8`)
- Built Debug and Release targets (`KiteEngine`, `KiteCookerLib`, `KiteEditorUI`, `KiteEditor`, `KiteRuntime`, `KiteCooker`, `KiteCookerLintTests`, `KiteM28DecalBufferTests`, `KiteM29ECpuVfxConcurrencyTests`, `KiteM29EGpuSimAndExposedCBVTests`, `KiteM29ERadixSortAndClusteredVFXTests`, `KiteM39GpuParityAndCurvesTests`, `KiteM39DepthCollisionSubEmittersRibbonsTests`, `KiteM39HalfResLightsVectorFieldsTests`, `KiteM39MeshSurfaceBeamDecalTests`) and synchronized `KiteEngine.dll` into `build/Tests/<Config>/`.
- **Result:** All Debug and Release builds exited `0`.

### 3.2 CPU CTest Regression (`-L cpu -j 8`)
- **Suite (`6` tests):** `KiteM39GpuParityAndCurvesTests`, `KiteM39DepthCollisionSubEmittersRibbonsTests`, `KiteM39HalfResLightsVectorFieldsTests`, `KiteM39MeshSurfaceBeamDecalTests`, `KiteM29ECpuVfxConcurrencyTests`, `KiteCookerLintTests`.
- **Debug Result:** **`6/6` PASSED (`100%`)** in **`3.44s`** (`0.10s`, `0.16s`, `0.21s`, `0.16s`, `1.24s`, `3.39s`).
- **Release Result:** **`6/6` PASSED (`100%`)** in **`0.95s`** (`0.06s`, `0.10s`, `0.13s`, `0.07s`, `0.25s`, `0.91s`; post-`ShaderPrewarmer.cpp` `KiteCookerLintTests` re-verified at `3.10s` Debug / `0.90s` Release).

### 3.3 Sequential GPU CTest Regression (`-L gpu -j 1`, D3D12 & Vulkan w/ Validation)
- **Suite (`7` tests):** `KiteM29EGpuSimAndExposedCBVTests`, `KiteM29ERadixSortAndClusteredVFXTests`, `KiteM39GpuParityAndCurvesTests_GPU`, `KiteM39DepthCollisionSubEmittersRibbonsTests_GPU`, `KiteM39HalfResLightsVectorFieldsTests_GPU`, `KiteM39MeshSurfaceBeamDecalTests_GPU`, `KiteM28DecalBufferTests`.
- **Debug Result:** **`7/7` PASSED (`100%`)** in **`80.15s`** (`10.50s`, `8.66s`, `10.11s`, `11.15s`, `9.84s`, `9.06s`, `20.80s`).
- **Release Result:** **`7/7` PASSED (`100%`)** in **`37.42s`** (`5.61s`, `5.01s`, `5.44s`, `5.52s`, `5.41s`, `5.18s`, `5.23s`).
- **Release Verbose `KiteM39MeshSurfaceBeamDecalTests_GPU` (`5.01s`):**
  - **Beam D3D12-vs-Vulkan PSNR:** **`99 dB`**
  - **Decal Forward+ D3D12-vs-Vulkan PSNR:** **`99 dB`**
  - **Decal VisBuffer D3D12-vs-Vulkan PSNR:** **`99 dB`**

### 3.4 Architecture Governance & Strict VFS Runtime Export (`Release`)
- **Architecture Check (`python scripts/check_architecture.py --root .`):** `KITE_ARCH_CHECK PASS` (`Files scanned: 1224; CMake files: 36; 0` violations).
- **Strict VFS Export (`python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output .../scratch/m39_export_verify --configuration Release`):** **`5/5` PASSED** (`empty`, `vehicle`, `spline`, `terrain`, `project` across export, packaged preflight, imports, `dx12`, `vulkan`, and missing-package checks in **`626.44s`**).
- **Interactive Editor GUI:** `NOT RUN`.
