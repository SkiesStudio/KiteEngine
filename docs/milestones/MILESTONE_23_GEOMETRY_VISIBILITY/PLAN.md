# Milestone 23 — Scalable Geometry and Virtual Geometry Plan

**Status** — Proposed execution plan. Implementation starts only at the explicitly released wave, batch, or checkpoint range.
**Execution Structure** — **6 Release Waves / 23 Batches (`M23-A0`..`M23-I3`, split into `34` Atomic Checkpoints)** across Phases `52.0`–`52.3`, covering all `46` canonical requirements (`C23-00.1`..`C23-18.3`).
**Baseline** — Post-M22 `main` (`432db182`): accepted M14 architecture, M15 raster baseline contracts, accepted M16 Material Graph Studio (`MAT-A`..`MAT-E` at `6b189a10`), M19 skeletal skinning (`space6`), M20-C1 native compute-to-indirect foundation (`RHIIndirectCommandBatch` + `RenderGraph::DeclareBuffer`), M21 `AXDC` v3 cooker & packaged gameplay fixture, and M22 CPU simulation scaling (`IsolationMatches=0` + `M22-E2` hardening).
**M16 Ray Tracing Deferred Policy** — Hardware Ray Tracing (`RT-01`..`RT-09`) is currently `DEFERRED` on `main` per [`ROADMAP.md`](../../../ROADMAP.md). All M23 batches execute and close on the **RT Off + raster fallback** matrix while implementing and verifying the shared receiver surface & temporal-validity contract (`depth`, `normal`, `material`, `motion`, and history validity across LOD/cut transitions). Live RT-On Shadows / Reflections / TLAS proxy verification remains `DEFERRED (pending M16 RT)` and does not block M23 closure.
**Watchdog Governance** — Wrap every multi-second build, CTest, native GPU test, capture, benchmark, and soak command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).
**Architecture** — [M23 geometry, visibility and lighting contracts](ARCHITECTURE.md).

---

## 1. Scope, dependencies and M22 handoffs

- **Phase 52.0 (`M23-A0` / `C23-00`)** establishes the clean module boundary before M23 feature expansion by extracting scene rendering (`RenderService`, `SceneExtraction`, `RHISceneRenderer`, `ScenePassConstants.hpp`, `Passes/*`, RHI/GL scene adapters, VFX/Material rendering queues) from `Engine/Scene` into **`Engine/SceneRendering`** (`Axle::SceneRendering`), isolating pure-CPU/DXC `MaterialGraphProgram` into **`Axle::MaterialGraphCompiler`** (so `Engine/Cooker` unlinks `Axle::Scene`), splitting pure-simulation `CameraDirector` (`Engine/Scene`) from GPU view dispatch (`SceneViewDispatcher` in `Engine/SceneRendering`), and removing legacy `Scene::Render*` seams and eager GPU mesh resolution from scene serialization/prefabs/undo.
- **Phase 52.1 (`C23-01`–`C23-03`)** owns cooked autoLOD via pinned `ThirdParty/meshoptimizer` into `AXDC` v3 `LODS` sections (`DerivedCacheStore` + `AXPK` v2), screen-size projected coverage with hysteresis, temporal transitions, and shadow-caster LOD policy.
- **Phase 52.2 (`C23-04`–`C23-12`)** owns GPU-driven geometry (`UnifiedGeometryArena` in `space8`, `GPUInstanceData`, indirect culling for both camera & shadow casters, Two-Phase conservative `max()` Hi-Z occlusion, flat meshlets in `AXDC` v3 `MSHL`, Cluster DAG in `AXDC` v3 `CDAG`, Visibility Buffer + Compute `VisBufferResolvePass` using analytic barycentric derivatives & `space9` generation-safe bindless tables, Skeletal `space6` Forward+ shared-depth routing, and native Task/Mesh rasterization). Fine-grained on-demand geometry page streaming remains a separate feature scope.
- **Phase 52.3 (`C23-13`–`C23-18`)** owns view-frustum Clustered Forward+ lighting (`space3`) shared by Forward (including Skeletal `space6`) and Visibility Resolve, receiver surface & temporal-validity contracts, material binning/wave fast paths, and strict RenderGraph / 64-DWORD Root Signature (`space0`..`space9`) contracts.

### Reference & M22 handoff inputs
- Record [M15 U11-E](../MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#s115-batch-u11-e-checkpoint-u11-e-2-stage--post-refactor-ab-scorecard-parity-and-zero-debt-m15-closure) source and evidence for stateful passes, shared surface and lighting evaluation, view and capture policy, descriptor lifetimes, frame completion, and transient resources.
- Use [M16 RT-01.1 and RT-08D](../MILESTONE_16_RAY_TRACING/PLAN.md) as the receiver-contract reference (`MAT-E` is active; live `RT-01`..`RT-09` execution is gated until M16 RT activation).
- Use the [M19 native skeletal path](../MILESTONE_19_ANIMATION/PLAN.md) for deformed draws, the [M20 shared native indirect fixture](../MILESTONE_20_VFX/PLAN.md) (`RHIIndirectCommandBatch`) for baseline argument/count/completion validation, the [M21 derived-product contract](../MILESTONE_21_COOKER/ARCHITECTURE.md) (`SectionedBinaryContainer` `AXDC` v3, `DerivedCacheStore`, `AXPK` v2) for import/cook integration, and [M22 CPU simulation scaling](../MILESTONE_22_SIMULATION_SCALE/PLAN.md) for dense-scene CPU headroom. Preserve M21's packaged gameplay fixture as the authored-product regression reference.
- Close the three explicit **M22 -> M23 handoffs** from [`M22_CLOSURE_REPORT.md`](../../reviews/M22_CLOSURE_REPORT.md#L93):
  1. Compact prefix `BoneLODPlan` (`ActiveBoneCount`) palette truncation on explicitly remapped M23 skeletal LOD meshes (`M23-B2` / `C23-01.2`).
  2. `RenderMeshInstance::PrevWorldTransform` for non-skinned per-instance motion vectors (`M23-D1` / `C23-04.1`).
  3. Real AABB volume bounds provider for `SceneSpatialGrid::QueryFrustum` (`M23-D1` / `M23-D2`).
- Use CPU indexed Forward as the reference for GPU culling and fixed-slot ForwardPBR as the reference for visibility shading. First prove indexed visibility with flat meshlets, then add Cluster DAG cuts and Task/Mesh rasterization against that reference.

---

## 2. Release waves and atomic checkpoint schedule

Six release waves organize the `23` batches (`M23-A0`..`M23-I3`) into **`34` single-responsibility Atomic Checkpoints** (separating offline C++ cooker code, low-level RHI plumbing, runtime HLSL passes, and shadow/camera paths). In the tables below, `NN.n` means `C23-NN.n`. Section 3 carries the canonical acceptance status.

### Wave 0 — Module separation & GPU contracts (`M23-A0.1`..`M23-A2`)

| Checkpoint | Atomic leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|
| **M23-A0.1** | `00.1` | `Engine/SceneRendering`, `Axle::MaterialGraphCompiler`, `Engine/Scene`, `Engine/Cooker`, `Engine/UI`, `scripts/architecture_rules.json` | Create `Engine/SceneRendering` (`Axle::SceneRendering`) and pure-CPU/DXC `Axle::MaterialGraphCompiler` (`MaterialGraphProgram.*`), move scene rendering/pass/VFX-render/Material-render files per [ARCHITECTURE.md §1.1](ARCHITECTURE.md#11-target-layered-ownership--concrete-file-allocation), unlink `Axle::Scene` from `Engine/Cooker`, add `Axle::SceneRendering` to `UI` while keeping `Plugins/*` & `PluginServices` Scene-only, and pass `check_architecture.py` (`0` allowances) + `U11-B4` facade test. |
| **M23-A0.2** | `00.2` | `CameraDirector`, `SceneViewDispatcher`, `Scene`, `EditorLayer`, `RuntimeLayer` | Split pure-simulation `CameraDirector::Evaluate()` (`Engine/Scene`) from GPU `SceneViewDispatcher::SubmitViews()` (`Engine/SceneRendering`), keep `AnimationPresentationCameraHint` pure-CPU on `Scene`, and pass `CameraDirectorUnitTests` + multi-view Editor/Runtime parity checks in Debug & Release. |
| **M23-A0.3** | `00.3` | `Scene.hpp/.cpp`, `MeshResourceResolver`, `SceneSerializer.cpp`, `SceneExtraction.cpp` | Remove `Scene::RenderGeometryPass`, `RenderShadowPass`, `RenderSkeletalMeshes`, and `m_ExtractionMaterialCache`; split pure-CPU mesh identity/URI from GPU upload in `MeshResourceResolver`; remove stale `RHIMeshRegistry.hpp` include in `SceneSerializer.cpp`; pass headless `Prefab*`, `SceneUndoUnitTests`, `SceneCodecUnitTests`, and `verify_runtime_export.py` in Debug & Release. |
| **M23-A1** | `11.1`, `18.1` | `RenderCapabilities`, `RenderGraph`, `Engine/SceneRendering` | Freeze capability branches (Skeletal `space6` shared-depth routing + RT-Off vs gated M16 RT-On), freeze the **`space0`..`space9` Root Signature Space Map** (`< 64` DWORDs on D3D12), supported view policies, and RenderGraph resource/usage contracts. |
| **M23-A2** | `11.2`, `18.2` | `Engine/RHI` (`RHIIndirectCommandBatch`, `RHICommandBuffer`), `Tests/` | Extend and rerun the M20-C1 compute-to-indexed-indirect fixture for geometry argument ABI, count modes (`HardwareCountBuffer`/`FixedCount`), storage-to-indirect barriers, and buffer/descriptor leases across overlapping frames on D3D12 and Vulkan. |

### Wave 1 — Cooked autoLOD & screen-size selection (`M23-B1.1`..`M23-C2.2`)

| Checkpoint | Atomic leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|
| **M23-B1.1** | `01.1` | `ThirdParty/meshoptimizer`, `Engine/Asset`, `Engine/Cooker` | Vendor & pin `ThirdParty/meshoptimizer` (`UPSTREAM_PIN.txt` + CMake) and implement deterministic static-mesh LOD simplification (`100/50/25/10%` targets, attribute discontinuity/material seam preservation, error bounds & stop reasons). |
| **M23-B1.2** | `03.1` | `Engine/Cooker`, `DerivedCacheStore`, `Engine/Asset` | Serialize & validate `AXDC` v3 `LODS` optional-fallback sections, `DerivedCacheStore` provenance/invalidation, `AXPK` v2 packaging, and LOD0 recovery when optional sections are missing or corrupt. |
| **M23-B2** | `01.2` | `Engine/Animation` (`Skeleton`, `BoneLODPlan`), `Engine/Cooker`, `Engine/SceneRendering` | Cook & decode skeletal LODs integrating M22's compact prefix `BoneLODPlan` (`ActiveBoneCount`) on explicitly remapped skeletal LOD meshes. Render selected levels across multiple poses on `AxleSkinnedRenderingTests` (`dx12`, `vulkan`, `gl`). |
| **M23-C1** | `02.1` | `Engine/SceneRendering` (`SceneViewDispatcher`, LOD selector) | Projected coverage against conservative bounds and per-view hysteresis in production camera views. Compare selected LOD sequence against a reference trace across near-plane intersections, scale edits, resizes, and camera cuts. |
| **M23-C2.1** | `02.2` | `Engine/SceneRendering`, `Passes/ForwardOpaquePass` | Camera temporal dither LOD transitions across supported opaque, cutout, blended, picking, and TAA/MSAA paths with zero depth holes or persistent ghosting. |
| **M23-C2.2** | `03.2` | `Engine/SceneRendering`, `Passes/ShadowPass` | Independent light-space/cascade shadow-caster LOD selection policy and silhouette/contact parity checks under camera and light movement. |

### Wave 2 — GPU instance stream, arena, culling & flat meshlets (`M23-D1.1`..`M23-E3`)

| Checkpoint | Atomic leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|
| **M23-D1.1** | `04.1` | `RenderWorld.hpp`, `SceneSpatialGrid`, `SceneExtraction`, `Engine/SceneRendering` | Add `RenderMeshInstance::PrevWorldTransform` (from `SceneTransformHistory`), wire real entity AABB volume bounds into `SceneSpatialGrid::QueryFrustum`, introduce **`UnifiedGeometryArena`** (`ByteAddressBuffer` sub-allocator in `space8`), and pack `GPUInstanceData` ABI. |
| **M23-D1.2** | `04.2` | `Engine/SceneRendering`, `Engine/RHI` | Implement completion-owned frame stream upload slices and geometry/material generation retention across overlapping views, ring exhaustion, failed submission, and device reset. |
| **M23-D2.1** | `05.1` | `Engine/SceneRendering`, `RHIIndirectCommandBatch` | GPU frustum culling and single-arena (`UnifiedGeometryArena`) multi-draw discrete-LOD indexed indirect rendering for camera views. Verify CPU/GPU parity across nonzero offsets/empty/overflow cases and measure submission/binding/batch costs. |
| **M23-D2.2** | `03.2`, `05.1` | `Passes/ShadowPass`, `RHIIndirectCommandBatch` | Reuse GPU frustum culling + `UnifiedGeometryArena` indexed indirect in **`ShadowPass`** (CSM cascades & active Local Shadow casters) with GPU shadow-LOD selection, eliminating `O(N * Cascades)` CPU shadow draw loops for static casters. |
| **M23-E1.1** | `06.1`, `06.2` | `ThirdParty/meshoptimizer`, `Engine/Cooker`, `Engine/Asset` | Cook bounded flat meshlets (`<= 64` verts / `<= 126` tris, cones, locked boundaries) via `meshoptimizer` and serialize/validate `AXDC` v3 `MSHL` optional-fallback sections with discrete-LOD fallback. |
| **M23-E1.2** | `06.3` | `Engine/SceneRendering`, `UnifiedGeometryArena` | Implement GPU VRAM budget admission controller into `UnifiedGeometryArena`, staging domain accounting, preflighted indexed fallback under forced budget pressure, and hot-reload generation retention. |
| **M23-E2** | `05.2` | `Engine/SceneRendering`, HLSL compute culling | Add conservative meshlet normal-cone rejection and verify exact parity against cone-disabled references for near-plane, nonuniform-scale, mirrored, and two-sided geometry. |
| **M23-E3** | `05.3` | `Passes/HiZGenerationPass`, `Engine/SceneRendering` | Add conservative `max()` depth pyramid (preserving SSR's `min()` semantics) and explicit two-phase Hi-Z culling edges. Verify same-frame recovery at openings and after occluder motion, history resets, and view changes. |

### Wave 3 — Clustered Forward+ lighting (`M23-F1`..`M23-F2`)

| Checkpoint | Atomic leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|
| **M23-F1** | `13.1`, `14.1` | `Engine/Renderer` (`FroxelShaderConstants`), `Engine/SceneRendering` | Build the view-frustum 3D cluster grid and run deterministic `ClusterLightCulling` in **`space3`** for directional, point, spot, and rect lights. Verify GPU readbacks against a CPU reference beyond legacy fixed-array limits. |
| **M23-F2** | `14.2`, `15.1` | `Passes/ForwardOpaquePass`, `Passes/TransparentAndRefractionPass`, `MaterialGraph*` | Integrate bounded cluster capacity/overflow diagnostics and `space3` clustered shading on opaque & transparent ForwardPBR (including Skeletal `space6`) and supported generated Material Graphs with overlapping lights and refraction. |

### Wave 4 — Visibility Buffer, bindless resolve & hybrid surface contracts (`M23-G1`..`M23-G4`)

| Checkpoint | Atomic leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|
| **M23-G1** | `08.1`, `08.2` | `Engine/SceneRendering` (`Passes/*`) | Freeze visibility & depth ABI (`space8`) and record indexed opaque coverage in mixed Visibility/Forward views, explicitly verifying **Skeletal `space6` Forward+ & cutout shared-depth arbitration**, sky, picking, and downstream inputs. |
| **M23-G2** | `09.1` | `Engine/SceneRendering` (`VisBufferResolvePass`) | Run dedicated **Compute `VisBufferResolvePass`** reading `UnifiedGeometryArena` (`space8`) & `ClusterLightCulling` (`space3`), computing **Analytic Clip-Space Barycentric Partial Derivatives** (`SampleGrad` UV derivatives + exact motion) with HDR parity against ForwardPBR. |
| **M23-G3.1** | `09.2` | `Engine/RHI` (`RHIBindlessRegistry`), `Engine/SceneRendering` | Upgrade `RHIBindlessRegistry` in **`space9`** into generation-safe typed texture/sampler/material tables within D3D12's 64-DWORD Root Signature budget, with descriptor tier budgets, nonuniform reflection validation (DXIL/SPIR-V), defaults, and deferred retirement. |
| **M23-G3.2** | `09.3`, `15.2`, `17.1` | `Axle::MaterialGraphCompiler`, `Passes/*`, `RenderGraph` | Extend `space9` bindless resolve to supported generated Material Graphs (with `space1` fixed-slot Forward parity & fallback), share one `space3` `ClusterLightCulling` grid generation across Forward & Resolve, and validate single-grid graph order. |
| **M23-G4** | `15.3`, `17.2`, `18.3` | `Passes/GeometrySurfacePass`, `Passes/*`, `RenderGraph` | Prepare receiver `depth/normal/material/motion` and per-sample temporal history validity across LOD/route transitions; validate hybrid pass ordering and mixed-view resource lifetimes under **RT Off + raster shadows/SSR/planar/probes** (RT-On shadow/reflection passes remain gated on M16 RT). |

### Wave 5 — Cluster DAG, Task/Mesh shaders, material binning & acceptance (`M23-H1.1`..`M23-I3`)

| Checkpoint | Atomic leaves | Primary modules / targets | Deliverable and batch gate |
|---|---|---|---|
| **M23-H1.1** | `07.1` | `Engine/Cooker`, `Engine/Asset`, `ThirdParty/meshoptimizer` | Offline Cooker Cluster DAG builder (`AXDC` v3 `CDAG` optional-fallback sections, atomic replacement groups, locked shared boundaries, cycle/seam/coverage validator) + `C23-06.3` VRAM admission recheck. |
| **M23-H1.2** | `07.2` | `Engine/SceneRendering` (`UnifiedGeometryArena`, HLSL compute DAG traversal) | Runtime GPU compute Cluster DAG cut selector (bounded traversal/output queues, atomic group cuts, discrete-LOD fallback, seam & temporal history parity on indexed visibility route). |
| **M23-H2.1** | `10.1` | `Engine/RHI` (`RHIDevice`, `RHICommandBuffer`, `RHIPipeline`), `Tests/` | Acquire `nri::MeshShaderInterface` in `RHIDevice`, implement `DrawMeshTasks`/`DrawMeshTasksIndirect` in `RHICommandBuffer`, add Mesh/Task PSO creation in `RHIPipelineCache`, and pass native D3D12/Vulkan RHI reflection & fallback fixture. |
| **M23-H2.2** | `10.2` | `Engine/SceneRendering` (`UnifiedGeometryArena`, Task/Mesh HLSL) | Production Task/Mesh cluster rasterizer pulling from `UnifiedGeometryArena` (`space8`), matching indexed visibility cluster cut, per-pixel ID, depth, and HDR output. |
| **M23-I1** | `16.1`, `16.2` | `Engine/SceneRendering` (Compute `VisBufferResolvePass`) | Measure bounded tile/material bins and a capped same-material wave fast path in Compute `VisBufferResolvePass` against the generic resolve. Verify generic fallback on mixed/overflow waves and record promotion measurements. |
| **M23-I2.1** | `11.3`, `12.1`, `17.3` | `Tests/`, `Editor`, `Runtime`, `docs/reviews/` | Freeze integrated candidate; run dense-scene geometry/lighting Release scorecards (with M22 CPU scaling active), production downgrade/recovery gates, clustered/overflow parity, and OpenGL 4.5 Forward evidence. |
| **M23-I2.2** | `12.2` | `Editor`, `Runtime`, `Tests/` | Execute Editor GPU visual capture matrix, failure/lifecycle tests (resize, reload, device reset), and 1,000-frame steady-state soak on physical D3D12 and Vulkan. |
| **M23-I3** | `12.3` | `docs/reviews/` | Consolidated independent review (`Codex` per `WORKING_PROTOCOL.md`), corrections, and required rechecks on final source; publish supported configurations, defaults, and evidence ledger. |

---

## 3. Canonical atomic checklist

### Phase 52.0 — Scene & SceneRendering Module Separation

#### C23-00 — `Engine/SceneRendering` extraction, `CameraDirector` split & `Scene` cleanup

- [x] **C23-00.1 — Extract `Engine/SceneRendering` (`Axle::SceneRendering`) and isolate `Axle::MaterialGraphCompiler`.** Move `RenderService`, `RenderRollout`, `RenderSnapshotQueue`, `RenderWorker`, `RenderWorkerCapture`, `SceneExtraction`, `RHISceneRenderer`, `RHISceneRendererPasses`, `ScenePassConstants.hpp`, `Passes/*`, RHI/GL scene adapters (`SceneRenderer`, `SceneRenderBridge`, `RHIMeshRegistry`, `RHIObjectPicker`, `RHIEnvironment`, `RHILocalShadows`, `RHIShadowDepthAtlas`, `RHICascadedShadows`, `GLSkeletalMeshAdapter`, `GLVFXCompatibilityAdapter`, `ParticleRenderer`), `VFXRenderPlanner`/`VFXCompileQueue`/`VFXMaterialBinding`, `MaterialTextureCache`/`CustomMaterialProgram`/`MaterialGraphResources.cpp` (native GPU resource upload)/`MaterialGraphRuntime`/`MaterialGraphCompileQueue`, and embedded HLSL sources into `Engine/SceneRendering` above `Engine/Scene`, `Engine/Renderer`, `Engine/RHI`, and `Engine/PhysicsDebug`. Isolate `MaterialGraphProgram.{hpp,cpp}`, `MaterialGraphLayout.cpp`, and pure-CPU `MaterialGraphInstance`/`RenameMaterialGraphParameter` (CPU/DXC lowering + layout/reflection) into **`Axle::MaterialGraphCompiler`** (depending only on `Axle::Asset`, `Axle::Renderer`, `Axle::RHI`) so `Engine/Cooker` (`ShaderPrewarmer` + `AssetDSL`-based `ProjectCooker`) unlinks `Axle::Scene` completely and never pulls `RHIDevice::Init`. Update `CMakeLists.txt`, `scripts/architecture_rules.json` (adding `Axle::SceneRendering` to `UI` while keeping `Plugins/*` and `PluginServices` Scene-only, forbidding `Scene -> SceneRendering`, `Scene -> PhysicsDebug`, `Cooker -> Scene`, `Cooker -> SceneRendering`, and `Scripts`/`PluginServices` -> `SceneRendering`, and preserving `m14_boundary_rules`), and all `Editor`, `Runtime`, `UI`, and `Tests` link edges.
  - **PASS when** `python scripts/check_architecture.py` passes with `0` allowances, `Scripts` (`AxleScripts.dll`), `PluginServices`, and `Cooker` compile/link without `Scene`, `SceneRendering`, or `PhysicsDebug` (except `Scripts`/`PluginServices` -> `Scene`), `RHISceneRenderer.hpp` preserves the `U11-B4` friendless facade test, and Debug/Release `AxleAllTests` (`ctest`) plus `scripts/verify_runtime_export.py` pass with zero functional regression.
- [x] **C23-00.2 — Split `CameraDirector` (Simulation) from `SceneViewDispatcher` (Rendering).** Retain `CameraRigSystem` and `CameraDirector::Evaluate()` (plus `CameraPose` and pure `DirectedCameraView` descriptors) and pure-CPU `AnimationPresentationCameraHint` in `Engine/Scene` with zero dependency on `RenderService`, `RuntimeRenderTargetRegistry`, `RHIDevice`, `RHITexture`, `RHIViewTargets`, or `Framebuffer`. Move `ViewDispatchParams` and `SubmitViews()` into `SceneViewDispatcher` inside `Engine/SceneRendering`, and cut over `EditorLayer`, `RuntimeLayer`, and camera dispatch tests.
  - **PASS when** `CameraDirector.hpp` and `CameraDirector.cpp` compile with zero RHI/GPU/RenderService includes, `SceneAudioBridge`, `SceneVFXSystem`, `Scene::ExecuteLatePresentationPhase`, and `AnimationPresentationCameraHint` operate unchanged in pure `Scene`, and `CameraDirectorUnitTests` plus multi-view/RT/overlay Editor & Runtime parity checks pass in Debug & Release.
- [x] **C23-00.3 — Clean legacy `Scene` render seams and eager GPU mesh resolution in codecs/prefabs/undo.** Remove `Scene::RenderGeometryPass`, `Scene::RenderShadowPass`, `Scene::RenderSkeletalMeshes`, `Scene::GetExtractionMaterialCacheSlot()`, and `Scene::m_ExtractionMaterialCache` from `Scene.hpp/.cpp` (migrating remaining legacy test callers onto `SceneRenderBridge`/`SceneRendering` and owning extraction material cache state inside `SceneRendering`). Split pure-CPU mesh identity/URI canonicalization (`ParseBuiltinMesh`, `MeshSourceRevision`, optional `BuiltinMeshURIResolver`) in `Engine/Scene` from lazy GPU mesh upload (`BuiltinMeshResources`, `ResolveMeshResources`, `RHIMeshRegistry`, `PrimitiveMesh`, `CreateVertexArrayFromMeshSource`) in `Engine/SceneRendering` so `SceneSerializer`, `PrefabSerializer`, `PrefabComposer`, `SceneTransactionHistory`, and `SceneComponentCodecs` never touch `RHIDevice` or `SceneRenderBridge` during pure-CPU operations. Remove the stale `#include <Axle/RHIMeshRegistry.hpp>` from `Engine/Scene/src/SceneSerializer.cpp`.
  - **PASS when** `Scene.hpp` has zero `Render*Pass`/`RenderSkeletalMeshes`/`void*` extraction cache members, `PrefabUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests`, and `SceneCodecUnitTests` execute headless without GPU/RHI initialization, and all scene/mesh/animation/environment rendering tests pass in Debug & Release.

### Phase 52.1 — Cooked autoLOD

#### C23-01 — Automated mesh decimation

- [x] **C23-01.1 — Generate static LOD chains during import/cook.** Vendor and pin `ThirdParty/meshoptimizer` (`UPSTREAM_PIN.txt` + CMake) and integrate it in the shared derived-geometry build path emitting the `LODS` optional-fallback section in M21's 64-bit `AXDC` v3 container. Preserve LOD0, material assignment, attribute discontinuities, and authored data.
  - **PASS when** suitable fixtures produce LOD1/2/3 near the `50/25/10%` triangle targets. A mesh that reaches an error or topology limit retains a valid level, with actual triangle counts, measured errors, and the stop reason recorded. Verify valid bounds and indices and deterministic results for repeated equivalent inputs.
- [x] **C23-01.2 — Generate skeletal and supported deforming LODs.** Preserve the skeletal geometry contract, vertex attributes, weights, joints, and material slots. Integrate M22's `Skeleton::BuildPrefixBoneLODPlan` (`BoneLODPlan`) to emit and bind compact prefix `ActiveBoneCount` palettes when skeletal LOD vertices are explicitly remapped. Keep a valid base representation for unsupported deformation.
  - **PASS when** imported and cooked products render supported LODs in multiple poses on `AxleSkinnedRenderingTests` (`dx12`, `vulkan`, `gl`) without invalid weights, slot changes, compact-palette indexing faults, or seams beyond the frozen tolerance. An incompatible derived level selects the valid base representation with a diagnostic.

#### C23-02 — Screen-size selection and transitions

- [x] **C23-02.1 — Implement projected coverage and hysteresis.** Use conservative projected bounds and view-specific selection history. Freeze thresholds, projection behavior, hysteresis, and resets.
  - **PASS when** threshold jitter does not oscillate across levels, expected crossings and resets occur, and distinct views select independently. Cover near-plane intersections, scale changes, viewport resizing, and camera cuts.
- [x] **C23-02.2 — Integrate temporal transitions.** Use consistent dither coverage across geometry, depth, normal, motion, and picking as applicable. Preserve blended-surface ordering and alpha semantics under the declared transition policy.
  - **PASS when** motion sequences show no LOD pop, depth holes, doubled coverage, incorrect picking, or persistent ghosting. Exercise supported opaque, cutout, blended, and animated assets with the applicable TAA and MSAA modes.

#### C23-03 — Shadow LOD and cache lifetime

- [x] **C23-03.1 — Version and validate derived mesh data.** Key `DerivedCacheStore` entries by source identity and revision/content, cook profile, schema, and `meshoptimizer` version using `AXDC` v3 `SectionedBinaryContainer` (`LODS`, `MSHL`, `CDAG` with `AXDC_SECTION_OPTIONAL_FALLBACK`). Publish complete products with validated section ranges and material mapping inside `AXPK` v2 packaged assets.
  - **PASS when** changing relevant inputs invalidates the product, identical inputs produce deterministic results, and Editor loose and Runtime packaged paths use equivalent LODs. Missing or corrupt optional `AXDC` sections recover LOD0 from a valid base product. Mounted `AXPK` packages remain read-only.
- [x] **C23-03.2 — Select a shadow-caster LOD independently and route static casters via GPU culling.** Use light-space/cascade coverage, geometry error, and material policy to permit coarser casters within the shadow tolerance, and drive CSM cascades and active Local Shadow casters through GPU frustum culling + `UnifiedGeometryArena` indexed indirect (`M23-D2.2`) so shadow submission avoids `O(N * Cascades)` CPU draw loops.
  - **PASS when** the selected caster reduces triangles on the scale fixture, static shadow passes execute via GPU-culled indirect commands on D3D12/Vulkan, and contacts, cutouts, and silhouettes stay within the frozen limits. Off-camera casters and independently rendered cascades remain correct under camera and light movement.

### Phase 52.2 — GPU-driven geometry and visibility

#### C23-04 — GPU instance stream

- [x] **C23-04.1 — Define `UnifiedGeometryArena` and pack the instance ABI.** Add `RenderMeshInstance::PrevWorldTransform` (populated from M22's `SceneTransformHistory`), wire a real entity AABB volume bounds provider for `SceneSpatialGrid::QueryFrustum`, and sub-allocate static/meshlet geometry into `UnifiedGeometryArena` (`ByteAddressBuffer` in `space8`). Include stable instance identity and generation, current/previous transforms, conservative bounds, geometry/material references, meshlet/LOD/arena byte offsets, and visibility flags in `GPUInstanceData` packed from the immutable `RenderWorld` snapshot.
  - **PASS when** CPU layout assertions and DXIL/SPIR-V use agree, `SceneSpatialGrid::QueryFrustum` uses real AABB volumes, `UnifiedGeometryArena` offsets bind cleanly within `space8`, and extraction fixtures preserve stable identity, material mapping, and non-skinned/skinned motion across reorder, spawn/despawn, and reload.
- [x] **C23-04.2 — Retain frame stream generations.** Use completion-owned upload slices and retain the exact geometry/material generations they reference.
  - **PASS when** overlapping views/frames, ring exhaustion, failed submission, and device reset preserve valid in-flight data, publish deterministic fallback/diagnostics on failure, and safely reclaim retired slices.

#### C23-05 — GPU culling and indirect commands

- [x] **C23-05.1 — Emit frustum-culled discrete-LOD indexed commands.** Group compatible pipelines and `UnifiedGeometryArena` bindings atop `RHIIndirectCommandBatch` for both camera views (`M23-D2.1`) and CSM/local shadow passes (`M23-D2.2`). Define the draw record lookup, capacity, deterministic output ordering, and submission policy for `HardwareCountBuffer` and `FixedCount` modes.
  - **PASS when** native argument and instance readbacks, submitted draws, and image coverage match a CPU reference at identical LOD across camera and shadow views. Include mixed meshes, nonzero index/vertex/instance offsets, empty outputs, and command overflow. Record CPU submission time, binding changes, and indirect batch counts for repeated and distinct geometry inside `UnifiedGeometryArena`.
- [x] **C23-05.2 — Add safe meshlet normal-cone rejection.** Define transform and material conditions for cone use, with a conservative path for unproven bounds.
  - **PASS when** visible coverage agrees with the cone-disabled reference for near-plane, nonuniform-scale, mirrored, and two-sided cases, while a suitable workload demonstrates genuine cone rejection.
- [x] **C23-05.3 — Add two-phase conservative Hi-Z occlusion.** Reuse `HiZGenerationPass` where compatible to build a `max()` occlusion pyramid (preserving SSR's `min()` reduction semantics), use compatible history to defer candidates, render first-phase depth from valid current-view coverage, and retest deferred work against current conservative depth before final visibility.
  - **PASS when** the graph proves first-phase depth feeds the current pyramid and retested draws contribute to final coverage in the same frame. Verify no false rejections in margin, thin-occluder, opening, odd-size, and moving-camera/occluder fixtures. Include a change of occluder LOD or route that exposes an opening, and verify history invalidation, fail-open behavior, and measured rejection for genuinely occluded geometry.

#### C23-06 — Flat meshlet product

- [x] **C23-06.1 — Cook bounded meshlets and retain source correspondence.** Generate meshlets via pinned `meshoptimizer` of at most `64` vertices and `126` triangles in the default profile. Preserve stable cluster IDs, source triangle and material mapping, conservative bounds/cones, and locked boundary metadata.
  - **PASS when** deterministic static fixtures reproduce original triangle coverage and material assignment, and every meshlet respects the profile limits and measured bounds.
- [x] **C23-06.2 — Serialize and validate meshlet data.** Store flat meshlet payloads in the `AXDC` v3 `MSHL` section (`AXDC_SECTION_OPTIONAL_FALLBACK`), version ranges and identity within the derived geometry product, and define invalidation on geometry revisions.
  - **PASS when** loose and cooked loads agree, malformed `MSHL` ranges/IDs fail safely, and an unavailable or incompatible meshlet product routes to the corresponding discrete-LOD draw.
- [x] **C23-06.3 — Admit complete geometry generations within a GPU memory budget.** Account for meshlet and hierarchy data, fallback geometry, and overlapping generations. Track upload staging separately by memory domain. Establish an available indexed fallback before admitting an optional product. Report admission and fallback reasons by asset.
  - **PASS when** constrained-budget fixtures on both native backends reject an oversized product or replacement, retain complete raster coverage through an available budgeted fallback, and recover when the replacement fits. Hot reload and failed upload keep memory bounded while protecting in-flight generations.

#### C23-07 — Cluster DAG

- [x] **C23-07.1 — Cook a deterministic hierarchy with locked shared boundaries.** Emit `AXDC` v3 `CDAG` optional-fallback sections recording complete group replacements with shared conservative bounds and error. Validate parent/child coverage, stable IDs, material mapping, and compatible seams.
  - **PASS when** topology validation detects cycles, invalid ranges, incomplete group replacements, and broken coverage. Adjacent levels preserve shared boundary loops in deterministic fixtures. With the production hierarchy payload, recheck admission, replacement, and fallback under `C23-06.3`.
- [x] **C23-07.2 — Select legal cluster cuts on the GPU by projected error.** Traverse the cooked DAG per view with declared work and output bounds. Apply each group transition as a unit. Publish one complete cut for indexed rasterization and the later Task/Mesh route. Select a valid coarser cut or discrete LOD when traversal cannot finish within its bounds.
  - **PASS when** both native backends match a CPU reference on deterministic cuts and budget decisions without reading back to submit the frame. Exercise invalid hierarchy fallback and force traversal/output exhaustion during a group refinement. Verify complete coverage and compare mixed-level neighbors and moving-camera transitions for cracks, duplicate coverage, and visible pop. Rerun the per-sample history validity fixture from `C23-15.3` with an actual DAG cut change.

#### C23-08 — Visibility Buffer

- [x] **C23-08.1 — Freeze the visibility and depth ABI (`space8`).** Define instance/cluster/primitive identity, integer attachment format, clear sentinel, capacity, multi-draw partitioning, depth convention, sample count, and supported material coverage.
  - **PASS when** native readback disambiguates repeated mesh instances, primitive offsets, and partitions, preserves exact background IDs, and exercises identity capacity without wrapping or aliasing.
- [x] **C23-08.2 — Record indexed visibility in mixed views and route skeletal meshes safely.** Use a dedicated pass and share depth ownership with applicable Forward opaque/cutout draws and **Skeletal `space6` Forward+ opaque meshes** (keeping skeletal meshes out of `VisBuffer` until a deformed vertex arena exists under `SkinningRoutePolicy`). Preserve sky, picking, and the downstream surface and motion inputs.
  - **PASS when** mixed coverage and depth match the product raster reference, Skeletal `space6` and unsupported materials retain their applicable Forward+ depth-shared behavior, and each opaque pixel is shaded by its selected owner.

#### C23-09 — Visibility resolve and bindless material table

- [x] **C23-09.1 — Reconstruct and shade supported built-in PBR surfaces in Compute.** Implement `VisBufferResolvePass` as a **Compute Shader** reading `VisBuffer` + `UnifiedGeometryArena` (`space8`), `ClusterLightCulling` (`space3`), and **Analytic Clip-Space Barycentric Partial Derivatives** (`SampleGrad` UV derivatives, tangent basis, and exact motion from `PrevClipPos`) with shared surface/lighting evaluation.
  - **PASS when** attribute/HDR readbacks and images agree with fixed-slot ForwardPBR within the frozen tolerances, including clipping, minified textures, normal maps, UV seams, and primitive boundaries with zero quad-derivative silhouette artifacts.
- [x] **C23-09.2 — Upgrade `RHIBindlessRegistry` (`space9`) to generation-safe typed material tables.** Define descriptor index domains, default resources, nonuniform lookup, descriptor tier budgets (within D3D12's 64-DWORD Root Signature ceiling), and deferred retirement beyond the initial texture-only prototype.
  - **PASS when** native DXIL/SPIR-V use and reflection agree, Root Signatures stay `< 64` DWORDs, mixed materials sample the intended resources, and stale, missing, and exhausted entries yield specified diagnostics and valid default or fixed-slot raster output.
- [x] **C23-09.3 — Add validated dynamically indexed bindings for supported generated Material Graphs.** Publish the supported graph/resource classes and share the existing material interpretation. Route graphs outside that contract to their compatible fixed-slot Forward path.
  - **PASS when** supported generated shaders run with typed dynamic indexing and match their fixed-slot raster references on both native backends. Test mixed supported/unsupported graphs and a descriptor-tier downgrade in the production renderer.

#### C23-10 — Task and mesh shaders

- [ ] **C23-10.1 — Add native RHI pipeline and command support.** Acquire `nri::MeshShaderInterface` in `RHIDevice`, implement `DrawMeshTasks`/`DrawMeshTasksIndirect` in `RHICommandBuffer`, and add Mesh/Task PSO creation in `RHIPipelineCache`. Gate task/mesh on `IsMeshShaderSupported`, limits, shader reflection, and validated native commands while retaining indexed indirect as the equivalent geometry path.
  - **PASS when** D3D12 and Vulkan compile (`as_6_5+`/`ms_6_5+`), reflect, and run a native fixture, with unsupported features, limits, or shader failures selecting the declared indexed fallback.
- [ ] **C23-10.2 — Rasterize the same cluster cut and identity.**
  - **PASS when** native mesh and indexed modes match selected cluster/primitive coverage, depth, visibility IDs, and images at a fixed cluster cut. Test route changes and capture diagnostics.

#### C23-11 — Capabilities and fallbacks

- [x] **C23-11.1 — Define independent capability, Root Signature space ABI (`space0`..`space9`), and effective-view policy.** Consume the shared capability matrix and distinguish indexed indirect, draw count, visibility format/resolve, descriptor indexing, Task/Mesh, clustered shading, Skeletal `space6` Forward+ routing, and RT (explicitly separating active RT Off + raster fallback from gated M16 RT-On axes). Freeze the engine-wide `space0`..`space9` Root Signature Space Map (`< 64` DWORDs on D3D12) and classify unsupported view, sample-count, and material combinations.
  - **PASS when** policy tests cover each independent axis, D3D12 Root Signatures across M23 pipelines remain strictly `< 64` DWORDs without colliding with `space0`..`space7`, eligibility resolves before recording, and authored settings are preserved while reporting the effective route and reason.
- [x] **C23-11.2 — Prove a portable indexed-indirect baseline.**
  - **PASS when** a native fixture exercises supported `HardwareCountBuffer` and bounded `FixedCount` command modes on `RHIIndirectCommandBatch`, verifies draw/instance lookup and invalid range behavior, and demonstrates indexed direct/Forward when indirect is unavailable.
- [ ] **C23-11.3 — Verify production downgrades and recovery.**
  - **PASS when** forced Off, capability masks, resource/shader failures, and budget overflow preserve applicable visuals and authored data across Editor, Preview, Runtime loose/cooked, and declared subcaptures. Archive OpenGL 4.5 Forward evidence and distinguish physical adapter limits from forced downgrades.

#### C23-12 — Scale and final acceptance

- [ ] **C23-12.1 — Measure dense-scene geometry and lighting.** Compare the M15/M16 raster baseline (`M23 Off`) and eligible M23 routes under identical inputs (with M22 CPU simulation scaling active so CPU throttling does not mask GPU measurements). Isolate draw submission, triangle reduction, visibility bandwidth, resolve, and cluster costs. Include a close-to-far path with subpixel triangles and a layered opaque case with substantial overdraw.
  - **PASS when** the Release scorecards meet frozen fixture-specific CPU/GPU and memory budgets, show the target gain for promoted routes, and record reproducible counts and distributions. Report GPU geometry memory, derived package growth, and cold cook/load costs for the dense assets.
- [ ] **C23-12.2 — Verify integrated visual and lifecycle stability.**
  - **PASS when** the final candidate passes the native, fallback, deterministic readback, Editor visual, and lifecycle/soak matrix in Section 4. Report validation errors, effective routes, resource retirement, and image/temporal comparisons.
- [ ] **C23-12.3 — Complete the consolidated independent acceptance.**
  - **PASS when** the report maps every atomic leaf to production callers and verified evidence, closes required findings and rechecks, and records the accepted feature matrix, defaults, and source.

### Phase 52.3 — Clustered Forward+ and shared scheduling

#### C23-13 — View-frustum cluster grid

- [x] **C23-13.1 — Build a view-local grid (`space3`) with explicit tile and depth slicing.** Freeze tile dimensions, logarithmic depth mapping, clip range, projection policy, precision, and resource identity in `space3`. Reuse M15 `FroxelShaderConstants` projection math where equivalent.
  - **PASS when** CPU and native GPU references agree over tile/clip/slice boundaries, odd view sizes, and different views. Transparent samples select clusters using their own fragment depth.

#### C23-14 — Light culling and overflow

- [x] **C23-14.1 — Emit deterministic light offsets and indices (`space3`).** Source the eligible `RenderWorld` light lists and classify directional, point, spot, and rect lights conservatively. Keep shadow-map budgets explicit and distinct from cluster list capacity.
  - **PASS when** readbacks match reference classification for all types, resolve stable light identity across order changes, and cover a workload beyond the legacy fixed-array limits.
- [x] **C23-14.2 — Handle capacity limits with diagnostic fallback.** Bound total and per-cluster work, define a deterministic over-capacity route, and publish counters and the effective policy.
  - **PASS when** repeated overflow produces the same documented result and diagnostics, writes stay in bounds, remaining supported lights are evaluated once, and removing pressure recovers the normal route.

#### C23-15 — Shared clustered consumers and hybrid lighting

- [x] **C23-15.1 — Validate clustered lighting on Forward opaque and transparent surfaces.**
  - **PASS when** built-in ForwardPBR and supported generated Material Graph variants consume the same view grid with consistent attenuation, shadow identity, and transparent fragment depth. Check against reference shading with overlapping lights, filters, and refraction.
- [x] **C23-15.2 — Use the same grid for visibility shading.**
  - **PASS when** mixed visibility/Forward frames match the shared lighting reference and avoid double accumulation or stale cluster reads on either route.
- [x] **C23-15.3 — Preserve receiver surface contracts and secondary lighting readiness.** Prepare `depth/normal/material/motion` inputs from final opaque coverage and reuse shared surface terms in later shading. Provide per-sample temporal history validity when an LOD or route change alters geometry.
  - **PASS when** `depth/normal/material/motion` receiver inputs are ready for their consumers even with SSR, planar, TAA, and RT disabled, raster reflection/shadow/planar/probe fallbacks consume shared surface terms cleanly, and moving a camera through a geometry LOD or route transition on a reflective surface suppresses invalid history at affected samples while preserving valid history on unchanged samples. Record surface preparation cost and target bandwidth under RT Off; live RT-On shadow visibility and RT reflection resolve parity remain `DEFERRED (pending M16 RT)`.

#### C23-16 — Material divergence

- [ ] **C23-16.1 — Add bounded tile/material bins and built-in PBR families over the generic resolve.**
  - **PASS when** classification and permuted dispatch match the generic result, mixed/overflow cases recover through the generic path, and controlled coherent and mixed scenes report classification, resolve, and pipeline costs.
- [ ] **C23-16.2 — Add a same-material wave fast path.**
  - **PASS when** supported wave modes preserve output across wave sizes and heterogeneous material keys, fall back to the generic path when required, and have measured evidence and a documented shader-family/permutation cap.

#### C23-17 — Pass order and evidence

- [x] **C23-17.1 — Schedule one grid before its Forward and resolve consumers.**
  - **PASS when** production graph records cluster build before reads and binds one compatible grid generation across all consumers in each view.
- [x] **C23-17.2 — Enforce hybrid pass ordering.**
  - **PASS when** visibility/Forward receiver production, raster shadow/reflection/SSR/planar passes (plus declared gated M16 RT hooks), opaque direct/indirect evaluation, opaque scene-color consumers, transparency, and post-processing satisfy the declared edges in supported mixed paths. A missing producer, circular dependency, or incompatible view configuration selects a safe route or fails the graph before submission.
- [ ] **C23-17.3 — Archive integrated cluster and fallback evidence.**
  - **PASS when** the final report links cluster parity, capacity/overflow, timings, and OpenGL 4.5 Forward evidence, including the actual backend and effective route.

#### C23-18 — RenderGraph resource and feature contract

- [x] **C23-18.1 — Declare resource identity, usage and dependencies.** Define texture/buffer access (`RenderGraph::DeclareBuffer`, `RenderGraph::DeclareRead`) for visibility, depth, clusters, indirect args/count, material tables, and readbacks. Use the shared feature matrix for effective pass compatibility.
  - **PASS when** graph fixtures reject undeclared or incompatible access, wrong physical usage, stale generations, and reads before producers.
- [x] **C23-18.2 — Validate compute-to-draw transitions and completion.**
  - **PASS when** native tests verify storage writes become visible to indirect and shader reads with correct barriers, preserve descriptor/buffer leases through overlapping submissions, and reject unsafe reuse after a recording/submission failure.
- [x] **C23-18.3 — Validate mixed-view resource and history lifetime.**
  - **PASS when** live generation checks, per-view isolation, and frame retirement hold across same-size views, resize, scene replacement, feature toggles, receiver/reflection consumers, and device reset.

---

## 4. Verification and evidence

Build changed targets before using their results. Wrap every multi-second build, test, capture, benchmark, and soak command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`. For each delivered checkpoint, record base/head commits, requirement IDs, production entry points, exact commands and exit status, adapter/driver, effective route, fixtures, tolerances, and artifacts. Save self-verification separately from independent review per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md). Required checks without execution evidence remain `NOT RUN` (or `DEFERRED (pending M16 RT)` for RT-On checks).

### Standard verification commands
- Architecture check (`M23-A0+`): `python scripts/check_architecture.py`
- Watchdog-guarded CTest & native GPU sweeps (Debug & Release):
  - `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build --build-config <Debug|Release> --output-on-failure`
  - `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- <build>/bin/<Debug|Release>/AxleSkinnedRenderingTests.exe dx12|vulkan|gl`
  - `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py ...`

| Gate | Minimum evidence |
|---|---|
| Native and product matrix | Strict physical D3D12 and Vulkan in Debug/Release with validation. Cover Editor main/game and Preview, Runtime loose/cooked (`AXPK` v2), and declared planar/probe policies. Exercise CPU Forward, indexed indirect with discrete LOD (`LODS`), visibility indexed (`MSHL`/`CDAG`), and visibility Task/Mesh (`DrawMeshTasksIndirect`) on applicable hardware. Test OpenGL 4.5 on its supported Forward route. Verify **RT Off + raster shadows/SSR/planar/probes** across mixed M23 views; live RT-On Shadows/Reflections execution remains `DEFERRED (pending M16 RT)`. |
| Deterministic signals and images | Freeze fixtures, camera paths, seeds, thresholds, and reference products before scoring. Use exact comparisons for identities, expected command/cluster structures, and policy outcomes. Use predeclared tolerances for linear HDR, depth, derivatives, temporal convergence, and images. Freeze identical geometry and light sets for parity comparisons. Separately verify the error bounds of LOD, hierarchy, and overflow approximations. |
| Failure and lifecycle | Exercise capacity pressure, malformed derived `AXDC` payloads (`LODS`/`MSHL`/`CDAG`), missing shaders/descriptors, failed recording/submission, camera cut, scene/asset reload, view switch, odd/rapid resize, minimize/restore, and device reset. Run at least `1,000` steady-state frames on each native backend on the integrated route and verify bounded memory and resource counts. |
| Editor visuals | Use the [Editor GPU capture procedure](../../agents/EDITOR_VISUAL_CAPTURE.md). Inspect LOD and cluster transitions, moving occluders, cutout/shadow contacts, UV/normal maps, transparent refraction, clustered overflow, and route diagnostics. Correlate view captures with selected LOD/cluster counts and asset-specific fallback reasons. Save raw viewport and relevant UI captures alongside native readbacks. |
| Scale and budgets | Use accepted raster baseline with `M23 Off` and comparable M23 routes at Release 1080p/1440p (with M22 CPU scaling active). Use separate submission-heavy, geometry-heavy, lighting-heavy, and mixed-material workloads. Record resolution, scene/view/quality/RT-Off settings, instance/triangle/meshlet/light counts, and isolation toggles. Report cold start/compile separately from at least `120` warm-up and `1,000` measured frames per case. Record CPU extraction/submission/wait, GPU cull/raster/cluster/resolve/frame `p50/p95/p99/max`, visible counts, visibility bandwidth, and peak committed/transient VRAM. Freeze tolerances and promotion budgets after calibration and before acceptance measurements. |
| Consolidated audit | Archive reproducible commands, evidence manifests, comparisons, and performance reports in `docs/reviews/` or link the stored artifacts from the review. Map each atomic leaf to caller paths, independently verified evidence, and disposition. |

M23 closes at `M23-I3` when all mandatory leaves pass on the final integrated source (with RT-On checks cleanly tracked as `DEFERRED (pending M16 RT)` until M16 RT activates). Publish verified backend, view and material support, effective fallback routes, promoted defaults, and measured tradeoffs.
