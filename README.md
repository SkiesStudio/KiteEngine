# KiteEngine

[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://en.wikipedia.org/wiki/C%2B%2B20)
[![Direct3D 12](https://img.shields.io/badge/D3D12-NVIDIA%20NRI-0078D4.svg)](https://docs.microsoft.com/en-us/windows/win32/direct3d12/direct3d-12-graphics)
[![Vulkan](https://img.shields.io/badge/Vulkan-1.3%20NRI-red.svg)](https://www.vulkan.org/)
[![Hardware Ray Tracing](https://img.shields.io/badge/Ray%20Tracing-Inline%20RayQuery%20%2B%20SVGF-76B900.svg)](docs/reviews/M47_CLOSURE_REPORT.md)
[![Nanite 2.0](https://img.shields.io/badge/Geometry-Nanite%202.0%20%2B%20VSM-8A2BE2.svg)](docs/reviews/M44_NANITE_2_0_SCORECARD.md)
[![Jolt Physics](https://img.shields.io/badge/Physics-Jolt%205.2-orange.svg)](https://github.com/jrouwe/JoltPhysics)
[![EnTT ECS](https://img.shields.io/badge/ECS-EnTT%20v3.14-purple.svg)](https://github.com/skypjack/entt)
[![miniaudio](https://img.shields.io/badge/Audio-miniaudio-yellow.svg)](https://miniaud.io/)
[![CMake](https://img.shields.io/badge/CMake-3.22%2B-red.svg)](https://cmake.org/)
[![Platform](https://img.shields.io/badge/Platform-Windows%20x64%20(MSVC)-lightgrey.svg)](docs/architecture/ENGINE_LAYERS.md)
[![Architecture](https://img.shields.io/badge/Architecture-Zero%20Allowance%20(PASS)-brightgreen.svg)](scripts/check_architecture.py)

**KiteEngine** is a modular, data-oriented **3D Game Engine & Authoring IDE** written in **C++20**.

Built around strict unidirectional layering (`33` governed modules, `0` baseline allowances), dual-mode binary packaging (`KiteEngine.dll` for Editor/Hot-Reload/Tests vs. monolithic static Shipping `KiteRuntime.exe`), lock-free `enkiTS` task scheduling, and **100% RHI-native Direct3D 12 / Vulkan 1.3** rendering via NVIDIA NRI, KiteEngine scales from standalone physics sandboxes to streaming open worlds with virtualized geometry, physical atmospheres, and hardware ray tracing.

---

## Key Capabilities & Current Status (Through Milestone 47)

* **100% RHI-Native Multi-Backend Rendering (`Direct3D 12` & `Vulkan 1.3`)**:
  * Powered by pinned **NVIDIA NRI** (`NRI_VERSION 190`) across 3 hardware queues (`Graphics`, `AsyncCompute`, `AsyncCopy`), **Reversed-Z** main views (`Near -> 1.0`, `Far -> 0.0`), zero-alloc `RenderGraph` v2 with transient placed-memory aliasing (`~45%` 1440p VRAM savings), `<= 64`-DWORD Root Signature discipline across `space0`–`space9`, GPU crash breadcrumbs + `DeviceEpoch` recovery, and default pipelined async `RenderWorker` execution (`--sync-render` fallback). *(Legacy OpenGL compatibility support was retired in Milestone 24.)*
* **Hardware Ray Tracing 2.0 (Milestone 47)**:
  * Optional `nri::RayTracingInterface` + DXC `lib_6_6` / `SPV_KHR_ray_query` inline `RayQuery` execution with automatic raster fallback on non-RT tiers.
  * Persistent GPU Static BLAS caching preferring M44 cooked `"RTPR"` triangle proxies, M38 skeletal/morph dynamic BLAS refit, camera-relative LWC (`ViewOriginD`) TLAS streaming, inline `space9` `Cutout` opacity evaluation, M46 `SkyViewLUT` miss radiance, shared **`RTSVGFDenoiser`**, **`RayTracedShadowPass`**, **`RayTracedReflectionPass`**, **`RT-DDGI`** (`DDGIBackendMode::RTDDGI`), per-entity RT flags, `RayTracingQualityPreset` (`Off`/`Medium`/`High`/`Ultra`/`Custom`), and `RTDebugViewPass` inspection views.
* **Nanite 2.0 Virtual Geometry & Cluster-DAG Virtual Shadow Maps (Milestones 23, 26, 29, 36B, 37B, 44)**:
  * Quantized `CDAG` v2 Cluster DAGs, N-ary Cluster BVHs, Two-Phase Reversed-Z Hi-Z & Multi-Pass `DispatchIndirect` traversal, and live `AsyncCopy` `VPAG` streaming via `FixedSlotPagePool`.
  * Hybrid Hardware Mesh Shaders + 64-bit `InterlockedMax` Compute Software Rasterizer + two-stage `VisMaterialEvaluate` / `8×8` tile-binned `VisDeferredLighting` (`CSMainSimplePBR` vs. `CSMainFullExtended`).
  * Camera-Relative LWC GPU extraction (`ViewOriginD`), Nanite Landscape tiles (`TerrainWorldGrid`) with LRU `VirtualSplatPagePool`, GPU adaptive tessellation/displacement (`VisBufferTessellateDice.hlsl`), and `16K×16K` toroidal directional/local **Virtual Shadow Maps** backed by a `64 MB` `R32_UINT` physical page pool + SM 6.0 Wave Prefix Sum compaction.
* **Sunlight, Physical SkyAtmosphere 2.0 & Cinema Color Pipeline (Milestones 28, 37, 46)**:
  * Default **Hillaire 2020 4-LUT `PhysicalAtmosphere`** with chromatic Mie/Ozone scattering, `Ultra` SkyView corona, RGB spectral `AerialPerspectiveLUT`, Crepuscular Rays, 3D starfield & Moon disk, cloud-aware `DynamicSkyIBL`, `DirectionalLight` transmittance/Kelvin coupling (`Ctrl+L` viewport sun orbit), Time-of-Day presets, and **Create → Environment → Physical Sky & Sun Rig**.
  * Temporal half-res **`VolumetricClouds`** + `CloudShadowMap` (`b12` `EngineWind`), **3-Cascade Toroidal Clipmap DDGI** (`2m`/`6m`/`18m`), Roughness-Aware Stochastic Hi-Z SSR, Projected `DBuffer` Decals (`t13`–`t15`), Rect/Disk LTC Area Lights (`VSMSoftArea`), `.ies` photometric profiles, light cookies, **AgX / ACES 2.0** tonemapping, `32³` 3D LUT Color Grading, Physical Camera EV100, Bokeh DOF, and Per-Object Motion Blur.
* **Material System 2.0 (Milestones 36, 44)**:
  * Unified PBR kernel (`PBRCommon.hlsli`) across Forward+, VisBuffer (`Opaque`/`Cutout`/WPO/Displacement), Decals, VFX, and RT RayQuery.
  * Hierarchical `MaterialInstance` (`space9` zero-recompile parameter/texture overrides + `StaticSwitch` IR folding), compile-time inlined `MaterialFunction` subgraphs (`MF_Triplanar`, `MF_DetailNormal`, `MF_WetnessPuddle`, `MF_WeatherSnow`, `MaterialLayerBlend`), `70+` built-in MaterialGraph nodes (`18` `PBRMasterOutput` signatures), non-blocking async DXC compilation, and `enkiTS` `.kitetex` mip streaming over store-only `KTPK` v2 packages.
* **Data-Oriented ECS, LWC, Open-World Partition & Jolt Physics 5.2 (Milestones 17, 22, 27, 29D, 43)**:
  * **EnTT** ECS + `ParallelECS` hierarchy propagation, `glm::dvec3` CPU Large World Coordinates (`±50 km` / `±100 km`), unbounded `(TX, TZ)` `WorldPartitionSystem` (`KTDC WPAR` `.kitecell` async streaming), simulation significance tiers & spatial dormancy, `SceneEventBus` (ABI v5), and zero-disk `SceneTransactionHistory` Undo/Redo.
  * Multithreaded **Jolt Physics 5.2** via `enkiTS` (`JobSystemEnkiTS`), 4 BroadPhase layers (`128` `ObjectLayer`s), `PhysicsMaterial` + `SurfaceTagId`, ECS Joints, `JPH::Ragdoll`, `JPH::CharacterVirtual` KCC, lock-free `PhysicsContactCollector`, `RHIPhysicsDebugRenderer`, and optional `KITE_PHYSICS_DOUBLE_PRECISION=ON`.
* **Navigation, Deterministic Wind, Character Animation 2.0 & Visual FX 2.0 (Milestones 19–20, 29C, 29E, 31–32, 38–39)**:
  * **`Engine/Navigation`**: Vendored **Recast/Detour** (`v1.6.0`, `DT_POLYREF64`), async multi-agent tiled baker, `KTDC NAVM` `.kitenav` cooking, `DetourCrowd` closed-loop steering, and dormancy parity.
  * **`Engine/Animation`**: `KTDC ANIM` quantized clips (`22.54×` compression), compact `48 B` `SkeletalVertex` (`space6`), `SSE2`/`AVX2` SoA pose evaluation, sparse CSR GPU Morph Targets (`MRPH`), Full-Body Procedural IK (`Look-At`, `Two-Bone Arm`, `FABRIK/CCD`, Spring Bones), opt-in Dual Quaternion Skinning (`DQS`), Stride/Orientation Warping + Foot Locking, `RuntimeRetargetPoseOp`, and `KTDC POSE` KD-tree `MotionMatch`.
  * **`Engine/VFX`**: SoA `ParticlePool` + GPU Compute simulation + 4-pass GPU Radix Sort, Reversed-Z Scene Depth collision & zero-readback GPU Event Rings, GPU Ribbons, opt-in Half/Quarter-Res offscreen pass, Dual-Source Dynamic Particle Lights (`space3`), `.fga` Vector Fields (`KTDC VFLD`), optical-flow flipbooks, `MeshSurface` CDF emission, `Beam` & `Decal` outputs, and deterministic M32 `WindField` (`b12` `EngineWind`).
* **Production World Authoring & C-ABI Plugin Ecosystem (Milestones 25, 33–35, 41–45)**:
  * Versioned opaque C-ABI `Engine/PluginSDK` (`KiteSDK::Runtime` / `KiteSDK::Editor`) + `PluginServices` dense `TypeBucket` batch endpoints supporting hot-discovered Editor plugin DLLs and frozen static Shipping plugins:
    * [`Plugins/Terrain`](Plugins/Terrain/README.md) (`kite.terrain`): Multi-tile & infinite `TerrainWorldGrid`, `TerrainLayerStack`, `enkiTS` erosion, LRU splat pool, `TerrainSplineCarver` 2.0, HLODs, and LWC chunk streaming.
    * [`Plugins/Spline`](Plugins/Spline/README.md) (`kite.spline`): Centripetal Catmull-Rom / Bézier / Hermite (`spline-native-v3`), chunked `SplineExtruder` & `SplineMeshDeformer`, `SplineFollower` 2.0, `Junction`, `WaterRibbon` 2.0 (buoyancy/flow), and `SplineScatter`.
    * [`Plugins/Foliage`](Plugins/Foliage/README.md) (`kite.foliage`): Non-destructive `KTDC FOLI` v2 persistence, 9 multi-surface brushes, zero-disk `ProceduralGrass` rings, `O(1)` trunk physics & tree felling, `GPUIndirectCuller` Nanite foliage, `GrassBendMapUpdateCS`, and GPU Octahedral Impostors.
    * [`Plugins/Vehicle`](Plugins/Vehicle/README.md) (`kite.vehicle`): SDK-isolated vehicle data components, serialization, and `TelemetryPanel`.
* **Editor IDE, Studios, Scripting, Cooker & Strict VFS (Milestones 18, 21, 24, 40–41)**:
  * **`Editor/UI` (`KiteEditorUI`)**: 5-tier Neutral Matte Graphite + Warm Amber palette, `nanosvg` runtime SVG icon atlas (`61` SVG assets), Win32 borderless custom titlebar, `PluginActivityRail` + exclusive `ViewportMode`, Canvas2D Studio (`Engine/UI2D`), Animation/VFX/Material/Prefab Studios, `ProfilerPanel` (CPU/GPU/Memory/VRAM/Tile-Binning/RT telemetry), and C++ `KiteScripts.dll` hot-reload (`F9` / `Ctrl+B`).
  * **`Engine/Cooker` & `Tools/KiteCooker`**: Offline `.kitetex` (BC1–BC7 via `bc7enc_rdo`, RGBA16F, `.ies`, `.cube`), `.kiteshader` DXIL/SPIR-V prewarming (`0` runtime DXC in Shipping `KiteRuntime.exe`), `KTDC` containers, domain-prefixed `AssetLinter` rules (`A`/`F`/`G`/`L`/`M`/`N`/`R`/`T`/`V`/`W`), and store/LZ4 **`KTPK` v2** Strict VFS packaging.

---

## Architecture Stack

KiteEngine enforces a strict, unidirectional **33-module dependency graph** defined in [`scripts/architecture_rules.json`](scripts/architecture_rules.json) and verified on every commit by [`scripts/check_architecture.py`](scripts/check_architecture.py) (**`0` baseline allowances**). See [`docs/architecture/ENGINE_LAYERS.md`](docs/architecture/ENGINE_LAYERS.md) for the complete matrix.

```plaintext
Level 5 (Apps, Tooling, Gameplay):
  [ KiteEditor ]   [ KiteRuntime ]   [ KiteScripts.dll ]   [ Editor/UI (ImGui + nanosvg) ]
  [ PluginServices ]   [ Engine/Cooker ]   [ Tools/KiteCooker ]   [ ScriptTooling ]

Level 4 (Unified Facade, Rendering & C-ABI Plugins):
  [ Engine/EngineBundle (Kite::Engine -> KiteEngine.dll or static KiteEngine.lib) ]
  [ Engine/SceneRendering ]   [ Plugins: Terrain, Spline, Foliage, Vehicle -> PluginSDK ]

Level 3 (Simulation & World State):
  [ Engine/Scene (EnTT ECS, WorldPartition, Animation/VFX/Physics/Audio/UI Bridges) ]
  [ Engine/PhysicsDebug (RHIPhysicsDebugRenderer) ]

Level 2 (Domain Resources, Graphs, SDK Host):
  [ Asset ]  [ Renderer (RenderGraph v2) ]  [ MaterialGraphCompiler ]  [ Animation ]  [ VFX ]
  [ Project ]  [ UI2D (In-Game UI) ]  [ Plugin ]  [ PluginRuntime ]  [ PluginSDK ]

Level 1 (Hardware & OS Services):
  [ Platform (GLFW/Win32) ]  [ RHI (NVIDIA NRI D3D12/Vulkan + DXC VFS) ]
  [ Audio (miniaudio) ]      [ Physics (Jolt 5.2) ]     [ Navigation (Recast/Detour) ]

Level 0 (Foundations & Pinned ThirdParty/):
  [ Core (Log, enkiTS JobSystem, SPSC Profiler, MemoryTelemetry, VFS/KTDC/KTPK) ]  [ SceneData ]
  [ ThirdParty/: NRI, JoltPhysics, EnTT, enkiTS, recastnavigation, miniaudio, dxc, meshoptimizer, ... ]
```

---

## Milestones & Master Roadmap

KiteEngine has executed and documented **Milestones 01 through 47** (including `29B`, `29C`, `29D`, `29E`, `36B`, and `37B`) under the canonical authority of **[`ROADMAP.md`](ROADMAP.md)**:

| Era | Milestones | Scope | Status |
| :--- | :--- | :--- | :---: |
| **Foundations** | M01–M11 | Core framework, EnTT ECS, Jolt 3D physics, spatial audio, initial NRI D3D12/Vulkan & tooling. | Completed |
| **Stabilization & Core Systems** | M12–M21 | Architecture rules, `ViewContext`/passes, Canvas2D UI, Animation/VFX Studios, Prefab variants, `KiteCooker` & `KTPK` v2. | Completed |
| **Scale, RHI Refactor & Release** | M22–M30 | Logic LOD, Nanite geometry (`M23`/`M26`), 100% RHI-native cutover (`M24`), Reflection & SoA PluginServices (`M25`), Physics hardening (`M27`), Decals/Probes (`M28`), VSM & Skeletal Nanite (`M29`), Render Hardening/Perf (`M29B`–`M29E`), Master Rollout (`M30`). | Completed |
| **World & Plugin Ecosystem** | M31–M35 | Navigation + `enkiTS` Recast (`M31`), Deterministic Wind (`M32`), SDK-Native Terrain & Splines (`M33`), Non-Destructive Terrain Layers, Junctions, Water & Streaming (`M34`), Foliage Ecosystem (`M35`). | Completed |
| **AAA Systems 2.0** | M36–M39 | Material System 2.0 (`M36`), Pre-M37 Reversed-Z & RDG Blackboard (`M36B`), Physical Atmosphere/Clouds/DDGI/Color (`M37`), Shading-Tile Binning & Live `RenderWorker` (`M37B`), Character Animation 2.0 (`M38`), Visual FX 2.0 (`M39`). | Completed |
| **Editor Overhaul, World & Nanite/Foliage 2.0** | M40–M45 | `Editor/UI` extraction + `nanosvg` Graphite/Amber UI (`M40`), Plugin Activity Rail & Viewport Modes (`M41`), Spline 2.0 (`M42`), Terrain 2.0 + LWC World Partition (`M43`), Nanite 2.0 + Tessellation (`M44`), Foliage 2.0 + Procedural Grass & Impostors (`M45`). | Completed |
| **Atmosphere Polish & Hardware RT 2.0** | M46–M47 | Sunlight & SkyAtmosphere 2.0 (`M46`), Hardware Ray Tracing 2.0 (`RayQuery`, BLAS/LWC TLAS, RT Shadows/Reflections/`RT-DDGI` & SVGF, `M47`). | Completed |

---

## Documentation Hub

| Document | Scope |
| :--- | :--- |
| [**Master Roadmap**](ROADMAP.md) | Authoritative milestone index (`M01`–`M47`), phase progression, dependency graph, and governance rules. |
| [**Milestones Directory**](docs/milestones/README.md) | Companion `PLAN.md` and `ARCHITECTURE.md` specifications (`M24`–`M47`; `M01`–`M23` & `M27` archived in Git history). |
| [**Architecture Hub**](docs/architecture/README.md) | Post-M47 architectural baseline and subsystem references. |
| [**Engine Layers & Topology**](docs/architecture/ENGINE_LAYERS.md) | Complete 33-module dependency matrix (`scripts/architecture_rules.json`), Dual-Mode `Kite::Engine` DLL/static packaging, and firewalls. |
| [**`Engine/Core` & `EngineBundle`**](docs/architecture/CORE_ARCHITECTURE.md) | `Kite::Core` header catalog, 18-node `EngineSubsystemRegistry` DAG, lock-free SPSC Profiler, Memory Telemetry, and `enkiTS` `JobSystem`. |
| [**Rendering System Architecture**](docs/architecture/RENDERING_SYSTEM.md) | D3D12/Vulkan 3-queue pipeline, `RenderWorker`, `RenderGraph` v2, Reversed-Z, `space0`–`space9` ABI, Nanite 2.0, VSM, Atmosphere 2.0, and M47 Hardware Ray Tracing. |
| [**Material System 3.0 Architecture**](docs/architecture/MATERIAL_SYSTEM.md) | Unified `BaseMaterial3D` Relief/Height/`POM` + Self-Shadow + Nanite Displacement, `MaterialInstance`, `MaterialFunction`, `70+` MaterialGraph nodes (`18` `PBRMasterOutput` signatures), live Terrain sync, and RT RayQuery material evaluation. |
| [**Asset Import Hub & Guides**](docs/guides/ASSET_IMPORT_GUIDE.md) | Modular `KiteCooker` & `KiteEditor` importers with split guides: [`Model`](docs/guides/MODEL_IMPORT_GUIDE.md), [`Material`](docs/guides/MATERIAL_IMPORT_GUIDE.md), [`Animation`](docs/guides/ANIMATION_IMPORT_GUIDE.md), and [`Media`](docs/guides/MEDIA_IMPORT_GUIDE.md). |
| [**Physics Architecture & Usage Guide**](docs/guides/PHYSICS_GUIDE.md) | Jolt 5.2 ECS physics (`RigidBody3D`, `CollisionShape3D`, `CompoundCollider3D`, Joints, `RagdollComponent`, `CharacterControllerComponent`), Editor/Prefab authoring, YAML keys, `ScriptableEntity` APIs, layers, materials, scale presets, and AI quick-reference invariants. |
| [**NRI Integration Contract**](docs/design/NRI_INTEGRATION_CONTRACT.md) | Low-level NVIDIA NRI hardware contract (`NR-01`–`NR-12`), M26 `R64_UINT` patch, and M47 `nri::RayTracingInterface` scope. |
| [**Closure Reports & Scorecards**](docs/reviews/M47_CLOSURE_REPORT.md) | Verified scorecards and closure ledgers (including [M30](docs/reviews/M30_MASTER_SCORECARD.md), [M44](docs/reviews/M44_NANITE_2_0_SCORECARD.md), [M45](docs/reviews/M45_FOLIAGE_2_0_SCORECARD.md), [M46](docs/reviews/M46_SUNLIGHT_AND_SKY_SCORECARD.md), and [M47](docs/reviews/M47_RAY_TRACING_SCORECARD.md)). |
| [**Plugins & SDK READMEs**](Engine/PluginSDK/README.md) | C-ABI host SDK ([`PluginSDK`](Engine/PluginSDK/README.md), [`PluginRuntime`](Engine/PluginRuntime/README.md)) and first-party plugins ([`Terrain`](Plugins/Terrain/README.md), [`Spline`](Plugins/Spline/README.md), [`Foliage`](Plugins/Foliage/README.md), [`Vehicle`](Plugins/Vehicle/README.md)). |

---

## Getting Started

### Prerequisites
* **OS / Compiler**: Windows x64 with **MSVC 2022+ (C++20)** (multi-config Visual Studio or Ninja + MSVC environment).
* **Build System**: **CMake 3.22+** and **Python 3** (for architecture/watchdog/export scripts).
* **GPU**: Direct3D 12 (`SM 6.0` / `SM 6.6` for VisBuffer & RayQuery) or Vulkan 1.3 capable GPU + up-to-date graphics driver.
* **Vendored Dependencies**: All 20 dependencies live under `ThirdParty/` — no Git submodule checkout or external package manager setup is required.

### Configure & Build via CMake

```powershell
# 1. Configure CMake (generates multi-config build directory in build/)
cmake -B build

# 2. Build the full workspace in parallel (Release or Debug)
cmake --build build --config Release -j 8

# 3. Or build KiteEditor specifically
cmake --build build --config Release --target KiteEditor -j 8

# 4. Launch KiteEditor (defaults to Samples/Sandbox/Sandbox.kiteproj)
.\build\Editor\Release\KiteEditor.exe
```

Useful CMake configuration options ([`CMakeLists.txt`](CMakeLists.txt)):
* `KITE_BUILD_EDITOR` (`ON`), `KITE_BUILD_RUNTIME` (`ON`), `KITE_BUILD_TESTS` (`ON`), `KITE_BUILD_COOKER` (`OFF` unless Editor/Tests enabled)
* `KITE_BUILD_SHARED_ENGINE` (`ON` when Editor built -> `KiteEngine.dll`; `OFF` -> monolithic static `KiteEngine.lib` for Shipping `KiteRuntime.exe`)
* `KITE_ENABLE_PROFILER` (`ON` when Editor built; `OFF` strips profiler instrumentation for Shipping builds)
* `KITE_PHYSICS_DOUBLE_PRECISION` (`OFF` by default; `ON` enables 64-bit Jolt world coordinates for extreme distances)

### Useful CLI Flags & Verification

```powershell
# Launch Editor with explicit project, RHI backend, or synchronous render mode
.\build\Editor\Release\KiteEditor.exe --project Samples\Sandbox\Sandbox.kiteproj --rhi=dx12
.\build\Editor\Release\KiteEditor.exe --project Samples\Sandbox\Sandbox.kiteproj --rhi=vulkan --sync-render
.\build\Editor\Release\KiteEditor.exe --empty-project

# Headless cook & standalone Runtime export via Editor CLI
.\build\Editor\Release\KiteEditor.exe --project Samples\Sandbox\Sandbox.kiteproj --export ExportOut

# Verify strict module/layer architecture rules (0 violations allowed)
python scripts/check_architecture.py --root .

# Run pure-CPU CTest regression suite in parallel (-L cpu -j 8)
ctest --test-dir build -C Release -L cpu -j 8 --output-on-failure

# Run GPU CTest regression suite sequentially (-L gpu -j 1) to avoid PSO-cache/GPU contention
ctest --test-dir build -C Release -L gpu -j 1 --output-on-failure

# Verify Shipping Runtime Strict-VFS exports end-to-end
python scripts/verify_runtime_export.py --configuration Release
```

*(Other included sample projects live under [`Samples/AnimationDemo/`](Samples/AnimationDemo/) and [`Samples/VFXDemo/`](Samples/VFXDemo/).)*

---

## Controls & Shortcuts

### Editor Hotkeys ([`EditorShortcuts.cpp`](Editor/src/Services/EditorShortcuts.cpp))
| Hotkey | Action |
| :--- | :--- |
| **Ctrl + N** | New Empty Scene |
| **Ctrl + O** | Open Scene (`.kitescene`) |
| **Ctrl + Shift + O** | Open Project (`.kiteproj`) |
| **Ctrl + S / Ctrl + Shift + S** | Save Scene / Save Scene As... |
| **Ctrl + Z / Ctrl + Y (or Ctrl + Shift + Z)** | Undo / Redo Scene Edit |
| **F5 / F6 / F7 (or Esc)** | Play / Pause (or Resume) / Stop Simulation |
| **O** | Single Frame Step (while paused) |
| **Ctrl + R** | Reset Active Simulation |
| **F9 / Ctrl + B** | Compile & Hot-Reload C++ Scripts (`KiteScripts.dll`) |
| **F1** | Toggle Jolt Physics Debug Wireframes |
| **F2** | Toggle Camera Mode (Primary Game Camera vs. Eject Free-Fly in Play) |
| **F11** | Maximize / Restore Editor Window |
| **Shift + F1 / Esc** | Unlock Captured Viewport Cursor |

### 3D Viewport Navigation & Gizmos
| Action | Description |
| :--- | :--- |
| **Right Mouse + Drag** | Look / Rotate Camera (hold **W / A / S / D** to fly, **E / Q** up/down, **Shift** sprint) |
| **Left Click** | Raycast-pick Entity in Viewport (`RHIObjectPicker`) |
| **Q / W / E / R** | Gizmo Mode: Select (`Q`), Translate (`W`), Rotate (`E`), Scale (`R`) *(in Edit Mode)* |
| **F** | Frame Selected Entity |
| **Ctrl + L + Mouse Drag** | Orbit Directional / Physical Atmosphere Sun (`ViewportSunOrbitHelper`) |

---

## License

KiteEngine is open-source software licensed under the MIT License.
