# KiteEngine Architecture Documentation Hub

This directory contains the authoritative architectural documentation for **KiteEngine** following the **Milestone 24 (`M24`)** core architecture overhaul, RHI-only cutover, dual-mode binary topology, subsystem lifecycle DAG, lock-free profiler, memory telemetry, and unified viewport debug draw.

---

## Documents in This Hub

| Document | Scope |
| :--- | :--- |
| [**Engine Layer Architecture & Binary Topology (`ENGINE_LAYERS.md`)**](ENGINE_LAYERS.md) | 31 governed CMake modules across Levels 0–5, strict unidirectional dependency matrix (`scripts/architecture_rules.json` v3.0.0), Dual-Mode `Kite::Engine` (`KiteEngine.dll` vs static Shipping `KiteRuntime.exe`), M14/M24 vendor & backend isolation boundaries, and cross-layer M24 runtime pipelines. |
| [**`Engine/Core` & `EngineBundle` Architecture (`CORE_ARCHITECTURE.md`)**](CORE_ARCHITECTURE.md) | Internal structure of `Engine/Core` (`Kite::Core` / `Kite::Foundation`), complete Core header catalog, `KITE_API` cross-DLL ABI design, `EngineSubsystemRegistry` 17-node initialization/teardown DAG (`EngineBundle`), lock-free SPSC `ProfilerSession`, `MemoryTelemetryRegistry`, and `JobSystem` async ownership (`OperationOwner` / `OwnerToken`). |
| [**Material System Architecture (`MATERIAL_SYSTEM.md`)**](MATERIAL_SYSTEM.md) | Complete reference for flat PBR `Material`, programmable `MaterialGraph` (32 built-in nodes, WPO/VFX rules, DXIL/SPIR-V compilation), shared PBR BRDF kernel, M26 Two-Stage VisBuffer / Forward+ / `space9` bindless routing, `.kitetex` / `.kiteshader` cooking, and planned M33–M36 evolution. |
| [**Rendering System Architecture (`RENDERING_SYSTEM.md`)**](RENDERING_SYSTEM.md) | End-to-end rendering architecture across D3D12 & Vulkan 1.3: multi-view `SceneViewDispatcher` & `RenderWorld` extraction, `RenderPassScheduler` / `RenderGraph` / `RenderTransientGraph`, `RenderBackendPolicy` & `GeometryVisibilityPolicy`, `space0`–`space9` Root Signature ABI (`<= 64` DWORDs), canonical per-frame pass order, Nanite Virtual Geometry & `VPAG` streaming, lighting/GI/atmosphere, telemetry, and M28–M37 evolution. |

---

## Related Specifications & Governance

| Document | Scope |
| :--- | :--- |
| [**RHI / NVIDIA NRI Integration Contract**](../design/NRI_INTEGRATION_CONTRACT.md) | Hardware abstraction contract across Direct3D 12 and Vulkan 1.3 via NVIDIA NRI (`KITE_ENABLE_OPEN_GL` / compatibility OpenGL purged in M24 Wave 0). |
| [**Milestone 24 Closure Report**](../reviews/M24_CLOSURE_REPORT.md) | Verified test matrices, DX12/Vulkan smoke checks, 5-case Shipping `KiteRuntime.exe` export gate results, and M24 commit history (`2d825143`..`73ecdbc8`). |
| [**Master Roadmap**](../../ROADMAP.md) | Single source of truth for milestone execution order and active deliverables. |
| [**Milestones Directory**](../milestones/README.md) | Active milestone `ARCHITECTURE.md` and `PLAN.md` specifications (`M24`–`M37`). |

---

## Post-M24 Architectural Baseline

| Property | Baseline State |
| :--- | :--- |
| **Graphics Backend** | **100% RHI-Native** (`Direct3D 12` & `Vulkan 1.3` via NVIDIA NRI; legacy OpenGL compatibility backend purged in M24 Wave 0) |
| **Module Boundary Governance** | **31 modules**, **0 baseline allowances** (`scripts/architecture_rules.json` v3.0.0 enforced by `scripts/check_architecture.py`) |
| **Dual-Mode Engine Facade** | `Engine/EngineBundle` (`Kite::Engine`) — **`KiteEngine.dll`** (`KITE_BUILD_SHARED_ENGINE=ON`) for Editor/Tests/`KiteScripts.dll`, or static **`KiteEngine.lib`** (`KITE_BUILD_SHARED_ENGINE=OFF`) linked monolithically into Shipping `KiteRuntime.exe` |
| **Lifecycle Governance** | Deterministic **17-node DAG** via `EngineSubsystemRegistry` (`Engine/Core`) registered by `RegisterCoreEngineSubsystems()` (`Engine/EngineBundle`) with reverse-order teardown |
| **Profiling & Telemetry** | Lock-free SPSC `ProfilerSession` (`240`-frame ring, thread-safe `InternName()`, Chrome Trace & Summary JSON) + `MemoryTelemetryRegistry` (`PhysicalBacking` vs `LogicalBreakdown`); compiled out when `KITE_ENABLE_PROFILER=0` |
| **Shader Pipeline** | Virtual shader filesystem `RHIShaderLibrary` + DXC `VfsDxcIncludeHandler` shared across `RHIShaderCompiler`, `ShaderPrewarmer`, Cooker, and Shipping `Data.kitepak` (with Editor live hot-reload) |
