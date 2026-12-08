# KiteEngine `Engine/Core` & `Engine/EngineBundle` Architecture

This document details the internal architecture of **Level 0 Foundation (`Engine/Core` / `Kite::Core`)** and the **Unified Dual-Mode Engine Facade (`Engine/EngineBundle` / `Kite::Engine`)**.

---

## 1. Module Identity & Dependency Surface

`Engine/Core` compiles as an `OBJECT` target (`KiteCore`, aliased as `Kite::Core` and `Kite::Foundation`) and sits at **Level 0** alongside `Engine/SceneData`.

- **Direct Links ([`Engine/Core/CMakeLists.txt`](../../Engine/Core/CMakeLists.txt)):** `PUBLIC spdlog::spdlog`, `enkiTS`; `PRIVATE KiteLZ4` (plus `ThirdParty/glm` public include and `ThirdParty/stb` private include).
- **Zero Upward Dependencies:** `Core` is strictly forbidden from including `Platform`, `RHI`, `Renderer`, `Audio`, `Asset`, `Physics`, `Navigation`, `Scene`, `EditorUI`, `UI2D`, `Plugin*`, or any host application.
- **Vendor Firewall:** `Core` is strictly forbidden from including `GLFW/`, `imgui.h`, `Jolt/`, `NRI`, `NRD`, or `Extensions/`.

```mermaid
flowchart TD
    subgraph CoreInternal["Engine/Core (KiteCore — Level 0 Foundation)"]
        direction TB
        ABI["ABI & Foundation: Export.hpp, Types.hpp, Timestep.hpp, Path.hpp, PropertyReflection.hpp"]
        Logging["Non-Template Log Boundary: Log.hpp / Log.cpp (spdlog)"]
        DAG["Lifecycle Orchestrator: EngineSubsystem.hpp / EngineSubsystem.cpp"]
        Jobs["Task Scheduler: JobSystem.hpp / JobSystem.cpp (enkiTS + External Thread Scope)"]
        Prof["CPU & Frame Profiler: Profiler.hpp / Profiler.cpp (KITE_ENABLE_PROFILER)"]
        Mem["Memory & VRAM Telemetry: MemoryTelemetry.hpp / MemoryTelemetry.cpp"]
        VFS["VFS, Containers & Cooking Primitives: FileSystem, Package (KTPK v2), BlockText, UUID, CryptoHash, SectionedBinaryContainer (KTDC), CookManifest, CookedTexture, BuildEnvironment"]
        Geom["CPU Data Primitives: BuiltinMesh, GeometryTangents, DecodedImage, PhysicsDrawSettings"]
    end

    Bundle["Engine/EngineBundle (Kite::Engine — Dual-Mode Facade over 19 L0-L4 OBJECT Libs)"]
    Upper["Level 5 Consumers (Editor, EditorUI, Runtime, Scripts, Cooker, KiteCooker, PluginServices)"]

    CoreInternal --> Bundle
    Bundle --> Upper
```

---

## 2. Complete Header & Responsibility Catalog (`Engine/Core`)

| Category | Key Header(s) (`Engine/Core/include/Kite/`) | Key Responsibilities |
| :--- | :--- | :--- |
| **ABI & Core Types** | `Export.hpp`, `Types.hpp`, `Timestep.hpp`, `KiteCorePCH.hpp` | `KITE_API` dllexport/dllimport/static dispatch, fixed integer aliases (`u32`, `u64`, etc.), timestep container, precompiled header `CORE` |
| **Reflection Foundation** | `PropertyReflection.hpp`, `ComponentPropertyTree.hpp` | M25 Level-0 `TypeDescriptor`, `PropertyMeta`, and `ReflectionRegistry` unified across Scene/Prefab codecs and Editor property drawers |
| **Logging** | `Log.hpp` | Thread-safe `KITE_CORE_*` / `KITE_*` macros formatting client-side via header `fmt` into non-template `KITE_API` symbols (`EmitCore`, `EmitClient`, callback sinks) |
| **Subsystem DAG** | `EngineSubsystem.hpp` | `IEngineSubsystem` contract and `EngineSubsystemRegistry` singleton (`Register`, `ResolveStartupOrder`, `InitAll` with rollback, `ShutdownAll`, `GetLastShutdownOrder`) |
| **Multithreading** | `JobSystem.hpp` | `enki::TaskScheduler` owner thread guard (`IsMainThread`, `IsValidSchedulerContext`), lock-free `GetCurrentThreadIndex()`, `GetSchedulerThreadCapacity()`, `ScopedExternalThread` (`numExternalTaskThreads = 8` for `RenderWorker`), `ParallelFor` / `ParallelForRange`, `OperationOwner` & `OwnerToken` cancellation |
| **Profiler** | `Profiler.hpp` | `ProfilerSession` (`8192`-slot SPSC rings, `240`-frame ring history, `InternName()`, `AttachGPUTimingFrame()`, `IngestSimulationPhases()`, `AttachPhysicsTelemetry()`, `ExportChromeTraceJson()`, `ExportSummaryJson()` `schemaVersion: 2`), compile-out macros when `KITE_ENABLE_PROFILER=0` |
| **Memory Telemetry** | `MemoryTelemetry.hpp` | `MemoryTelemetryRegistry` distinguishing `PhysicalBacking` vs. `LogicalBreakdown` domains, custom domains, atomic alloc/free/peak counters, and GPU VRAM/AS gauges |
| **Paths, VFS & Containers** | `FileSystem.hpp`, `Path.hpp`, `BlockText.hpp`, `Package.hpp`, `UUID.hpp`, `CryptoHash.hpp`, `SectionedBinaryContainer.hpp` | Filesystem utilities, `Data.kitepak` `KTPK` v2 archive & range I/O, deterministic `.kitescene`/`.kiteproj` block-text parser, UUID/hashing, and versioned `KTDC` containers |
| **Cooking & CPU Primitives** | `BuildEnvironment.hpp`, `CookManifest.hpp`, `CookedTexture.hpp`, `DecodedImage.hpp`, `BuiltinMesh.hpp`, `GeometryTangents.hpp`, `PhysicsDrawSettings.hpp` | Pure-CPU cooked asset headers, `stb_image` decode wrapper, tangent/builtin geometry helpers, and shared physics debug draw settings |

---

## 3. Dual-Mode `KITE_API` & Cross-DLL ABI Safety

In shared builds (`KITE_BUILD_SHARED_ENGINE=ON`), engine symbols live in a **single binary (`KiteEngine.dll`)** imported by `KiteEditor.exe`, `KiteScripts.dll`, `KiteEditorUI`, `KiteCooker`, and test executables (`KITE_USE_ENGINE_DLL`). In Shipping builds (`KITE_BUILD_SHARED_ENGINE=OFF`), `KITE_API` expands to empty and all **19** L0–L4 `OBJECT` libraries archive statically into `KiteEngine.lib`.

```mermaid
flowchart LR
    subgraph CallerSide["Consumer Binaries (KiteEditor.exe / KiteScripts.dll / Tests)"]
        CallerLog["Caller calls KITE_INFO / KITE_PROFILE_SCOPE"]
        HeaderFmt["Inline header fmt::format produces std::string / std::string_view"]
        InternCache["Callsite static std::atomic const-char* cache"]
    end

    subgraph EngineDLL["Single Ownership Inside KiteEngine.dll (KITE_BUILDING_ENGINE_DLL)"]
        EmitAPI["KITE_API Log::EmitCore / Log::EmitClient (spdlog::logger owned here)"]
        ProfAPI["KITE_API ProfilerSession::Get() + InternName() String Pool"]
        RegAPI["KITE_API EngineSubsystemRegistry::Get() + MemoryTelemetryRegistry::Get()"]
    end

    CallerLog --> HeaderFmt
    HeaderFmt -- "Crosses DLL via non-template KITE_API + string_view" --> EmitAPI
    CallerLog --> InternCache
    InternCache -- "Interns once into Engine-owned deque storage" --> ProfAPI
    CallerLog -- "Single singleton instance across DLL + EXE" --> RegAPI
```

### Critical Cross-DLL Invariants
1. **Non-Template Logger Boundary:** `Log::EmitCore()` and `Log::EmitClient()` accept `std::string_view`, preventing MSVC STL/fmt ABI mismatches or duplicate `spdlog` logger registries across DLL boundaries (`KiteEngine.dll` <-> `KiteScripts.dll`).
2. **Single-Owner Global Singletons:** `Log`, `EngineSubsystemRegistry`, `ReflectionRegistry`, `ProfilerSession`, `MemoryTelemetryRegistry`, `JobSystem`, `RHIDevice`, `RHIShaderLibrary`, `RenderService`, and registries reside exclusively in L0–L4 compiled into `EngineBundle` (`KiteEngine.dll`), with non-inlined `KITE_API static Get()` accessors exported across DLL boundaries.
3. **Hot-Reload-Safe Profiler Literal Interning (`KiteScripts.dll` UAF Fix):** String literals stored inside `KiteScripts.dll` `.rdata` become invalid immediately on `FreeLibrary()`. Callsite `KITE_PROFILE_SCOPE` / `KITE_PROFILE_COUNTER` macros resolve pointers through `ProfilerSession::InternName()`, copying strings into `ProfilerState::InternStorage` (`std::deque<std::string>` guarded by `std::shared_mutex`) so every pointer in `ThreadProfileRing` remains valid across script unloads.

---

## 4. `EngineSubsystemRegistry` Lifecycle & 18-Node Bootstrap DAG

`EngineSubsystemRegistry` (`Engine/Core/include/Kite/EngineSubsystem.hpp`) drives deterministic **Kahn's topological sort** tie-broken by registration order (`std::priority_queue` keyed on `(RegistrationOrder, name)`), partial-init rollback on `OnInit()` failure, and **strict reverse-order `OnShutdown()`**.

[`RegisterCoreEngineSubsystems()`](../../Engine/EngineBundle/src/EngineBundle.cpp#L69) wires all **18** core engine subsystems as follows:

```mermaid
flowchart TD
    Log["Log"]
    Prof["ProfilerSession (when KITE_ENABLE_PROFILER=1)"]
    Job["JobSystem (enkiTS)"]
    Mem["MemoryTelemetryRegistry"]
    Refl["ReflectionRegistry"]
    Codec["ComponentCodecRegistry"]
    ShadLib["RHIShaderLibrary (VFS)"]
    Slang["RHISlangCompiler"]
    SurfTag["SurfaceTagRegistry"]
    AnimCache["AnimationResourceCache"]

    ShadComp["RHIShaderCompiler (DXC + VfsDxcIncludeHandler)"]
    RHI["RHIDevice (NRI D3D12 / Vulkan + RayTracing)"]
    Bindless["RHIBindlessRegistry"]
    PSO["RHIPipelineCache"]
    RTReg["RuntimeRenderTargetRegistry"]
    MeshReg["RHIMeshRegistry"]
    HotReload["ScriptHotReloadManager"]
    RenderSvc["RenderService"]

    Log --> Prof
    Prof --> Job
    Log --> Job
    Log --> Refl
    Log --> Codec
    Refl --> Codec
    Log --> ShadLib
    Log --> Mem
    Log --> Slang
    Log --> SurfTag
    Log --> AnimCache

    ShadLib --> ShadComp
    Log --> ShadComp

    Log --> RHI
    Mem --> RHI
    Job --> RHI

    Log --> HotReload
    Job --> HotReload

    RHI --> Bindless
    RHI --> PSO
    RHI --> RTReg
    RHI --> MeshReg

    RHI --> RenderSvc
    Bindless --> RenderSvc
    PSO --> RenderSvc
    ShadComp --> RenderSvc
    RTReg --> RenderSvc
    MeshReg --> RenderSvc
```

- When **`KITE_ENABLE_PROFILER=0`** (Shipping builds), `ProfilerSession` is omitted from registration and `JobSystem` depends directly on `Log` (`17` core subsystems instead of `18`).
- During teardown (`EngineSubsystemRegistry::ShutdownAll()`), initialized subsystems shut down in reverse topological order (`RenderService` -> `MeshRegistry` / `PSO` / `Bindless` / `RTRegistry` / `RHIDevice` -> `JobSystem` -> `ProfilerSession` -> `Log`), preventing use-after-shutdown across GPU, scheduler, and telemetry registries.

---

## 5. Lock-Free SPSC `ProfilerSession` Pipeline

When `KITE_ENABLE_PROFILER=1`, `ProfilerSession` captures CPU scopes, thread names, counters, simulation phase deltas, Jolt telemetry, M37B tile binning stats, M44 VPAG/streaming metrics, M47 RT AS/VRAM metrics, and RHI GPU pass timings synchronized by monotonic `ProfilerFrameIndex`:

```mermaid
flowchart LR
    subgraph Producers["Multi-Threaded Producers (Wait-Free / SPSC)"]
        PMain["Main Thread (KITE_PROFILE_FRAME / SCOPE)"]
        PRender["RenderWorker Thread (External Registered)"]
        PWorkers["enkiTS Worker Threads"]
        PScripts["KiteScripts.dll Gameplay Scopes"]
    end

    FastGate{"IsEnabledFast() relaxed atomic + InternName()"}
    Rings["Per-Thread alignas(64) ThreadProfileRing (8192 Slots, SPSC WriteIndex/ReadIndex)"]

    subgraph Consumer["Main-Thread Frame Boundary (EndFrame)"]
        Drain["Drain Active + Retired ThreadProfileRings"]
        Join["Join by ProfilerFrameIndex: SimulationPhases + PhysicsTelemetry + GPUTiming + Tile/RT Stats"]
        History["240-Frame Ring (std::deque ProfilerFrameRecord)"]
    end

    subgraph Sinks["UI & Automated Telemetry Sinks"]
        Panel["Editor ProfilerPanel (Editor/UI)"]
        Chrome["ExportChromeTraceJson()"]
        Summary["ExportSummaryJson() (schemaVersion: 2)"]
    end

    PMain --> FastGate
    PRender --> FastGate
    PWorkers --> FastGate
    PScripts --> FastGate
    FastGate --> Rings
    Rings --> Drain
    Drain --> Join
    Join --> History
    History --> Panel
    History --> Chrome
    History --> Summary
```

### Compile-Out Shipping Guarantee (`KITE_ENABLE_PROFILER=0`)
- All `KITE_PROFILE_*` macros expand directly to `((void)0)`.
- `Test_ProfilerDisabledTU.cpp` verifies zero overhead (`< 50 ns` threshold) and empty macro expansion.
- `scripts/verify_runtime_export.py` asserts that `ProfilerSession` does **not** appear in Shipping `KiteRuntime.map`.

---

## 6. `MemoryTelemetryRegistry` Dual-Kind Accounting

`MemoryTelemetryRegistry` (`Engine/Core/include/Kite/MemoryTelemetry.hpp`) separates real allocations from overlapping sub-allocator views so physical memory totals never double-count:

```mermaid
flowchart TD
    subgraph Physical["MemoryDomainKind::PhysicalBacking (Summed into TotalPhysicalBytes)"]
        MCore["Core"]
        MECS["SceneECS"]
        MPhys["PhysicsTempAllocator (TrackedTempAllocator)"]
        MAnim["AnimationScratch (PoseEvalScratch)"]
        MVFX["VFXPools (ParticlePool / VFXInstancePool)"]
        MRHIBuf["RHI_Buffers (m_OwnsMemory)"]
        MRHITex["RHI_Textures (m_OwnsMemory)"]
        MRHIBlk["RHI_MemoryBlocks"]
    end

    subgraph Logical["MemoryDomainKind::LogicalBreakdown (Non-Additive Views — Excluded from TotalPhysicalBytes)"]
        LArena["UnifiedGeometryArena"]
        LUnaliased["RHITransientUnaliased"]
        LAliased["RHITransientAliased"]
    end

    VRAM["GPU Adapter Query + M47 AS Stats: SetVRAMInfo(usageBytes, budgetBytes)"]
    Snap["MemoryTelemetrySnapshot -> ProfilerPanel Memory & VRAM Tab"]

    Physical --> Snap
    Logical -. "Breakdown / Aliasing Diagnostics" .-> Snap
    VRAM --> Snap
```

- **Thread-Safe Custom Extension & Static-Deinit Guard:** Subsystems or plugins can register custom domains at runtime via `RegisterCustomDomain(name, kind)`, while an atomic `s_TelemetryDestroyed` guard protects late destructor frees during process shutdown.

---

## 7. `JobSystem` (`enkiTS`), External Thread Registration & Async Ownership

`JobSystem` ([`JobSystem.hpp`](../../Engine/Core/include/Kite/JobSystem.hpp) / [`JobSystem.cpp`](../../Engine/Core/src/JobSystem.cpp)) owns the shared `enki::TaskScheduler`, configures `8` external task thread slots (`numExternalTaskThreads = 8`) alongside dedicated worker threads, exposes `GetCurrentThreadIndex()` and `GetSchedulerThreadCapacity()` for contention-free per-thread scratch indexing (used by `SceneData`, `SceneAnimationSystem`, and `PhysicsContactCollector`), allows `RenderWorker::ThreadMain` to participate in parallel `JobSystem::ParallelFor` work via RAII `JobSystem::ScopedExternalThread`, and guards deferred main-thread callbacks against destroyed owners via monotonic generation tokens (`OperationOwner` / `OwnerToken`):

```mermaid
sequenceDiagram
    participant Caller as Owning Subsystem (holds OperationOwner)
    participant JS as JobSystem (Main Thread)
    participant Worker as enkiTS Worker or Registered External Thread

    Caller->>Caller: Create OperationOwner (Valid=true, Generation=1)
    Caller->>JS: Post/Dispatch work capturing OwnerToken(Generation=1)
    JS->>Worker: ExecuteRange / AsyncLambdaTask (TaskExecutionScope)
    Worker->>JS: PostToMainThread(token, completion)
    alt Owner still alive at PumpMainThreadCompletions()
        JS->>Caller: Execute completion on Main Thread (Generation == 1 and Valid == true)
    else Owner invalidated or destroyed before pump
        Caller->>Caller: ~OperationOwner() / Invalidate() (Valid=false, Generation++)
        JS-->>Worker: Token invalid — discard stale completion cleanly
    end
```

---

## 8. Dedicated Verification Suites

- **`KiteEngineHostBoundaryTests` ([`Tests/src/Test_EngineHostBoundary.cpp`](../../Tests/src/Test_EngineHostBoundary.cpp)):** Verifies single-owner singletons across DLL boundaries, `EngineSubsystemRegistry` DAG order & rollback, `RHIShaderLibrary` VFS + hot-reload, cross-DLL `KITE_PROFILE_SCOPE` + `FreeLibrary()` literal stability, and Render/Service decoupling.
- **`KiteProfilerCoreTests` (`Tests/src/Test_ProfilerCore.cpp` & `Test_ProfilerDisabledTU.cpp`):** Verifies lock-free SPSC rings, `240`-frame ring wrap, `SimulationPhaseTimings` deltas, `MemoryTelemetryRegistry` Physical vs. Logical separation, JSON export (`ExportChromeTraceJson`, `ExportSummaryJson`), and `-DKITE_ENABLE_PROFILER=0` compile-out.
