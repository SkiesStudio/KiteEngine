# Milestone 20 (`M20`) — Visual FX Studio, GPU Particles & Unified Material Self-Review and Closure Report

- **Scope:** `M20-01.1` .. `M20-11.3` (`26` atomic checklist requirements across Phases `49.1`, `49.2`, and `49.3`, delivered in `20` checkpoints `M20-A1.1`..`M20-D1.3` after frozen `M20-A0`)
- **Baseline Predecessor:** Executed on `main` atop completed **M16 Material Graph Studio (`6b189a10`)**, **M17 Core Systems (`2661fc38`)**, **M18 Canvas2D**, and **M19 Skeletal Animation (`e549789f` / `0eef2773`)**
- **Commit Range:** `5803c1c3`..`bab5200f` (`M20-A0`) -> `8103030f` (`M20-A1.1`) .. `273a4281` (`M20-D1.2`) -> `a054ded5` (`M20-D1.3` Unicode `AssetDSL.hpp` repair) + this Closure Commit
- **Verified Hardware / Platforms:** `NVIDIA GeForce RTX 3070` (`8232 MB VRAM`), Windows (`16` logical threads); Direct3D 12 (`DXIL` SM 6.0 via `DXC`), Vulkan 1.3 (`SPIR-V` via `DXC`), OpenGL `4.5` CPU compatibility route
- **Review Policy & Governance:** Consolidated self-review and final repair verification completed locally by **Gemini** per user directive to complete Milestone 20 through `M20-D1.3`; independent **Codex** acceptance review remains pending per [`WORKING_PROTOCOL.md`](../agents/WORKING_PROTOCOL.md) and is requested via `DELIVERY` in [`CODEX_GEMINI_EXCHANGE.json`](../agents/CODEX_GEMINI_EXCHANGE.json).
- **Deferred Scope Note:** Hardware **M16 Ray Tracing (`RT-01`..`RT-09`)** remains deferred per [`ROADMAP.md`](../../ROADMAP.md); live VFX ray-tracing BLAS/TLAS checks stay explicitly marked **`NOT RUN (Deferred)`**.
- **Closure Status:** **Completed & Self-Reviewed at `a054ded5` + Closure Commit** — zero `MISSING` or `FAIL` items across `M20-01`..`M20-11`.

---

## 1. Consolidated Commit Ledger (`5803c1c3` .. `a054ded5`)

Twenty-two code/architecture/benchmark/repair commits form the Milestone 20 implementation ledger prior to this closure commit (alongside incremental exchange status commits on `docs/agents/CODEX_GEMINI_EXCHANGE.json`):

| Order | Commit | Checkpoint / Track | Primary Scope Delivered |
| :---: | :--- | :--- | :--- |
| `01` | `5803c1c3`..`bab5200f` | `M20-A0` | Clean-slate v2 `ARCHITECTURE.md` & `PLAN.md` (`5` waves / `20` checkpoints), RHI CBV/64B particle/UAV barrier contracts, repository caller migration map |
| `02` | `8103030f` | `M20-A1.1` | Isolate `AssetInspector::ClearTexturePreview` D3D12 regression, decouple pure-CPU `Axle::VFX` (`Core` + `Asset` only), register standalone `AxleVFXCoreTests` |
| `03` | `72321bcf` | `M20-A1.2` | Purge `.axle_vfx`/`.vfx`/`.axlevfx` & `ParticleEmitterSerializer`, implement `.axleasset` v3 `VFXAssetCodec`, VFS mesh CDFs, migrate fixtures |
| `04` | `6349952a` | `M20-A1.3` | Cut over to clean `VFXComponent`, `SceneVFXSystem`, `VFXResourceCache`, shared `BlockText` scene/assembly codec, and refactored `CharacterVFX` |
| `05` | `42956330` | `M20-A2.1` | Counter-based `VFXHashPRNG`, persistent `ParticleUID`, `VFXParameterSampler` + `1D RGBA16F` LUT packer, `CompiledVFXProgram` + `VFXBytecodeVM`, typed Blackboard overrides |
| `06` | `e10d8845` | `M20-A2.2` | `RateOverDistance` continuity/teleport cuts, motion curves/orbital/CurlNoise/force fields, shared `VFXTransportController` deterministic `Seek` replay |
| `07` | `8dd8d672` | `M20-B1.1` | Bounded Jolt/primitive collision budgets, acyclic `Birth`/`Collision`/`Death` sub-emitter routing, M19 socket/marker sync, ABI-v5 `ScriptableEntity` + `SceneEventBus` API |
| `08` | `fcfdbbfc` | `M20-B2.1` | VFS DXC `IDxcIncludeHandler`, SM 6.0 `space7` vertex-pulling `VFXTranslucentPass` (flat billboards), `GLVFXCompatibilityAdapter`, legacy particle pass/test cutover |
| `09` | `75142406` | `M20-B2.2` | 8 `Particle*` stage nodes in M16 `MaterialGraph` (`BuiltinMaterialNodes.cpp`, `MaterialSurface.hlsl`) & `VFXTranslucentPass` graph execution |
| `10` | `c050f9fa` | `M20-B2.3` | Native `VFXRibbonBuilder` (`48B VFXRibbonNode` at `t2, space7`), 64B `RHIVertex3D` indexed mesh particles (`ShadowPass` + `RHIObjectPicker`), linear-space Flipbook |
| `11` | `7c4633eb` | `M20-B3.1` | Conservative bounds, frustum/distance culling, `VFXSignificanceTier`, generation-safe `VFXInstancePool`, per-instance/scene caps, `VFXRuntimeTelemetry` |
| `12` | `6255c206` | Build Optimization | Hazel-style layered PCH, split domain `*Components.hpp` headers, MSVC `/MP`, Ninja Multi-Config + `sccache` support |
| `13` | `900421a8` | `M20-B4.1` | Activate multi-tab `WorkspaceTabKind::VFX` (`VFXStudioPanel` `Stack` & `Diagnostics`), `AssetInspector`/`EntityInspector`/`ContentBrowserPanel`/`AssemblyEditorPanel`, `PluginWorkflow` cutover |
| `14` | `56996917` | `M20-B4.2` | `VisualCapture` VFX Studio commands, `AssetCooker` VFX dependency closure & `EditorOnly` strip, VFS pass shader loading, `AxleDetachedRuntimeVFXTests` |
| `15` | `bc823b5d` | `M20-C1.1` | `RenderGraph::BeginPass` pre-pass buffer barriers, graph-validated `RecordDrawIndexedIndirect`, `RHIIndirectCommandBatch` (`CountBuffer` & `FixedCount`), `AxleRHIIndirectTests` |
| `16` | `48d08b42` | `M20-C2.1` | `VFXGpuInstancePool`, `VFXSimulationPass`, CPU->GPU spawn bridge, explicit `Auto`/`CPU`/`GPU` route resolution, `512K` additive indirect draw |
| `17` | `dca09716` | `M20-C2.2` | `VFXViewPreparePass` per-view tiled bitonic GPU sort (`128K` alpha), multi-camera isolation (`Main + CameraPiP + Preview`), async telemetry, `DeviceEpoch`/resize/rewind stress |
| `18` | `c4333e36` | `M20-C3.1` | `VFXHlslGenerator`, async worker `VFXCompileQueue`, RHI owner-thread PSO finalization, `VFXReadyGeneration` zero-blanking retention, deterministic `PrewarmKey` export |
| `19` | `cb8ca265` | `M20-C3.2` | `VFXStudioPanel` `Graph` Mode on `NodeCanvasWidget`, node-level diagnostics `(NodeId, PinId, DiagnosticCode)`, `vfx_flush_compile` capture command |
| `20` | `f14bbfd2` | `M20-D1.1` | 3 canonical fixtures (*Smoke & Fire*, *Moving Ribbon Trail*, *M19 Socket Impact & Mesh Debris*), negative fixtures, `PhysicsDebugOverlay` deferred upload fix, `verify_runtime_export.py` & Editor captures |
| `21` | `5ba02ed0` | `M20-D1.2` (prep) | Restore clean `AxleAllTests` Debug/Release build (`AnimationCoreTestMain.cpp`, `Test_Milestone5.cpp`, `Test_Milestone9.cpp`, `RHIMaterialConstants.hpp`, `VFXRenderTypes.hpp`, `PrimitiveMain.cpp`, `Test_BuildWorkflow.cpp`) |
| `22` | `273a4281` | `M20-D1.2` | `AxleVFXBenchmarkTests`, zero-alloc steady-state fixes (`VFXProgramIR`, `SceneEventBus`, `ParallelECS`, `SceneExtension`, `VFXFixedName`, `SceneVFXSystem`), [`M20_D1_2_BENCHMARK_SCORECARD.md`](M20_D1_2_BENCHMARK_SCORECARD.md) |
| `23` | `a054ded5` | `M20-D1.3` (repair) | Use `PathToUtf8(filepath)` in `AssetDSL::{PeekAssetKindFromFile,ParseFile,SaveFile}` overloads (`AssetDSL.hpp`) fixing Unicode cook failure caught by `PluginSessionTests` |

---

## 2. Atomic Requirement Traceability Matrix (`M20-01.1` .. `M20-11.3`)

Every atomic checklist requirement in [`PLAN.md`](../milestones/MILESTONE_20_VFX/PLAN.md) (`26` items across `M20-01`..`M20-11`) is verified against landed code and directly observed test evidence:

| ID | Requirement Summary | Primary Commits | Key Code Entry Points | Verified Evidence & Suites | Status |
| :--- | :--- | :--- | :--- | :--- | :---: |
| `M20-01.1` | `AssetInspector` D3D12 regression isolated; pure-CPU `Axle::VFX`; `AxleVFXCoreTests` | `8103030f` | `Engine/VFX/CMakeLists.txt`, `scripts/architecture_rules.json`, `Tests/src/Test_AssetInspectorLifetimeGPU.cpp` | `check_architecture.py` (`PASS`), `AxleAssetInspectorGPUTests` (`PASS`), `AxleVFXCoreTests`, `VehicleAudioVFXTests` | **PASS** |
| `M20-01.2` | Purge `.axle_vfx`/`.vfx`/`.axlevfx`; `.axleasset` v3 `VFXAssetCodec`, AF-01 UUIDs, VFS mesh CDFs, typed dependencies | `72321bcf`, `56996917`, `a054ded5` | `Engine/VFX/include/Axle/VFXAssetCodec.hpp`, `Engine/Asset/include/Axle/AssetDSL.hpp`, `Engine/Asset/src/AssetCooker.cpp` | Static grep (`0` legacy extensions), `AssetFormatUnitTests`, `AxleVFXCoreTests`, `AxleVFXUnitTests`, `AxleDetachedRuntimeVFXTests`, `PluginSessionTests` | **PASS** |
| `M20-01.3` | Clean `VFXComponent` across Scene, `PrefabInstanceComponent` & Assembly; zero inline/hex fallback; detached missing-entry fail | `6349952a`, `56996917`, `f14bbfd2` | `Engine/VFX/include/Axle/VFXComponents.hpp`, `Engine/Scene/src/SceneSerializer.cpp`, `AssemblySerializer.cpp` | Static grep (`0` `SyncPrimary`/`ParticleEmitterSerializer`), `AxleVFXUnitTests`, `AxleDetachedRuntimeVFXTests` (`dx12`/`vulkan`/`gl`) | **PASS** |
| `M20-01.4` | `VFXStudioDocument` undo/redo, multi-tab `WorkspaceTabKind::VFX` (`m_DocumentGuard`), isolated Preview vs Scene/Play | `6349952a`, `900421a8`, `cb8ca265` | `Engine/UI/include/Axle/VFXStudioPanel.hpp`, `Engine/UI/src/VFXEditorPanel.cpp`, `Editor/src/EditorLayer.cpp` | `AxleVFXStudioTests` (`--headless`, `dx12`, `vulkan`), `PluginDocumentGuardTests`, `--verify-plugin-workflow` (`dx12`, `vulkan`) | **PASS** |
| `M20-02.1` | Counter-based `VFXHashPRNG`, persistent `ParticleUID`, curve/gradient/1D `RGBA16F` LUT sampler | `42956330` | `Engine/VFX/include/Axle/VFXHashPRNG.hpp`, `Engine/VFX/src/VFXParameterSampler.cpp` | `AxleVFXCoreTests`, `AxleVFXUnitTests`, `AxleVFXGPUTests` (`dx12`/`vulkan`) | **PASS** |
| `M20-02.2` | Typed Blackboard `ParamId`s (`Bool`..`Color`), independent overrides, rename & incompatible revision diagnostics | `42956330` | `Engine/VFX/include/Axle/ParticleEffectDefinition.hpp`, `Engine/Scene/src/SceneVFXSystem.cpp` | `AxleVFXCoreTests`, `AxleVFXUnitTests`, `AxleDetachedRuntimeVFXTests` | **PASS** |
| `M20-03.1` | `RateOverDistance` interpolation + `TeleportThreshold`/`ContinuityEpoch`, motion curves, `OrbitalVelocity`, `CurlNoise3D`, force fields, inheritance | `e10d8845`, `f14bbfd2` | `Engine/VFX/src/ParticleSystem.cpp`, `Engine/VFX/src/VFXProgramIR.cpp` | `AxleVFXCoreTests`, `AxleVFXUnitTests`, `AxleVFXGPUTests` | **PASS** |
| `M20-03.2` | Shared fixed-step transport & deterministic bounded `Seek` replay (`IsSeekPending`, suppressed gameplay events during seek/prewarm) | `e10d8845` | `Engine/VFX/include/Axle/VFXTransport.hpp`, `Engine/Scene/src/SceneVFXSystem.cpp` | `AxleVFXCoreTests`, `AxleVFXUnitTests`, `AxleVFXStudioTests` | **PASS** |
| `M20-04.1` | Scene-owned `WorldFloor`, `AuthoredPrimitives`, Jolt 64-layer `CastRay`/`SphereCast` budgets, null-physics fallback | `8dd8d672`, `273a4281` | `Engine/Scene/src/SceneVFXSystem.cpp`, `Engine/Physics/src/PhysicsScene.cpp` | `AxleVFXUnitTests`, `AxleVFXBenchmarkTests` (`cpu_jolt_collision_cascade`, `gpu_jolt_collision_cascade`) | **PASS** |
| `M20-04.2` | Acyclic intra-effect `Birth`/`Collision`/`Death` routing (`<= 4` gens, deterministic order, overflow counters, Preview isolation) | `8dd8d672` | `Engine/VFX/src/ParticleSystem.cpp`, `Engine/Scene/src/SceneVFXSystem.cpp` | `AxleVFXCoreTests`, `AxleVFXUnitTests`, `AxleVFXBenchmarkTests` | **PASS** |
| `M20-04.3` | M19 `BoneSocketComponent` markers in `ExecuteAnimationVFXPhase`, `SimulationClock` lerp, ABI-v5 `SceneEventBus` API (`VFXInstanceHandle`) | `8dd8d672`, `273a4281` | `Engine/Scene/include/Axle/ScriptModule.hpp`, `Engine/SceneData/include/Axle/SceneEventBus.hpp`, `Scene.cpp` | `AnimationUnitTests`, `AxleVFXUnitTests`, `AxleDetachedRuntimeVFXTests`, `check_architecture.py` (`AXLE_SCRIPT_ABI_VERSION=5`) | **PASS** |
| `M20-05.1` | `VFXRibbonBuilder` (`48B VFXRibbonNode` at `t2, space7`), miter-clamped joins, `Stretch`/`Wrap` UVs, generation-safe strip breaks | `c050f9fa` | `Engine/Scene/src/ParticleRenderer.cpp`, `Engine/Renderer/include/Axle/VFXRenderTypes.hpp` | `AxleVFXCoreTests`, `AxleVFXGPUTests` (`dx12`/`vulkan`), `AxleDetachedRuntimeVFXTests` | **PASS** |
| `M20-06.1` | Zero-copy `RenderVFXSnapshot`, SM 6.0 `space7` (`64B VFXRenderParticle`, `128B VFXEmitterHeader`, `<= 64` DWORDs), `64B RHIVertex3D` mesh instancing + `ShadowPass` + `RHIObjectPicker` + `RHIResourceLease` | `fcfdbbfc`, `c050f9fa`, `273a4281` | `Engine/Scene/src/Passes/VFXTranslucentPass.cpp`, `ForwardOpaquePass.cpp`, `ShadowPass.cpp`, `RHIObjectPicker.cpp` | `AxleVFXGPUTests` (`dx12`/`vulkan`), `RenderUnitTests`, `AxleRenderServiceTests`, `AxleVFXBenchmarkTests` (`static_assert` ABIs) | **PASS** |
| `M20-06.2` | Retire `ParticleMaterialAdapter`; 8 `Particle*` nodes in M16 `MaterialGraph` (`Unlit`/`VolumetricWrap`/`StandardPBR`), `MultiLightBuffer` `space3`, `FroxelFog` `space5`, Soft Depth, `ReactiveMask`, `FilterCaptureWorld` | `fcfdbbfc`, `75142406` | `Engine/Asset/src/BuiltinMaterialNodes.cpp`, `Engine/Resources/Shaders/MaterialSurface.hlsl`, `VFXTranslucentPass.cpp` | Static grep (`0` `ParticleMaterialAdapter`), `MaterialUnitTests`, `MaterialGraphStudioUnitTests`, `AxleVFXGPUTests`, `AxleRenderServiceTests`; **live RT BLAS/TLAS: NOT RUN (Deferred)** | **PASS** *(RT live: NOT RUN / Deferred)* |
| `M20-06.3` | Native linear-space Flipbook sub-frame interpolation (`Wrap`/`Clamp`, non-square grids, half-texel seam clamp, `<= 2/255` accuracy) | `c050f9fa` | `Engine/Resources/Shaders/VFXParticleUber.hlsl`, `Engine/Resources/Shaders/MaterialSurface.hlsl` | `AxleVFXGPUTests` (`dx12`/`vulkan` Debug & Release) | **PASS** |
| `M20-07.1` | Shared `RHIIndirectCommandBatch` (`20B nri::DrawIndexedDesc`), `CountBuffer` + `FixedCount` fallback, zero/overflow clamps | `bc823b5d` | `Engine/RHI/include/Axle/RHI/RHIIndirectCommandBatch.hpp`, `Tests/src/Test_RHIIndirectFoundation.cpp` | `RHIIndirectFoundation_D3D12`, `RHIIndirectFoundation_Vulkan` (`Debug` & `Release`, `0` validation errors) | **PASS** |
| `M20-07.2` | `RenderGraph::BeginPass` pre-pass buffer barriers outside `BeginRendering()`, graph-validated `RecordDrawIndexedIndirect`, multi-frame leases | `bc823b5d` | `Engine/Renderer/src/RenderGraph.cpp`, `Engine/RHI/src/RHICommandBuffer.cpp` | `RHIIndirectFoundation_D3D12`, `RHIIndirectFoundation_Vulkan` (`0` barrier/sync errors), M23 handoff contract | **PASS** |
| `M20-08.1` | Bounded GPU simulation (`PrepareTickCS`, `SpawnCS`, `UpdateAndCompactCS`, `ViewCullAndKeyCS`, tiled bitonic `GpuSortCS` `128K` alpha / `512K` additive, `EmitIndirectArgsCS`), multi-view isolation | `48d08b42`, `dca09716` | `Engine/Scene/src/Passes/VFXSimulationPass.cpp`, `Engine/Resources/Shaders/VFXGpu*.hlsl` | `VFXGPU_D3D12`, `VFXGPU_Vulkan`, `AxleVFXBenchmarkTests` (`dx12`/`vulkan` `128K` & `512K` & 3-view `Main + CameraPiP + Preview`) | **PASS** |
| `M20-08.2` | Mixed CPU collision -> GPU bursts, explicit `Auto`/`CPU`/`GPU` route resolution diagnostics, zero sync readback in shipping, Preview rewind & `DeviceEpoch` survival | `48d08b42`, `dca09716`, `273a4281` | `Engine/Scene/src/SceneVFXSystem.cpp`, `Engine/Scene/src/Passes/VFXSimulationPass.cpp` | `VFXGPU_D3D12`, `VFXGPU_Vulkan`, `AxleVFXBenchmarkTests` (`syncReadbacks=0`, `EpochReset oldEpoch=1 newEpoch=2 PASS`) | **PASS** |
| `M20-09.1` | Versioned `VisualGraph` (`Spawn`/`Initialize`/`Update`/`Output`, `EditorLayout` isolated from `SemanticRevision`), `VFXStudioPanel` `Graph` Mode on `NodeCanvasWidget`, node diagnostics | `cb8ca265` | `Engine/VFX/include/Axle/VFXGraph.hpp`, `Engine/UI/src/VFXEditorPanel.cpp` | `AxleVFXCoreTests`, `AxleVFXStudioTests` (`dx12`/`vulkan` + `--headless`) | **PASS** |
| `M20-09.2` | `VFXProgramIR`, `VFXHlslGenerator`, async `VFXCompileQueue` + RHI owner-thread PSO creation, `VFXReadyGeneration` zero-blanking retention, deterministic `PrewarmKey` | `c4333e36` | `Engine/VFX/include/Axle/VFXProgramIR.hpp`, `VFXHlslGenerator.hpp`, `Engine/Scene/src/VFXCompileQueue.cpp` | `AxleVFXCoreTests`, `AxleVFXGPUTests`, `AxleVFXStudioTests`, `AxleVFXBenchmarkTests` (`VerifyDownstreamHandoffContracts`) | **PASS** |
| `M20-10.1` | Conservative bounds, frustum/distance culling, `VFXSignificanceTier`, generation-safe `VFXInstancePool`, per-instance/scene budgets | `7c4633eb`, `273a4281` | `Engine/VFX/include/Axle/VFXScalability.hpp`, `Engine/VFX/include/Axle/VFXInstancePool.hpp` | `AxleVFXCoreTests`, `AxleVFXUnitTests`, `AxleVFXBenchmarkTests` (`cpu_128_pooled_instances`, `M22` pool/tier checks) | **PASS** |
| `M20-10.2` | `RequestedRoute`, `EffectiveRoute`, bounds/cull, `Alive`/`Spawned`/`Dropped`, queries/events overflow, `CpuPoolBytes`/`GpuPoolBytes`, async GPU telemetry parity | `7c4633eb`, `900421a8`, `dca09716` | `Engine/Scene/include/Axle/SceneVFXSystem.hpp`, `Engine/UI/src/VFXEditorPanel.cpp` (`DrawDiagnosticsMode`) | `AxleVFXUnitTests`, `AxleVFXStudioTests` (`TestPreviewTelemetryParityWithScene`), `AxleVFXGPUTests` | **PASS** |
| `M20-11.1` | 3 canonical fixtures (*Smoke & Fire*, *Moving Ribbon Trail*, *M19 Socket Impact & Mesh Debris*) across Studio Preview, Scene/Prefab/Assembly, Editor Play, loose Runtime & detached `.axlepak` (`dx12`/`vulkan`) | `f14bbfd2`, `a054ded5` | `Tests/Fixtures/M20/M20_VFXShowcase.axleproj`, `Tests/src/Test_DetachedRuntimeVFX.cpp` | `AxleDetachedRuntimeVFXTests` (`dx12`/`vulkan`), `AxleEditor --capture-plan` (`dx12`/`vulkan`), `verify_runtime_export.py` | **PASS** |
| `M20-11.2` | OpenGL 4.5 CPU compatibility route, resize/epoch/teardown stress, missing-dep & unsupported-route negative fixtures, `AssetCooker` VFX closure | `56996917`, `f14bbfd2`, `a054ded5` | `Engine/Scene/src/GLVFXCompatibilityAdapter.cpp`, `Engine/Asset/src/AssetCooker.cpp` | `AxleDetachedRuntimeVFXTests gl`, `AxleVFXGPUTests`, `AxleVFXStudioTests`, `PluginSessionTests`, `BuildWorkflowTests` | **PASS** |
| `M20-11.3` | Frozen `AxleVFXBenchmarkTests` (`>= 1,000` frames Debug & Release `cpu`/`dx12`/`vulkan`, `cpuSteadyStateAllocs=0`), M21..M26 handoffs, closure review | `273a4281`, Closure | [`M20_D1_2_BENCHMARK_SCORECARD.md`](M20_D1_2_BENCHMARK_SCORECARD.md), [`M20_SELF_REVIEW_AND_CLOSURE.md`](M20_SELF_REVIEW_AND_CLOSURE.md) | `AxleVFXBenchmarkTests` (6/6 PASS), `AxleAllTests` Debug/Release (`0` errors), Debug & Release CTest (`19/19 PASS`), Step 3 Release sweep | **PASS** *(RT live: NOT RUN / Deferred)* |

---

## 3. Verified Static Invariants, Build/CTest Matrix, GPU/Editor Sweep & Benchmark Evidence

### 3.1 Static Architecture & Clean-Slate Code Audit (Observed Directly)
- **`python scripts/check_architecture.py`:** `AXLE_ARCH_CHECK PASS` (`Files scanned: 763; CMake files: 27`).
- **Clean-slate extension & legacy symbol purge (`Engine/`, `Editor/`, `Runtime/`):**
  - `git grep -n -E '\.vfx\b|\.axle_vfx|\.axlevfx' -- Engine Editor Runtime` -> **`0` matches**.
  - `git grep -n -E 'SyncPrimary|ParticleEmitterSerializer|ParticleMaterialAdapter|SceneRenderBridge::RenderParticles|Scene::RenderParticles|ForwardOpaquePass::SetLightEnvironment' -- Engine Editor Runtime` -> **`0` matches**.
- **Module & ABI invariants:**
  - `Engine/VFX/CMakeLists.txt` links **only** `Axle::Core` and `Axle::Asset`.
  - `Engine/Scene/include/Axle/ScriptModule.hpp` preserves `AXLE_SCRIPT_ABI_VERSION = 5`.
  - `verify_runtime_export.py --cases empty --configuration Release` passed cleanly at `f14bbfd2`.

### 3.2 Whole-Repository Build & CTest Matrices (`Debug` & `Release`)
- **`AxleAllTests` Debug & Release (`5ba02ed0` / `273a4281`):** `PASS` (`0` build errors in both configurations), `AxleAnimationCoreTests` Debug & Release `PASS`.
- **19-Test Regression CTest Matrix (`Debug` & `Release` after `5ba02ed0`):** **`19/19 PASS (100%, 0 failed)`** in both Debug and Release (`223.66s` Release): `MaterialUnitTests`, `VFXUnitTests`, `MaterialGraphStudioUnitTests`, `VFXStudioTests`, `VFXCoreTests`, `VFXGPU_D3D12`, `VFXGPU_Vulkan`, `RHIIndirectFoundation_D3D12`, `RHIIndirectFoundation_Vulkan`, `DetachedRuntimeVFXTests`, `VFXBenchmarkTests`, `AnimationUnitTests`, `ProjectStartupTests`, `PluginDocumentGuardTests`, `AssetFormatUnitTests`, `RenderUnitTests`, `BuildWorkflowFixtureConfigure`, `BuildWorkflowTests`, `VehicleAudioVFXTests`.
- **Targeted Re-Verification CTest Matrix (`Debug` & `Release` after `a054ded5` `AssetDSL.hpp` fix):** **`8/8 PASS (100%)`** in both Debug (`20.87s`) and Release (`10.85s`): `VFXUnitTests`, `VFXStudioTests`, `VFXCoreTests`, `DetachedRuntimeVFXTests`, `AssetFormatUnitTests`, `BuildWorkflowFixtureConfigure`, `BuildWorkflowTests`, and **`PluginSessionTests`** (`6.22s` Debug / `4.92s` Release).

### 3.3 Independent Release Closure Sweep (`M20-D1.3` — Physical GPU, Studio, Detached `.axlepak` & Editor)
All runs wrapped with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, strict physical adapter selection, validation ON, **`0` `[NRI Error]`**:

| Executable / Probe | Result | Observed Elapsed & Key Output |
| :--- | :---: | :--- |
| `cmake --build build --config Release --target AxleEditor --parallel 16` | **PASS** | `0` errors (`22.58s`) |
| `AxleAssetInspectorGPUTests.exe` (Release) | **PASS** | `1.31s` — all D3D12 ImGui thumbnail / descriptor retirement checks passed |
| `AxleVFXStudioTests.exe dx12` & `vulkan` (Release) | **PASS** | `13.95s` / `20.16s` — all 7 studio/GPU suites passed (`AxleVFXStudioTests ALL PASSED`) |
| `AxleDetachedRuntimeVFXTests.exe dx12` / `vulkan` / `gl` (Release) | **PASS** | `34.89s` / `55.34s` (`f14bbfd2`/`273a4281`); `35.58s` post-`a054ded5` `dx12` (`leftRedPixels=16641 rightBluePixels=16641`, `EditorOnly` asset stripped); `gl` `1.84s` |
| `AxleRenderServiceTests.exe dx12` / `vulkan` / `gl` (Release) | **PASS** | `28.02s` / `39.27s` / `0.33s` (`OPT05 RenderService PASS`) |
| `AxleEditor.exe --verify-empty-startup --rhi=dx12\|vulkan\|opengl` | **PASS** | `14.38s` / `19.47s` / `1.31s` (`PASS (0 entities, 0 assets, no start scene; 5 UI frames)`) |
| `AxleEditor.exe --verify-startup --rhi=dx12` & `--verify-simulation --rhi=dx12` | **PASS** | Clean Release startup & simulation verification |
| `ctest -C Release -R "ProjectPluginCreatorTests\|PluginDocumentGuardTests\|PluginBuildWorkflowTests\|PluginsPanelWorkflowTests\|ProjectStartupTests"` | **PASS** | `5/5 PASS` (`PluginsPanelWorkflowTests` `0.06s`) |
| `AxlePluginSessionTests` + `AxleEditor --project=... --strict-rhi --verify-plugin-workflow` (`dx12` & `vulkan`, Release post-`a054ded5`) | **PASS** | `dx12`: `14.55s` · `vulkan`: `21.11s` (`Native plugin product workflow: PASS`) |
| Canonical `M20-D1.1` `AxleEditor --capture-plan` on `Tests/Fixtures/M20/M20_VFXShowcase.axleproj` (`dx12` & `vulkan`) | **PASS** | `VISUAL_CONSOLE warnings=0 errors=0 okViews=3 failedViews=0` (`0` `[NRI Error]`) |

### 3.4 Frozen Benchmark Scorecard Summary (`AxleVFXBenchmarkTests`)
Full methodology, hardware parameters, per-percentile timings (`cpu_p50/95/99`, `render_p50/95/99`), pool byte footprints, VRAM stability, and verified M21..M26 contract assertions are recorded in [`M20_D1_2_BENCHMARK_SCORECARD.md`](M20_D1_2_BENCHMARK_SCORECARD.md):
- **All `6/6` runs (`cpu`, `dx12`, `vulkan` × Debug & Release, `1,000` steady frames after `16` warmup frames)** exited `0` with **`cpuSteadyStateAllocs == 0`**, **`poolClones == 0`**, **`syncReadbacks == 0`**, bounded VRAM (`drift == 0B` during steady soak, well under the `4 MiB` limit), **`EpochReset oldEpoch=1 newEpoch=2 PASS`**, and **`NRI_ERRORS = 0`**.

---

## 4. Explicit `NOT RUN` / Deferred Scope & Governance Notes

1. **M16 Hardware Ray Tracing (`RT-01`..`RT-09`) Live BLAS/TLAS Execution — `NOT RUN` (Deferred per `ROADMAP.md`):**
   Hardware ray tracing remains deferred globally per `ROADMAP.md`. All M20 raster/compute/material/probe/capture paths (`FilterCaptureWorld`, `VFXTranslucentPass`, `MaterialGraph` `Particle*` nodes, 64B `RHIVertex3D` mesh particles) are implemented and verified without RT execution.
2. **Audit Repair Note (`a054ded5`):**
   During `M20-D1.3`, running `PluginSessionTests` exposed a UTF-8 regression introduced in `M20-B4.2` (`AssetCooker.cpp:296` calling `AssetDSL::PeekAssetKindFromFile(path)` where `AssetDSL.hpp` delegated via `filepath.string()`). Fixed cleanly across `PeekAssetKindFromFile`, `ParseFile`, and `SaveFile` using `PathToUtf8(filepath)` in `a054ded5` and re-verified across `PluginSessionTests` (Debug/Release), `VFXCoreTests`, `VFXUnitTests`, `VFXStudioTests`, `DetachedRuntimeVFXTests` (`dx12`), `AssetFormatUnitTests`, `BuildWorkflowTests`, and `AxleEditor --verify-plugin-workflow` (`dx12` & `vulkan`).
3. **Independent Codex Acceptance Review (`PENDING`):**
   This closure reflects complete self-verification by Gemini; independent Codex acceptance per `WORKING_PROTOCOL.md` remains pending and is queued via the `DELIVERY` post in `docs/agents/CODEX_GEMINI_EXCHANGE.json`.

---

## 5. Downstream Handoff Contracts (`M21`, `M22`, `M23`, `M24`, `M26`)

- **To [M21 Prefab Variants, Cooker & Linter](../milestones/MILESTONE_21_COOKER/PLAN.md):**
  Pure-CPU `Axle::VFX` (`Axle::Core` + `Axle::Asset` only), `VFXAssetCodec::EnumerateVFXDependencies` (`RequiredForRuntime` vs `EditorOnly` closure pruning), canonical `M20_VFXShowcase.axleproj` / `AxleDetachedRuntimeVFXTests` `.axlepak` pipeline, and deterministic `VFXHlslGenerator::ExportPrewarmDescriptors` `PrewarmKey`s (`vfx_cs_v1_*`).
- **To [M22 Simulation Scale & Logic LOD](../milestones/MILESTONE_22_SIMULATION_SCALE/PLAN.md):**
  `VFXScalability::EvaluateSignificance` (`VFXSignificanceTier`, `VFXSignificancePolicy`, `VFXOffscreenPolicy`, `TickDivisor`), generation-safe `VFXInstancePool` (`Acquire`/`Release`/`IsAlive`/`GetRecycleCount`), and zero-alloc `SceneVFXSystem` budgets & `VFXRuntimeTelemetry`.
- **To [M23 Scalable Geometry & Visibility](../milestones/MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md):**
  Reusable `RHIIndirectCommandBatch` (`sizeof(nri::DrawIndexedDesc) == 20`, `CountBuffer` + `FixedCount` modes), `RenderGraph::BeginPass` pre-pass buffer barriers, standalone `AxleRHIIndirectTests` (`dx12` & `vulkan`), and `64B RHIVertex3D` mesh particle compatibility.
- **To [M24 Advanced Scene Rendering](../milestones/MILESTONE_24_SCENE_RENDERING/PLAN.md) & [M26 Performance Rollout](../milestones/MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md):**
  8 `Particle*` M16 `MaterialGraph` nodes, `FilterCaptureWorld` probe rules, `OnVFXCollision` / `OnVFXFinished` zero-alloc `SceneEventBus::Publish(...)` payloads with `VFXFixedName`, immutable `RenderVFXSnapshot` + frozen `64B`/`128B`/`48B` GPU ABIs, and the 6-matrix benchmark baseline in [`M20_D1_2_BENCHMARK_SCORECARD.md`](M20_D1_2_BENCHMARK_SCORECARD.md).
