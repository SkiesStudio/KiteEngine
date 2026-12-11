# KiteEngine Architecture Documentation Hub

This directory contains the authoritative architectural documentation for **KiteEngine** across the **100% RHI-native** codebase through **Milestone 47 (`M47`)**: 33-module unidirectional layer governance, dual-mode binary topology, 18-node subsystem lifecycle DAG, lock-free profiler & memory telemetry, Material System 2.0, Nanite 2.0 / VSM, Atmosphere 2.0, and Hardware Ray Tracing 2.0.

---

## Documents in This Hub

| Document | Scope |
| :--- | :--- |
| [**Engine Layer Architecture & Binary Topology (`ENGINE_LAYERS.md`)**](ENGINE_LAYERS.md) | 33 governed CMake modules across Levels 0–5, strict unidirectional dependency matrix (`scripts/architecture_rules.json` v3.0.0), Dual-Mode `Kite::Engine` (`KiteEngine.dll` vs. static Shipping `KiteRuntime.exe`), vendor/backend isolation firewalls, and cross-layer runtime pipelines. |
| [**`Engine/Core` & `EngineBundle` Architecture (`CORE_ARCHITECTURE.md`)**](CORE_ARCHITECTURE.md) | Internal structure of `Engine/Core` (`Kite::Core` / `Kite::Foundation`), complete Core header catalog, `KITE_API` cross-DLL ABI design, `EngineSubsystemRegistry` 18-node initialization/teardown DAG (`EngineBundle`), lock-free SPSC `ProfilerSession`, `MemoryTelemetryRegistry`, and `JobSystem` (`enkiTS` + `ScopedExternalThread` + `OwnerToken`). |
| [**Material System Architecture (`MATERIAL_SYSTEM.md`)**](MATERIAL_SYSTEM.md) | Complete reference for Material System 3.0: flat PBR `Material` (`HeightMap`, `ReliefMode`, `GPUMaterialReliefRecord`), Master Graph templates, programmable `MaterialGraph` (`70+` built-in nodes, `18` `PBRMasterOutput` signatures, WPO/Displacement/Cutout/VFX), `MaterialInstance`, `MaterialFunction`, M47 inline `RayQuery` evaluation, Terrain material sync, `.kitetex` / `.kiteshader` cooking, and mip streaming. |
| [**Material System Usage Guide (`MATERIAL_SYSTEM_GUIDE.md`)**](../guides/MATERIAL_SYSTEM_GUIDE.md) | Practical Human & AI quick-start covering AI Fast Path invariants, Blender/UE5 mapping, `BaseMaterial3D` vs. `MaterialInstance` vs. `MaterialGraph`, surface relief (`POM` + self-shadow, Poisson `--height-from-normal`, Nanite Tessellation), and live Terrain material layer synchronization (`M51` Material System 3.0). |
| [**Rendering System Architecture (`RENDERING_SYSTEM.md`)**](RENDERING_SYSTEM.md) | End-to-end rendering architecture across D3D12 & Vulkan 1.3: 3-queue GPU scheduling, live pipelined `RenderWorker`, `RenderFrameBlackboard` & zero-alloc `RenderGraph` v2 with transient aliasing, Reversed-Z, `space0`–`space9` Root Signature ABI (`<= 64` DWORDs), Nanite 2.0 & Tessellation, VSM, Atmosphere 2.0, Volumetric Clouds, 3-Cascade DDGI / `RT-DDGI`, Character Animation 2.0 / VFX 2.0 rendering seams, and M47 Hardware Ray Tracing (`RayQuery` Shadows, Reflections, `RT-DDGI`, `RTSVGFDenoiser`). |
| [**External Asset Import Hub (`ASSET_IMPORT_GUIDE.md`)**](../guides/ASSET_IMPORT_GUIDE.md) | Router & architecture overview for modular `KiteCooker` / `KiteEditor` asset import tools ([`MODEL_IMPORT_GUIDE.md`](../guides/MODEL_IMPORT_GUIDE.md), [`MATERIAL_IMPORT_GUIDE.md`](../guides/MATERIAL_IMPORT_GUIDE.md), [`ANIMATION_IMPORT_GUIDE.md`](../guides/ANIMATION_IMPORT_GUIDE.md), [`MEDIA_IMPORT_GUIDE.md`](../guides/MEDIA_IMPORT_GUIDE.md)). |
| [**Physics Architecture & Usage Guide (`PHYSICS_GUIDE.md`)**](../guides/PHYSICS_GUIDE.md) | Authoritative human + AI reference for KiteEngine physics (`Jolt 5.2`): AI invariants, ECS components (`RigidBody3D`, `CollisionShape3D`, `CompoundCollider3D`, `CharacterControllerComponent`, Joints, `RagdollComponent`), Editor/Prefab workflows, YAML codec keys, `ScriptableEntity` runtime APIs, BroadPhase layers, materials, scale presets, and shape cooking. |

---

## Related Specifications & Governance

| Document | Scope |
| :--- | :--- |
| [**RHI / NVIDIA NRI Integration Contract**](../design/NRI_INTEGRATION_CONTRACT.md) | Hardware abstraction contract (`NR-01`–`NR-12`) across Direct3D 12 and Vulkan 1.3 via NVIDIA NRI (`NRI_VERSION 190`), including M26 `R64_UINT` patch and M47 `nri::RayTracingInterface`. |
| [**Master Roadmap**](../../ROADMAP.md) | Single source of truth for milestone execution order (`M01`–`M47`). |
| [**Milestones Directory**](../milestones/README.md) | Milestone `ARCHITECTURE.md` and `PLAN.md` specifications (`M24`–`M47`). |
| [**Milestone Scorecards & Closure Reports**](../reviews/M47_CLOSURE_REPORT.md) | Verified test matrices, scorecards, and closure reports (e.g., [M30](../../docs/reviews/M30_MASTER_SCORECARD.md), [M44](../../docs/reviews/M44_NANITE_2_0_SCORECARD.md), [M45](../../docs/reviews/M45_FOLIAGE_2_0_SCORECARD.md), [M46](../../docs/reviews/M46_SUNLIGHT_AND_SKY_SCORECARD.md), [M47](../../docs/reviews/M47_RAY_TRACING_SCORECARD.md)). |

---

## Current Architectural Baseline (Post-M47)

| Property | Baseline State |
| :--- | :--- |
| **Graphics & Ray Tracing Backend** | **100% RHI-Native** (`Direct3D 12` & `Vulkan 1.3` via NVIDIA NRI across `Graphics`, `AsyncCompute`, and `AsyncCopy` queues + optional `nri::RayTracingInterface` `RayQuery` + `RTSVGFDenoiser`; OpenGL compatibility purged in M24 Wave 0) |
| **Module Boundary Governance** | **33 modules** across **36 CMake files**, **0 baseline allowances** (`scripts/architecture_rules.json` v3.0.0 enforced by `scripts/check_architecture.py`) |
| **Dual-Mode Engine Facade** | `Engine/EngineBundle` (`Kite::Engine`) wrapping **19 L0–L4 `OBJECT` libraries** — **`KiteEngine.dll`** (`KITE_BUILD_SHARED_ENGINE=ON`) for Editor/Tests/`KiteScripts.dll`, or static **`KiteEngine.lib`** (`KITE_BUILD_SHARED_ENGINE=OFF`) linked monolithically into Shipping `KiteRuntime.exe` |
| **Editor UI Isolation (M40/M41)** | `Editor/UI` (`KiteEditorUI`) at Level 5 using `ThirdParty/nanosvg` runtime SVG icons (`Editor/Resources`) and opaque C-ABI `PluginActivityRail` / `EditorPanelServiceId = 12` — **zero** `imgui.h` or `nanosvg` leakage into `Engine/Core`–`SceneRendering`, Plugins, or `KiteRuntime` |
| **Lifecycle Governance** | Deterministic **18-node DAG** via `EngineSubsystemRegistry` (`17` when `KITE_ENABLE_PROFILER=0`) registered by `RegisterCoreEngineSubsystems()` with reverse-order teardown |
| **Profiling & Telemetry** | Lock-free SPSC `ProfilerSession` (`240`-frame ring, thread-safe `InternName()`, Chrome Trace & Summary JSON `schemaVersion: 2`) + `MemoryTelemetryRegistry` (`PhysicalBacking` vs. `LogicalBreakdown`); compiled out when `KITE_ENABLE_PROFILER=0` |
| **Shader Pipeline** | Virtual shader filesystem `RHIShaderLibrary` + DXC `VfsDxcIncludeHandler` (`DXIL` + `SPIR-V`, SM `6_0` / `lib_6_6` `SPV_KHR_ray_query`) shared across `RHIShaderCompiler`, `ShaderPrewarmer`, `KiteCooker`, and Shipping `Data.kitepak` |
