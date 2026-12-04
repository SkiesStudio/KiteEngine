# Milestone 28 Closure Report — Advanced Scene Rendering

**Milestone**: Milestone 28 (`M28` — Phases `57.0`–`57.4`)  
**Status**: **Completed & Verified (`25/25` Canonical Leaves Complete)**  
**Pre-Pause Baseline**: `79c3b90f` (Waves 0–2 & `C28-07.1`)  
**Completion Commits (Wave 3A–Wave 4)**: `eea766cc`, `81e1a020`, `d2990895`, `5d534ff2`, `3f1839c4`, `1af4abc8`, `8cffda69`, `29e0dddc`, `3dc48f13`, `18ff95b3`, plus closure commit on `main`  
**Reviews & Scorecards**:
- [Octahedral Evaluation](M28_OCTAHEDRAL_EVALUATION.md) (`Hold (Cubemap Default)`)
- [Scene Rendering Scorecard](M28_SCENE_RENDERING_SCORECARD.md) (`1,000`-frame `1920x1080` D3D12 + Vulkan soak & validation matrix)

---

## 1. Executive Summary & Promoted M28 Defaults

Milestone 28 completed post-M24/M25/M26/M31/M32 hardening, regression restoration, Studio/Preview diagnostic unification, multi-backend stress testing, packaged `KTPK` v2 export verification, and `1,000`-frame `1920x1080` soak validation across **Direct3D 12** and **Vulkan**:

- **Reflection Probe Storage (`Hold (Cubemap Default)`)**: Octahedral equal-area storage (`Cube N -> Oct 2*N`) remains implemented, validated (`50.9855 dB` @ 1080p, `51.7502 dB` @ 512x288), and selectable per probe, while Cubemap remains the promoted default per [M28_OCTAHEDRAL_EVALUATION.md](M28_OCTAHEDRAL_EVALUATION.md).
- **Decoupled DBuffer Layout**: `DBufferNormal` (`t14, space4`, `R16G16B16A16_FLOAT` / `R16G16` oct normal + `.b` replace weight + `.a` normal opacity) and `DBufferRoughMetal` (`t15, space4`, `R8G8B8A8_UNORM` independent Roughness `.rg` + Metallic `.ba`) with `DecalChannelMask::Metallic`, `OverrideRoughness`, `OverrideMetallic`, M17 `LayerComponent` bitmasking, and `AffectStaticMeshes` / `AffectSkeletalMeshes` receiver filtering (`eea766cc`).
- **Nanite × Decal Convergence**: `VisBufferStage1ExtractWPO` evaluates displaced WPO vertices via `EngineWind` (`b12, space0`) without bloating static Nanite draws (`d2990895`), and `MotionVectorsVisComposite` copies dual-time validity + `g_DecalCorrespondenceHash` (`t8, space8`) into `Velocity`/`MotionPreviousDepth` while skipping redundant `MotionVectorsStage` CPU re-rasterization (`5d534ff2`).
- **Lifecycle & Transient Policy**: `allowAlias = true` enabled across all 5 M28 transient targets in `RHISceneRendererPasses.cpp` (ready for M29B placed-heap qualification), `CaptureViewStateGuard` isolates main-view decal/route state from sub-captures, and `m_DecalViewHistories` keys on `(viewKey, width, height)` with clean `RetireView(viewKey)` teardown (`81e1a020`).
- **Invariant Engine/Editor Source**: `git diff --stat 3dc48f13..HEAD` shows zero changes to `Engine/`, `Editor/`, `Tools/`, `scripts/`, or `Test_M28ContractAndPolicy`..`Test_M28CompatAndLifecycle` after the commit-9 baseline; only `Test_M28AcceptanceAndScorecard.cpp` (GPU boost warmup refinement) and closure/scorecard docs changed thereafter.

---

## 2. Canonical 25-Leaf Audit (`C28-01.1`..`C28-09.3`)

| Leaf | Commit(s) | Production Callers / Owning Modules | Verified Evidence | Verdict |
|---|---|---|---|---|
| **C28-01.1** (`space4` ABI, `t8 space8`, `PrefilterInfo`) | `79c3b90f`, `eea766cc`, `81e1a020`, `5d534ff2` | `Engine/Core/include/Kite/Types.hpp`, `Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp`, `VisMaterialEvaluate.hlsl`, `VisDeferredLighting.hlsl`, `ForwardPBR.hlsl` | `KiteM28ContractAndPolicyTests` (`cpu`), `ValidateM28PassOrder`, `< 64` Root DWORD contracts | **PASS** |
| **C28-01.2** (`DecalData.hpp`, DBuffer formats, `GPUInstanceData`) | `79c3b90f`, `eea766cc`, `81e1a020` | `Engine/Renderer/include/Kite/DecalData.hpp`, `RHISceneRendererPasses.cpp`, `SceneDrawListBuilder.cpp` | `KiteM28ContractAndPolicyTests` (`160B` `GPUDecalVolume`, `256B` constants, `Metallic` / override bits) | **PASS** |
| **C28-02.1** (`DecalVolumeComponent`, codecs, Prefab/Undo) | `79c3b90f`, `eea766cc` | `Engine/Scene/include/Kite/DecalComponents.hpp`, `Engine/Scene/src/SceneComponentCodecs.cpp`, `Engine/UI/src/CustomComponentInspectors_Rendering.cpp` | `KiteM28ContractAndPolicyTests`, `ReflectionAndSerializationTests`, `KiteM28CompatAndLifecycleTests` | **PASS** |
| **C28-02.2** (`ValidateDecalMaterialEligibility`, `CookGraphBuilder`, `SceneExtraction`) | `79c3b90f`, `eea766cc` | `Engine/Asset/src/MaterialGraphHLSL.*`, `Engine/SceneRendering/src/SceneExtraction.cpp`, `Engine/Cooker/src/CookGraphBuilder.cpp` | `KiteM28ContractAndPolicyTests`, `KiteM28DecalBufferTests`, `KiteM28RouteUnificationTests` | **PASS** |
| **C28-03.1** (Probe/GTAO/DDGI SRVs, SSR/Planar post-decal parity) | `79c3b90f`, `3f1839c4` | `Engine/SceneRendering/src/VisibilityBufferPass.cpp`, `EnvironmentCoordinator.cpp`, `SSRPass.cpp`, `PlanarReflectionPass.cpp`, `VisDeferredLighting.hlsl` | `KiteM28ReflectionProbesTests`, `KiteM28AcceptanceAndScorecardTests` (`M28_IntegratedSceneUnification`) | **PASS** |
| **C28-03.2** (Probe capture guards, `FilterCaptureWorld`, LRU, `KTPK` v2) | `79c3b90f`, `81e1a020`, `3f1839c4` | `Engine/SceneRendering/src/Passes/CaptureCoordinator*.cpp`, `CaptureCoordinatorInternal.hpp`, `ReflectionCapturePass.cpp` | `KiteM28ReflectionProbesTests`, `KiteM28RouteUnificationTests` | **PASS** |
| **C28-04.1** (`OctahedralPrefilter.hlsl`, border gutters, fallback) | `79c3b90f`, `3f1839c4` | `Engine/Resources/Shaders/OctahedralPrefilter.hlsl`, `ReflectionProbeCommon.hlsli`, `CaptureCoordinator_Prefilter.cpp` | `KiteM28ReflectionProbesTests`, `KiteM28OctahedralEvalTests` (`PSNR = 50.9855–51.7503 dB`) | **PASS** |
| **C28-04.2** (Frozen Octahedral vs Cubemap A/B evaluation) | `3f1839c4` | `Tests/src/Test_M28OctahedralEval.cpp`, `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md` | `KiteM28OctahedralEvalTests` + `--full-eval` report archiving `Hold (Cubemap Default)` | **PASS** |
| **C28-05.1** (Stage 1 receiver prepass + zero-decal bypass) | `79c3b90f`, `d2990895`, `3f1839c4` | `GeometrySurfacePass.cpp`, `VisibilityBufferScenePass.cpp`, `ForwardOpaquePass.cpp`, `VisBufferStage1Extract.hlsl` | `KiteM28DecalBufferTests`, `KiteM28AcceptanceAndScorecardTests` | **PASS** |
| **C28-05.2** (`DecalBufferPass`, `DecalTileCullCS`, `DecalProjectCS`) | `79c3b90f`, `eea766cc`, `3f1839c4` | `Engine/SceneRendering/src/Passes/DecalBufferPass.cpp`, `DecalTileCullCS.hlsl`, `DecalProjectCS.hlsl` | `KiteM28DecalBufferTests`, `KiteM28AcceptanceAndScorecardTests` (`0.145–0.189 ms` @ 1080p) | **PASS** |
| **C28-05.3** (Shared `ApplyDecalDBuffer` across VisBuffer & Forward+) | `79c3b90f`, `eea766cc`, `5d534ff2` | `DecalCommon.hlsli`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `VisMaterialEvaluate.hlsl`, `VisMaterialGraphEvaluate.hlsl`, `VisBufferResolve.hlsl` | `KiteM28DecalBufferTests`, `KiteM28AcceptanceAndScorecardTests` (`66.1079 dB` Vis vs Fwd) | **PASS** |
| **C28-06.1** (Ping-pong `DecalCorrespondenceHash`, TAA, RT boundary) | `79c3b90f`, `81e1a020`, `5d534ff2` | `DecalBufferPass.cpp`, `DecalClearCorrespondenceCS.hlsl`, `Velocity.hlsl`, `TAA.hlsl`, `RHISceneRenderer.cpp` | `KiteM28DecalBufferTests`, `KiteM28CompatAndLifecycleTests` (`RetireView`, `>0 -> 0` clear) | **PASS** |
| **C28-06.2** (Editor Decal Inspector, Gizmos, M20 orientation helper) | `79c3b90f`, `eea766cc` | `CustomComponentInspectors_Rendering.cpp`, `ViewportGizmos.cpp`, `DecalProjectionHelper.*` | `KiteM28ContractAndPolicyTests` + Engine/UI compile (`NOT RUN`: interactive mouse session) | **PASS** |
| **C28-06.3** (`.kiteshader` prewarm & packaged `KTPK` v2 Runtime parity) | `79c3b90f`, `5d534ff2`, `3dc48f13` | `Engine/Cooker/src/ShaderPrewarmer.cpp`, `Engine/RHI/RHIShaderLibrary`, `scripts/verify_runtime_export.py` | `verify_runtime_export.py build/Editor/Release/KiteEditor.exe --configuration Release` (`5/5 PASS`) | **PASS** |
| **C28-07.0a** (Decouple `Metallic`/`Roughness`, M17 layers, Static/Skeletal, `EffectiveSortOrder`) | `eea766cc`, `3f1839c4` | `Types.hpp`, `DecalData.hpp`, `DecalComponents.hpp`, `SceneExtraction.cpp`, `DecalCommon.hlsli`, `DecalProjectCS.hlsl`, `CustomComponentInspectors_Rendering.cpp` | `KiteM28ContractAndPolicyTests`, `ReflectionAndSerializationTests`, `KiteM28DecalBufferTests` (D3D12 & Vulkan) | **PASS** |
| **C28-07.0b** (`allowAlias = true`, full `CaptureViewStateGuard`, `(viewKey, w, h)` / `RetireView`, `M28PassKind`) | `81e1a020`, `29e0dddc` | `GeometryVisibilityPolicy.hpp/.cpp`, `RHISceneRenderer.hpp/.cpp`, `RHISceneRendererPasses.cpp`, `CaptureCoordinator*.hpp` | `KiteM28ContractAndPolicyTests`, `KiteM28RouteUnificationTests`, `KiteM28CompatAndLifecycleTests`, `check_architecture.py` | **PASS** |
| **C28-07.0c** (`VisBufferStage1ExtractWPO` + `MotionVectorsVisComposite`) | `d2990895`, `5d534ff2` | `VisBufferStage1ExtractWPO.hlsl`, `MotionVectorsVisComposite.hlsl`, `VisibilityBufferPass.cpp`, `GeometrySurfacePass.cpp`, `MaterialGraphProgram.cpp`, `ShaderPrewarmer.cpp` | `KiteM26ResolveAndMaterialsTests`, `KiteM28DecalBufferTests`, `KiteM28ContractAndPolicyTests` | **PASS** |
| **C28-07.0d** (Restore lean `KiteM28*` CTest suite + `M28_OCTAHEDRAL_EVALUATION.md`) | `3f1839c4` | `Tests/CMakeLists.txt`, `Test_M28ContractAndPolicy.cpp`, `Test_M28ReflectionProbes.cpp`, `Test_M28OctahedralEval.cpp`, `Test_M28DecalBuffer.cpp` | Debug & Release CTest on D3D12 & Vulkan (`0` `[NRI Error]`) | **PASS** |
| **C28-07.1** (Validate Material Graphs across `Auto` VisBuffer, Forward+, Refractive) | `79c3b90f`, `1af4abc8`, `3dc48f13` | `RHISceneRendererPasses.cpp`, `VisibilityBufferScenePass.cpp`, `SceneDrawListBuilder.cpp`, `VFXTranslucentPass.cpp` | `KiteM28RouteUnificationTests` (`PSNR = 68.4566 dB`), `KiteM28AcceptanceAndScorecardTests` | **PASS** |
| **C28-07.2** (Studio/Preview M28 diagnostics + sub-capture isolation) | `1af4abc8` | `AssetPreviewPanel.cpp`, `MaterialGraphStudioPanel*.cpp`, `RenderService.cpp`, `RHISceneRendererPasses.cpp` | `KiteM28RouteUnificationTests` (`PSNR = 100 dB` Main View pre/post sub-capture, Debug & Release) | **PASS** |
| **C28-08.1** (`CPUForward` compat, round-trip persistence, `Canvas2D`/`rt://`, Telemetry) | `8cffda69` | `SceneRenderBridge`, `Tests/src/Test_M28CompatAndLifecycle.cpp` | `KiteM28CompatAndLifecycleTests` (`53.366 dB` CPUForward parity, `100 dB` Canvas2D/`rt://`, 31 GPU passes) | **PASS** |
| **C28-08.2** (Downgrades, live hot-reload, invalid edits, resize, `RetireView`, `DeviceEpoch`) | `29e0dddc` | `RenderBackendPolicy`, `RHISceneRenderer.cpp`, `Tests/src/Test_M28CompatAndLifecycle.cpp` | `KiteM28CompatAndLifecycleTests` (Debug & Release D3D12/Vulkan, `0` `[NRI Error]`) | **PASS** |
| **C28-09.1** (Section 4 Matrix, `verify_runtime_export.py`, GPU PNG captures) | `3dc48f13` | `Tests/src/Test_M28AcceptanceAndScorecard.cpp`, `scripts/verify_runtime_export.py` | `KiteM28AcceptanceAndScorecardTests`, `verify_runtime_export.py --configuration Release` (`5/5 PASS`), PNG captures inspected | **PASS** |
| **C28-09.2** (`1,000`-frame `1920x1080` soak & `M28_SCENE_RENDERING_SCORECARD.md`) | `18ff95b3` | `Tests/src/Test_M28AcceptanceAndScorecard.cpp`, `docs/reviews/M28_SCENE_RENDERING_SCORECARD.md` | `1,000`-frame Release 1080p soak (`472.75 s`, `mem_delta_bytes=0`, D3D12 `0.189 ms` / VK `0.145 ms` DecalBuffer) + Release/Debug CTest (`0` `[NRI Error]`) | **PASS** |
| **C28-09.3** (Final audit, `M28_CLOSURE_REPORT.md`, `PLAN.md` & `ROADMAP.md`) | Closure commit | `docs/reviews/M28_CLOSURE_REPORT.md`, `PLAN.md`, `ROADMAP.md` | Full 25-leaf audit + `python scripts/check_architecture.py --root .` (`PASS`) | **PASS** |

---

## 3. Final Verification & Explicit Scope Ledger

### 3.1 Verification Executed on Current Final Code State
- **Post-final-edit tests after `18ff95b3` (zero edits to `Engine/`, `Editor/`, `Tools/`, `scripts/`, or `Test_M28ContractAndPolicy..CompatAndLifecycle` since `3dc48f13`)**:
  - `.\build\Tests\Release\KiteM28AcceptanceAndScorecardTests.exe --soak --frames 1000 --width 1920 --height 1080 --no-validation` -> **PASS** (`472.75 s`, D3D12 + Vulkan, `mem_delta_bytes = 0`, `DecalBufferPass` `0.18944 ms` DX12 / `0.145408 ms` VK).
  - `.\build\Tests\Release\KiteM28AcceptanceAndScorecardTests.exe --backend d3d12 --frames 16 --width 1920 --height 1080` (`EnableValidation = true`) -> **PASS** (`0` `[NRI Error]`).
  - `.\build\Tests\Release\KiteM28AcceptanceAndScorecardTests.exe --backend vulkan --frames 16 --width 1920 --height 1080` (`EnableValidation = true`) -> **PASS** (`192.72 s`, `0` `[NRI Error]`).
  - `ctest --test-dir build -C Release -R "^KiteM28AcceptanceAndScorecardTests$" --output-on-failure -V -j 1` -> **PASS** (`307.22 s`, D3D12 + Vulkan `validation=1`, `0` `[NRI Error]`).
  - `ctest --test-dir build -C Debug -R "^KiteM28AcceptanceAndScorecardTests$" --output-on-failure -V -j 1` -> **PASS** (`326.78 s`, D3D12 + Vulkan `validation=1`, `0` `[NRI Error]`).
- **Pre-`18ff95b3` tests on unchanged engine/packaging targets**:
  - `KiteM28ContractAndPolicyTests`, `KiteM28ReflectionProbesTests`, `KiteM28OctahedralEvalTests`, `KiteM28DecalBufferTests`, `KiteM28RouteUnificationTests`, and `KiteM28CompatAndLifecycleTests` passed in Debug & Release across commits `eea766cc`..`3dc48f13` (`0` `[NRI Error]`).
  - `python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --configuration Release` -> **`5/5 PASS`** (`empty`, `vehicle`, `spline`, `terrain`, `project`; verified at `3dc48f13` with identical `Engine/`, `Editor/`, `Tools/` sources).
  - `python scripts/check_architecture.py --root .` -> **`KITE_ARCH_CHECK PASS`** (`0` violations).

### 3.2 `NOT RUN` & `DEFERRED` Ledger
- **Interactive Desktop GUI (`KiteEditor` manual interactive viewport/inspector mouse session)**: **`NOT RUN`** *(mitigated by programmatic headless Editor Preview/Studio panel tests, `KiteM28RouteUnificationTests`, `verify_runtime_export.py` `5/5`, and inspected headless GPU PNG captures across all 3 frozen `M28_*` fixtures)*.
- **Live `M16 RT-On` Hardware Ray-Traced Hit Integration (`RT-08D`)**: **`DEFERRED (pending M16 RT)`** *(contract/boundary policies verified under `RT Off + raster fallback`, preserving `Stage1GeomNormal` origin-bias separation and secondary-hit material routing)*.
- **Runtime Placed-Heap Aliasing Activation (`SupportsTransientResourceAliasing`)**: **`HANDED OFF TO M29B`** *(M28 declared `allowAlias = true` on all 5 M28 transient targets in `RHISceneRendererPasses.cpp`; runtime telemetry currently records `transient_uses_aliasing=0` / `~183 MiB` peak @ `1920x1080` until M29B qualifies driver placed heaps in `RHIDevice.cpp`)*.

---

## 4. Handoff to Milestone 29 (`VSM`), Milestone 29B (`RDG`), and Milestone 30 (`Master Rollout`)

- **Frozen M28 Regression Fixtures**: `M28_ProbeParityAndOctahedral`, `M28_LayeredDecalsAndMasks`, and `M28_IntegratedSceneUnification` in `Tests/src/Test_M28AcceptanceAndScorecard.cpp` are frozen for M29 (VSM shadow compatibility on decal receivers and WPO foliage/meshes) and M30 (master multi-backend parity + quality preset qualification).
- **Space4 & Transient Contracts**: `space4` (`t0..t15`) float SRVs and `t8, space8` / `u11..u12, space2` contracts remain frozen (`0` added D3D12 Root DWORDs); all 5 M28 transient targets have `allowAlias = true` ready for M29B placed-heap activation.
