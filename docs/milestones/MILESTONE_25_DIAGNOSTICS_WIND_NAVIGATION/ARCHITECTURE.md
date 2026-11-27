# Milestone 25 — Visual Diagnostics, Wind & Navigation Architecture

## 1. Target and Scope

Phase 54 establishes interactive runtime diagnostics, shared wind/environment state, and core spatial navigation without refactoring `Engine/Scene` into `SceneRenderer` yet:

1. **Stage 1 (`M25-01`–`M25-04`)** adds low-overhead CPU/GPU profiling hooks in `Engine/Core` and `Engine/RHI`, an interactive Profiler + Debug Draw UI in `Editor/`, and a shared `WindField` in `Engine/Scene`.
2. **Stage 2 (`M25-05`–`M25-08`)** introduces `Engine/Navigation` (backed by Recast & Detour) as a first-class engine subsystem alongside `Engine/Physics` and `Engine/Audio`, providing NavMesh baking, pathfinding, and crowd avoidance for gameplay scripts and future `Plugins/AI`.

---

## 2. Architecture and Data Flow

```mermaid
flowchart TD
    subgraph Stage1 ["Stage 1: Diagnostics & Wind"]
        CoreProf["M25-01: Core CPU Profiler & Memory Ring-Buffer"]
        RHIProf["M25-02: RHI GPU Timestamps & Draw Counters"]
        EditorUI["M25-03: Editor Profiler & Debug Draw Overlay"]
        Wind["M25-04: Scene WindField / WindZoneComponent"]

        CoreProf --> EditorUI
        RHIProf --> EditorUI
        Wind -->|"Read Wind Vector"| RenderVFX["Renderer / VFX / Audio / Physics"]
    end

    subgraph Stage2 ["Stage 2: Engine/Navigation"]
        GeomSrc["Scene Meshes + Physics Colliders + Plugins/Terrain"] -->|"M25-06: Geometry Extract"| Baker["Recast Tiled NavMesh Baker"]
        Baker --> NavWorld["M25-05: NavigationWorld / NavMeshAsset"]
        NavWorld --> RuntimeAPI["M25-07: Detour FindPath / Crowd / Obstacles"]
        RuntimeAPI --> Consumers["ScriptableEntity / PluginServices / Future Plugins/AI"]
        NavWorld -->|"M25-08: Debug Polys & Paths"| EditorUI
    end
```

### 2.1. Profiling & Debug Overlay (`M25-01`–`M25-03`)
- **Zero-Allocation Hot Path:** `AXLE_PROFILE_SCOPE` writes fixed-size POD events into thread-local buffers, merged at frame end into a bounded ring buffer (`N` frames).
- **RHI Timestamps:** Resolved asynchronously with frame-in-flight latency (matching NRI/D3D12/Vulkan fence epochs) so the Profiler never stalls the GPU.
- **Headless / Shipping Safety:** Profiling macros compile cleanly in `Runtime/` (can be stripped or toggled via build config) with zero `Editor/` linkage in `Engine/`.

### 2.2. Wind & Environment State (`M25-04`)
- **Owned by `Engine/Scene`:** Keeps `WindField` accessible to `Renderer`, `VFX`, `Audio`, and `Physics` without introducing reverse dependencies from `Engine/` into `Plugins/`.
- **Future `Plugins/Weather` Seam:** A future Weather plugin simply writes to `EnvironmentState` / `WindField` rather than re-implementing wind sampling in shaders or particles.

### 2.3. `Engine/Navigation` (`M25-05`–`M25-08`)
- **Why `Engine/` instead of `Plugins/`:** Navigation needs direct, high-frequency access to `Scene` geometry, `Physics` colliders, and `Plugins/Terrain` surfaces, and avoids circular plugin dependencies when `Plugins/AI` consumes `FindPath`.
- **Clean Boundary:** `Engine/Navigation` depends only on `Engine/Core`, `Engine/Scene` (or a thin geometry-provider interface), `Engine/Physics` (optional collider extraction), and `ThirdParty/recastnavigation`. `Editor/` owns only the bake UI and viewport debug rendering.
