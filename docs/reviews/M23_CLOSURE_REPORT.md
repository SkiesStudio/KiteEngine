# Milestone 23 — Geometry & Visibility Closure & Self-Verification Report

- **Milestone:** `M23-GEOMETRY-VISIBILITY` (Phases `52.0`–`52.3`, 6 Release Waves / 23 Batches / 34 Checkpoints, 46 canonical atomic leaves `C23-00.1`–`C23-18.3`)
- **Latest Code & Test Baseline:** `186b52d9` (`bebf25d7` + `edcb6e8a` + `186b52d9`) on `main`
- **Verification Authority Status:**
  - **Gemini Self-Verification (`45/46` leaves `[x]`):** Completed across architecture checks, Release/Debug CTest (`20/20`), post-final-edit integration/scorecard/prewarm/skinned/export suites, standalone Wave 2–5 GPU suites, and Editor GPU visual captures.
  - **Codex Independent Acceptance (`C23-12.3`):** **PENDING** (`[ ]` kept open in [`PLAN.md`](../milestones/MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md) per `GEMINI.md` Rule 4 until Codex completes independent acceptance review).
  - **Gated Out-of-Scope Dependency (`M16 RT`):** `EnableRayTracing = false` (`RT Off + raster fallback`); all `M16 RT-On` checks remain **`DEFERRED (pending M16 RT)`** per [`PLAN.md`](../milestones/MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md) §§1 & 4.
- **Companion Scorecard:** [`M23_SCALE_SCORECARD.md`](M23_SCALE_SCORECARD.md)

---

## 1. Executive Summary & Architectural Highlights

Milestone 23 completes AxleEngine's transition to a bounded-boundary, GPU-driven geometry and clustered lighting pipeline while preserving bit-accurate fallback compatibility across Direct3D 12 (`SM 6.0`/`6.5`), Vulkan `1.3` (`SPIR-V`), OpenGL `4.5` Forward, Editor/Viewport/PiP/AssetPreview views, and loose vs `AXPK` v2 packaged runtimes:

1. **Module Boundary Extraction (`Phase 52.0` / `C23-00`):** Extracted `Axle::SceneRendering` (`Engine/SceneRendering`) and pure-CPU `Axle::MaterialGraphCompiler` (`Engine/MaterialGraphCompiler`), split simulation `CameraDirector` from GPU `SceneViewDispatcher`, removed legacy `Scene::Render*` seams, and eliminated eager GPU mesh upload from serialization, prefabs, and undo (`check_architecture.py`: `846` source files, `31` CMake files, `AXLE_ARCH_CHECK PASS`).
2. **Cooked AutoLOD, Meshlets & Cluster DAG (`Phases 52.1–52.2`):** Vendored pinned `ThirdParty/meshoptimizer` into the offline cooker emitting optional-fallback `LODS`, `MSHL` (`<= 64` verts / `<= 126` tris), and `CDAG` sections inside 64-bit `AXDC` v3 and `AXPK` v2, plus compact prefix `BoneLODPlan` skeletal decimation, screen-size coverage with hysteresis and temporal dither transitions, and independent shadow-caster LOD selection.
3. **GPU Indirect Culling + Main-Path Material Instancing (`C23-04`–`C23-05`, `edcb6e8a`):** `ForwardOpaquePass`, `ShadowPass`, `SceneDrawListBuilder`, `GPUInstanceStream`, and `GPUIndirectCuller` pack immutable `RenderWorld` instances into `UnifiedGeometryArena` (`space8`), perform GPU frustum/LOD culling (`GPUFrustumLODCull.hlsl`) for both camera views and CSM/local shadows, and batch compatible procedural materials via `g_ForwardIndirectMaterials` (`t1, space8`, `VSMainIndirectArena`), cutting draws `48.3x` (`338 -> 7`, `camInd = 1/320`) on `LayeredOverdraw48Lights` and `20.9x` (`146 -> 7`, `camInd = 1/128`) on `CloseToFarSubpixel`.
4. **9-Stage Production Visibility Buffer (`C23-07`–`C23-10`, `bebf25d7`):** `VisibilityBufferScenePass` + `VisibilityBufferPass` orchestrate `GPUClusterDAGSelector` (`ClusterDAGCutSelect.hlsl`), Two-Phase conservative `max()` Hi-Z culling & `GPUClusterCuller` (`GPUClusterCull.hlsl`), indexed indirect and native Task/Mesh rasterization (`VisBufferMeshShader.hlsl`), bounded tile/material bin classification + same-material wave fast path, and `VisBufferResolve` (`space3` clustered lights + `space9` generation-safe bindless PBR & MaterialGraphs) while safely routing skeletal meshes through `space6` Forward+ sharing scene depth.
5. **Strict Root Signature & RenderGraph Discipline (`C23-11`, `C23-18`):** All shaders remain under the 64-DWORD D3D12 Root Signature ceiling (`RootDWORDs = 54/64` verified in `AxleSkinnedRenderingTests`, explicit `space0`..`space9` ABI, explicit `RenderGraph::DeclareBuffer` / `DeclareRead` transitions, and deferred descriptor/buffer retirement).

---

## 2. Complete Commit Ledger (`M23-GEOMETRY-VISIBILITY`)

| Order | Commit | Scope / Checkpoint | Summary |
| :---: | :--- | :--- | :--- |
| `1` | `bf92b862` | `docs(m23)` | Refine M23 architecture and 6-wave checkpoint plan to post-M22 baseline |
| `2` | `4d730cde` | `docs(m23)` | Add GPU contracts, `space0`..`space9` ABI, and 34-checkpoint split |
| `3` | `5f7ff896` | `refactor(m23-a0.3)` | Remove legacy `Scene` render seams and split pure-CPU mesh identity |
| `4` | `f251536a` | `refactor(m23-a0.2)` | Split pure-simulation `CameraDirector` from `SceneViewDispatcher` |
| `5` | `152a4016` | `refactor(m23-a0.1)` | Extract `Engine/SceneRendering` and `Engine/MaterialGraphCompiler` with zero-allowance boundaries |
| `6` | `3be9c411` | `feat(m23-a1)` | Freeze capability axes, `space0`..`space9` ABI, view route policy, and RenderGraph M23 contracts |
| `7` | `a7124757` | `feat(m23-a2)` | Harden `RHIIndirectCommandBatch`/`RHICommandBuffer` and prove portable D3D12/Vulkan geometry indirect baseline |
| `8` | `e7adf754` | `feat(m23-b1.1)` | Vendor `meshoptimizer` v1.3 and implement deterministic static-mesh LOD simplification |
| `9` | `9c5fac9d` | `feat(m23-b1.2)` | Serialize/validate `AXDC` v3 `LODS` section, version `DerivedCache` provenance, and enforce loose/`AXPK` parity |
| `10` | `510a1083` | `feat(m23-b2)` | Implement skeletal autoLOD and compact prefix `BoneLODPlan` |
| `11` | `8de3af48` | `feat(m23-c1)` | Implement projected coverage and per-view hysteresis LOD selection |
| `12` | `f5abbf36` | `feat(m23-c2.1)` | Integrate temporal dither LOD transitions across forward, depth/normal/motion, picking, TAA and MSAA |
| `13` | `ee858160` | `feat(m23-c2.2)` | Implement independent light-space and cascade shadow-caster LOD policy |
| `14` | `551d123e` | `feat(m23-d1)` | Implement `UnifiedGeometryArena`, `GPUInstanceStream`, `PrevWorldTransform` and spatial AABB bounds |
| `15` | `f30e60ef` | `feat(m23-d2)` | Implement GPU frustum/LOD indirect culling for camera and `ShadowPass` |
| `16` | `28abe1b8` | `feat(m23-e1)` | Implement flat meshlet cooking, `AXDC` `MSHL` codec, and budgeted `UnifiedGeometryArena` admission |
| `17` | `8b93dbb0` | `feat(m23-e2-e3)` | Implement safe meshlet normal-cone culling and two-phase conservative `max()` Hi-Z occlusion |
| `18` | `7921605c` | `feat(m23-f1-f2)` | Implement `space3` view-frustum Clustered Forward+ lighting and Material Graph integration |
| `19` | `0e6f2269` | `feat(m23-g1-g2-g3.1)` | Implement `space9` bindless tables, `space8` Visibility Buffer, and Compute `VisBufferResolvePass` |
| `20` | `f5c8796a` | `feat(m23-g3.2-g4)` | Integrate `space9` bindless MaterialGraphs, production `RHISceneRenderer` Visibility Buffer, and receiver contracts |
| `21` | `93e45ec7` | `feat(m23)` | Implement Wave 5 Batch A Cluster DAG cooker and GPU cut selection |
| `22` | `754bcfef` | `chore` | Ignore local `build-debug` directory |
| `23` | `428441b0` | `feat(m23)` | Implement task/mesh visibility pipeline and binned wave resolve (`M23-H2`, `M23-I1`) |
| `24` | `73e1b1fb` | `docs(m24)` | *(Unrelated M24 doc commit present in branch history)* Clarify RT dependencies and rendering acceptance |
| `25` | `bebf25d7` | `feat(m23)` | Integrate Cluster DAG selection, Two-Phase Hi-Z occlusion, and Binned/Wave Resolve into VisibilityBuffer main pipeline |
| `26` | `edcb6e8a` | `feat(m23)` | Wire Camera GPU indirect culling, per-instance indirect materials, main-path telemetry, and shader prewarmers |
| `27` | `186b52d9` | `test(m23)` | Add main-path GPU parity (`SubtestE`), scorecard suite, and sync Wave 0-1 CTest contracts |

*(Docs/Exchange closure commit follows this report without modifying code or shaders.)*

---

## 3. Canonical Requirement-to-Evidence Traceability Matrix (`C23-00.1`..`C23-18.3`)

Every atomic leaf (`46` total) maps to its implementing commits, production modules, and verified evidence. Leaves verified via runs executed **after** the final edit (`186b52d9`) are labeled **(Post-Edit)**; standalone Wave 2–5 & Editor capture runs executed immediately prior to the 2-line `ForwardPBR.hlsl` `#else` compatibility string restore and unit-test contract updates (identical M23 logic) are explicitly labeled **(Pre-`#else` Restore)**.

| Leaf ID | Requirement | Commits | Primary Production Modules | Verification Evidence & Status |
| :--- | :--- | :--- | :--- | :--- |
| `C23-00.1` | Extract `Axle::SceneRendering` & isolate `Axle::MaterialGraphCompiler` | `152a4016` | `Engine/SceneRendering/*`, `Engine/MaterialGraphCompiler/*`, `Engine/Cooker/src/ShaderPrewarmer.cpp` | `check_architecture.py` (`846` files, `31` CMake files, `PASS`), `ArchitectureBoundaryChecks`, `ArchitectureForbiddenEdgeFixture`, `ArchitectureStressTests` — **PASS (Post-Edit R/D)** |
| `C23-00.2` | Split `CameraDirector` (Simulation) from `SceneViewDispatcher` (Rendering) | `f251536a` | `Engine/Scene/include/Axle/CameraDirector.hpp`, `Engine/SceneRendering/include/Axle/SceneViewDispatcher.hpp` | `CameraDirectorUnitTests` — **PASS (Post-Edit R/D)** |
| `C23-00.3` | Clean legacy `Scene` render seams & eager GPU mesh resolution | `5f7ff896` | `Engine/Scene/include/Axle/{Scene,MeshResourceResolver}.hpp`, `Engine/SceneRendering/include/Axle/{RHIMeshRegistry,SceneMeshResourceResolver,SceneRenderBridge}.hpp` | `SceneCodecUnitTests`, `PrefabUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests` — **PASS (Post-Edit R/D)** |
| `C23-01.1` | Generate static LOD chains (`meshoptimizer`, `AXDC` v3 `LODS`) | `e7adf754`, `9c5fac9d` | `Engine/Asset/include/Axle/StaticMeshLOD.hpp`, `Engine/Cooker/include/Axle/GeometryCooker.hpp` | `StaticMeshLODUnitTests`, `DerivedCacheUnitTests` — **PASS (Post-Edit R/D)** |
| `C23-01.2` | Generate skeletal LODs & compact prefix `BoneLODPlan` | `510a1083` | `Engine/Cooker/include/Axle/SkeletalGeometryCooker.hpp` | `SkeletalMeshLODUnitTests` — **PASS (Post-Edit R/D)**; `AxleSkinnedRenderingTests` — **PASS (Post-Edit R, Pre-`#else` D)** |
| `C23-02.1` | Projected coverage & per-view hysteresis LOD selection | `8de3af48` | `Engine/Renderer/include/Axle/LODSelection.hpp` | `LODSelectionUnitTests`, `LODRenderingGPU_{dx12,vulkan}` — **PASS (Post-Edit R/D)** |
| `C23-02.2` | Temporal dither LOD transitions across forward/depth/normal/motion/picking/TAA/MSAA | `f5abbf36` | `Engine/SceneRendering/src/Passes/{ForwardOpaquePass,GeometrySurfacePass}.*`, `Engine/SceneRendering/include/Axle/RHIObjectPicker.hpp` | `LODRenderingGPU_{dx12,vulkan}`, `RenderGraphGPU_{dx12,vulkan}` — **PASS (Post-Edit R/D)** |
| `C23-03.1` | Version & validate `DerivedCacheStore` (`AXDC` v3 `LODS`/`MSHL`/`CDAG` + `AXPK` v2) | `9c5fac9d`, `186b52d9` | `Engine/Asset/src/AssetSerializer.cpp` | `DerivedCacheUnitTests` — **PASS (Post-Edit R/D)**; `AxleM23AcceptanceAndScorecardTests` (`base=233728B`, `derived=946840B`, `axpk=465458B`) — **PASS (Post-Edit R/D)** |
| `C23-03.2` | Independent shadow-caster LOD policy & GPU-culled shadow submission | `ee858160`, `f30e60ef` | `Engine/SceneRendering/src/Passes/ShadowPass.*`, `Engine/SceneRendering/include/Axle/{RHICascadedShadows,RHILocalShadows,RHIShadowDepthAtlas}.hpp` | `LODRenderingGPU_{dx12,vulkan}` — **PASS (Post-Edit R/D)**; `AxleGPUIndirectCullingTests` — **PASS (Pre-`#else` R/D)**; `AxleM23AcceptanceAndScorecardTests` CSM cull (`0.018–0.047 ms`) — **PASS (Post-Edit R/D)** |
| `C23-04.1` | `UnifiedGeometryArena` (`space8`), `GPUInstanceData`, `PrevWorldTransform`, AABB bounds | `551d123e`, `edcb6e8a` | `Engine/Renderer/include/Axle/GPUInstanceData.hpp`, `Engine/SceneRendering/include/Axle/{UnifiedGeometryArena,GPUInstanceStream}.hpp` | `AxleGPUInstanceStreamTests` (`cpu`/`dx12`/`vulkan`) — **PASS (Pre-`#else` R/D)**; `SubtestE` — **PASS (Post-Edit R/D)** |
| `C23-04.2` | Completion-owned frame stream slices & deferred generation retirement | `551d123e` | `Engine/SceneRendering/src/GPUInstanceStream.cpp`, `Engine/RHI/include/Axle/RHI/RHIBindless.hpp` | `AxleGPUInstanceStreamTests` — **PASS (Pre-`#else` R/D)**; `1,000`-frame Release soak `memDelta <= 0` — **PASS (Post-Edit R)** |
| `C23-05.1` | GPU frustum/LOD indexed-indirect culling for camera & shadow views | `f30e60ef`, `edcb6e8a` | `Engine/Resources/Shaders/GPUFrustumLODCull.hlsl`, `Engine/Resources/Shaders/ForwardPBR.hlsl` (`VSMainIndirectArena`), `Engine/SceneRendering/src/{GPUIndirectCuller,Passes/ForwardOpaquePass,Passes/SceneDrawListBuilder}.cpp` | `AxleGPUIndirectCullingTests` — **PASS (Pre-`#else` R/D)**; `SubtestE` (`camBatches=2/12, diffInd=0`) & Scorecard (`camInd=1/320`, `1/128`) — **PASS (Post-Edit R/D)** |
| `C23-05.2` | Safe meshlet normal-cone rejection & conservative fallback | `8b93dbb0` | `Engine/Resources/Shaders/GPUClusterCull.hlsl`, `Engine/SceneRendering/src/GPUClusterCuller.cpp` | `AxleClusterConeAndHiZTests` (`cpu`/`dx12`/`vulkan`) — **PASS (Pre-`#else` R/D)** |
| `C23-05.3` | Two-phase conservative `max()` Hi-Z occlusion preserving SSR `min()` | `8b93dbb0`, `bebf25d7` | `Engine/SceneRendering/src/Passes/{HiZGenerationPass,VisibilityBufferScenePass}.cpp`, `Engine/Resources/Shaders/GPUClusterCull.hlsl` | `AxleClusterConeAndHiZTests` — **PASS (Pre-`#else` R/D)**; Main-path `VisBufferPhase2Raster` (`0.003–0.034 ms`) — **PASS (Post-Edit R/D)** |
| `C23-06.1` | Cook bounded flat meshlets (`<= 64` verts / `<= 126` tris) | `28abe1b8` | `Engine/Asset/include/Axle/StaticMeshlet.hpp`, `Engine/Cooker/include/Axle/GeometryCooker.hpp` | `AxleFlatMeshletAndAdmissionTests` — **PASS (Pre-`#else` R/D)**; `DerivedCacheUnitTests` — **PASS (Post-Edit R/D)** |
| `C23-06.2` | Serialize & validate `AXDC` v3 `MSHL` optional-fallback section | `28abe1b8` | `Engine/Asset/src/AssetSerializer.cpp`, `Engine/Asset/include/Axle/StaticMeshlet.hpp` | `AxleFlatMeshletAndAdmissionTests` — **PASS (Pre-`#else` R/D)**; `DerivedCacheUnitTests` (`corrupt MSHL CRC` fallback) — **PASS (Post-Edit R/D)** |
| `C23-06.3` | Budgeted `UnifiedGeometryArena` admission with indexed fallback guarantee | `28abe1b8`, `93e45ec7` | `Engine/SceneRendering/include/Axle/UnifiedGeometryArena.hpp` | `AxleFlatMeshletAndAdmissionTests` & `AxleClusterDAGTests` — **PASS (Pre-`#else` R/D)** |
| `C23-07.1` | Cook deterministic Cluster DAG (`AXDC` v3 `CDAG`, locked boundaries) | `93e45ec7` | `Engine/Asset/include/Axle/StaticClusterDAG.hpp`, `Engine/Renderer/include/Axle/ClusterDAGData.hpp` | `AxleClusterDAGTests` (`cpu`/`dx12`/`vulkan`) — **PASS (Pre-`#else` R/D)** |
| `C23-07.2` | Select legal cluster cuts on GPU by projected error | `93e45ec7`, `bebf25d7` | `Engine/Resources/Shaders/ClusterDAGCutSelect.hlsl`, `Engine/SceneRendering/src/GPUClusterDAGSelector.cpp` | `AxleClusterDAGTests` — **PASS (Pre-`#else` R/D)**; `SubtestE` (`dagCands=12`) & Scorecard (`VisBufferDAGSelect` `0.083–0.307 ms`) — **PASS (Post-Edit R/D)** |
| `C23-08.1` | Freeze `space8` Visibility Buffer & depth ABI | `0e6f2269`, `bebf25d7` | `Engine/Renderer/include/Axle/{VisibilityBufferData,VisBufferInlineShaders}.hpp`, `Engine/SceneRendering/include/Axle/VisibilityBufferPass.hpp` | `RenderUnitTests`, `M23A1CapabilityAndGraphContract` — **PASS (Post-Edit R/D)**; `AxleVisibilityBufferBindlessTests` — **PASS (Pre-`#else` R/D)** |
| `C23-08.2` | Record indexed visibility in mixed views & route Skeletal `space6` Forward+ | `0e6f2269`, `f5c8796a`, `bebf25d7` | `Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp`, `Engine/SceneRendering/src/RHISceneRendererPasses.cpp` | `SubtestC` (`visBytes=262144, recBytes=917504`) & `SubtestE` (`diffVisIdx=6.77105e-05`) — **PASS (Post-Edit R/D)**; `AxleSkinnedRenderingTests` — **PASS (Post-Edit R, Pre-`#else` D)** |
| `C23-09.1` | Compute `VisBufferResolve` with analytic clip-space barycentric derivatives | `0e6f2269`, `bebf25d7` | `Engine/SceneRendering/src/VisibilityBufferPass.cpp`, `Engine/Renderer/include/Axle/VisBufferInlineShaders.hpp` | `SubtestB` (`HDR=2.39354e-07, LDR=2.03451e-06`) & `SubtestE` (`diffVisIdx=6.77105e-05`) — **PASS (Post-Edit R/D)** |
| `C23-09.2` | Upgrade `RHIBindlessRegistry` (`space9`) to generation-safe typed tables | `0e6f2269` | `Engine/RHI/include/Axle/RHI/RHIBindless.hpp` | `AxleVisibilityBufferBindlessTests` — **PASS (Pre-`#else` R/D)**; `M23A1CapabilityAndGraphContract` (`BindlessTier >= 1`) — **PASS (Post-Edit R/D)** |
| `C23-09.3` | Dynamically indexed `space9` bindings for supported Material Graphs | `f5c8796a` | `Engine/MaterialGraphCompiler/include/Axle/MaterialGraphProgram.hpp`, `Engine/SceneRendering/src/RHISceneRenderer.cpp` | `SubtestA` (`diffT2=3.70998e-06 (dx12) / 0 (vulkan), diffT1=0`) — **PASS (Post-Edit R/D)**; `AxleVisibilityBufferBindlessTests` — **PASS (Pre-`#else` R/D)** |
| `C23-10.1` | Native RHI `nri::MeshShaderInterface` PSO & `DrawMeshTasks*` support | `428441b0` | `Engine/RHI/include/Axle/RHI/{RHIDevice,RHICommandBuffer,RHIPipeline}.hpp` | `RenderGraphGPU_{dx12,vulkan}` (`RenderGraphMain.cpp` MeshShader capability tests) — **PASS (Post-Edit R/D)** |
| `C23-10.2` | Rasterize identical cluster cut via Task/Mesh shaders | `428441b0`, `bebf25d7` | `Engine/Resources/Shaders/VisBufferMeshShader.hlsl`, `Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp` | `AxleMeshShaderVisibilityTests` — **PASS (Pre-`#else` R/D)**; `SubtestE` (`diffVisMesh=6.77105e-05`) & `VisibilityMeshShader` Scorecard — **PASS (Post-Edit R/D)** |
| `C23-11.1` | Freeze capability axes, `space0`..`space9` ABI, & effective-view policy | `3be9c411`, `edcb6e8a`, `186b52d9` | `Engine/Renderer/include/Axle/{RenderCapabilities,RenderBackendPolicy,GeometryVisibilityPolicy,SceneRenderSettings}.hpp`, `Engine/Renderer/src/{RenderBackendPolicy,GeometryVisibilityPolicy}.cpp` | `M23A1CapabilityAndGraphContract`, `RenderUnitTests` — **PASS (Post-Edit R/D)** |
| `C23-11.2` | Prove portable indexed-indirect baseline on D3D12 & Vulkan | `a7124757` | `Engine/RHI/include/Axle/RHI/RHIIndirectCommandBatch.hpp` | `RHIIndirectFoundation_{D3D12,Vulkan}` — **PASS (Post-Edit R/D)** |
| `C23-11.3` | Verify production downgrades & OpenGL `4.5` Forward recovery | `edcb6e8a`, `186b52d9` | `Engine/Renderer/src/GeometryVisibilityPolicy.cpp`, `Engine/Cooker/src/ShaderPrewarmer.cpp`, `Tests/src/Test_M23AcceptanceAndScorecard.cpp` | `AxleM23AcceptanceAndScorecardTests gl` (`draws=6, nonBlack=10046, GL_NO_ERROR`), `AxleShaderPrewarmTests`, `verify_runtime_export.py` (`5/5`) — **PASS (Post-Edit R); Self-Verified `[x]`** |
| `C23-12.1` | Measure dense-scene geometry & lighting (`1,000`-frame Scorecard) | `edcb6e8a`, `186b52d9` | `Engine/SceneRendering/src/RHISceneRenderer.cpp`, `Tests/src/Test_M23AcceptanceAndScorecard.cpp` | [`M23_SCALE_SCORECARD.md`](M23_SCALE_SCORECARD.md) Release `120+1000` frames + Debug `10` frames DX12/Vulkan (`0` errors) — **PASS (Post-Edit R/D); Self-Verified `[x]`** |
| `C23-12.2` | Verify integrated visual, Editor capture, packaged parity & lifecycle stability | `186b52d9` | `Engine/SceneRendering/*`, `Engine/Cooker/*` | `1,000`-frame `memDelta <= 0`, `verify_runtime_export.py` R/D (`5/5`), `AxlePackagedProductTests`, `AxleRuntimeRenderTests`, `3` Editor GPU Capture suites (`0` errors) — **PASS; Self-Verified `[x]`** |
| `C23-12.3` | Complete consolidated independent acceptance | *(This doc)* | [`M23_CLOSURE_REPORT.md`](M23_CLOSURE_REPORT.md), [`PLAN.md`](../milestones/MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md) | **PENDING CODEX INDEPENDENT REVIEW (`[ ]` kept open per `GEMINI.md` Rule 4)** |
| `C23-13.1` | Build view-local Clustered Forward+ grid (`space3`) | `7921605c` | `Engine/Renderer/include/Axle/ClusteredLightData.hpp`, `Engine/SceneRendering/include/Axle/ClusterLightCuller.hpp` | `AxleClusteredForwardPlusTests` (`cpu`/`dx12`/`vulkan`) — **PASS (Pre-`#else` R/D)** |
| `C23-14.1` | Emit deterministic light offsets & indices (`space3`) | `7921605c` | `Engine/SceneRendering/src/ClusterLightCuller.cpp` | `AxleClusteredForwardPlusTests` & `49`-light `LayeredOverdraw48Lights` (`ClusterLightCull` `0.073–0.208 ms`) — **PASS (Post-Edit R/D)** |
| `C23-14.2` | Handle cluster capacity overflow with diagnostic fallback | `7921605c`, `edcb6e8a` | `Engine/SceneRendering/src/ClusterLightCuller.cpp`, `Engine/Renderer/include/Axle/RenderDiagnostics.hpp` | `AxleClusteredForwardPlusTests` — **PASS (Pre-`#else` R/D)** |
| `C23-15.1` | Validate clustered lighting on Forward opaque & transparent surfaces | `7921605c`, `edcb6e8a` | `Engine/Resources/Shaders/ForwardPBR.hlsl`, `Engine/SceneRendering/src/Passes/ForwardOpaquePass.cpp` | `SubtestE` & `GPUIndirectLOD` 49-light Scorecard (`diffInd=0`) — **PASS (Post-Edit R/D)** |
| `C23-15.2` | Share `space3` clustered light grid with `VisBufferResolve` | `0e6f2269`, `bebf25d7` | `Engine/SceneRendering/src/VisibilityBufferPass.cpp`, `Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp` | `SubtestB`/`SubtestE` (`diffVisIdx=6.77105e-05, diffVisMesh=6.77105e-05`) & `Visibility*` 49-light Scorecard — **PASS (Post-Edit R/D)** |
| `C23-15.3` | Preserve receiver `depth/normal/material/motion` & temporal history validity | `f5c8796a`, `bebf25d7` | `Engine/SceneRendering/src/Passes/{VisibilityBufferScenePass,GeometrySurfacePass}.cpp` | `SubtestD PASS` & `SubtestC` (`visBytes=262144, recBytes=917504`) — **PASS (Post-Edit R/D)** |
| `C23-16.1` | Bounded tile/material bin classification over generic resolve | `428441b0`, `bebf25d7` | `Engine/Renderer/include/Axle/VisBufferBinningData.hpp`, `Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp` | `AxleVisBufferBinningTests` (`TiledBinned` — **Pre-`#else` R/D**); `SubtestE` (`binTiles=264`) & `VisBinClassify` (`0.073–0.331 ms`) — **PASS (Post-Edit R/D)** |
| `C23-16.2` | Same-material wave fast path in Visibility Resolve | `428441b0`, `bebf25d7` | `Engine/SceneRendering/src/VisibilityBufferPass.cpp`, `Engine/Renderer/include/Axle/VisBufferInlineShaders.hpp` | `AxleVisBufferBinningTests` (`-5.5%` DX12 Wave speedup — **Pre-`#else` R/D**); `SubtestE` (`wave=(292,222)`) — **PASS (Post-Edit R/D)** |
| `C23-17.1` | Schedule one clustered light grid before Forward & Resolve consumers | `7921605c`, `f5c8796a` | `Engine/SceneRendering/src/RHISceneRendererPasses.cpp` | `SubtestE` & Scorecard per-pass telemetry (`0` validation errors) — **PASS (Post-Edit R/D)** |
| `C23-17.2` | Enforce hybrid pass ordering across Visibility, Skeletal, Forward, Sky & Picking | `f5c8796a`, `bebf25d7` | `Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp`, `Engine/SceneRendering/src/RHISceneRendererPasses.cpp` | `SubtestC` / `SubtestD` / `SubtestE` — **PASS (Post-Edit R/D)** |
| `C23-17.3` | Archive integrated cluster & fallback evidence | `186b52d9` | [`M23_SCALE_SCORECARD.md`](M23_SCALE_SCORECARD.md), [`M23_CLOSURE_REPORT.md`](M23_CLOSURE_REPORT.md) | `AxleM23AcceptanceAndScorecardTests` (`dx12`, `vulkan`, `gl`) & `SubtestE` — **PASS (Post-Edit R/D); Self-Verified `[x]`** |
| `C23-18.1` | Declare `RenderGraph` resource identity, usage & compatibility transitions | `3be9c411`, `bebf25d7` | `Engine/Renderer/include/Axle/RenderGraph.hpp`, `Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp` | `M23A1CapabilityAndGraphContract`, `RenderGraphGPU_{dx12,vulkan}` — **PASS (Post-Edit R/D)** |
| `C23-18.2` | Validate compute-to-draw indirect & UAV barriers (`0` validation errors) | `a7124757`, `bebf25d7` | `Engine/SceneRendering/src/GPUIndirectCuller.cpp`, `Engine/SceneRendering/src/Passes/VisibilityBufferScenePass.cpp` | `RenderGraphGPU_{dx12,vulkan}`, `RHIIndirectFoundation_{D3D12,Vulkan}`, Scorecard R/D — **PASS (Post-Edit R/D)** |
| `C23-18.3` | Validate mixed-view resource & history lifetime | `3be9c411`, `186b52d9` | `Engine/SceneRendering/src/RHISceneRenderer.cpp`, `Engine/Renderer/include/Axle/ViewRequest.hpp` | `RenderUnitTests`, `AxleM23AcceptanceAndScorecardTests` (`1,000`-frame soak), Editor Captures (`errors=0, failedViews=0`) — **PASS** |

---

## 4. Verification Matrix & Exact Timings

### 4.1 Post-Final-Edit Suite Matrix (After `186b52d9` / Zero Code Changes Afterwards)

| Check / Suite | Configuration & Scope | Result | Key Observed Measurements |
| :--- | :--- | :---: | :--- |
| `python scripts/check_architecture.py --root .` | Repo-wide dependency & CMake check | **PASS** | `Files scanned: 846; CMake files: 31; AXLE_ARCH_CHECK PASS` |
| Wave 0–1 CTest (`20` tests) | **Release** (`ArchitectureStressTests`, `RHIIndirectFoundation_*`, `Prefab*`, `RenderGraphGPU_*`, `RenderUnitTests`, `M23A1CapabilityAndGraphContract`, `SceneCodec*`, `ArchitectureBoundary*`, `ArchitectureForbiddenEdge*`, `SceneUndo*`, `CameraDirector*`, `DerivedCache*`, `StaticMeshLOD*`, `SkeletalMeshLOD*`, `LODSelection*`, `LODRenderingGPU_*`) | **20/20 PASS** | `Total Test time = 263.80 sec` (`RenderUnitTests` `130.68 sec`) |
| Wave 0–1 CTest (`20` tests) | **Debug** (same `20` targets) | **20/20 PASS** | `Total Test time = 272.13 sec` |
| `AxleM23HybridVisibilityIntegrationTests` | **Release & Debug** (`cpu`, `dx12`, `vulkan`) | **6/6 PASS** | `SubtestA diffT2=3.70998e-06 (dx12) / 0 (vulkan), diffT1=0`; `SubtestB HDR=2.39354e-07, LDR=2.03451e-06`; `SubtestC visBytes=262144, recBytes=917504`; `SubtestD PASS`; `SubtestE camBatches=2/12, diffInd=0, dagCands=12, binTiles=264, wave=(292,222), diffVisIdx=6.77105e-05, diffVisMesh=6.77105e-05` |
| `AxleM23AcceptanceAndScorecardTests` | **Release** (`cpu`, `gl`, `dx12` `120+1000`, `vulkan` `120+1000`) & **Debug** (`cpu`, `gl`, `dx12 --frames 10`, `vulkan --frames 10`) | **8/8 PASS** | `0` RHI validation errors; see [`M23_SCALE_SCORECARD.md`](M23_SCALE_SCORECARD.md) |
| `AxleShaderPrewarmTests` | **Release** (`cpu`, `dx12`, `vulkan`, `opengl`) | **4/4 PASS** | Zero shader compilation / PSO creation failures |
| `AxleSkinnedRenderingTests` | **Release** (`dx12`, `vulkan`, `gl`) | **3/3 PASS** | `RootDWORDs=54/64`, OpenGL `>128`-joint clamp & shadow parity PASS |
| `scripts/verify_runtime_export.py` | **Release** (`empty`, `vehicle`, `spline`, `terrain`, `project`) | **5/5 PASS** | Each case `-export 0`, `-dx12 0`, `-vulkan 0`, `-missing-package 1`; `"Selected static Runtime exports and detached native startup: PASS"` |

### 4.2 Immediately Preceding Standalone & Editor Capture Matrix (Pre-`#else` Restore)

Executed cleanly under the exact same Wave 2–5 / M23 runtime implementation immediately prior to the 2-line `#else u_Params.w` string restore in `ForwardPBR.hlsl` and the 3 unit-test contract updates in `186b52d9`:

- **Standalone Wave 2–5 GPU Suites (`cpu`/`dx12`/`vulkan`, `24` Release + `24` Debug runs):**
  `AxleGPUInstanceStreamTests`, `AxleGPUIndirectCullingTests`, `AxleFlatMeshletAndAdmissionTests`, `AxleClusterConeAndHiZTests`, `AxleClusteredForwardPlusTests`, `AxleVisibilityBufferBindlessTests`, `AxleClusterDAGTests`, `AxleMeshShaderVisibilityTests`, `AxleVisBufferBinningTests` — **ALL PASS** (`VisBufferBinning` microbenchmark Release DX12 `Generic 3.302ms / WaveFastPath 3.120ms / TiledBinned 3.753ms`, Vulkan `2.622ms / 3.104ms / 3.052ms`).
- **Packaged, Runtime & Debug Prewarm/Skinned/Export Parity:**
  - `AxlePackagedProductTests` (`cook`, `dx12`, `vulkan`, `opengl` — **4/4 PASS** Release & Debug).
  - `AxleRuntimeRenderTests` (`dx12`, `vulkan` — **2/2 PASS** Release & Debug with `build-debug/Engine/PluginSDK/Debug` on `PATH`).
  - `AxleShaderPrewarmTests` (`4/4` PASS Debug) & `AxleSkinnedRenderingTests` (`3/3` PASS Debug).
  - `scripts/verify_runtime_export.py` **Debug** (`5/5` PASS: `"Selected static Runtime exports and detached native startup: PASS"`).
- **Editor GPU Visual Captures (`--no-fallback --rhi-validation`, `errors = 0`, `failedViews = 0`, `nonFinite = 0`):**
  - `M21_IntegratedShowcase` (Release D3D12/Vulkan + Debug D3D12/Vulkan; `14` PNGs across `default`, `fx`, `cam2` visually inspected): HUD, hero PBR, beacon, VFX, and Render FX UI verified clean.
  - `M15_RoughnessSweep` (D3D12/Vulkan; `4` PNGs `_vp`/`_editor`, `635328` nonBlack pixels visually inspected): smooth rough-to-glossy specular gradient preserved.
  - `U9_Materials` (D3D12/Vulkan; `14` PNGs, `okViews = 84`, `errors = 0` visually inspected): Plum Velvet Sheen, Copper Wax SSS, Dispersive Amber Glass, SSR, and Asset Preview panels verified.

---

## 5. Promoted Feature Matrix & Effective View Route Policy (`SceneRenderSettings` / `GeometryVisibilityPolicy`)

| View / Context | Hardware & Config Condition | Authored `GeometryRouteMode` (`Auto`) -> `EffectiveRoute` | `ClusteredLights` / `Bindless` / `RT` |
| :--- | :--- | :--- | :--- |
| `Main` / `SecondaryCamera` / `CameraPiP` / `AssetPreview` | D3D12/Vulkan `SM 6.5` Mesh Shader + Admitted Meshlets + `Depth` + `MSAA == 1` + `!IsSubCapture` | `VisibilityTaskMesh` | `space3` opt-in (`false` default) / `space9` auto-promoted / `EnableRayTracing = false` |
| `Main` / `SecondaryCamera` / `CameraPiP` / `AssetPreview` | D3D12/Vulkan without Mesh Shader interface (`SupportsMeshShaderInterface = false`) + Admitted Meshlets + `Depth` + `MSAA == 1` | `VisibilityIndexedIndirect` | `space3` opt-in / `space9` auto-promoted / `EnableRayTracing = false` |
| `Main` / `SecondaryCamera` / `CameraPiP` / `AssetPreview` | Missing meshlet admission, `MSAA > 1`, `IsSubCapture`, or `VisBuffer` unavailable | `GPUCulledIndexedIndirectLOD` | `space3` opt-in / `space9` inactive / `EnableRayTracing = false` |
| Any GPU Scene View | Forced `M23_Off` (`CPUForward`) or `OpenGL 4.5` (`gl` backend) | `CPUForward` | Fixed-slot PBR (`GL_NO_ERROR`; >16 point lights gracefully clamped without crash) |
| Shadow Views (CSM / Local Shadows) | D3D12 / Vulkan static shadow casters | Independent `GPUIndirectCuller` shadow path (`GPUFrustumLODCull.hlsl`) + `ShadowLODMaxTexelError = 1.5f` | `space0`..`space2` + `space8` indirect |
| Skeletal Meshes inside Hybrid Views | Any `Visibility*` view with skeletal instances | `Skeletal space6 Forward+` sharing scene depth | Excluded from `VisBuffer` under `SkinningRoutePolicy` |

- **Promoted `SceneRenderSettings` Defaults:** `GeometryRouteMode = GeometryVisibilityMode::Auto`, `EnableClusteredLighting = false` (explicitly opt-in), `EnableBindlessMaterials = false` (auto-promoted when `Visibility*` active), `EnableRayTracing = false`, `EnableMeshLOD = true`, `EnableLODTemporalDither = true`, `LODBias = 0.0f`, `LODHysteresisFraction = 0.10f`, `LODTransitionDuration = 0.15f`, `LODMaxProjectedPixelError = 2.5f`, `EnableShadowLOD = true`, `ShadowLODMaxTexelError = 1.5f`.

---

## 6. Deferred Items, Known Pre-Existing Notes & Handoff State

1. **Independent Codex Acceptance (`C23-12.3`):** Kept **`[ ]` OPEN** in [`PLAN.md`](../milestones/MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md). No claims of completed independent acceptance are made by Gemini.
2. **M16 Ray Tracing (`M16 RT-On` checks):** **`DEFERRED (pending M16 RT)`** across capability checks, captures, and scorecards (`EnableRayTracing = false` = `RT Off + raster fallback`).
3. **Unrelated Pre-Existing M21 Failure (`AxlePreviewRenderTests dx12`):** Fails at `PreviewProductMain.cpp:135` because `AssetKind::Prefab` thumbnail generation is omitted in M21's `AssetThumbnailManager.cpp:246` (while all 3D RHI preview checks in the executable passed). Untouched by M23 and preserved out-of-scope.
4. **M26 Handoff Observation:** On `128`–`320` instance `1080p` workloads, `GPUIndirectLOD` (`GPUCulledIndexedIndirectLOD`) delivers the best end-to-end Release balance (`48.3x` fewer draws, `-27.7%`/`-31.0%` CPU `p50`, `-38.5%` Vulkan GPU `p50`), while `Visibility*` already reduces Vulkan GPU `p50` (`-34.8%` / `-24.8%`) with fullscreen compute `VisBufferResolve` (`10.96–19.80 ms`) and 9-stage Graph orchestration identified for **M26 Performance Rollout**.
