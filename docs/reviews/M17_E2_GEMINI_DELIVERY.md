# Milestone 17 (`M17-E2`) — Implementer Delivery & Verification Report

- **Date:** 2026-11-25
- **Branch / Worktree:** `feat/m17-core-systems` (`D:/WorkSpace/AxleEngine-m17-core`)
- **Stage Status:** **Stage 1 (`M17-A1`..`B2`) & Stage 2 Implementer Delivery (`M17-C1`..`E2`) DELIVERED & VERIFIED**; **Stage 2 (`M17-E3`) Independent Codex Closure PENDING** under [WORKING_PROTOCOL.md](../agents/WORKING_PROTOCOL.md).
- **Verified Code Freeze HEAD:** `08d3394a19475b53a3ee53d02813ddf76a49ba44` (`fix(m17-e2): avoid aliasing MainViewTargets onto secondary overlay views`)

---

## 1. Delivered Commit History (`M17-A1` through `M17-E2`)

| Checkpoint | Commit SHA | Summary |
| --- | --- | --- |
| `M17-A1` | `35b05103` | Stripped `OnImGuiRender`, severed script ImGui linkage (`ABI v5`), purged `<Axle/Vehicle.hpp>` fixture scripts, locked Zero-ImGui enforcement in `check_architecture.py` & `architecture_rules.json` |
| `M17-A2` | `45b44027` | Deleted `UICanvasImGuiRenderer` across all 3 Editor surfaces, fixed Vulkan/GL GPU `CanvasRenderer`, stripped Canvas/Runtime/Gauge hardcodes, added `SceneRuntimeControl` & owner-scoped `UIDataContext` actions |
| `M17-B1` | `88085961` *(merged to `main` in `a1c0b7f7`)* | Replaced `NativeScriptComponent` with UB-free `ScriptStackComponent` / `ScriptFieldAccessor`, `OnUpdate`/`OnFixedUpdate`, full 6-type field persistence, `EntityRef` UUID remap, and pre-`FreeLibrary` teardown barrier |
| `M17-B2` | `79556cce` | Extracted Editor-only `Axle::ScriptTooling`, isolated per-project `<ProjectRoot>/Intermediate/Scripts/`, enforced strict project-switch isolation, verified shipping `/OPT:REF` parity across `.hpp`/`.cpp` scripts |
| `M17-C1` | `e19a525a` | Implemented `EntityStateComponent` hierarchy + Jolt `RemoveBody`/`AddBody`, 64-layer Jolt + 32x32 collision matrix (`LayerComponent`), and `GameplayTagComponent` |
| `M17-C2` | `dc1f05a2` | Implemented deterministic `PhysicsContactCollector` (`CharacterVirtual` + synthetic exit), double-buffered `SceneEventBus` (`maxDrainDepth = 4`), DLL-bridged `InputActionMap`, possession, and `PrefabInstanceComponent` |
| `M17-D1` | `06b2eb93` | Expanded `CameraComponent`, fixed Roll/Scale camera math, implemented GPU `ViewportRect`/`ClearMode`/`CameraPiP`/`SecondaryCamera` across `RHISceneRenderer` & OpenGL + `RuntimeRenderTargetRegistry` |
| `M17-D2` | `19aa5301` | Implemented layer-filtered `PhysicsScene::CastRay`/`SphereCast`, `SpringArmComponent`, `CameraFollowComponent`, `CameraShakeComponent`, `CameraDirector`, `SceneAudioBridge` fallback, and Play host cutover |
| `M17-E1` | `0278700c` | Implemented stylized Camera/SpringArm gizmos (`ViewRequest::ExtraDebugLines`), `CameraPiP` preview inset (`RenderViewKind::CameraPiP`), child-aware Pilot + Eject, `F` Frame Selected, `Alt+LMB` Orbit, `MMB` Pan, `RMB+Wheel` Fly Speed + HUD |
| `M17-E2` fix | `08d3394a` | Fixed secondary-overlay `ViewTargets` aliasing in `CameraDirector::SubmitViews` (`ovReq.ViewTargets = nullptr`) and added `RenderService` swapchain fallback (`m_DefaultMainTargets`) for headless/runtime overlays |

---

## 2. Final `E2` Integration Fix Verified at `08d3394a`

During the M17-E2 multi-camera Play capture (`MainCamera` + sub-rect `ClearDepthOnly` `OrthoOverlayCam`), `EditorCapture_DX12` initially logged `View target configuration does not match canonical ViewTargetContract policy`.
- **Root Cause:** `CameraDirector::SubmitViews` aliased `params.MainViewTargets` onto secondary overlay requests whose non-destructive clear mode (`ClearDepthOnly`/`DontClear`) legitimately strips post-processing in `RHISceneRenderer`.
- **Resolution (`08d3394a`):** [CameraDirector.cpp](../../Engine/Scene/src/CameraDirector.cpp) sets `ovReq.ViewTargets = nullptr` so `RHISceneRenderer` uses per-key `m_KeyedImplicitViews` targeting `MainColorTarget` + `MainDepthTarget`, while [RenderService.cpp](../../Engine/Scene/src/RenderService.cpp) binds `m_DefaultMainTargets` (`Color`/`Depth`) onto `SecondaryCamera` requests when swapchain-hosted (`RuntimeLayer`).

---

## 3. Post-Fix Verification Matrix (`08d3394a`, Re-run After Last Code Edit)

All commands below executed cleanly under `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`.

### 3.1. Architecture Boundaries & Include Leakage Audit
- `python scripts/check_architecture.py`: **PASS** (`Files scanned: 675; CMake files: 26`, `AXLE_ARCH_CHECK PASS`).
- `git grep -n "Vehicle\.hpp" -- Engine/ Runtime/ Editor/ Samples/ Tests/`: **PASS** (`0` matches).
- `git grep -n "imgui\.h" -- Engine/Scene/ Engine/UI/include/Axle/UI/ Engine/UI/src/UI2D/ Runtime/ Engine/Scripts/`: **PASS** (`0` matches).

### 3.2. Debug & Release CTest Suites (19/19 PASS in Both Configs)
Regex filter executed in both `Debug` (70.58s) and `Release` (49.87s):
`ProjectScriptBoundaryTests`, `ScriptLifecycleReviewTests`, `ScriptPersistenceAndReflectionUnitTests`, `Canvas2DAndUIBridgeUnitTests`, `ActorGameplayUnitTests`, `CameraFoundationUnitTests`, `CameraDirectorUnitTests`, `EditorCameraUXUnitTests`, `ArchitectureBoundaryChecks`, `ArchitectureForbiddenEdgeFixture`, `SceneMutationUnitTests`, `SceneDataUnitTests`, `SceneDataBoundaryTests`, `SharedRuntimePhasesUnitTests`, `SimulationClockUnitTests`, `EditorCutoverUnitTests`, `RuntimeProductParityUnitTests`, `FoundationUnitTests`, `RenderUnitTests`.
- **Debug:** `19/19 Passed` (`0` failed).
- **Release:** `19/19 Passed` (`0` failed).

### 3.3. Release GPU, Canvas2D & Multi-Backend Visual Capture Evidence
- `AxleCameraFoundationTests.exe --gpu=dx12` / `--gpu=vulkan`: **PASS** (`[PASS] CameraFoundationTests`, `0` `[NRI Error]`).
- `AxleCameraDirectorTests.exe --gpu=dx12` / `--gpu=vulkan`: **PASS** (`[PASS] CameraDirectorTests`, `0` `[NRI Error]`).
- `AxleEditorCameraUXTests.exe --gpu=dx12` / `--gpu=vulkan`: **PASS** (`[PASS] EditorCameraUXTests`, `0` `[NRI Error]`).
- `AxleRenderServiceTests.exe dx12 canvas` / `vulkan canvas` / `gl canvas`: **PASS** (`OPT05 RenderService PASS` across all 3 backends, `0` `[NRI Error]`).
- `AxleRuntimeRenderTests.exe dx12` / `vulkan` / `gl`: **PASS** (`OPT05 Runtime PASS` across all 3 backends, `0` `[NRI Error]`).
- Editor Multi-Camera + PiP + Gizmo Capture Plans (`m17_camera_ux.axlescene` with `MainCamera` + sub-rect `OrthoOverlayCam`):
  - **D3D12** (`AxleEditor.exe --rhi=dx12 --capture-plan=build/m17_e2_captures/plan_dx12.txt`): **PASS** (`VISUAL_CONSOLE infos=179 warnings=0 errors=0 okViews=31 failedViews=0`, `0` `[NRI Error]`; `edit_pip_viewport_dx12.png`: `1103x610`, `nonFinite=0`, `nonBlack=672830`, `min=0.124023`, `max=1`, `meanLuma=0.813934`; generated `edit_pip_editor_dx12.png`, `play_director_dx12.png`, `play_ejected_dx12.png`).
  - **Vulkan** (`AxleEditor.exe --rhi=vulkan --capture-plan=build/m17_e2_captures/plan_vulkan.txt`): **PASS** (`VISUAL_CONSOLE infos=179 warnings=0 errors=0 okViews=31 failedViews=0`, `0` `[NRI Error]`; `edit_pip_viewport_vulkan.png`: `1103x610`, `nonFinite=0`, `nonBlack=672830`, `min=0.124023`, `max=1`, `meanLuma=0.8139`; generated `edit_pip_editor_vulkan.png`, `play_director_vulkan.png`, `play_ejected_vulkan.png`).
  - **OpenGL `--capture-plan` scope note:** `AxleEditor.exe --rhi=opengl --capture-plan=...` exited `1` because `VisualCapture` requires a native `ApplicationRenderContext` (`VisualCapture: missing ApplicationRenderContext`); OpenGL Canvas2D & Runtime rendering parity was verified directly via `AxleRenderServiceTests gl canvas` and `AxleRuntimeRenderTests gl`.

### 3.4. Startup, Simulation & Shipping Runtime Export Parity (Release)
- `AxleEditor.exe --verify-empty-startup --rhi=dx12`: **PASS** (`0 entities, 0 assets, no start scene; 5 UI frames`).
- `AxleEditor.exe --verify-simulation --rhi=dx12` & `--rhi=vulkan`: **PASS** (`PRODUCT_SIM_PASS` at `30`, `60`, `144` Hz, `0` `[NRI Error]`).
- `AxleRuntime.exe --project=Samples/Sandbox/Sandbox.axleproj --verify-simulation --rhi=dx12` & `--rhi=vulkan`: **PASS** (`PRODUCT_SIM_PASS` at `30`, `60`, `144` Hz, `0` `[NRI Error]`).
- `python -u scripts/verify_runtime_export.py build/Editor/Release/AxleEditor.exe --cases project --configuration Release --output build/m17_e2_export`: **PASS** (`project-export 0`, `project-packaged-preflight 0`, `project-imports 0`, `project-dx12 0`, `project-vulkan 0`, `project-missing-package 1`, `Selected static Runtime exports and detached native startup: PASS`).

---

## 4. Handoff State for `M17-E3` (Codex Independent Closure)

- Code source for M17 is frozen at `08d3394a` (followed only by documentation/report commits on `feat/m17-core-systems`).
- `M17-E3` consolidated frozen-source review, any Codex-requested verification/repairs, and final closure sign-off before opening `M18`–`M25` remain **OPEN** for Codex per [WORKING_PROTOCOL.md](../agents/WORKING_PROTOCOL.md).
