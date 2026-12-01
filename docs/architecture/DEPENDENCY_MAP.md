# Historical dependency snapshot

> **Dated source snapshot:** this survey predates the 2026-11-04 Vehicle
> retirement and later sample cleanup. It is retained for architectural context,
> not current API/feature support. Follow the [optimization roadmap](../ROADMAP.md)
> for execution; unavailable source paths below are historical references.

Current enforced boundaries and reproduction: [architecture acceptance](../guides/ARCHITECTURE_ACCEPTANCE.md).

Reviewed: 2026-11-01. Link dependencies, build-order constraints and textual include edges are different relationships. This report keeps them separate.

## 1. Direct target links

Extracted from first-party target_link_libraries calls. Platform conditions/generator expressions and ThirdParty internals are not fully evaluated. PUBLIC propagates usage requirements; PRIVATE static linkage may still contribute final link requirements.

| Target | Scope | Dependencies | Definition |
|---|---|---|---|
| `KiteEditor` | PRIVATE | `Kite::Core`, `Kite::Platform`, `Kite::RHI`, `Kite::Renderer`, `Kite::Audio`, `Kite::Asset`, `Kite::UI`, `Kite::Physics`, `Kite::Scene`, `Kite::Vehicle`, `Kite::Project`, `Kite::Spline`, `Kite::Terrain`, `Kite::Animation`, `Kite::VFX` | [Editor/CMakeLists.txt](../../Editor/CMakeLists.txt) |
| `KiteScripts` | PRIVATE | `Kite::Core`, `Kite::Platform`, `Kite::Renderer`, `Kite::Scene`, `Kite::Physics`, `Kite::Vehicle`, `Kite::UI` | [Editor/CMakeLists.txt](../../Editor/CMakeLists.txt) |
| `KiteTests` | PRIVATE | `Kite::Core`, `Kite::Platform`, `Kite::RHI`, `Kite::Renderer`, `Kite::Audio`, `Kite::Asset`, `Kite::UI`, `Kite::UI2D`, `Kite::Physics`, `Kite::Scene`, `Kite::Vehicle`, `Kite::Project`, `Kite::Spline`, `Kite::Terrain`, `Kite::Animation`, `Kite::VFX` | [Tests/CMakeLists.txt](../../Tests/CMakeLists.txt) |
| `KiteAnimation` | PUBLIC | `Kite::Core`, `Kite::Renderer`, `Kite::Asset` | [Engine/Animation/CMakeLists.txt](../../Engine/Animation/CMakeLists.txt) |
| `KiteAsset` | PUBLIC | `Kite::Core`, `Kite::Renderer`, `Kite::RHI` | [Engine/Asset/CMakeLists.txt](../../Engine/Asset/CMakeLists.txt) |
| `KiteAudio` | PUBLIC | `Kite::Core` | [Engine/Audio/CMakeLists.txt](../../Engine/Audio/CMakeLists.txt) |
| `KiteCore` | PUBLIC | `spdlog::spdlog`, `glfw`, `enkiTS` | [Engine/Core/CMakeLists.txt](../../Engine/Core/CMakeLists.txt) |
| `KitePhysics` | PUBLIC | `Kite::Core`, `Kite::Renderer`, `Kite::RHI`, `Kite::Asset`, `Jolt` | [Engine/Physics/CMakeLists.txt](../../Engine/Physics/CMakeLists.txt) |
| `KitePlatform` | PUBLIC | `Kite::Core` | [Engine/Platform/CMakeLists.txt](../../Engine/Platform/CMakeLists.txt) |
| `KitePlatform` | PRIVATE | `glfw` | [Engine/Platform/CMakeLists.txt](../../Engine/Platform/CMakeLists.txt) |
| `KitePlatform` | PRIVATE | `comdlg32` | [Engine/Platform/CMakeLists.txt](../../Engine/Platform/CMakeLists.txt) |
| `KiteProject` | PUBLIC | `Kite::Core` | [Engine/Project/CMakeLists.txt](../../Engine/Project/CMakeLists.txt) |
| `KiteRenderer` | PUBLIC | `Kite::Core`, `Kite::Platform` | [Engine/Renderer/CMakeLists.txt](../../Engine/Renderer/CMakeLists.txt) |
| `KiteRenderer` | PRIVATE | `glad` | [Engine/Renderer/CMakeLists.txt](../../Engine/Renderer/CMakeLists.txt) |
| `KiteRHI` | PUBLIC | `Kite::Core`, `Kite::Platform`, `NRI` | [Engine/RHI/CMakeLists.txt](../../Engine/RHI/CMakeLists.txt) |
| `KiteScene` | PUBLIC | `Kite::Core`, `Kite::RHI`, `Kite::Renderer`, `Kite::Animation`, `Kite::Physics`, `Kite::Vehicle`, `Kite::Asset`, `Kite::Audio`, `Kite::VFX`, `Kite::UI2D` | [Engine/Scene/CMakeLists.txt](../../Engine/Scene/CMakeLists.txt) |
| `KiteUI2D` | PUBLIC | `Kite::Core`, `Kite::Platform`, `Kite::Renderer`, `Kite::RHI` | [Engine/UI/CMakeLists.txt](../../Engine/UI/CMakeLists.txt) |
| `KiteUI` | PUBLIC | `Kite::UI2D`, `Kite::Core`, `Kite::Platform`, `Kite::Renderer`, `Kite::Asset`, `Kite::Physics`, `Kite::Scene`, `Kite::Vehicle`, `Kite::Audio`, `Kite::VFX`, `Kite::RHI` | [Engine/UI/CMakeLists.txt](../../Engine/UI/CMakeLists.txt) |
| `KiteUI` | PRIVATE | `glfw`, `glad` | [Engine/UI/CMakeLists.txt](../../Engine/UI/CMakeLists.txt) |
| `KiteUI` | PRIVATE | `d3d12`, `dxgi`, `d3dcompiler` | [Engine/UI/CMakeLists.txt](../../Engine/UI/CMakeLists.txt) |
| `KiteUI` | PRIVATE | `Vulkan::Vulkan` | [Engine/UI/CMakeLists.txt](../../Engine/UI/CMakeLists.txt) |
| `KiteVehicle` | PUBLIC | `Kite::Core`, `Kite::Physics`, `Kite::Renderer`, `Kite::Audio`, `Kite::VFX`, `Jolt` | `Engine/Vehicle/CMakeLists.txt` (historical path; unavailable in this checkout) |
| `KiteVFX` | PUBLIC | `Kite::Core`, `Kite::Renderer`, `Kite::RHI`, `Kite::Asset` | [Engine/VFX/CMakeLists.txt](../../Engine/VFX/CMakeLists.txt) |
| `KiteVFX` | PRIVATE | `glad` | [Engine/VFX/CMakeLists.txt](../../Engine/VFX/CMakeLists.txt) |
| `KiteSpline` | PUBLIC | `Kite::Core`, `Kite::Renderer`, `Kite::Physics`, `Kite::Scene`, `Kite::UI` | [Plugins/Spline/CMakeLists.txt](../../Plugins/Spline/CMakeLists.txt) |
| `KiteTerrain` | PUBLIC | `Kite::Core`, `Kite::Renderer`, `Kite::Physics`, `Kite::Scene`, `Kite::UI`, `Kite::Spline` | [Plugins/Terrain/CMakeLists.txt](../../Plugins/Terrain/CMakeLists.txt) |
| `KiteRuntime` | PRIVATE | `Kite::Core`, `Kite::Platform`, `Kite::Renderer`, `Kite::Audio`, `Kite::Asset`, `Kite::Physics`, `Kite::Vehicle`, `Kite::Scene`, `Kite::Project`, `Kite::UI2D`, `Kite::Spline`, `Kite::Terrain`, `Kite::Animation`, `Kite::VFX` | [Runtime/CMakeLists.txt](../../Runtime/CMakeLists.txt) |

## 2. Engine target graph

A → B means A declares a direct link to B. Common Core edges are omitted from the drawing; the table retains them. UI and UI2D are separate targets.

```mermaid
flowchart TD
    KiteAnimation --> KiteAsset
    KiteAnimation --> KiteRenderer
    KiteAsset --> KiteRHI
    KiteAsset --> KiteRenderer
    KiteEditor --> KiteAnimation
    KiteEditor --> KiteAsset
    KiteEditor --> KiteAudio
    KiteEditor --> KitePhysics
    KiteEditor --> KitePlatform
    KiteEditor --> KiteProject
    KiteEditor --> KiteRHI
    KiteEditor --> KiteRenderer
    KiteEditor --> KiteScene
    KiteEditor --> KiteSpline
    KiteEditor --> KiteTerrain
    KiteEditor --> KiteUI
    KiteEditor --> KiteVFX
    KiteEditor --> KiteVehicle
    KitePhysics --> KiteAsset
    KitePhysics --> KiteRHI
    KitePhysics --> KiteRenderer
    KiteRHI --> KitePlatform
    KiteRenderer --> KitePlatform
    KiteRuntime --> KiteAnimation
    KiteRuntime --> KiteAsset
    KiteRuntime --> KiteAudio
    KiteRuntime --> KitePhysics
    KiteRuntime --> KitePlatform
    KiteRuntime --> KiteProject
    KiteRuntime --> KiteRenderer
    KiteRuntime --> KiteScene
    KiteRuntime --> KiteSpline
    KiteRuntime --> KiteTerrain
    KiteRuntime --> KiteUI2D
    KiteRuntime --> KiteVFX
    KiteRuntime --> KiteVehicle
    KiteScene --> KiteAnimation
    KiteScene --> KiteAsset
    KiteScene --> KiteAudio
    KiteScene --> KitePhysics
    KiteScene --> KiteRHI
    KiteScene --> KiteRenderer
    KiteScene --> KiteUI2D
    KiteScene --> KiteVFX
    KiteScene --> KiteVehicle
    KiteScripts --> KitePhysics
    KiteScripts --> KitePlatform
    KiteScripts --> KiteRenderer
    KiteScripts --> KiteScene
    KiteScripts --> KiteUI
    KiteScripts --> KiteVehicle
    KiteSpline --> KitePhysics
    KiteSpline --> KiteRenderer
    KiteSpline --> KiteScene
    KiteSpline --> KiteUI
    KiteTerrain --> KitePhysics
    KiteTerrain --> KiteRenderer
    KiteTerrain --> KiteScene
    KiteTerrain --> KiteSpline
    KiteTerrain --> KiteUI
    KiteTests --> KiteAnimation
    KiteTests --> KiteAsset
    KiteTests --> KiteAudio
    KiteTests --> KitePhysics
    KiteTests --> KitePlatform
    KiteTests --> KiteProject
    KiteTests --> KiteRHI
    KiteTests --> KiteRenderer
    KiteTests --> KiteScene
    KiteTests --> KiteSpline
    KiteTests --> KiteTerrain
    KiteTests --> KiteUI
    KiteTests --> KiteUI2D
    KiteTests --> KiteVFX
    KiteTests --> KiteVehicle
    KiteUI --> KiteAsset
    KiteUI --> KiteAudio
    KiteUI --> KitePhysics
    KiteUI --> KitePlatform
    KiteUI --> KiteRHI
    KiteUI --> KiteRenderer
    KiteUI --> KiteScene
    KiteUI --> KiteUI2D
    KiteUI --> KiteVFX
    KiteUI --> KiteVehicle
    KiteUI2D --> KitePlatform
    KiteUI2D --> KiteRHI
    KiteUI2D --> KiteRenderer
    KiteVFX --> KiteAsset
    KiteVFX --> KiteRHI
    KiteVFX --> KiteRenderer
    KiteVehicle --> KiteAudio
    KiteVehicle --> KitePhysics
    KiteVehicle --> KiteRenderer
    KiteVehicle --> KiteVFX
```

## 3. Build order

add_dependencies does not mean inheritance or a runtime call.

| Target | Build prerequisites | Definition |
|---|---|---|
| `KiteEditor` | `KiteScripts` | [Editor/CMakeLists.txt](../../Editor/CMakeLists.txt) |
| `KiteTests` | `KiteTestResources`, `KiteTestScripts` | [Tests/CMakeLists.txt](../../Tests/CMakeLists.txt) |
| `KiteRuntime` | `KiteScripts` | [Runtime/CMakeLists.txt](../../Runtime/CMakeLists.txt) |

## 4. Cross-directory includes

Includes are textual, including inactive preprocessor branches. This is not a call graph. Engine/UI combines two targets, so directory-level edges cannot by themselves establish target cycles. Counts below retain the 2026-11-01 survey grouping (including tests under Editor at that time); example links follow the new Tests layout. Recompute counts before using them to assess current module isolation.

| Consumer module | Included module | Include occurrences | Example |
|---|---|---:|---|
| Editor | Engine/Animation | 8 | [Tests/src/TestCommon.hpp:53](../../Tests/src/TestCommon.hpp#L53) → `Kite/Skeleton.hpp` |
| Editor | Engine/Asset | 15 | [Editor/src/EditorLayer.cpp:1](../../Editor/src/EditorLayer.cpp#L1) → `Kite/TextureDescriptor.hpp` |
| Editor | Engine/Audio | 2 | [Editor/src/EditorLayer.cpp:18](../../Editor/src/EditorLayer.cpp#L18) → `Kite/AudioEngine.hpp` |
| Editor | Engine/Core | 18 | [Tests/Fixtures/Assets/scripts/CarController.hpp:7](../../Tests/Fixtures/Assets/scripts/CarController.hpp#L7) → `Kite/Log.hpp` |
| Editor | Engine/Physics | 10 | [Tests/Fixtures/Assets/scripts/VehicleChaseCamera.hpp:9](../../Tests/Fixtures/Assets/scripts/VehicleChaseCamera.hpp#L9) → `Kite/PhysicsScene.hpp` |
| Editor | Engine/Platform | 14 | [Tests/Fixtures/Assets/scripts/CarController.hpp:5](../../Tests/Fixtures/Assets/scripts/CarController.hpp#L5) → `Kite/Input.hpp` |
| Editor | Engine/Project | 5 | [Editor/src/EditorLayer.cpp:15](../../Editor/src/EditorLayer.cpp#L15) → `Kite/Project.hpp` |
| Editor | Engine/RHI | 30 | [Editor/src/EditorLayer.cpp:30](../../Editor/src/EditorLayer.cpp#L30) → `Kite/RHI/RHIDevice.hpp` |
| Editor | Engine/Renderer | 21 | [Editor/src/EditorLayer.cpp:5](../../Editor/src/EditorLayer.cpp#L5) → `Kite/RenderCommand.hpp` |
| Editor | Engine/Scene | 61 | [Tests/Fixtures/Assets/scripts/CarController.hpp:2](../../Tests/Fixtures/Assets/scripts/CarController.hpp#L2) → `Kite/ScriptableEntity.hpp` |
| Editor | Engine/UI | 37 | [Editor/src/EditorLayer.cpp:35](../../Editor/src/EditorLayer.cpp#L35) → `Kite/UI/RectTransformGizmo.hpp` |
| Editor | Engine/VFX | 10 | [Tests/src/Test_Milestone9.cpp:20](../../Tests/src/Test_Milestone9.cpp#L20) → `Kite/ParticleEmitterSerializer.hpp` |
| Editor | Engine/Vehicle | 5 | [Tests/Fixtures/Assets/scripts/RacingHUD.hpp:8](../../Tests/Fixtures/Assets/scripts/RacingHUD.hpp#L8) → `Kite/Vehicle.hpp` |
| Editor | Plugins/Spline | 11 | [Editor/src/EditorLayer.cpp:19](../../Editor/src/EditorLayer.cpp#L19) → `KiteSpline/SplineComponent.hpp` |
| Editor | Plugins/Terrain | 15 | [Editor/src/EditorLayer.cpp:24](../../Editor/src/EditorLayer.cpp#L24) → `KiteTerrain/TerrainPlugin.hpp` |
| Engine/Animation | Engine/Core | 4 | [Engine/Animation/include/Kite/AnimationPose.hpp:2](../../Engine/Animation/include/Kite/AnimationPose.hpp#L2) → `Kite/Types.hpp` |
| Engine/Animation | Engine/Renderer | 3 | [Engine/Animation/include/Kite/Animator.hpp:6](../../Engine/Animation/include/Kite/Animator.hpp#L6) → `Kite/SkinningPipeline.hpp` |
| Engine/Asset | Engine/Core | 21 | [Engine/Asset/include/Kite/AssetCooker.hpp:2](../../Engine/Asset/include/Kite/AssetCooker.hpp#L2) → `Kite/Types.hpp` |
| Engine/Asset | Engine/Platform | 1 | [Engine/Asset/src/AssetManager.cpp:3](../../Engine/Asset/src/AssetManager.cpp#L3) → `Kite/Window.hpp` |
| Engine/Asset | Engine/RHI | 1 | [Engine/Asset/include/Kite/AssetManager.hpp:8](../../Engine/Asset/include/Kite/AssetManager.hpp#L8) → `Kite/RHI/RHIMaterial.hpp` |
| Engine/Asset | Engine/Renderer | 4 | [Engine/Asset/include/Kite/AssetManager.hpp:6](../../Engine/Asset/include/Kite/AssetManager.hpp#L6) → `Kite/Texture2D.hpp` |
| Engine/Audio | Engine/Core | 10 | [Engine/Audio/include/Kite/AudioClip.hpp:2](../../Engine/Audio/include/Kite/AudioClip.hpp#L2) → `Kite/Types.hpp` |
| Engine/Core | Engine/Physics | 1 | [Engine/Core/src/Application.cpp:6](../../Engine/Core/src/Application.cpp#L6) → `Kite/PhysicsEngine.hpp` |
| Engine/Core | Engine/Platform | 2 | [Engine/Core/include/Kite/Application.hpp:6](../../Engine/Core/include/Kite/Application.hpp#L6) → `Kite/Window.hpp` |
| Engine/Core | Engine/Renderer | 1 | [Engine/Core/src/Application.cpp:5](../../Engine/Core/src/Application.cpp#L5) → `Kite/RenderCommand.hpp` |
| Engine/Physics | Engine/Asset | 1 | [Engine/Physics/include/Kite/PhysicsMaterial.hpp:3](../../Engine/Physics/include/Kite/PhysicsMaterial.hpp#L3) → `Kite/AssetDSL.hpp` |
| Engine/Physics | Engine/Core | 18 | [Engine/Physics/include/Kite/CharacterController.hpp:2](../../Engine/Physics/include/Kite/CharacterController.hpp#L2) → `Kite/Types.hpp` |
| Engine/Physics | Engine/Platform | 1 | [Engine/Physics/src/PhysicsDebugRenderer.cpp:3](../../Engine/Physics/src/PhysicsDebugRenderer.cpp#L3) → `Kite/Window.hpp` |
| Engine/Physics | Engine/RHI | 7 | [Engine/Physics/include/Kite/RHIPhysicsDebugRenderer.hpp:4](../../Engine/Physics/include/Kite/RHIPhysicsDebugRenderer.hpp#L4) → `Kite/RHI/RHICommon.hpp` |
| Engine/Physics | Engine/Renderer | 4 | [Engine/Physics/include/Kite/PhysicsDebugRenderer.hpp:3](../../Engine/Physics/include/Kite/PhysicsDebugRenderer.hpp#L3) → `Kite/Shader.hpp` |
| Engine/Platform | Engine/Core | 5 | [Engine/Platform/include/Kite/Events.hpp:2](../../Engine/Platform/include/Kite/Events.hpp#L2) → `Kite/Types.hpp` |
| Engine/Project | Engine/Core | 5 | [Engine/Project/include/Kite/Project.hpp:2](../../Engine/Project/include/Kite/Project.hpp#L2) → `Kite/Types.hpp` |
| Engine/RHI | Engine/Core | 19 | [Engine/RHI/include/Kite/RHI/RHICommon.hpp:2](../../Engine/RHI/include/Kite/RHI/RHICommon.hpp#L2) → `Kite/Types.hpp` |
| Engine/RHI | Engine/Platform | 2 | [Engine/RHI/include/Kite/RHI/RHISurface.hpp:3](../../Engine/RHI/include/Kite/RHI/RHISurface.hpp#L3) → `Kite/Window.hpp` |
| Engine/Renderer | Engine/Core | 30 | [Engine/Renderer/include/Kite/Buffer.hpp:2](../../Engine/Renderer/include/Kite/Buffer.hpp#L2) → `Kite/Types.hpp` |
| Engine/Renderer | Engine/Platform | 6 | [Engine/Renderer/src/Cubemap.cpp:6](../../Engine/Renderer/src/Cubemap.cpp#L6) → `Kite/Window.hpp` |
| Engine/Scene | Engine/Animation | 8 | [Engine/Scene/include/Kite/Components.hpp:12](../../Engine/Scene/include/Kite/Components.hpp#L12) → `Kite/SkeletalMesh.hpp` |
| Engine/Scene | Engine/Asset | 5 | [Engine/Scene/src/AssemblySerializer.cpp:4](../../Engine/Scene/src/AssemblySerializer.cpp#L4) → `Kite/AssetSerializer.hpp` |
| Engine/Scene | Engine/Audio | 2 | [Engine/Scene/include/Kite/Components.hpp:9](../../Engine/Scene/include/Kite/Components.hpp#L9) → `Kite/AudioSource.hpp` |
| Engine/Scene | Engine/Core | 39 | [Engine/Scene/include/Kite/AssemblySerializer.hpp:2](../../Engine/Scene/include/Kite/AssemblySerializer.hpp#L2) → `Kite/Types.hpp` |
| Engine/Scene | Engine/Physics | 10 | [Engine/Scene/include/Kite/AssemblySerializer.hpp:5](../../Engine/Scene/include/Kite/AssemblySerializer.hpp#L5) → `Kite/PhysicsScene.hpp` |
| Engine/Scene | Engine/Platform | 2 | [Engine/Scene/src/SceneRenderer.cpp:5](../../Engine/Scene/src/SceneRenderer.cpp#L5) → `Kite/Window.hpp` |
| Engine/Scene | Engine/RHI | 22 | [Engine/Scene/include/Kite/Components.hpp:30](../../Engine/Scene/include/Kite/Components.hpp#L30) → `Kite/RHI/RHIMaterial.hpp` |
| Engine/Scene | Engine/Renderer | 18 | [Engine/Scene/include/Kite/Components.hpp:4](../../Engine/Scene/include/Kite/Components.hpp#L4) → `Kite/VertexArray.hpp` |
| Engine/Scene | Engine/UI | 3 | [Engine/Scene/include/Kite/Components.hpp:20](../../Engine/Scene/include/Kite/Components.hpp#L20) → `Kite/UI/UIDocument.hpp` |
| Engine/Scene | Engine/VFX | 9 | [Engine/Scene/include/Kite/CharacterVFX.hpp:5](../../Engine/Scene/include/Kite/CharacterVFX.hpp#L5) → `Kite/ParticleSystem.hpp` |
| Engine/Scene | Engine/Vehicle | 5 | [Engine/Scene/include/Kite/Components.hpp:11](../../Engine/Scene/include/Kite/Components.hpp#L11) → `Kite/VehicleAudio.hpp` |
| Engine/UI | Engine/Asset | 18 | [Engine/UI/include/Kite/AssetPreviewPanel.hpp:3](../../Engine/UI/include/Kite/AssetPreviewPanel.hpp#L3) → `Kite/AssetSerializer.hpp` |
| Engine/UI | Engine/Audio | 9 | [Engine/UI/src/AssetInspector.cpp:11](../../Engine/UI/src/AssetInspector.cpp#L11) → `Kite/AudioEngine.hpp` |
| Engine/UI | Engine/Core | 41 | [Engine/UI/include/Kite/AssemblyEditorPanel.hpp:2](../../Engine/UI/include/Kite/AssemblyEditorPanel.hpp#L2) → `Kite/Types.hpp` |
| Engine/UI | Engine/Physics | 7 | [Engine/UI/include/Kite/AssemblyEditorPanel.hpp:7](../../Engine/UI/include/Kite/AssemblyEditorPanel.hpp#L7) → `Kite/PhysicsScene.hpp` |
| Engine/UI | Engine/Platform | 10 | [Engine/UI/include/Kite/ImGuiLayer.hpp:4](../../Engine/UI/include/Kite/ImGuiLayer.hpp#L4) → `Kite/Window.hpp` |
| Engine/UI | Engine/RHI | 10 | [Engine/UI/include/Kite/HLSLStudioPanel.hpp:3](../../Engine/UI/include/Kite/HLSLStudioPanel.hpp#L3) → `Kite/RHI/RHIShader.hpp` |
| Engine/UI | Engine/Renderer | 23 | [Engine/UI/include/Kite/AssemblyEditorPanel.hpp:4](../../Engine/UI/include/Kite/AssemblyEditorPanel.hpp#L4) → `Kite/Framebuffer.hpp` |
| Engine/UI | Engine/Scene | 33 | [Engine/UI/include/Kite/AssemblyEditorPanel.hpp:3](../../Engine/UI/include/Kite/AssemblyEditorPanel.hpp#L3) → `Kite/AssemblySerializer.hpp` |
| Engine/UI | Engine/VFX | 8 | [Engine/UI/include/Kite/CurveEditorWidget.hpp:3](../../Engine/UI/include/Kite/CurveEditorWidget.hpp#L3) → `Kite/VFXCommon.hpp` |
| Engine/UI | Engine/Vehicle | 5 | [Engine/UI/src/EntityInspector.cpp:6](../../Engine/UI/src/EntityInspector.cpp#L6) → `Kite/Vehicle.hpp` |
| Engine/VFX | Engine/Asset | 1 | [Engine/VFX/src/ParticleEmitterSerializer.cpp:2](../../Engine/VFX/src/ParticleEmitterSerializer.cpp#L2) → `Kite/AssetDSL.hpp` |
| Engine/VFX | Engine/Core | 6 | [Engine/VFX/include/Kite/ParticleRenderer.hpp:3](../../Engine/VFX/include/Kite/ParticleRenderer.hpp#L3) → `Kite/Types.hpp` |
| Engine/VFX | Engine/Platform | 1 | [Engine/VFX/src/ParticleRenderer.cpp:3](../../Engine/VFX/src/ParticleRenderer.cpp#L3) → `Kite/Window.hpp` |
| Engine/VFX | Engine/RHI | 12 | [Engine/VFX/include/Kite/RHIParticleRenderer.hpp:10](../../Engine/VFX/include/Kite/RHIParticleRenderer.hpp#L10) → `Kite/RHI/RHICommon.hpp` |
| Engine/VFX | Engine/Renderer | 7 | [Engine/VFX/include/Kite/ParticleRenderer.hpp:4](../../Engine/VFX/include/Kite/ParticleRenderer.hpp#L4) → `Kite/Shader.hpp` |
| Engine/Vehicle | Engine/Audio | 2 | `Engine/Vehicle/include/Kite/VehicleAudio.hpp:5` (historical path; unavailable in this checkout) → `Kite/AudioSource.hpp` |
| Engine/Vehicle | Engine/Core | 9 | `Engine/Vehicle/include/Kite/Vehicle.hpp:2` (historical path; unavailable in this checkout) → `Kite/Types.hpp` |
| Engine/Vehicle | Engine/Physics | 2 | `Engine/Vehicle/include/Kite/Vehicle.hpp:5` (historical path; unavailable in this checkout) → `Kite/PhysicsScene.hpp` |
| Engine/Vehicle | Engine/VFX | 2 | `Engine/Vehicle/include/Kite/VehicleVFX.hpp:6` (historical path; unavailable in this checkout) → `Kite/ParticleSystem.hpp` |
| Plugins/Spline | Engine/Core | 7 | [Plugins/Spline/include/KiteSpline/Curve3D.hpp:2](../../Plugins/Spline/include/KiteSpline/Curve3D.hpp#L2) → `Kite/Types.hpp` |
| Plugins/Spline | Engine/Physics | 4 | [Plugins/Spline/include/KiteSpline/SplineComponent.hpp:5](../../Plugins/Spline/include/KiteSpline/SplineComponent.hpp#L5) → `Kite/PhysicsScene.hpp` |
| Plugins/Spline | Engine/Renderer | 3 | [Plugins/Spline/include/KiteSpline/SplineComponent.hpp:4](../../Plugins/Spline/include/KiteSpline/SplineComponent.hpp#L4) → `Kite/VertexArray.hpp` |
| Plugins/Spline | Engine/Scene | 3 | [Plugins/Spline/include/KiteSpline/SplineEditor.hpp:3](../../Plugins/Spline/include/KiteSpline/SplineEditor.hpp#L3) → `Kite/Entity.hpp` |
| Plugins/Terrain | Engine/Core | 13 | [Plugins/Terrain/include/KiteTerrain/TerrainChunk.hpp:3](../../Plugins/Terrain/include/KiteTerrain/TerrainChunk.hpp#L3) → `Kite/Types.hpp` |
| Plugins/Terrain | Engine/Physics | 4 | [Plugins/Terrain/include/KiteTerrain/TerrainCollider.hpp:4](../../Plugins/Terrain/include/KiteTerrain/TerrainCollider.hpp#L4) → `Kite/PhysicsScene.hpp` |
| Plugins/Terrain | Engine/Renderer | 4 | [Plugins/Terrain/include/KiteTerrain/TerrainChunk.hpp:4](../../Plugins/Terrain/include/KiteTerrain/TerrainChunk.hpp#L4) → `Kite/VertexArray.hpp` |
| Plugins/Terrain | Engine/Scene | 4 | [Plugins/Terrain/include/KiteTerrain/TerrainEditor.hpp:4](../../Plugins/Terrain/include/KiteTerrain/TerrainEditor.hpp#L4) → `Kite/Entity.hpp` |
| Plugins/Terrain | Plugins/Spline | 5 | [Plugins/Terrain/include/KiteTerrain/TerrainSplineCarver.hpp:4](../../Plugins/Terrain/include/KiteTerrain/TerrainSplineCarver.hpp#L4) → `KiteSpline/SplineComponent.hpp` |
| Runtime | Engine/Asset | 1 | [Runtime/src/RuntimeLayer.cpp:6](../../Runtime/src/RuntimeLayer.cpp#L6) → `Kite/AssetSerializer.hpp` |
| Runtime | Engine/Audio | 1 | [Runtime/src/RuntimeLayer.cpp:9](../../Runtime/src/RuntimeLayer.cpp#L9) → `Kite/AudioEngine.hpp` |
| Runtime | Engine/Core | 7 | [Runtime/src/Main.cpp:1](../../Runtime/src/Main.cpp#L1) → `Kite/Application.hpp` |
| Runtime | Engine/Physics | 1 | [Runtime/src/RuntimeLayer.hpp:7](../../Runtime/src/RuntimeLayer.hpp#L7) → `Kite/PhysicsScene.hpp` |
| Runtime | Engine/Platform | 2 | [Runtime/src/RuntimeLayer.hpp:13](../../Runtime/src/RuntimeLayer.hpp#L13) → `Kite/Input.hpp` |
| Runtime | Engine/Project | 1 | [Runtime/src/RuntimeLayer.hpp:9](../../Runtime/src/RuntimeLayer.hpp#L9) → `Kite/Project.hpp` |
| Runtime | Engine/Renderer | 3 | [Runtime/src/RuntimeLayer.cpp:5](../../Runtime/src/RuntimeLayer.cpp#L5) → `Kite/PrimitiveMesh.hpp` |
| Runtime | Engine/Scene | 6 | [Runtime/src/RuntimeLayer.cpp:4](../../Runtime/src/RuntimeLayer.cpp#L4) → `Kite/SceneSerializer.hpp` |
| Runtime | Engine/UI | 2 | [Runtime/src/RuntimeLayer.hpp:15](../../Runtime/src/RuntimeLayer.hpp#L15) → `Kite/UI/Canvas2D.hpp` |
| Runtime | Engine/Vehicle | 1 | [Runtime/src/RuntimeLayer.hpp:5](../../Runtime/src/RuntimeLayer.hpp#L5) → `Kite/Vehicle.hpp` |
| Runtime | Plugins/Spline | 3 | [Runtime/src/RuntimeLayer.cpp:10](../../Runtime/src/RuntimeLayer.cpp#L10) → `KiteSpline/SplineComponent.hpp` |
| Runtime | Plugins/Terrain | 4 | [Runtime/src/RuntimeLayer.cpp:13](../../Runtime/src/RuntimeLayer.cpp#L13) → `KiteTerrain/TerrainComponent.hpp` |
| Samples | Engine/Core | 3 | `Samples/TestProject/assets/scripts/CarController.hpp:7` (historical path; unavailable in this checkout) → `Kite/Log.hpp` |
| Samples | Engine/Physics | 1 | `Samples/TestProject/assets/scripts/VehicleChaseCamera.hpp:9` (historical path; unavailable in this checkout) → `Kite/PhysicsScene.hpp` |
| Samples | Engine/Platform | 6 | `Samples/TestProject/assets/scripts/CarController.hpp:5` (historical path; unavailable in this checkout) → `Kite/Input.hpp` |
| Samples | Engine/Scene | 11 | `Samples/TestProject/assets/scripts/CarController.hpp:2` (historical path; unavailable in this checkout) → `Kite/ScriptableEntity.hpp` |
| Samples | Engine/Vehicle | 2 | `Samples/TestProject/assets/scripts/RacingHUD.hpp:8` (historical path; unavailable in this checkout) → `Kite/Vehicle.hpp` |

## 5. Architectural interpretation

- Core uses Platform/Renderer/Physics through Application and explicit include paths. These reverse source dependencies are absent from its target link list.
- Renderer OpenGL and RHI are parallel targets; Renderer does not declare a link to RHI.
- Scene → UI2D and UI → Scene do not form a target cycle because UI2D and UI differ.
- Runtime → Spline/Terrain → UI is a transitive tooling dependency; its binary impact requires linker-map inspection.
- Editor → Runtime → Scripts is build ordering. Runtime also stages its executable into the Editor output folder.

Survey totals: **114 direct Kite target edges** and **92 cross-module include pairs**.
