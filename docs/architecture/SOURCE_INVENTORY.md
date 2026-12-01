# Source Inventory

> **Dated source snapshot:** this survey predates the 2026-11-04 Vehicle
> retirement and later sample cleanup. It is retained for architectural context,
> not current API/feature support. Follow the [optimization roadmap](../ROADMAP.md)
> for execution; unavailable source paths below are historical references.

Reviewed: 2026-11-01. This inventory scans first-party C++ source, shaders and text assets/configuration. Vendored internals, media, binary terrain/mesh payloads, generated build output, caches and documentation prose are excluded from this source table. Existing domain guides were reviewed separately.

Path maintenance (2026-11-03): test sources and sample assets below now point to
`Tests/src` and `Tests/Fixtures`. The following counts remain the original survey
snapshot, not a fresh line-count measurement.

**420 text files; 113,222 lines.** Every listed file was read by tooling; manual architectural analysis focuses on build/APIs/ownership/integration paths.

| Source | Lines | Extracted class/struct names |
|---|---:|---|
| [Tests/Fixtures/LegacyAssets/scenes/CharacterSandbox.kitescene](../../Tests/Fixtures/LegacyAssets/scenes/CharacterSandbox.kitescene) | 423 | — |
| [Tests/Fixtures/LegacyAssets/scenes/OffRoadTrack.kitescene](../../Tests/Fixtures/LegacyAssets/scenes/OffRoadTrack.kitescene) | 448 | — |
| [Tests/Fixtures/LegacyAssets/ui/PauseMenu.kiteasset](../../Tests/Fixtures/LegacyAssets/ui/PauseMenu.kiteasset) | 89 | — |
| [Tests/Fixtures/LegacyAssets/ui/RacingHUD.kiteasset](../../Tests/Fixtures/LegacyAssets/ui/RacingHUD.kiteasset) | 215 | — |
| `Tests/Fixtures/Assets/audio/Collision_Impact.wav.meta` (historical path; unavailable in this checkout) | 4 | — |
| `Tests/Fixtures/Assets/audio/Engine_Coast.wav.meta` (historical path; unavailable in this checkout) | 4 | — |
| `Tests/Fixtures/Assets/audio/Engine_Power.wav.meta` (historical path; unavailable in this checkout) | 4 | — |
| `Tests/Fixtures/Assets/audio/Suspension_Thud.wav.meta` (historical path; unavailable in this checkout) | 4 | — |
| `Tests/Fixtures/Assets/audio/Tire_Squeal.wav.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/materials/BlackRubber.kiteasset](../../Tests/Fixtures/Assets/materials/BlackRubber.kiteasset) | 19 | — |
| `Tests/Fixtures/Assets/materials/BlackRubber.kiteasset.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/materials/GoldMetallic.kiteasset](../../Tests/Fixtures/Assets/materials/GoldMetallic.kiteasset) | 28 | — |
| `Tests/Fixtures/Assets/materials/GoldMetallic.kiteasset.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/materials/SilverCarPaint.kiteasset](../../Tests/Fixtures/Assets/materials/SilverCarPaint.kiteasset) | 19 | — |
| `Tests/Fixtures/Assets/materials/SilverCarPaint.kiteasset.meta` (historical path; unavailable in this checkout) | 4 | — |
| `Tests/Fixtures/Assets/models/.cache/SportsCar_Chassis.kitebin.meta` (historical path; unavailable in this checkout) | 4 | — |
| `Tests/Fixtures/Assets/models/.cache/SportsCar_Wheel.kitebin.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/models/sedan-sports.mtl](../../Tests/Fixtures/Assets/models/sedan-sports.mtl) | 6 | — |
| `Tests/Fixtures/Assets/models/sedan-sports.mtl.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/models/SportsCar_Chassis.kiteasset](../../Tests/Fixtures/Assets/models/SportsCar_Chassis.kiteasset) | 1165 | — |
| `Tests/Fixtures/Assets/models/SportsCar_Chassis.kiteasset.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/models/SportsCar_Chassis.kitemesh](../../Tests/Fixtures/Assets/models/SportsCar_Chassis.kitemesh) | 1172 | — |
| `Tests/Fixtures/Assets/models/SportsCar_Chassis.kitemesh.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/models/SportsCar_Wheel.kiteasset](../../Tests/Fixtures/Assets/models/SportsCar_Wheel.kiteasset) | 880 | — |
| `Tests/Fixtures/Assets/models/SportsCar_Wheel.kiteasset.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/models/SportsCar_Wheel.kitemesh](../../Tests/Fixtures/Assets/models/SportsCar_Wheel.kitemesh) | 887 | — |
| `Tests/Fixtures/Assets/models/SportsCar_Wheel.kitemesh.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/models/wheel-racing.mtl](../../Tests/Fixtures/Assets/models/wheel-racing.mtl) | 6 | — |
| `Tests/Fixtures/Assets/models/wheel-racing.mtl.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/prefabs/SportsCar_Assembly.kite](../../Tests/Fixtures/Assets/prefabs/SportsCar_Assembly.kite) | 383 | — |
| `Tests/Fixtures/Assets/prefabs/SportsCar_Assembly.kite.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/scenes/CarTest.kitescene](../../Tests/Fixtures/Assets/scenes/CarTest.kitescene) | 655 | — |
| `Tests/Fixtures/Assets/scenes/CarTest.kitescene.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/scenes/CharacterSandbox.kitescene](../../Tests/Fixtures/Assets/scenes/CharacterSandbox.kitescene) | 423 | — |
| `Tests/Fixtures/Assets/scenes/CharacterSandbox.kitescene.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/scenes/OffRoadTrack.kitescene](../../Tests/Fixtures/Assets/scenes/OffRoadTrack.kitescene) | 448 | — |
| `Tests/Fixtures/Assets/scenes/OffRoadTrack.kitescene.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/scenes/VehicleSandbox.kitescene](../../Tests/Fixtures/Assets/scenes/VehicleSandbox.kitescene) | 807 | — |
| `Tests/Fixtures/Assets/scenes/VehicleSandbox.kitescene.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/scripts/CarController.hpp](../../Tests/Fixtures/Assets/scripts/CarController.hpp) | 196 | CarController |
| `Tests/Fixtures/Assets/scripts/CarController.hpp.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/scripts/RacingHUD.hpp](../../Tests/Fixtures/Assets/scripts/RacingHUD.hpp) | 514 | RacingHUD |
| `Tests/Fixtures/Assets/scripts/RacingHUD.hpp.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/scripts/RotatorScript.hpp](../../Tests/Fixtures/Assets/scripts/RotatorScript.hpp) | 37 | RotatorScript |
| `Tests/Fixtures/Assets/scripts/RotatorScript.hpp.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/scripts/ThirdPersonCamera.hpp](../../Tests/Fixtures/Assets/scripts/ThirdPersonCamera.hpp) | 180 | ThirdPersonCamera |
| `Tests/Fixtures/Assets/scripts/ThirdPersonCamera.hpp.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/scripts/ThirdPersonController.hpp](../../Tests/Fixtures/Assets/scripts/ThirdPersonController.hpp) | 209 | ThirdPersonController |
| `Tests/Fixtures/Assets/scripts/ThirdPersonController.hpp.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/scripts/VehicleChaseCamera.hpp](../../Tests/Fixtures/Assets/scripts/VehicleChaseCamera.hpp) | 655 | VehicleChaseCamera |
| `Tests/Fixtures/Assets/scripts/VehicleChaseCamera.hpp.meta` (historical path; unavailable in this checkout) | 4 | — |
| `Tests/Fixtures/Assets/terrain/OffRoadTerrain.kiteterrain.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/ui/PauseMenu.kiteasset](../../Tests/Fixtures/Assets/ui/PauseMenu.kiteasset) | 89 | — |
| `Tests/Fixtures/Assets/ui/PauseMenu.kiteasset.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Tests/Fixtures/Assets/ui/RacingHUD.kiteasset](../../Tests/Fixtures/Assets/ui/RacingHUD.kiteasset) | 215 | — |
| `Tests/Fixtures/Assets/ui/RacingHUD.kiteasset.meta` (historical path; unavailable in this checkout) | 4 | — |
| [Editor/CMakeLists.txt](../../Editor/CMakeLists.txt) | 153 | — |
| [Editor/src/EditorLayer.cpp](../../Editor/src/EditorLayer.cpp) | 4029 | — |
| [Editor/src/EditorLayer.hpp](../../Editor/src/EditorLayer.hpp) | 249 | EditorLayer, InitialBodyState, ModelImportModalData |
| [Editor/src/Main.cpp](../../Editor/src/Main.cpp) | 250 | — |
| [Editor/src/Scripts/ScriptsModule.cpp](../../Editor/src/Scripts/ScriptsModule.cpp) | 58 | — |
| [Tests/src/Test.cpp](../../Tests/src/Test.cpp) | 446 | — |
| [Tests/src/Test_Milestone1.cpp](../../Tests/src/Test_Milestone1.cpp) | 247 | — |
| [Tests/src/Test_Milestone10.cpp](../../Tests/src/Test_Milestone10.cpp) | 907 | MockTransparentItem |
| [Tests/src/Test_Milestone2.cpp](../../Tests/src/Test_Milestone2.cpp) | 433 | — |
| [Tests/src/Test_Milestone3.cpp](../../Tests/src/Test_Milestone3.cpp) | 878 | TestComponentItem, ReflectionDemoScript |
| [Tests/src/Test_Milestone4.cpp](../../Tests/src/Test_Milestone4.cpp) | 1055 | — |
| [Tests/src/Test_Milestone5.cpp](../../Tests/src/Test_Milestone5.cpp) | 1015 | WheelDef |
| [Tests/src/Test_Milestone6.cpp](../../Tests/src/Test_Milestone6.cpp) | 1918 | — |
| [Tests/src/Test_Milestone7.cpp](../../Tests/src/Test_Milestone7.cpp) | 1972 | WheelDef |
| [Tests/src/Test_Milestone8_Part1.cpp](../../Tests/src/Test_Milestone8_Part1.cpp) | 1507 | — |
| [Tests/src/Test_Milestone8_Part2.cpp](../../Tests/src/Test_Milestone8_Part2.cpp) | 3828 | Resolution, VSInput, VSOutput, PSInput, PushConstants, VSOut, VSInput, VSOutput, VSOutput, VSInput, VSOutput, Particle, VSOut, TestData, Vertex3D, CameraUniforms, ObjectUniforms, Vertex2D, RenderMeshTag, VSOut |
| [Tests/src/Test_Milestone8_Part3.cpp](../../Tests/src/Test_Milestone8_Part3.cpp) | 4765 | ResizingStep |
| [Tests/src/Test_Milestone8_Part4.cpp](../../Tests/src/Test_Milestone8_Part4.cpp) | 2865 | — |
| [Tests/src/Test_Milestone9.cpp](../../Tests/src/Test_Milestone9.cpp) | 1301 | — |
| [Tests/src/TestCommon.hpp](../../Tests/src/TestCommon.hpp) | 349 | ScopedGLContext, CarPlayerScript |
| [Engine/Animation/CMakeLists.txt](../../Engine/Animation/CMakeLists.txt) | 25 | — |
| [Engine/Animation/include/Kite/AnimationClip.hpp](../../Engine/Animation/include/Kite/AnimationClip.hpp) | 78 | Keyframe, AnimationChannel, AnimationClip |
| [Engine/Animation/include/Kite/AnimationPose.hpp](../../Engine/Animation/include/Kite/AnimationPose.hpp) | 49 | BoneTransform, AnimationPose |
| [Engine/Animation/include/Kite/AnimationStateMachine.hpp](../../Engine/Animation/include/Kite/AnimationStateMachine.hpp) | 103 | AnimationState, AnimationTransition, AnimationStateMachine |
| [Engine/Animation/include/Kite/Animator.hpp](../../Engine/Animation/include/Kite/Animator.hpp) | 48 | Animator |
| [Engine/Animation/include/Kite/BlendSpace1D.hpp](../../Engine/Animation/include/Kite/BlendSpace1D.hpp) | 40 | BlendSpacePoint1D, BlendSpace1D |
| [Engine/Animation/include/Kite/Bone.hpp](../../Engine/Animation/include/Kite/Bone.hpp) | 19 | Bone |
| [Engine/Animation/include/Kite/SkeletalMesh.hpp](../../Engine/Animation/include/Kite/SkeletalMesh.hpp) | 49 | SkeletalVertex, SkeletalMeshData, SkeletalMesh |
| [Engine/Animation/include/Kite/SkeletalMeshImporter.hpp](../../Engine/Animation/include/Kite/SkeletalMeshImporter.hpp) | 40 | SkeletalMeshImporter |
| [Engine/Animation/include/Kite/Skeleton.hpp](../../Engine/Animation/include/Kite/Skeleton.hpp) | 47 | Skeleton |
| [Engine/Animation/src/AnimationClip.cpp](../../Engine/Animation/src/AnimationClip.cpp) | 187 | — |
| [Engine/Animation/src/AnimationPose.cpp](../../Engine/Animation/src/AnimationPose.cpp) | 122 | — |
| [Engine/Animation/src/AnimationStateMachine.cpp](../../Engine/Animation/src/AnimationStateMachine.cpp) | 173 | — |
| [Engine/Animation/src/Animator.cpp](../../Engine/Animation/src/Animator.cpp) | 77 | — |
| [Engine/Animation/src/BlendSpace1D.cpp](../../Engine/Animation/src/BlendSpace1D.cpp) | 102 | — |
| [Engine/Animation/src/SkeletalMesh.cpp](../../Engine/Animation/src/SkeletalMesh.cpp) | 79 | — |
| [Engine/Animation/src/SkeletalMeshImporter.cpp](../../Engine/Animation/src/SkeletalMeshImporter.cpp) | 904 | Face |
| [Engine/Animation/src/Skeleton.cpp](../../Engine/Animation/src/Skeleton.cpp) | 74 | — |
| [Engine/Asset/CMakeLists.txt](../../Engine/Asset/CMakeLists.txt) | 24 | — |
| [Engine/Asset/include/Kite/AssetCooker.hpp](../../Engine/Asset/include/Kite/AssetCooker.hpp) | 38 | CookSettings, CookResult, AssetCooker |
| [Engine/Asset/include/Kite/AssetDSL.hpp](../../Engine/Asset/include/Kite/AssetDSL.hpp) | 110 | AssetProperty, AssetBlock, AssetDocument, AssetDSL |
| [Engine/Asset/include/Kite/AssetManager.hpp](../../Engine/Asset/include/Kite/AssetManager.hpp) | 88 | AssetManager |
| [Engine/Asset/include/Kite/AssetMetadata.hpp](../../Engine/Asset/include/Kite/AssetMetadata.hpp) | 23 | AssetMetadata |
| [Engine/Asset/include/Kite/AssetMetadataSerializer.hpp](../../Engine/Asset/include/Kite/AssetMetadataSerializer.hpp) | 17 | AssetMetadataSerializer |
| [Engine/Asset/include/Kite/AssetSerializer.hpp](../../Engine/Asset/include/Kite/AssetSerializer.hpp) | 160 | KiteMeshSource, KiteLoadedMesh, KiteSubmeshSource, KitePackagePart, KiteLoadedPackage, AssetSerializer, AssetCompileResult |
| [Engine/Asset/include/Kite/AssetTypes.hpp](../../Engine/Asset/include/Kite/AssetTypes.hpp) | 92 | — |
| [Engine/Asset/include/Kite/TerrainAsset.hpp](../../Engine/Asset/include/Kite/TerrainAsset.hpp) | 25 | TerrainAsset |
| [Engine/Asset/include/Kite/TextureDescriptor.hpp](../../Engine/Asset/include/Kite/TextureDescriptor.hpp) | 41 | TextureDescriptor |
| [Engine/Asset/src/AssetCooker.cpp](../../Engine/Asset/src/AssetCooker.cpp) | 325 | — |
| [Engine/Asset/src/AssetDSL.cpp](../../Engine/Asset/src/AssetDSL.cpp) | 784 | — |
| [Engine/Asset/src/AssetManager.cpp](../../Engine/Asset/src/AssetManager.cpp) | 497 | — |
| [Engine/Asset/src/AssetMetadataSerializer.cpp](../../Engine/Asset/src/AssetMetadataSerializer.cpp) | 94 | — |
| [Engine/Asset/src/AssetSerializer.cpp](../../Engine/Asset/src/AssetSerializer.cpp) | 1664 | HeaderProps, ObjGroupData, RawPart, RawPart |
| [Engine/Asset/src/TerrainAsset.cpp](../../Engine/Asset/src/TerrainAsset.cpp) | 79 | — |
| [Engine/Asset/src/TextureDescriptor.cpp](../../Engine/Asset/src/TextureDescriptor.cpp) | 152 | — |
| [Engine/Audio/CMakeLists.txt](../../Engine/Audio/CMakeLists.txt) | 18 | — |
| [Engine/Audio/include/Kite/AudioClip.hpp](../../Engine/Audio/include/Kite/AudioClip.hpp) | 42 | AudioClip |
| [Engine/Audio/include/Kite/AudioEngine.hpp](../../Engine/Audio/include/Kite/AudioEngine.hpp) | 51 | AudioEngineSpecification, AudioEngine |
| [Engine/Audio/include/Kite/AudioListener.hpp](../../Engine/Audio/include/Kite/AudioListener.hpp) | 29 | AudioListener |
| [Engine/Audio/include/Kite/AudioSource.hpp](../../Engine/Audio/include/Kite/AudioSource.hpp) | 128 | AudioSource |
| [Engine/Audio/src/AudioClip.cpp](../../Engine/Audio/src/AudioClip.cpp) | 91 | — |
| [Engine/Audio/src/AudioEngine.cpp](../../Engine/Audio/src/AudioEngine.cpp) | 147 | — |
| [Engine/Audio/src/AudioListener.cpp](../../Engine/Audio/src/AudioListener.cpp) | 66 | — |
| [Engine/Audio/src/AudioSource.cpp](../../Engine/Audio/src/AudioSource.cpp) | 307 | — |
| [Engine/Audio/src/miniaudio_impl.cpp](../../Engine/Audio/src/miniaudio_impl.cpp) | 6 | — |
| [Engine/Core/CMakeLists.txt](../../Engine/Core/CMakeLists.txt) | 26 | — |
| [Engine/Core/include/Kite/Application.hpp](../../Engine/Core/include/Kite/Application.hpp) | 57 | ApplicationSpecification, Application |
| [Engine/Core/include/Kite/ApplicationUI.hpp](../../Engine/Core/include/Kite/ApplicationUI.hpp) | 16 | ApplicationUIContext |
| [Engine/Core/include/Kite/FileSystem.hpp](../../Engine/Core/include/Kite/FileSystem.hpp) | 39 | FileSystem |
| [Engine/Core/include/Kite/JobSystem.hpp](../../Engine/Core/include/Kite/JobSystem.hpp) | 147 | JobHandle, JobSystem, LambdaTaskSet, LambdaRangeTaskSet |
| [Engine/Core/include/Kite/Layer.hpp](../../Engine/Core/include/Kite/Layer.hpp) | 27 | Layer |
| [Engine/Core/include/Kite/LayerStack.hpp](../../Engine/Core/include/Kite/LayerStack.hpp) | 32 | LayerStack |
| [Engine/Core/include/Kite/Log.hpp](../../Engine/Core/include/Kite/Log.hpp) | 50 | Log |
| [Engine/Core/include/Kite/Package.hpp](../../Engine/Core/include/Kite/Package.hpp) | 99 | PackageHeader, PackageEntry, Package, PackageWriter, PendingEntry |
| [Engine/Core/include/Kite/Timestep.hpp](../../Engine/Core/include/Kite/Timestep.hpp) | 19 | Timestep |
| [Engine/Core/include/Kite/Types.hpp](../../Engine/Core/include/Kite/Types.hpp) | 65 | — |
| [Engine/Core/include/Kite/UUID.hpp](../../Engine/Core/include/Kite/UUID.hpp) | 29 | UUID |
| [Engine/Core/src/Application.cpp](../../Engine/Core/src/Application.cpp) | 141 | — |
| [Engine/Core/src/FileSystem.cpp](../../Engine/Core/src/FileSystem.cpp) | 239 | — |
| [Engine/Core/src/JobSystem.cpp](../../Engine/Core/src/JobSystem.cpp) | 204 | JobSystemData, AsyncLambdaTask |
| [Engine/Core/src/LayerStack.cpp](../../Engine/Core/src/LayerStack.cpp) | 30 | — |
| [Engine/Core/src/Log.cpp](../../Engine/Core/src/Log.cpp) | 48 | — |
| [Engine/Core/src/Package.cpp](../../Engine/Core/src/Package.cpp) | 415 | — |
| [Engine/Core/src/UUID.cpp](../../Engine/Core/src/UUID.cpp) | 18 | — |
| [Engine/Physics/CMakeLists.txt](../../Engine/Physics/CMakeLists.txt) | 22 | — |
| [Engine/Physics/include/Kite/CharacterController.hpp](../../Engine/Physics/include/Kite/CharacterController.hpp) | 116 | CharacterControllerSettings, CharacterController, CharacterContactListenerImpl |
| [Engine/Physics/include/Kite/JobSystemEnkiTS.hpp](../../Engine/Physics/include/Kite/JobSystemEnkiTS.hpp) | 65 | JobSystemEnkiTS, EnkiJob, EnkiTask |
| [Engine/PhysicsDebug/include/Kite/PhysicsDebugRenderer.hpp](../../Engine/PhysicsDebug/include/Kite/PhysicsDebugRenderer.hpp) | 52 | DebugLineVertex, PhysicsDebugRenderer |
| [Engine/Physics/include/Kite/PhysicsEngine.hpp](../../Engine/Physics/include/Kite/PhysicsEngine.hpp) | 17 | PhysicsEngine |
| [Engine/Physics/include/Kite/PhysicsLayers.hpp](../../Engine/Physics/include/Kite/PhysicsLayers.hpp) | 84 | ObjectLayerPairFilterImpl, BPLayerInterfaceImpl, ObjectVsBroadPhaseLayerFilterImpl |
| [Engine/Physics/include/Kite/PhysicsMaterial.hpp](../../Engine/Physics/include/Kite/PhysicsMaterial.hpp) | 90 | PhysicsMaterial |
| [Engine/Physics/include/Kite/PhysicsMath.hpp](../../Engine/Physics/include/Kite/PhysicsMath.hpp) | 48 | — |
| [Engine/Physics/include/Kite/PhysicsScene.hpp](../../Engine/Physics/include/Kite/PhysicsScene.hpp) | 196 | PhysicsSettings, RayCastHit, BoxBodyProps, SphereBodyProps, CylinderBodyProps, ConeBodyProps, PlaneBodyProps, PhysicsDrawSettings, PhysicsScene |
| [Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp](../../Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp) | 146 | RHIDebugLineVertex, RHIPhysicsDebugConstants, JoltInitHelper, RHIPhysicsDebugRenderer |
| [Engine/Physics/src/CharacterController.cpp](../../Engine/Physics/src/CharacterController.cpp) | 221 | — |
| [Engine/Physics/src/JobSystemEnkiTS.cpp](../../Engine/Physics/src/JobSystemEnkiTS.cpp) | 129 | — |
| [Engine/PhysicsDebug/src/PhysicsDebugRenderer.cpp](../../Engine/PhysicsDebug/src/PhysicsDebugRenderer.cpp) | 137 | — |
| [Engine/Physics/src/PhysicsEngine.cpp](../../Engine/Physics/src/PhysicsEngine.cpp) | 73 | — |
| [Engine/Physics/src/PhysicsScene.cpp](../../Engine/Physics/src/PhysicsScene.cpp) | 447 | — |
| [Engine/PhysicsDebug/src/RHIPhysicsDebugRenderer.cpp](../../Engine/PhysicsDebug/src/RHIPhysicsDebugRenderer.cpp) | 451 | — |
| [Engine/Platform/CMakeLists.txt](../../Engine/Platform/CMakeLists.txt) | 22 | — |
| [Engine/Platform/include/Kite/Events.hpp](../../Engine/Platform/include/Kite/Events.hpp) | 44 | WindowResizeEvent, WindowCloseEvent, KeyPressedEvent, KeyReleasedEvent, MouseMovedEvent, MouseScrolledEvent, MouseButtonPressedEvent, MouseButtonReleasedEvent |
| [Engine/Platform/include/Kite/Input.hpp](../../Engine/Platform/include/Kite/Input.hpp) | 51 | InputContext, Input |
| [Engine/Platform/include/Kite/KeyCodes.hpp](../../Engine/Platform/include/Kite/KeyCodes.hpp) | 76 | — |
| [Engine/Platform/include/Kite/PlatformUtils.hpp](../../Engine/Platform/include/Kite/PlatformUtils.hpp) | 15 | FileDialogs |
| [Engine/Platform/include/Kite/Window.hpp](../../Engine/Platform/include/Kite/Window.hpp) | 108 | WindowProps, Window, WindowData |
| [Engine/Platform/src/Input.cpp](../../Engine/Platform/src/Input.cpp) | 176 | — |
| [Engine/Platform/src/PlatformUtils.cpp](../../Engine/Platform/src/PlatformUtils.cpp) | 160 | — |
| [Engine/Platform/src/Window.cpp](../../Engine/Platform/src/Window.cpp) | 265 | — |
| [Engine/Project/CMakeLists.txt](../../Engine/Project/CMakeLists.txt) | 14 | — |
| [Engine/Project/include/Kite/Project.hpp](../../Engine/Project/include/Kite/Project.hpp) | 46 | ProjectConfig, Project |
| [Engine/Project/include/Kite/ProjectSerializer.hpp](../../Engine/Project/include/Kite/ProjectSerializer.hpp) | 19 | ProjectSerializer |
| [Engine/Project/src/Project.cpp](../../Engine/Project/src/Project.cpp) | 87 | — |
| [Engine/Project/src/ProjectSerializer.cpp](../../Engine/Project/src/ProjectSerializer.cpp) | 89 | — |
| [Engine/Renderer/CMakeLists.txt](../../Engine/Renderer/CMakeLists.txt) | 31 | — |
| [Engine/Renderer/include/Kite/Buffer.hpp](../../Engine/Renderer/include/Kite/Buffer.hpp) | 121 | BufferElement, BufferLayout, VertexBuffer, IndexBuffer |
| [Engine/Renderer/include/Kite/Cubemap.hpp](../../Engine/Renderer/include/Kite/Cubemap.hpp) | 71 | CubemapSpecification, IBLMaps, Cubemap |
| [Engine/Renderer/include/Kite/Framebuffer.hpp](../../Engine/Renderer/include/Kite/Framebuffer.hpp) | 33 | FramebufferSpecification, Framebuffer |
| [Engine/Renderer/include/Kite/Material.hpp](../../Engine/Renderer/include/Kite/Material.hpp) | 236 | Material |
| [Engine/Renderer/include/Kite/PerspectiveCamera.hpp](../../Engine/Renderer/include/Kite/PerspectiveCamera.hpp) | 67 | PerspectiveCamera |
| [Engine/Renderer/include/Kite/PerspectiveCameraController.hpp](../../Engine/Renderer/include/Kite/PerspectiveCameraController.hpp) | 57 | PerspectiveCameraController |
| [Engine/Renderer/include/Kite/PrimitiveMesh.hpp](../../Engine/Renderer/include/Kite/PrimitiveMesh.hpp) | 40 | MeshInfo, PrimitiveMesh |
| [Engine/Renderer/include/Kite/RenderCommand.hpp](../../Engine/Renderer/include/Kite/RenderCommand.hpp) | 42 | RenderCommand |
| [Engine/Renderer/include/Kite/Shader.hpp](../../Engine/Renderer/include/Kite/Shader.hpp) | 47 | Shader |
| [Engine/Renderer/include/Kite/ShadowMap.hpp](../../Engine/Renderer/include/Kite/ShadowMap.hpp) | 76 | ShadowMapSpecification, ShadowMap |
| [Engine/Renderer/include/Kite/SkinningPipeline.hpp](../../Engine/Renderer/include/Kite/SkinningPipeline.hpp) | 46 | SkinningPipeline |
| [Engine/Renderer/include/Kite/Skybox.hpp](../../Engine/Renderer/include/Kite/Skybox.hpp) | 77 | SkyboxSpecification, Skybox |
| [Engine/Renderer/include/Kite/Texture2D.hpp](../../Engine/Renderer/include/Kite/Texture2D.hpp) | 86 | TextureSpecification, Texture2D |
| [Engine/Renderer/include/Kite/VertexArray.hpp](../../Engine/Renderer/include/Kite/VertexArray.hpp) | 30 | VertexArray |
| [Engine/Renderer/src/Buffer.cpp](../../Engine/Renderer/src/Buffer.cpp) | 78 | — |
| [Engine/Renderer/src/Cubemap.cpp](../../Engine/Renderer/src/Cubemap.cpp) | 678 | — |
| [Engine/Renderer/src/Framebuffer.cpp](../../Engine/Renderer/src/Framebuffer.cpp) | 108 | OpenGLFramebuffer |
| [Engine/Renderer/src/Material.cpp](../../Engine/Renderer/src/Material.cpp) | 734 | — |
| [Engine/Renderer/src/PerspectiveCamera.cpp](../../Engine/Renderer/src/PerspectiveCamera.cpp) | 101 | — |
| [Engine/Renderer/src/PerspectiveCameraController.cpp](../../Engine/Renderer/src/PerspectiveCameraController.cpp) | 157 | — |
| [Engine/Renderer/src/PrimitiveMesh.cpp](../../Engine/Renderer/src/PrimitiveMesh.cpp) | 524 | — |
| [Engine/Renderer/src/RenderCommand.cpp](../../Engine/Renderer/src/RenderCommand.cpp) | 124 | — |
| [Engine/Renderer/src/Shader.cpp](../../Engine/Renderer/src/Shader.cpp) | 170 | — |
| [Engine/Renderer/src/ShadowMap.cpp](../../Engine/Renderer/src/ShadowMap.cpp) | 283 | — |
| [Engine/Renderer/src/SkinningPipeline.cpp](../../Engine/Renderer/src/SkinningPipeline.cpp) | 206 | — |
| [Engine/Renderer/src/Skybox.cpp](../../Engine/Renderer/src/Skybox.cpp) | 223 | — |
| [Engine/Renderer/src/stb_image.cpp](../../Engine/Renderer/src/stb_image.cpp) | 3 | — |
| [Engine/Renderer/src/Texture2D.cpp](../../Engine/Renderer/src/Texture2D.cpp) | 277 | — |
| [Engine/Renderer/src/VertexArray.cpp](../../Engine/Renderer/src/VertexArray.cpp) | 137 | — |
| [Engine/Resources/Shaders/AtmosphericSkybox.hlsl](../../Engine/Resources/Shaders/AtmosphericSkybox.hlsl) | 181 | — |
| [Engine/Resources/Shaders/Canvas2D.hlsl](../../Engine/Resources/Shaders/Canvas2D.hlsl) | 148 | — |
| [Engine/Resources/Shaders/Checkerboard.frag](../../Engine/Resources/Shaders/Checkerboard.frag) | 536 | — |
| [Engine/Resources/Shaders/Checkerboard.vert](../../Engine/Resources/Shaders/Checkerboard.vert) | 22 | — |
| [Engine/Resources/Shaders/ForwardPBR.hlsl](../../Engine/Resources/Shaders/ForwardPBR.hlsl) | 505 | — |
| [Engine/Resources/Shaders/ForwardScene.hlsl](../../Engine/Resources/Shaders/ForwardScene.hlsl) | 127 | — |
| [Engine/Resources/Shaders/FXAA.hlsl](../../Engine/Resources/Shaders/FXAA.hlsl) | 158 | — |
| [Engine/Resources/Shaders/ObjectID.hlsl](../../Engine/Resources/Shaders/ObjectID.hlsl) | 61 | — |
| [Engine/Resources/Shaders/Particle.frag](../../Engine/Resources/Shaders/Particle.frag) | 153 | — |
| [Engine/Resources/Shaders/Particle.hlsl](../../Engine/Resources/Shaders/Particle.hlsl) | 246 | — |
| [Engine/Resources/Shaders/Particle.vert](../../Engine/Resources/Shaders/Particle.vert) | 99 | — |
| [Engine/Resources/Shaders/PhysicsWireframe.hlsl](../../Engine/Resources/Shaders/PhysicsWireframe.hlsl) | 47 | — |
| [Engine/Resources/Shaders/ShadowDepth.frag](../../Engine/Resources/Shaders/ShadowDepth.frag) | 5 | — |
| [Engine/Resources/Shaders/ShadowDepth.vert](../../Engine/Resources/Shaders/ShadowDepth.vert) | 10 | — |
| [Engine/Resources/Shaders/SkeletalMesh.vert](../../Engine/Resources/Shaders/SkeletalMesh.vert) | 53 | — |
| [Engine/Resources/Shaders/SkeletalShadowDepth.vert](../../Engine/Resources/Shaders/SkeletalShadowDepth.vert) | 37 | — |
| [Engine/Resources/Shaders/Skybox.frag](../../Engine/Resources/Shaders/Skybox.frag) | 140 | — |
| [Engine/Resources/Shaders/Skybox.vert](../../Engine/Resources/Shaders/Skybox.vert) | 16 | — |
| [Engine/Resources/Shaders/ToneMapping.hlsl](../../Engine/Resources/Shaders/ToneMapping.hlsl) | 150 | — |
| [Engine/RHI/CMakeLists.txt](../../Engine/RHI/CMakeLists.txt) | 35 | — |
| [Engine/RHI/include/Kite/RHI/RHIBarrier.hpp](../../Engine/RHI/include/Kite/RHI/RHIBarrier.hpp) | 329 | RHITextureBarrier, RHIBufferBarrier, RHIGlobalBarrier, RHIBarrierGroup, RHIBufferState, RHIResourceStateTracker |
| [Engine/RHI/include/Kite/RHI/RHIBindless.hpp](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp) | 77 | RHIBindlessRegistry |
| [Engine/RHI/include/Kite/RHI/RHIBuffer.hpp](../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp) | 200 | RHIBufferDesc, RHIBuffer, RHIVideoMemoryInfo, RHIMemoryManager |
| [Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp](../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp) | 138 | RHICommandBuffer |
| [Engine/RHI/include/Kite/RHI/RHICommon.hpp](../../Engine/RHI/include/Kite/RHI/RHICommon.hpp) | 89 | RHIAdapterInfo, RHIDeviceCapabilities, RHIDeviceDesc |
| [Engine/RHI/include/Kite/RHI/RHIDescriptorPool.hpp](../../Engine/RHI/include/Kite/RHI/RHIDescriptorPool.hpp) | 84 | RHIDescriptorPoolDesc, RHIDescriptorPool |
| [Engine/RHI/include/Kite/RHI/RHIDevice.hpp](../../Engine/RHI/include/Kite/RHI/RHIDevice.hpp) | 81 | NRIInterfaces, RHIDevice |
| [Engine/Renderer/include/Kite/RHIECSStreamer.hpp](../../Engine/Renderer/include/Kite/RHIECSStreamer.hpp) | 150 | GPUInstanceData, GPUIndirectDrawCommand, GPUIndirectDrawIndexedCommand, RHIECSStreamResult, RHIMeshBatchKey, RHIMultiMeshBatch, RHIECSStreamer |
| [Engine/RHI/include/Kite/RHI/RHILight.hpp](../../Engine/RHI/include/Kite/RHI/RHILight.hpp) | 230 | RHIDirectionalLight, RHIPointLight, RHISpotLight, RHIGPUDirectionalLight, RHIGPUPointLight, RHIGPUSpotLight, RHIMultiLightBufferData, RHIMultiLightBuffer |
| [Engine/RHI/include/Kite/RHI/RHIMaterial.hpp](../../Engine/RHI/include/Kite/RHI/RHIMaterial.hpp) | 196 | RHIMaterialDesc, RHIMaterial |
| [Engine/RHI/include/Kite/RHI/RHIMesh.hpp](../../Engine/RHI/include/Kite/RHI/RHIMesh.hpp) | 127 | RHISubmesh, RHIMesh |
| [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp) | 241 | RHIPipelineLayout, RHIRasterizerDesc, RHIDepthStencilDesc, RHIBlendAttachmentDesc, RHIInputAssemblyDesc, RHIVertexLayoutAttribute, RHIVertexStream, RHIVertexInputDesc, RHIGraphicsPipelineDesc, RHIComputePipelineDesc, RHIPipelineCache, PipelineEntry |
| [Engine/RHI/include/Kite/RHI/RHISampler.hpp](../../Engine/RHI/include/Kite/RHI/RHISampler.hpp) | 193 | RHISamplerDesc, RHISampler |
| [Engine/RHI/include/Kite/RHI/RHIShader.hpp](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp) | 277 | RHIShaderMacro, RHIShaderCompileDesc, RHIShaderBytecode, RHIShaderVariable, RHIShaderConstantBuffer, RHIShaderResourceBinding, RHIVertexAttribute, RHIAutoPipelineLayout, DescriptorSetStorage, RHIShaderReflection, RHIShaderCompileResult, RHIShaderCompiler |
| [Engine/RHI/include/Kite/RHI/RHIStreamer.hpp](../../Engine/RHI/include/Kite/RHI/RHIStreamer.hpp) | 140 | RHIStreamerDesc, RHIStreamedBuffer, RHIStreamChunk, RHIStreamTextureDesc, RHIStreamer |
| [Engine/RHI/include/Kite/RHI/RHISurface.hpp](../../Engine/RHI/include/Kite/RHI/RHISurface.hpp) | 52 | RHISurface |
| [Engine/RHI/include/Kite/RHI/RHISwapChain.hpp](../../Engine/RHI/include/Kite/RHI/RHISwapChain.hpp) | 107 | RHISwapChainDesc, SwapChainTextureEntry, FrameInFlight, RHISwapChain |
| [Engine/RHI/include/Kite/RHI/RHISwitcher.hpp](../../Engine/RHI/include/Kite/RHI/RHISwitcher.hpp) | 40 | RHIBackendConfig, RHISwitcher |
| [Engine/RHI/include/Kite/RHI/RHITexture.hpp](../../Engine/RHI/include/Kite/RHI/RHITexture.hpp) | 172 | RHITextureDesc, RHITexture |
| [Engine/RHI/include/Kite/RHI/RHITransform.hpp](../../Engine/RHI/include/Kite/RHI/RHITransform.hpp) | 59 | RHIObjectPushConstants, RHISceneConstants |
| [Engine/RHI/include/Kite/RHI/RHIVertexLayout.hpp](../../Engine/RHI/include/Kite/RHI/RHIVertexLayout.hpp) | 193 | RHIVertex3D, RHISkinnedVertex3D |
| [Engine/RHI/src/RHIBarrier.cpp](../../Engine/RHI/src/RHIBarrier.cpp) | 251 | — |
| [Engine/RHI/src/RHIBindless.cpp](../../Engine/RHI/src/RHIBindless.cpp) | 197 | — |
| [Engine/RHI/src/RHIBuffer.cpp](../../Engine/RHI/src/RHIBuffer.cpp) | 431 | — |
| [Engine/RHI/src/RHICommandBuffer.cpp](../../Engine/RHI/src/RHICommandBuffer.cpp) | 562 | — |
| [Engine/RHI/src/RHIDescriptorPool.cpp](../../Engine/RHI/src/RHIDescriptorPool.cpp) | 195 | — |
| [Engine/RHI/src/RHIDevice.cpp](../../Engine/RHI/src/RHIDevice.cpp) | 422 | — |
| [Engine/RHI/src/RHIECSStreamer.cpp](../../Engine/RHI/src/RHIECSStreamer.cpp) | 116 | — |
| [Engine/RHI/src/RHILight.cpp](../../Engine/RHI/src/RHILight.cpp) | 131 | — |
| [Engine/RHI/src/RHIMaterial.cpp](../../Engine/RHI/src/RHIMaterial.cpp) | 631 | — |
| [Engine/RHI/src/RHIMesh.cpp](../../Engine/RHI/src/RHIMesh.cpp) | 835 | FaceDef, SmoothingGroup |
| [Engine/RHI/src/RHIPipeline.cpp](../../Engine/RHI/src/RHIPipeline.cpp) | 494 | — |
| [Engine/RHI/src/RHISampler.cpp](../../Engine/RHI/src/RHISampler.cpp) | 98 | — |
| [Engine/RHI/src/RHIShader.cpp](../../Engine/RHI/src/RHIShader.cpp) | 1229 | — |
| [Engine/RHI/src/RHIStreamer.cpp](../../Engine/RHI/src/RHIStreamer.cpp) | 240 | — |
| [Engine/RHI/src/RHISurface.cpp](../../Engine/RHI/src/RHISurface.cpp) | 89 | — |
| [Engine/RHI/src/RHISwapChain.cpp](../../Engine/RHI/src/RHISwapChain.cpp) | 506 | — |
| [Engine/RHI/src/RHISwitcher.cpp](../../Engine/RHI/src/RHISwitcher.cpp) | 142 | — |
| [Engine/RHI/src/RHITexture.cpp](../../Engine/RHI/src/RHITexture.cpp) | 179 | — |
| [Engine/Scene/CMakeLists.txt](../../Engine/Scene/CMakeLists.txt) | 35 | — |
| [Engine/Scene/include/Kite/AssemblySerializer.hpp](../../Engine/Scene/include/Kite/AssemblySerializer.hpp) | 69 | AssemblyNode, AssemblyData, AssemblySerializer |
| [Engine/Scene/include/Kite/CharacterVFX.hpp](../../Engine/Scene/include/Kite/CharacterVFX.hpp) | 96 | CharacterVFXConfig, CharacterVFX |
| [Engine/Scene/include/Kite/Components.hpp](../../Engine/Scene/include/Kite/Components.hpp) | 1602 | IDComponent, TagComponent, TransformComponent, MeshInstance3D, MaterialComponent, CollisionShape3D, RigidBody3D, HierarchyComponent, NativeScriptComponent, VehicleComponent, WheelComponent, DirectionalLightComponent, PointLightComponent, SpotLightComponent, CameraComponent, SkyboxComponent, AssemblyComponent, AudioListenerComponent, AudioSourceComponent, VehicleAudioComponent, SkeletalMeshComponent, AnimatorComponent, CharacterControllerComponent, ParticleEmitterStack, ParticleEmitterComponent, VehicleVFXComponent, CharacterVFXComponent, UICanvasComponent |
| [Engine/Scene/include/Kite/Entity.hpp](../../Engine/Scene/include/Kite/Entity.hpp) | 87 | Entity |
| [Engine/Scene/include/Kite/ParallelECS.hpp](../../Engine/Scene/include/Kite/ParallelECS.hpp) | 282 | ParallelECS, CommandBuffer, always_false |
| [Engine/Scene/include/Kite/RHIMeshRegistry.hpp](../../Engine/Scene/include/Kite/RHIMeshRegistry.hpp) | 70 | RHIMeshRegistry |
| [Engine/Scene/include/Kite/RHIObjectPicker.hpp](../../Engine/Scene/include/Kite/RHIObjectPicker.hpp) | 102 | RHIObjectIDPushConstants, RHIObjectPicker |
| [Engine/Scene/include/Kite/RHISceneRenderer.hpp](../../Engine/Scene/include/Kite/RHISceneRenderer.hpp) | 305 | RHISkyboxConstants, RHIToneMappingConstants, RHIFXAAConstants, RHISceneRenderer |
| [Engine/Scene/include/Kite/Scene.hpp](../../Engine/Scene/include/Kite/Scene.hpp) | 139 | RuntimeVehicleData, Scene |
| [Engine/Scene/include/Kite/SceneRenderer.hpp](../../Engine/Scene/include/Kite/SceneRenderer.hpp) | 101 | SceneRenderSettings, SceneRenderer |
| [Engine/Scene/include/Kite/SceneSerializer.hpp](../../Engine/Scene/include/Kite/SceneSerializer.hpp) | 46 | SceneSerializerContext, SceneSerializer |
| [Engine/Scene/include/Kite/ScriptableEntity.hpp](../../Engine/Scene/include/Kite/ScriptableEntity.hpp) | 50 | ScriptableEntity |
| [Engine/Scene/include/Kite/ScriptCompiler.hpp](../../Engine/Scene/include/Kite/ScriptCompiler.hpp) | 115 | CompilerDiagnostic, CompilationResult, ScriptCompiler |
| [Engine/Scene/include/Kite/ScriptField.hpp](../../Engine/Scene/include/Kite/ScriptField.hpp) | 156 | ScriptField, ScriptFieldRegistry |
| [Engine/Scene/include/Kite/ScriptHotReloadManager.hpp](../../Engine/Scene/include/Kite/ScriptHotReloadManager.hpp) | 84 | HotReloadResult, ScriptHotReloadManager |
| [Engine/Scene/include/Kite/ScriptModule.hpp](../../Engine/Scene/include/Kite/ScriptModule.hpp) | 63 | ScriptMetadata, ScriptModuleRegistry |
| [Engine/Scene/include/Kite/ScriptRegistry.hpp](../../Engine/Scene/include/Kite/ScriptRegistry.hpp) | 68 | ScriptRegistry |
| [Engine/Scene/src/AssemblySerializer.cpp](../../Engine/Scene/src/AssemblySerializer.cpp) | 1357 | RawAssemblyEntity |
| [Engine/Scene/src/CharacterVFX.cpp](../../Engine/Scene/src/CharacterVFX.cpp) | 171 | — |
| [Engine/Scene/src/Entity.cpp](../../Engine/Scene/src/Entity.cpp) | 220 | — |
| [Engine/Scene/src/RHIMeshRegistry.cpp](../../Engine/Scene/src/RHIMeshRegistry.cpp) | 213 | — |
| [Engine/Scene/src/RHIObjectPicker.cpp](../../Engine/Scene/src/RHIObjectPicker.cpp) | 369 | — |
| [Engine/Scene/src/RHISceneRenderer.cpp](../../Engine/Scene/src/RHISceneRenderer.cpp) | 1794 | VSInput, PSInput, DrawItem |
| [Engine/Scene/src/Scene.cpp](../../Engine/Scene/src/Scene.cpp) | 1767 | — |
| [Engine/Scene/src/SceneRenderer.cpp](../../Engine/Scene/src/SceneRenderer.cpp) | 747 | PointLight, SpotLight |
| [Engine/Scene/src/SceneSerializer.cpp](../../Engine/Scene/src/SceneSerializer.cpp) | 1853 | PendingHierarchy |
| [Engine/Scene/src/ScriptCompiler.cpp](../../Engine/Scene/src/ScriptCompiler.cpp) | 324 | — |
| [Engine/Scene/src/ScriptHotReloadManager.cpp](../../Engine/Scene/src/ScriptHotReloadManager.cpp) | 310 | — |
| [Engine/Scene/src/ScriptRegistry.cpp](../../Engine/Scene/src/ScriptRegistry.cpp) | 214 | — |
| [Engine/UI/CMakeLists.txt](../../Engine/UI/CMakeLists.txt) | 124 | — |
| [Engine/UI/include/Kite/AssemblyEditorPanel.hpp](../../Engine/UI/include/Kite/AssemblyEditorPanel.hpp) | 79 | AssemblyEditorPanel |
| [Engine/UI/include/Kite/AssetPreviewPanel.hpp](../../Engine/UI/include/Kite/AssetPreviewPanel.hpp) | 97 | AssetPreviewPanel |
| [Engine/UI/include/Kite/AssetThumbnailManager.hpp](../../Engine/UI/include/Kite/AssetThumbnailManager.hpp) | 83 | AssetCachedMeta, AssetThumbnailManager |
| [Engine/UI/include/Kite/ConsolePanel.hpp](../../Engine/UI/include/Kite/ConsolePanel.hpp) | 57 | ConsoleMessage, EditorConsoleSink, ConsolePanel |
| [Engine/UI/include/Kite/ContentBrowserPanel.hpp](../../Engine/UI/include/Kite/ContentBrowserPanel.hpp) | 88 | ContentBrowserPanel |
| [Engine/UI/include/Kite/CurveEditorWidget.hpp](../../Engine/UI/include/Kite/CurveEditorWidget.hpp) | 19 | CurveEditorWidget |
| [Engine/UI/include/Kite/DebugPanel.hpp](../../Engine/UI/include/Kite/DebugPanel.hpp) | 50 | TelemetryData, DebugPanel |
| [Engine/UI/include/Kite/HLSLStudioPanel.hpp](../../Engine/UI/include/Kite/HLSLStudioPanel.hpp) | 86 | HLSLStudioPanel |
| [Engine/UI/include/Kite/ImGuiLayer.hpp](../../Engine/UI/include/Kite/ImGuiLayer.hpp) | 125 | ImGuiLayer |
| [Engine/UI/include/Kite/RHIViewportDescriptor.hpp](../../Engine/UI/include/Kite/RHIViewportDescriptor.hpp) | 91 | RHIViewportDesc, RHIViewportDescriptor |
| [Engine/UI/include/Kite/SceneHierarchyPanel.hpp](../../Engine/UI/include/Kite/SceneHierarchyPanel.hpp) | 134 | SceneHierarchyPanel |
| [Engine/UI/include/Kite/UI/Canvas2D.hpp](../../Engine/UI/include/Kite/UI/Canvas2D.hpp) | 68 | Canvas2DStats, Canvas2D |
| [Engine/UI/include/Kite/UI/RectTransform.hpp](../../Engine/UI/include/Kite/UI/RectTransform.hpp) | 49 | RectTransform |
| [Engine/UI/include/Kite/UI/RectTransformGizmo.hpp](../../Engine/UI/include/Kite/UI/RectTransformGizmo.hpp) | 96 | RectTransformGizmoSettings, RectTransformGizmo |
| [Engine/UI/include/Kite/UI/UIDataContext.hpp](../../Engine/UI/include/Kite/UI/UIDataContext.hpp) | 93 | UIDataContext |
| [Engine/UI/include/Kite/UI/UIDocument.hpp](../../Engine/UI/include/Kite/UI/UIDocument.hpp) | 110 | UIPropertyBinding, UIDocument |
| [Engine/UI/include/Kite/UI/UIFont.hpp](../../Engine/UI/include/Kite/UI/UIFont.hpp) | 46 | GlyphMetrics, UIFont |
| [Engine/UI/include/Kite/UI/UINode.hpp](../../Engine/UI/include/Kite/UI/UINode.hpp) | 172 | UINode, UICanvasNode, UIRectangleNode, UITextNode, UIImageNode, UIProgressBarNode, UIRadialGaugeNode, UIBoxContainerNode, UIButtonNode |
| [Engine/UI/include/Kite/UI/UIParser.hpp](../../Engine/UI/include/Kite/UI/UIParser.hpp) | 24 | UIParser |
| [Engine/UI/include/Kite/UI/UITypes.hpp](../../Engine/UI/include/Kite/UI/UITypes.hpp) | 79 | UIRect, UIStyle, UIVertex |
| [Engine/UI/include/Kite/UICanvasDesignerPanel.hpp](../../Engine/UI/include/Kite/UICanvasDesignerPanel.hpp) | 59 | UICanvasDesignerPanel |
| [Engine/UI/include/Kite/UICanvasImGuiRenderer.hpp](../../Engine/UI/include/Kite/UICanvasImGuiRenderer.hpp) | 47 | UICanvasMapping, UICanvasImGuiRenderer |
| [Engine/UI/include/Kite/UIPalettePanel.hpp](../../Engine/UI/include/Kite/UIPalettePanel.hpp) | 70 | UIWidgetDescriptor, UIPalettePanel |
| [Engine/UI/include/Kite/UIVectorIcons.hpp](../../Engine/UI/include/Kite/UIVectorIcons.hpp) | 413 | — |
| [Engine/UI/include/Kite/VFXEditorPanel.hpp](../../Engine/UI/include/Kite/VFXEditorPanel.hpp) | 120 | VFXEditorPanel |
| [Engine/UI/src/AssemblyEditorPanel.cpp](../../Engine/UI/src/AssemblyEditorPanel.cpp) | 635 | — |
| [Engine/UI/src/AssetInspector.cpp](../../Engine/UI/src/AssetInspector.cpp) | 957 | — |
| [Engine/UI/src/AssetPreviewPanel.cpp](../../Engine/UI/src/AssetPreviewPanel.cpp) | 744 | — |
| [Engine/UI/src/AssetThumbnailManager.cpp](../../Engine/UI/src/AssetThumbnailManager.cpp) | 567 | GLStateScope |
| [Engine/UI/src/ConsolePanel.cpp](../../Engine/UI/src/ConsolePanel.cpp) | 334 | DisplayEntry |
| [Engine/UI/src/ContentBrowserPanel.cpp](../../Engine/UI/src/ContentBrowserPanel.cpp) | 1647 | AssetVisualMeta |
| [Engine/UI/src/CurveEditorWidget.cpp](../../Engine/UI/src/CurveEditorWidget.cpp) | 314 | — |
| [Engine/UI/src/DebugPanel.cpp](../../Engine/UI/src/DebugPanel.cpp) | 68 | — |
| [Engine/UI/src/EntityInspector.cpp](../../Engine/UI/src/EntityInspector.cpp) | 2800 | AvailableItem |
| [Engine/UI/src/HLSLStudioPanel.cpp](../../Engine/UI/src/HLSLStudioPanel.cpp) | 468 | TextEditCallbackData |
| [Engine/UI/src/ImGuiLayer.cpp](../../Engine/UI/src/ImGuiLayer.cpp) | 1203 | VulkanDispatchTable, ImGuiLoaderContext |
| [Engine/UI/src/RectTransformGizmo.cpp](../../Engine/UI/src/RectTransformGizmo.cpp) | 465 | CanvasViewportMapping |
| [Engine/UI/src/RHIViewportDescriptor.cpp](../../Engine/UI/src/RHIViewportDescriptor.cpp) | 292 | — |
| [Engine/UI/src/SceneHierarchyPanel.cpp](../../Engine/UI/src/SceneHierarchyPanel.cpp) | 1221 | — |
| [Engine/UI/src/UI2D/Canvas2D.cpp](../../Engine/UI/src/UI2D/Canvas2D.cpp) | 251 | — |
| [Engine/UI/src/UI2D/RectTransform.cpp](../../Engine/UI/src/UI2D/RectTransform.cpp) | 150 | — |
| [Engine/UI/src/UI2D/UIDocument.cpp](../../Engine/UI/src/UI2D/UIDocument.cpp) | 296 | — |
| [Engine/UI/src/UI2D/UIFont.cpp](../../Engine/UI/src/UI2D/UIFont.cpp) | 186 | — |
| [Engine/UI/src/UI2D/UINode.cpp](../../Engine/UI/src/UI2D/UINode.cpp) | 523 | — |
| [Engine/UI/src/UI2D/UIParser.cpp](../../Engine/UI/src/UI2D/UIParser.cpp) | 568 | — |
| [Engine/UI/src/UI2D/UITypes.cpp](../../Engine/UI/src/UI2D/UITypes.cpp) | 58 | — |
| [Engine/UI/src/UICanvasDesignerPanel.cpp](../../Engine/UI/src/UICanvasDesignerPanel.cpp) | 299 | — |
| [Engine/UI/src/UICanvasImGuiRenderer.cpp](../../Engine/UI/src/UICanvasImGuiRenderer.cpp) | 221 | — |
| [Engine/UI/src/UIPalettePanel.cpp](../../Engine/UI/src/UIPalettePanel.cpp) | 428 | — |
| [Engine/UI/src/VFXEditorPanel.cpp](../../Engine/UI/src/VFXEditorPanel.cpp) | 932 | — |
| `Engine/Vehicle/CMakeLists.txt` (historical path; unavailable in this checkout) | 22 | — |
| `Engine/Vehicle/include/Kite/Vehicle.hpp` (historical path; unavailable in this checkout) | 56 | Vehicle |
| `Engine/Vehicle/include/Kite/VehicleAudio.hpp` (historical path; unavailable in this checkout) | 99 | VehicleAudioConfig, VehicleAudio |
| `Engine/Vehicle/include/Kite/VehicleConfig.hpp` (historical path; unavailable in this checkout) | 68 | WheelConfig, VehicleConfig |
| `Engine/Vehicle/include/Kite/VehicleTelemetry.hpp` (historical path; unavailable in this checkout) | 28 | WheelTelemetryData, VehicleTelemetryData |
| `Engine/Vehicle/include/Kite/VehicleVFX.hpp` (historical path; unavailable in this checkout) | 133 | VehicleVFXConfig, VehicleVFX |
| `Engine/Vehicle/src/Vehicle.cpp` (historical path; unavailable in this checkout) | 305 | — |
| `Engine/Vehicle/src/VehicleAudio.cpp` (historical path; unavailable in this checkout) | 254 | — |
| `Engine/Vehicle/src/VehicleVFX.cpp` (historical path; unavailable in this checkout) | 291 | — |
| [Engine/VFX/CMakeLists.txt](../../Engine/VFX/CMakeLists.txt) | 27 | — |
| [Engine/VFX/include/Kite/CurlNoise.hpp](../../Engine/VFX/include/Kite/CurlNoise.hpp) | 50 | CurlNoiseConfig, CurlNoise |
| [Engine/VFX/include/Kite/ParticleCollision.hpp](../../Engine/VFX/include/Kite/ParticleCollision.hpp) | 93 | ParticleCollisionPlane, ParticleCollisionBox, ParticleCollisionConfig, ParticleCollisionSolver |
| [Engine/VFX/include/Kite/ParticleEmitter.hpp](../../Engine/VFX/include/Kite/ParticleEmitter.hpp) | 119 | ParticleEmitterShape, ParticleEmitterConfig |
| [Engine/VFX/include/Kite/ParticleEmitterSerializer.hpp](../../Engine/VFX/include/Kite/ParticleEmitterSerializer.hpp) | 22 | ParticleEmitterSerializer |
| [Engine/VFX/include/Kite/ParticleForceField.hpp](../../Engine/VFX/include/Kite/ParticleForceField.hpp) | 77 | ParticleForceField, ParticleForceFieldManager |
| [Engine/VFX/include/Kite/ParticlePool.hpp](../../Engine/VFX/include/Kite/ParticlePool.hpp) | 118 | ParticleSpawnData, ParticlePool |
| [Engine/VFX/include/Kite/ParticleRenderer.hpp](../../Engine/VFX/include/Kite/ParticleRenderer.hpp) | 133 | ParticleInstanceVertex, ParticlePointLight, ParticleLightEnvironment, ParticleRenderer |
| [Engine/VFX/include/Kite/ParticleSystem.hpp](../../Engine/VFX/include/Kite/ParticleSystem.hpp) | 67 | ParticleSystem |
| [Engine/VFX/include/Kite/RHIParticleRenderer.hpp](../../Engine/VFX/include/Kite/RHIParticleRenderer.hpp) | 165 | RHIParticleConstants, RHIParticleRenderer |
| [Engine/VFX/include/Kite/VFXCommon.hpp](../../Engine/VFX/include/Kite/VFXCommon.hpp) | 348 | FloatRange, ParticleBurst, CurveKeyframe, FloatCurve, GradientColorKey, GradientAlphaKey, ColorGradient, SubEmitterConfig, VFXRandom |
| [Engine/VFX/src/CurlNoise.cpp](../../Engine/VFX/src/CurlNoise.cpp) | 131 | — |
| [Engine/VFX/src/ParticleCollision.cpp](../../Engine/VFX/src/ParticleCollision.cpp) | 213 | — |
| [Engine/VFX/src/ParticleEmitter.cpp](../../Engine/VFX/src/ParticleEmitter.cpp) | 319 | — |
| [Engine/VFX/src/ParticleEmitterSerializer.cpp](../../Engine/VFX/src/ParticleEmitterSerializer.cpp) | 468 | — |
| [Engine/VFX/src/ParticleForceField.cpp](../../Engine/VFX/src/ParticleForceField.cpp) | 129 | — |
| [Engine/VFX/src/ParticlePool.cpp](../../Engine/VFX/src/ParticlePool.cpp) | 89 | — |
| [Engine/VFX/src/ParticleRenderer.cpp](../../Engine/VFX/src/ParticleRenderer.cpp) | 515 | — |
| [Engine/VFX/src/ParticleSystem.cpp](../../Engine/VFX/src/ParticleSystem.cpp) | 322 | — |
| [Engine/VFX/src/RHIParticleRenderer.cpp](../../Engine/VFX/src/RHIParticleRenderer.cpp) | 448 | — |
| [Plugins/Spline/CMakeLists.txt](../../Plugins/Spline/CMakeLists.txt) | 45 | — |
| [Plugins/Spline/include/KiteSpline/Curve3D.hpp](../../Plugins/Spline/include/KiteSpline/Curve3D.hpp) | 116 | SplineNode, SplineFrame, ArcLengthSample, Curve3D |
| [Plugins/Spline/include/KiteSpline/SplineComponent.hpp](../../Plugins/Spline/include/KiteSpline/SplineComponent.hpp) | 46 | SplineComponent |
| [Plugins/Spline/include/KiteSpline/SplineEditor.hpp](../../Plugins/Spline/include/KiteSpline/SplineEditor.hpp) | 33 | SplineEditor |
| [Plugins/Spline/include/KiteSpline/SplinePlugin.hpp](../../Plugins/Spline/include/KiteSpline/SplinePlugin.hpp) | 20 | SplinePlugin |
| [Plugins/Spline/include/KiteSpline/SplineSerializer.hpp](../../Plugins/Spline/include/KiteSpline/SplineSerializer.hpp) | 15 | SplineSerializer |
| [Plugins/Spline/include/KiteSpline/TrackGenerator.hpp](../../Plugins/Spline/include/KiteSpline/TrackGenerator.hpp) | 43 | TrackMeshData, TrackGenerator |
| [Plugins/Spline/src/Curve3D.cpp](../../Plugins/Spline/src/Curve3D.cpp) | 474 | — |
| [Plugins/Spline/src/SplineEditor.cpp](../../Plugins/Spline/src/SplineEditor.cpp) | 383 | — |
| [Plugins/Spline/src/SplinePlugin.cpp](../../Plugins/Spline/src/SplinePlugin.cpp) | 24 | — |
| [Plugins/Spline/src/SplineSerializer.cpp](../../Plugins/Spline/src/SplineSerializer.cpp) | 142 | — |
| [Plugins/Spline/src/TrackGenerator.cpp](../../Plugins/Spline/src/TrackGenerator.cpp) | 220 | ProfilePoint |
| [Plugins/Terrain/CMakeLists.txt](../../Plugins/Terrain/CMakeLists.txt) | 55 | — |
| [Plugins/Terrain/include/KiteTerrain/TerrainChunk.hpp](../../Plugins/Terrain/include/KiteTerrain/TerrainChunk.hpp) | 45 | TerrainVertex, TerrainChunk |
| [Plugins/Terrain/include/KiteTerrain/TerrainCollider.hpp](../../Plugins/Terrain/include/KiteTerrain/TerrainCollider.hpp) | 42 | TerrainCollider |
| [Plugins/Terrain/include/KiteTerrain/TerrainComponent.hpp](../../Plugins/Terrain/include/KiteTerrain/TerrainComponent.hpp) | 35 | TerrainComponent |
| [Plugins/Terrain/include/KiteTerrain/TerrainData.hpp](../../Plugins/Terrain/include/KiteTerrain/TerrainData.hpp) | 85 | TerrainSplatLayers, TerrainData |
| [Plugins/Terrain/include/KiteTerrain/TerrainEditor.hpp](../../Plugins/Terrain/include/KiteTerrain/TerrainEditor.hpp) | 27 | TerrainEditor |
| [Plugins/Terrain/include/KiteTerrain/TerrainMesh.hpp](../../Plugins/Terrain/include/KiteTerrain/TerrainMesh.hpp) | 51 | TerrainMesh |
| [Plugins/Terrain/include/KiteTerrain/TerrainPlugin.hpp](../../Plugins/Terrain/include/KiteTerrain/TerrainPlugin.hpp) | 22 | TerrainPlugin |
| [Plugins/Terrain/include/KiteTerrain/TerrainSculptor.hpp](../../Plugins/Terrain/include/KiteTerrain/TerrainSculptor.hpp) | 62 | SculptSettings, SculptResult, TerrainSculptor |
| [Plugins/Terrain/include/KiteTerrain/TerrainSerializer.hpp](../../Plugins/Terrain/include/KiteTerrain/TerrainSerializer.hpp) | 15 | TerrainSerializer |
| [Plugins/Terrain/include/KiteTerrain/TerrainSplineCarver.hpp](../../Plugins/Terrain/include/KiteTerrain/TerrainSplineCarver.hpp) | 33 | CarveSettings, TerrainSplineCarver |
| [Plugins/Terrain/src/TerrainCollider.cpp](../../Plugins/Terrain/src/TerrainCollider.cpp) | 189 | — |
| [Plugins/Terrain/src/TerrainData.cpp](../../Plugins/Terrain/src/TerrainData.cpp) | 301 | — |
| [Plugins/Terrain/src/TerrainEditor.cpp](../../Plugins/Terrain/src/TerrainEditor.cpp) | 207 | — |
| [Plugins/Terrain/src/TerrainMesh.cpp](../../Plugins/Terrain/src/TerrainMesh.cpp) | 312 | — |
| [Plugins/Terrain/src/TerrainPlugin.cpp](../../Plugins/Terrain/src/TerrainPlugin.cpp) | 24 | — |
| [Plugins/Terrain/src/TerrainSculptor.cpp](../../Plugins/Terrain/src/TerrainSculptor.cpp) | 179 | — |
| [Plugins/Terrain/src/TerrainSerializer.cpp](../../Plugins/Terrain/src/TerrainSerializer.cpp) | 116 | — |
| [Plugins/Terrain/src/TerrainSplineCarver.cpp](../../Plugins/Terrain/src/TerrainSplineCarver.cpp) | 107 | — |
| [Runtime/CMakeLists.txt](../../Runtime/CMakeLists.txt) | 43 | — |
| [Runtime/src/Main.cpp](../../Runtime/src/Main.cpp) | 122 | — |
| [Runtime/src/RuntimeLayer.cpp](../../Runtime/src/RuntimeLayer.cpp) | 472 | CanvasItem |
| [Runtime/src/RuntimeLayer.hpp](../../Runtime/src/RuntimeLayer.hpp) | 55 | RuntimeLayer |
| `Samples/TestProject/assets/materials/BlackRubber.kiteasset` (historical path; unavailable in this checkout) | 19 | — |
| `Samples/TestProject/assets/materials/GoldMetallic.kiteasset` (historical path; unavailable in this checkout) | 19 | — |
| `Samples/TestProject/assets/materials/SilverCarPaint.kiteasset` (historical path; unavailable in this checkout) | 19 | — |
| `Samples/TestProject/assets/models/SportsCar_Chassis.kitemesh` (historical path; unavailable in this checkout) | 1172 | — |
| `Samples/TestProject/assets/models/SportsCar_Wheel.kitemesh` (historical path; unavailable in this checkout) | 887 | — |
| `Samples/TestProject/assets/prefabs/SportsCar_Assembly.kite` (historical path; unavailable in this checkout) | 383 | — |
| [Samples/TestProject/assets/scenes/Test.kitescene](../../Samples/TestProject/assets/scenes/Test.kitescene) | 360 | — |
| `Samples/TestProject/assets/scripts/CarController.hpp` (historical path; unavailable in this checkout) | 196 | CarController |
| `Samples/TestProject/assets/scripts/RacingHUD.hpp` (historical path; unavailable in this checkout) | 514 | RacingHUD |
| `Samples/TestProject/assets/scripts/VehicleChaseCamera.hpp` (historical path; unavailable in this checkout) | 655 | VehicleChaseCamera |
| [Samples/TestProject/TestProject.kiteproj](../../Samples/TestProject/TestProject.kiteproj) | 5 | — |
| [CMakeLists.txt](../../CMakeLists.txt) | 75 | — |
| [build.sh](../../build.sh) | 101 | — |
| [.gitignore](../../.gitignore) | 90 | — |
| [.gitmodules](../../.gitmodules) | 28 | — |
| [Tests/Fixtures/LegacyProject.kiteproj](../../Tests/Fixtures/LegacyProject.kiteproj) | 6 | — |
