# Milestone 36 — Material System 2.0: MaterialInstance, MaterialFunction, Expanded Nodes, Cutout VisBuffer & Texture Streaming Plan

**Status:** **Completed & Verified** (`feat/m36-material-2.0`, `c9e2d5d5`..`b5fd33c9`, `C36-01`..`C36-12`; interactive Editor GUI visual inspection `NOT RUN` — see [`M36_CLOSURE_REPORT.md`](../../../docs/reviews/M36_CLOSURE_REPORT.md)) — rebased atop **M30** ahead of [**M36B Pre-M37 Render Hardening**](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/PLAN.md) and **M37**.  
**Execution Structure:** **4 Release Waves / 8 Batches (`M36-A0`..`M36-D2`) / 16 Atomic Checkpoints (`M36-A0.1` → `M36-D2.2`)** across Phases `65.0`–`65.3`, covering **12 canonical requirements (`C36-01`..`C36-12`)**.  
**Baseline:** Post-M26 (two-stage `VisMaterialEvaluate` + `VisMaterialGraphEvaluate` + `VisDeferredLighting`, persistent `RHIBindlessRegistry` `space9`), M28 (Decal/Probe route unification), [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md) (`RenderMaterialTable` handle-indexed snapshots, `AsyncCopyQueue` DMA streaming & `enkiTS` Async PSO infrastructure when available, falling back cleanly to graphics-queue upload), [M30](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) (Production Quality Preset Defaults & Benchmark Rollout), M33 Wave 0 (`RenderProceduralTextureOverride`, `(MaterialGen, TextureOverrideKey)` descriptor caching, `Texture2DArray` reflection), M24 (`MemoryTelemetryRegistry`, `ViewportDebugDrawSettings`), and M21 (`KTDC`/`KTPK` v2, `.kitetex`, `.kiteshader`, `CookGraphBuilder`). Feeds cleanly into [**M36B Pre-M37 Render Hardening**](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/PLAN.md) ahead of **M37**.  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & `-L cpu` tests, and keep `-L gpu` tests sequential (`-j 1`) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves & Non-Goals

1. **Wave 0 (`M36-A0`–`A1`, Phase `65.0`) — Expanded Production Material Graph Node Library (`70+` Nodes):** Expand `BuiltinMaterialNodes.cpp` and `BuiltinMaterialLowerings.cpp` with Mesh/Scene inputs (`VertexColor`, `UV1`, `WorldNormal`, `WorldTangent`, `ViewDirection`, `CameraPosition`, `ObjectPosition`, `ObjectBounds`, `InstanceRandom`, `ScreenPosition`, `SceneDepth`, `PixelDepth`, `IsFrontFace`), full scalar/vector Math & Control ops (`Divide`, `Modulo`, `Abs`, `Sign`, `Floor`, `Ceil`, `Round`, `Frac`, `Min`, `Max`, `Saturate`, `Step`, `Smoothstep`, `Remap`, `Dot`, `Cross`, `Normalize`, `Length`, `Distance`, `Reflect`, `Refract`, `Sqrt`, `Exp`, `Log`, `Atan2`, `TransformVector`, `Branch`, `StaticSwitch`, `DitherTemporalAA`), and Texture/Procedural nodes (`TextureParameter2D`, `TriplanarSample`, `ParallaxOcclusionMapping`, `SimplexNoise`, `VoronoiNoise`, `FBM`, `RotateUV`, `Panner`, `Swizzle`) across D3D12 & Vulkan under `<= 64`-DWORD Root Signatures.
2. **Wave 1 (`M36-B1`–`B2`, Phase `65.1`) — Hierarchical `MaterialInstance` & Zero-Recompile Overrides:** Introduce `AssetKind::MaterialInstance` (`AssetDSL.hpp` / `AssetTypes.hpp`) with cycle-checked multi-level Parent Master -> Child Instance inheritance, `StaticSwitch` IR permutation folding, zero-recompile `space9` texture/parameter binding and Forward+ `(MaterialGen, TextureOverrideKey)` descriptor caching, and Editor `MaterialInstance` Inspector + Undo/Redo.
3. **Wave 2 (`M36-C1`–`C2`, Phase `65.2`) — `MaterialFunction` Subgraphs, `Cutout` VisBuffer & Master Graph Unification:** Introduce `AssetKind::MaterialFunction` subgraphs inlined into `MaterialGraphIR` (**0 runtime overhead**), built-in `MF_Triplanar`/`MF_DetailNormal`/`MF_WetnessPuddle`/`MF_WeatherSnow` + `MaterialLayerBlend`, `Cutout` MaterialGraph execution in `VisMaterialGraphEvaluate.hlsl` & `EvaluateBindlessComputeEligibilityFromIR`, and Built-in Master Graph consolidation (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`) with lossless legacy `Material` migration.
4. **Wave 3 (`M36-D1`–`D2`, Phase `65.3`) — Mip-Level `.kitetex` Streaming, Async Shader/PSO Compilation, Cooking & Closure:** Implement `enkiTS` camera-distance mip streaming over store-only `KTPK` v2 (`FileSystem::ReadFileRange`, resident `<= 64×64` mip tail, M24 `"TextureStreamingPool"` telemetry, default-off `TextureMipStreaming` debug channel), harden non-blocking async `MaterialGraphCompileQueue` + background PSO compilation with placeholder fallback, extend `CookGraphBuilder` + `ShaderPrewarmer` + `TextureCooker` + `AssetLinter` `M001`–`M004`, validate Strict VFS `KiteRuntime`, and archive `docs/reviews/M36_CLOSURE_REPORT.md`.

**Explicit Non-Goals:**
- Full hardware/virtualized Virtual Texturing (SVT / RVT page-table atlases) remains out of scope (M36 delivers mip-level `.kitetex` streaming).
- Hardware Ray Tracing material hit shaders (`RT-01`..`RT-09`) remain owned by deferred M16 RT.
- Module layer rules in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) remain strictly enforced (`0` allowances).

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — Expanded Production Material Graph Node Library (`M36-A0.1`..`M36-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M36-A0.1** | `C36-01` | `Engine/Asset/` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`, `MaterialGraphHLSL.cpp`), `Engine/Resources/Shaders/KiteDepthCommon.hlsli` | Add Mesh/Scene inputs (`VertexColor` matching M35 schema, `UV1`, `WorldNormal`, `WorldTangent`, `ViewDirection`, `CameraPosition`, `ObjectPosition`, `ObjectBounds`, `InstanceRandom`, `ScreenPosition`, `SceneDepth`, `PixelDepth`, `IsFrontFace`) routing depth linearization through shared `KiteLinearizeSceneDepth(...)` in `KiteDepthCommon.hlsli` (ready for M36B Reversed-Z cutover) + WPO validation across Forward+ & VisBuffer. |
| **M36-A0.2** | `C36-01` | `Engine/Asset/` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Engine/MaterialGraphCompiler/` | Add full Math & Control nodes (`Divide`, `Modulo`, `Abs`, `Sign`, `Floor`, `Ceil`, `Round`, `Frac`, `Min`, `Max`, `Saturate`, `Step`, `Smoothstep`, `Remap`, `Dot`, `Cross`, `Normalize`, `Length`, `Distance`, `Reflect`, `Refract`, `Sqrt`, `Exp`, `Log`, `Atan2`, `TransformVector`, `Branch`, `StaticSwitch`, `DitherTemporalAA`). |
| **M36-A1.1** | `C36-02` | `Engine/Asset/` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`, `MaterialGraphHLSL.cpp`), `Engine/MaterialGraphCompiler/` | Add Texture & Procedural nodes (`TextureParameter2D`, `TriplanarSample`, `ParallaxOcclusionMapping` with clamped step budget & explicit derivatives, `SimplexNoise`, `VoronoiNoise`, `FBM`, `RotateUV`, `Panner`, `Swizzle`) validated under `<= 64` D3D12 DWORDs. |
| **M36-A1.2** | `C36-01`, `C36-02` | `Tests/` (`Test_MaterialGraphNodes.cpp`, `Tests/CMakeLists.txt`) | Add `KiteMaterialGraphNodesTests` verifying schema signatures, WPO rejection of implicit-derivative ops, `VertexColor`/`InstanceRandom` M35 alignment, and D3D12 DXIL / Vulkan SPIR-V compilation parity across all `70+` nodes. |

### Wave 1 — Hierarchical `MaterialInstance` & Zero-Recompile Overrides (`M36-B1.1`..`M36-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M36-B1.1** | `C36-03` | `Engine/Asset/` (`AssetDSL.hpp`, `AssetTypes.hpp`, `MaterialInstance.hpp/.cpp`, `AssetSerializer.cpp`), `Engine/MaterialGraphCompiler/` | Implement `AssetKind::MaterialInstance` + `AssetType::MaterialInstance`, multi-level parent chain inheritance (`ParentMaterialUUID`), DAG cycle rejection, override serialization, and compile-time `StaticSwitch` IR folding keyed by canonical `SemanticKey`. |
| **M36-B1.2** | `C36-04`, `C36-05` | `Engine/SceneRendering/` (`MaterialGraphResources.cpp`, `MaterialGraphRuntime.cpp`, `SceneExtraction.cpp`), `Engine/Renderer/` (`RenderWorld.hpp`), `Engine/RHI/` (`RHIBindless.hpp/.cpp`) | Wire zero-recompile `MaterialInstance` Scalar/Vector param heap updates and `TextureParameter2D` `space9` handle remapping + `(MaterialGen, TextureOverrideKey)` Forward+ descriptor caching (`0` shader recompiles / `0` new PSOs / stack `std::array`/`std::span` descriptor range updates with `0` per-frame `std::vector` heap allocs on texture & parameter overrides). |
| **M36-B2.1** | `C36-03`..`C36-05` | `Engine/UI/` (`MaterialInstanceEditorPanel.cpp`, `AssetBrowserPanel.cpp`), `Engine/Scene/` (`SceneComponentCodecs.cpp`), `Editor/` | Add `MaterialInstance` Inspector UI (inherited parent display, per-property override checkboxes, scalar/color/texture pickers, `StaticSwitch` toggles, reset-to-parent) and Editor Undo/Redo + drag-drop assignment parity. |
| **M36-B2.2** | `C36-03`..`C36-05` | `Tests/` (`Test_MaterialInstance.cpp`, `Tests/CMakeLists.txt`) | Add `KiteMaterialInstanceTests` verifying 3-level inheritance, cycle rejection, zero-recompile shader cache counts across 50 texture-varied instances, `StaticSwitch` permutation caching, and D3D12/Vulkan parity. |

### Wave 2 — `MaterialFunction` Subgraphs, `Cutout` VisBuffer & Master Graph Unification (`M36-C1.1`..`M36-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M36-C1.1** | `C36-06` | `Engine/Asset/` (`AssetDSL.hpp`, `AssetTypes.hpp`, `MaterialFunction.hpp/.cpp`, `MaterialGraph.cpp`), `Engine/UI/` | Implement `AssetKind::MaterialFunction` (`.kiteasset` typed input/output subgraphs), `MaterialGraphIR` compile-time function inlining (`0` runtime call cost, cycle detection), built-in `MF_Triplanar`/`MF_DetailNormal`/`MF_WetnessPuddle`/`MF_WeatherSnow`, and `MaterialLayerBlend`. |
| **M36-C1.2** | `C36-07` | `Engine/Asset/` (`MaterialGraphHLSL.cpp`), `Engine/Resources/Shaders/` (`VisMaterialGraphEvaluate.hlsl`, `VisBufferRaster.hlsl`, `VisBufferMeshShader.hlsl`, `VSMClusterRasterHW.hlsl`), `Engine/SceneRendering/` (`VisibilityBufferScenePass.cpp`) | Extend `EvaluateBindlessComputeEligibilityFromIR` and `VisMaterialGraphEvaluate.hlsl` to run `Cutout` MaterialGraphs directly in M26 Two-Stage VisBuffer while keeping `Subsurface`/`Dual-Lobe`/`Transparent`/`Texture2DArray` graphs cleanly on Forward+; deliver **VSM WPO Shadow Parity** by replacing hardcoded sinusoidal `VSMApplyOptionalWPO` in `VSMClusterRasterHW.hlsl` with genuine `KiteEvaluateWPO` / M32 `EngineWind` (`b12, space0`) / M35 `FoliageWindBend` shadow evaluation (`<= 64` DWORDs). |
| **M36-C2.1** | `C36-08`, `C36-09` | `Engine/Asset/` (`BuiltinMasterMaterials.*`, `AssetSerializer.cpp`), `Engine/Renderer/` (`Material.hpp`, `RenderWorld.hpp`), `Engine/Scene/` | Ship built-in Master Graph templates (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`) unifying legacy fixed-function `Material` assets via lossless `MaterialInstance` migration onto one canonical shader pipeline. |
| **M36-C2.2** | `C36-06`..`C36-09` | `Tests/` (`Test_MaterialFunctionsAndCutoutVis.cpp`, `Tests/CMakeLists.txt`) | Add `KiteMaterialFunctionsAndCutoutVisTests` verifying nested `MaterialFunction` inlining, `Cutout` VisBuffer vs Forward+ PSNR parity (`>= 40 dB`), VSM WPO shadow/main-view silhouette alignment, lossless legacy `Material` migration, and D3D12/Vulkan `<= 64`-DWORD compliance. |

### Wave 3 — Mip-Level `.kitetex` Streaming, Async Compilation, Cooking & Closure (`M36-D1.1`..`M36-D2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M36-D1.1** | `C36-10` | `Engine/Core/` (`CookedTexture.*`), `Engine/RHI/` (`RHITexture.*`, `RHIBindless.*`), `Engine/SceneRendering/` (`TextureStreamingManager.*`), `Engine/Renderer/` (`ViewportDebugDrawSettings.hpp`) | Implement `enkiTS` camera-distance mip-level `.kitetex` streaming via `FileSystem::ReadFileRange` (resident `<= 64×64` mip tail, `RHICompletionToken`-guarded mip swap, LRU budget in M24 `"TextureStreamingPool"`, default-off `TextureMipStreaming` debug channel). |
| **M36-D1.2** | `C36-11` | `Engine/SceneRendering/` (`MaterialGraphCompileQueue.cpp`, `MaterialGraphRuntime.cpp`, `SceneExtraction.cpp`) | Harden background async shader + PSO compilation for cold loads and live graph edits with deterministic placeholder material rendering (`0` frame hitches; prior ready generation retained on edit error). |
| **M36-D2.1** | `C36-12` | `Engine/Cooker/` (`CookGraphBuilder.cpp`, `ShaderPrewarmer.cpp`, `TextureCooker.cpp`, `AssetLinter.cpp`), `Runtime/` | Extend `CookGraphBuilder` transitive dependencies (`MaterialInstance`/`MaterialFunction`), prewarm all reachable `StaticSwitch` permutations into `.kiteshader`, pack streamable store-only `.kitetex` mips into `KTPK` v2, add `AssetLinter` `M001`–`M004`, and verify Strict VFS `KiteRuntime`. |
| **M36-D2.2** | `C36-01`..`C36-12` | `Tests/` (`Test_TextureStreamingAndMaterial2.cpp`), `docs/reviews/M36_CLOSURE_REPORT.md` | Add `KiteTextureStreamingAndMaterial2Tests`, run Debug/Release D3D12 & Vulkan regression, `check_architecture.py` (`0` violations), and `verify_runtime_export.py`, and archive `docs/reviews/M36_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C36-01`..`C36-12`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C36-01` | Expanded Mesh/Scene inputs (`VertexColor`, `InstanceRandom`, `WorldNormal`, etc.) & full Math/Control nodes | `M36-A0.1`, `M36-A0.2`, `M36-A1.2` | §1.1, §4.1 | `MaterialGraphNodesTests` | Completed (`c9e2d5d5`) |
| `C36-02` | Texture & Procedural nodes (`TextureParameter2D`, `TriplanarSample`, `POM`, `SimplexNoise`/`VoronoiNoise`/`FBM`) | `M36-A1.1`, `M36-A1.2` | §1.1, §4.1 | `MaterialGraphNodesTests` | Completed (`c9e2d5d5`) |
| `C36-03` | `AssetKind::MaterialInstance` multi-level inheritance + cycle detection + `StaticSwitch` IR folding | `M36-B1.1`, `M36-B2.1`, `M36-B2.2` | §1.2, §4.2 | `MaterialInstanceTests` | Completed (`3950b983`) |
| `C36-04` | Zero-recompile `MaterialInstance` Scalar/Vector & `TextureParameter2D` `space9` / `(MaterialGen, TextureOverrideKey)` binding | `M36-B1.2`, `M36-B2.2` | §1.2, §4.2 | `MaterialInstanceTests` | Completed (`3950b983`) |
| `C36-05` | Editor `MaterialInstance` Inspector UI, override toggles, reset-to-parent & Undo/Redo | `M36-B2.1`, `M36-B2.2` | §1.2, §4.2 | `MaterialInstanceTests` | Completed (`3950b983`; GUI `NOT RUN`) |
| `C36-06` | `AssetKind::MaterialFunction` compile-time inlined subgraphs, built-in `MF_*` library & `MaterialLayerBlend` | `M36-C1.1`, `M36-C2.2` | §1.3, §4.2 | `MaterialFunctionsAndCutoutVisTests` | Completed (`9aab44f1`, `38a37bd9`) |
| `C36-07` | Transitive dependency tracking across `MaterialInstance` & `MaterialFunction` in `MaterialGraphIR` & `CookGraphBuilder` | `M36-C1.1`, `M36-D2.1` | §1.3, §4.2 | `MaterialFunctionsAndCutoutVisTests`, `TextureStreamingAndMaterial2Tests` | Completed (`9aab44f1`, `54f9d2ea`) |
| `C36-08` | `Cutout` MaterialGraph execution in M26 Two-Stage VisBuffer (`VisMaterialGraphEvaluate`) with Forward+ parity | `M36-C1.2`, `M36-C2.2` | §1.4, §4.3 | `MaterialFunctionsAndCutoutVisTests` | Completed (`8afb1558`, `38a37bd9`) |
| `C36-09` | Built-in Master Graph consolidation (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`) & lossless legacy `Material` migration | `M36-C2.1`, `M36-C2.2` | §1.4, §4.3 | `MaterialFunctionsAndCutoutVisTests` | Completed (`da7d7f13`, `38a37bd9`) |
| `C36-10` | Camera-distance mip-level `.kitetex` streaming over `FileSystem::ReadFileRange`, resident mip tail, M24 `"TextureStreamingPool"` & `TextureMipStreaming` | `M36-D1.1`, `M36-D2.2` | §1.5, §4.4 | `TextureStreamingAndMaterial2Tests` | Completed (`8e8de6e8`, `b5fd33c9`) |
| `C36-11` | Non-blocking async shader + PSO compilation with deterministic placeholder fallback (`0` frame hitches) | `M36-D1.2`, `M36-D2.2` | §1.5, §4.4 | `TextureStreamingAndMaterial2Tests` | Completed (`a56688be`, `b5fd33c9`) |
| `C36-12` | `ShaderPrewarmer` `StaticSwitch` prewarming, `TextureCooker` streamable layout, `AssetLinter` `M001`–`M004` & Strict VFS Runtime | `M36-D2.1`, `M36-D2.2` | §1.6, §4.4 | `TextureStreamingAndMaterial2Tests`, `ArchitectureBoundaryChecks` | Completed (`54f9d2ea`, `b5fd33c9`) |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug -j 8 --target KiteEditor KiteMaterialGraphNodesTests KiteMaterialInstanceTests KiteMaterialFunctionsAndCutoutVisTests KiteTextureStreamingAndMaterial2Tests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release -j 8 --target KiteEditor KiteMaterialGraphNodesTests KiteMaterialInstanceTests KiteMaterialFunctionsAndCutoutVisTests KiteTextureStreamingAndMaterial2Tests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug -L cpu -j 8 --output-on-failure -R "MaterialGraphNodesTests|MaterialInstanceTests|MaterialFunctionsAndCutoutVisTests|TextureStreamingAndMaterial2Tests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug -L gpu -j 1 --output-on-failure -V -R "MaterialGraphNodesTests|MaterialInstanceTests|MaterialFunctionsAndCutoutVisTests|TextureStreamingAndMaterial2Tests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L cpu -j 8 --output-on-failure -R "MaterialGraphNodesTests|MaterialInstanceTests|MaterialFunctionsAndCutoutVisTests|TextureStreamingAndMaterial2Tests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L gpu -j 1 --output-on-failure -V -R "MaterialGraphNodesTests|MaterialInstanceTests|MaterialFunctionsAndCutoutVisTests|TextureStreamingAndMaterial2Tests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m36-export-verify --configuration Release
```
