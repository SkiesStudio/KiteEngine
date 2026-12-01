# C++ Class and Struct Index

> **Dated source snapshot:** this survey predates the 2026-11-04 Vehicle
> retirement and later sample cleanup. It is retained for architectural context,
> not current API/feature support. Follow the [optimization roadmap](../ROADMAP.md)
> for execution; unavailable source paths below are historical references.

This is a lexical declaration index, not a compiler AST. It includes nested/local/test types and duplicate names in samples. It does not resolve namespaces, aliases, templates or conditional compilation completely. See [class diagrams](CLASS_RELATIONSHIPS.md) for manually interpreted ownership and integration relationships.

**445 declaration locations.**

| Name | Declared base | Source |
|---|---|---|
| `CarController` | `public Kite::ScriptableEntity` | [Tests/Fixtures/Assets/scripts/CarController.hpp:11](../../Tests/Fixtures/Assets/scripts/CarController.hpp#L11) |
| `RacingHUD` | `public Kite::ScriptableEntity` | [Tests/Fixtures/Assets/scripts/RacingHUD.hpp:16](../../Tests/Fixtures/Assets/scripts/RacingHUD.hpp#L16) |
| `RotatorScript` | `public Kite::ScriptableEntity` | [Tests/Fixtures/Assets/scripts/RotatorScript.hpp:8](../../Tests/Fixtures/Assets/scripts/RotatorScript.hpp#L8) |
| `ThirdPersonCamera` | `public Kite::ScriptableEntity` | [Tests/Fixtures/Assets/scripts/ThirdPersonCamera.hpp:14](../../Tests/Fixtures/Assets/scripts/ThirdPersonCamera.hpp#L14) |
| `ThirdPersonController` | `public Kite::ScriptableEntity` | [Tests/Fixtures/Assets/scripts/ThirdPersonController.hpp:13](../../Tests/Fixtures/Assets/scripts/ThirdPersonController.hpp#L13) |
| `VehicleChaseCamera` | `public Kite::ScriptableEntity` | [Tests/Fixtures/Assets/scripts/VehicleChaseCamera.hpp:23](../../Tests/Fixtures/Assets/scripts/VehicleChaseCamera.hpp#L23) |
| `EditorLayer` | `public Kite::Layer` | [Editor/src/EditorLayer.hpp:40](../../Editor/src/EditorLayer.hpp#L40) |
| `InitialBodyState` | `—` | [Editor/src/EditorLayer.hpp:203](../../Editor/src/EditorLayer.hpp#L203) |
| `ModelImportModalData` | `—` | [Editor/src/EditorLayer.hpp:210](../../Editor/src/EditorLayer.hpp#L210) |
| `MockTransparentItem` | `—` | [Tests/src/Test_Milestone10.cpp:333](../../Tests/src/Test_Milestone10.cpp#L333) |
| `TestComponentItem` | `—` | [Tests/src/Test_Milestone3.cpp:394](../../Tests/src/Test_Milestone3.cpp#L394) |
| `ReflectionDemoScript` | `public Kite::ScriptableEntity` | [Tests/src/Test_Milestone3.cpp:592](../../Tests/src/Test_Milestone3.cpp#L592) |
| `WheelDef` | `—` | [Tests/src/Test_Milestone5.cpp:780](../../Tests/src/Test_Milestone5.cpp#L780) |
| `WheelDef` | `—` | [Tests/src/Test_Milestone7.cpp:507](../../Tests/src/Test_Milestone7.cpp#L507) |
| `Resolution` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:323](../../Tests/src/Test_Milestone8_Part2.cpp#L323) |
| `VSInput` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:522](../../Tests/src/Test_Milestone8_Part2.cpp#L522) |
| `VSOutput` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:528](../../Tests/src/Test_Milestone8_Part2.cpp#L528) |
| `PSInput` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:592](../../Tests/src/Test_Milestone8_Part2.cpp#L592) |
| `PushConstants` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:694](../../Tests/src/Test_Milestone8_Part2.cpp#L694) |
| `VSOut` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:699](../../Tests/src/Test_Milestone8_Part2.cpp#L699) |
| `VSInput` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:805](../../Tests/src/Test_Milestone8_Part2.cpp#L805) |
| `VSOutput` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:808](../../Tests/src/Test_Milestone8_Part2.cpp#L808) |
| `VSOutput` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:878](../../Tests/src/Test_Milestone8_Part2.cpp#L878) |
| `VSInput` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:932](../../Tests/src/Test_Milestone8_Part2.cpp#L932) |
| `VSOutput` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:942](../../Tests/src/Test_Milestone8_Part2.cpp#L942) |
| `Particle` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:1057](../../Tests/src/Test_Milestone8_Part2.cpp#L1057) |
| `VSOut` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:1267](../../Tests/src/Test_Milestone8_Part2.cpp#L1267) |
| `TestData` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:1805](../../Tests/src/Test_Milestone8_Part2.cpp#L1805) |
| `Vertex3D` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:1846](../../Tests/src/Test_Milestone8_Part2.cpp#L1846) |
| `CameraUniforms` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:1964](../../Tests/src/Test_Milestone8_Part2.cpp#L1964) |
| `ObjectUniforms` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:1972](../../Tests/src/Test_Milestone8_Part2.cpp#L1972) |
| `Vertex2D` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:2002](../../Tests/src/Test_Milestone8_Part2.cpp#L2002) |
| `RenderMeshTag` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:2283](../../Tests/src/Test_Milestone8_Part2.cpp#L2283) |
| `VSOut` | `—` | [Tests/src/Test_Milestone8_Part2.cpp:3572](../../Tests/src/Test_Milestone8_Part2.cpp#L3572) |
| `ResizingStep` | `—` | [Tests/src/Test_Milestone8_Part3.cpp:2441](../../Tests/src/Test_Milestone8_Part3.cpp#L2441) |
| `ScopedGLContext` | `—` | [Tests/src/TestCommon.hpp:159](../../Tests/src/TestCommon.hpp#L159) |
| `CarPlayerScript` | `public Kite::ScriptableEntity` | [Tests/src/TestCommon.hpp:188](../../Tests/src/TestCommon.hpp#L188) |
| `Keyframe` | `—` | [Engine/Animation/include/Kite/AnimationClip.hpp:14](../../Engine/Animation/include/Kite/AnimationClip.hpp#L14) |
| `AnimationChannel` | `—` | [Engine/Animation/include/Kite/AnimationClip.hpp:19](../../Engine/Animation/include/Kite/AnimationClip.hpp#L19) |
| `AnimationClip` | `—` | [Engine/Animation/include/Kite/AnimationClip.hpp:34](../../Engine/Animation/include/Kite/AnimationClip.hpp#L34) |
| `BoneTransform` | `—` | [Engine/Animation/include/Kite/AnimationPose.hpp:10](../../Engine/Animation/include/Kite/AnimationPose.hpp#L10) |
| `AnimationPose` | `—` | [Engine/Animation/include/Kite/AnimationPose.hpp:24](../../Engine/Animation/include/Kite/AnimationPose.hpp#L24) |
| `AnimationState` | `—` | [Engine/Animation/include/Kite/AnimationStateMachine.hpp:19](../../Engine/Animation/include/Kite/AnimationStateMachine.hpp#L19) |
| `AnimationTransition` | `—` | [Engine/Animation/include/Kite/AnimationStateMachine.hpp:32](../../Engine/Animation/include/Kite/AnimationStateMachine.hpp#L32) |
| `AnimationStateMachine` | `—` | [Engine/Animation/include/Kite/AnimationStateMachine.hpp:41](../../Engine/Animation/include/Kite/AnimationStateMachine.hpp#L41) |
| `Animator` | `—` | [Engine/Animation/include/Kite/Animator.hpp:12](../../Engine/Animation/include/Kite/Animator.hpp#L12) |
| `BlendSpacePoint1D` | `—` | [Engine/Animation/include/Kite/BlendSpace1D.hpp:10](../../Engine/Animation/include/Kite/BlendSpace1D.hpp#L10) |
| `BlendSpace1D` | `—` | [Engine/Animation/include/Kite/BlendSpace1D.hpp:15](../../Engine/Animation/include/Kite/BlendSpace1D.hpp#L15) |
| `Bone` | `—` | [Engine/Animation/include/Kite/Bone.hpp:10](../../Engine/Animation/include/Kite/Bone.hpp#L10) |
| `SkeletalVertex` | `—` | [Engine/Animation/include/Kite/SkeletalMesh.hpp:12](../../Engine/Animation/include/Kite/SkeletalMesh.hpp#L12) |
| `SkeletalMeshData` | `—` | [Engine/Animation/include/Kite/SkeletalMesh.hpp:22](../../Engine/Animation/include/Kite/SkeletalMesh.hpp#L22) |
| `SkeletalMesh` | `—` | [Engine/Animation/include/Kite/SkeletalMesh.hpp:29](../../Engine/Animation/include/Kite/SkeletalMesh.hpp#L29) |
| `SkeletalMeshImporter` | `—` | [Engine/Animation/include/Kite/SkeletalMeshImporter.hpp:10](../../Engine/Animation/include/Kite/SkeletalMeshImporter.hpp#L10) |
| `Skeleton` | `—` | [Engine/Animation/include/Kite/Skeleton.hpp:10](../../Engine/Animation/include/Kite/Skeleton.hpp#L10) |
| `Face` | `—` | [Engine/Animation/src/SkeletalMeshImporter.cpp:479](../../Engine/Animation/src/SkeletalMeshImporter.cpp#L479) |
| `CookSettings` | `—` | [Engine/Asset/include/Kite/AssetCooker.hpp:11](../../Engine/Asset/include/Kite/AssetCooker.hpp#L11) |
| `CookResult` | `—` | [Engine/Asset/include/Kite/AssetCooker.hpp:21](../../Engine/Asset/include/Kite/AssetCooker.hpp#L21) |
| `AssetCooker` | `—` | [Engine/Asset/include/Kite/AssetCooker.hpp:31](../../Engine/Asset/include/Kite/AssetCooker.hpp#L31) |
| `AssetProperty` | `—` | [Engine/Asset/include/Kite/AssetDSL.hpp:24](../../Engine/Asset/include/Kite/AssetDSL.hpp#L24) |
| `AssetBlock` | `—` | [Engine/Asset/include/Kite/AssetDSL.hpp:42](../../Engine/Asset/include/Kite/AssetDSL.hpp#L42) |
| `AssetDocument` | `—` | [Engine/Asset/include/Kite/AssetDSL.hpp:72](../../Engine/Asset/include/Kite/AssetDSL.hpp#L72) |
| `AssetDSL` | `—` | [Engine/Asset/include/Kite/AssetDSL.hpp:79](../../Engine/Asset/include/Kite/AssetDSL.hpp#L79) |
| `AssetManager` | `—` | [Engine/Asset/include/Kite/AssetManager.hpp:16](../../Engine/Asset/include/Kite/AssetManager.hpp#L16) |
| `AssetMetadata` | `—` | [Engine/Asset/include/Kite/AssetMetadata.hpp:9](../../Engine/Asset/include/Kite/AssetMetadata.hpp#L9) |
| `AssetMetadataSerializer` | `—` | [Engine/Asset/include/Kite/AssetMetadataSerializer.hpp:7](../../Engine/Asset/include/Kite/AssetMetadataSerializer.hpp#L7) |
| `KiteMeshSource` | `—` | [Engine/Asset/include/Kite/AssetSerializer.hpp:13](../../Engine/Asset/include/Kite/AssetSerializer.hpp#L13) |
| `KiteLoadedMesh` | `—` | [Engine/Asset/include/Kite/AssetSerializer.hpp:27](../../Engine/Asset/include/Kite/AssetSerializer.hpp#L27) |
| `KiteSubmeshSource` | `—` | [Engine/Asset/include/Kite/AssetSerializer.hpp:34](../../Engine/Asset/include/Kite/AssetSerializer.hpp#L34) |
| `KitePackagePart` | `—` | [Engine/Asset/include/Kite/AssetSerializer.hpp:52](../../Engine/Asset/include/Kite/AssetSerializer.hpp#L52) |
| `KiteLoadedPackage` | `—` | [Engine/Asset/include/Kite/AssetSerializer.hpp:61](../../Engine/Asset/include/Kite/AssetSerializer.hpp#L61) |
| `AssetSerializer` | `—` | [Engine/Asset/include/Kite/AssetSerializer.hpp:70](../../Engine/Asset/include/Kite/AssetSerializer.hpp#L70) |
| `AssetCompileResult` | `—` | [Engine/Asset/include/Kite/AssetSerializer.hpp:142](../../Engine/Asset/include/Kite/AssetSerializer.hpp#L142) |
| `TerrainAsset` | `—` | [Engine/Asset/include/Kite/TerrainAsset.hpp:12](../../Engine/Asset/include/Kite/TerrainAsset.hpp#L12) |
| `TextureDescriptor` | `—` | [Engine/Asset/include/Kite/TextureDescriptor.hpp:16](../../Engine/Asset/include/Kite/TextureDescriptor.hpp#L16) |
| `HeaderProps` | `—` | [Engine/Asset/src/AssetSerializer.cpp:387](../../Engine/Asset/src/AssetSerializer.cpp#L387) |
| `ObjGroupData` | `—` | [Engine/Asset/src/AssetSerializer.cpp:751](../../Engine/Asset/src/AssetSerializer.cpp#L751) |
| `RawPart` | `—` | [Engine/Asset/src/AssetSerializer.cpp:932](../../Engine/Asset/src/AssetSerializer.cpp#L932) |
| `RawPart` | `—` | [Engine/Asset/src/AssetSerializer.cpp:1146](../../Engine/Asset/src/AssetSerializer.cpp#L1146) |
| `AudioClip` | `—` | [Engine/Audio/include/Kite/AudioClip.hpp:15](../../Engine/Audio/include/Kite/AudioClip.hpp#L15) |
| `AudioEngineSpecification` | `—` | [Engine/Audio/include/Kite/AudioEngine.hpp:16](../../Engine/Audio/include/Kite/AudioEngine.hpp#L16) |
| `AudioEngine` | `—` | [Engine/Audio/include/Kite/AudioEngine.hpp:23](../../Engine/Audio/include/Kite/AudioEngine.hpp#L23) |
| `AudioListener` | `—` | [Engine/Audio/include/Kite/AudioListener.hpp:7](../../Engine/Audio/include/Kite/AudioListener.hpp#L7) |
| `AudioSource` | `—` | [Engine/Audio/include/Kite/AudioSource.hpp:25](../../Engine/Audio/include/Kite/AudioSource.hpp#L25) |
| `ApplicationSpecification` | `—` | [Engine/Core/include/Kite/Application.hpp:14](../../Engine/Core/include/Kite/Application.hpp#L14) |
| `Application` | `—` | [Engine/Core/include/Kite/Application.hpp:23](../../Engine/Core/include/Kite/Application.hpp#L23) |
| `ApplicationUIContext` | `—` | [Engine/Core/include/Kite/ApplicationUI.hpp:7](../../Engine/Core/include/Kite/ApplicationUI.hpp#L7) |
| `FileSystem` | `—` | [Engine/Core/include/Kite/FileSystem.hpp:11](../../Engine/Core/include/Kite/FileSystem.hpp#L11) |
| `JobHandle` | `—` | [Engine/Core/include/Kite/JobSystem.hpp:16](../../Engine/Core/include/Kite/JobSystem.hpp#L16) |
| `JobSystem` | `—` | [Engine/Core/include/Kite/JobSystem.hpp:32](../../Engine/Core/include/Kite/JobSystem.hpp#L32) |
| `LambdaTaskSet` | `public enki::ITaskSet` | [Engine/Core/include/Kite/JobSystem.hpp:92](../../Engine/Core/include/Kite/JobSystem.hpp#L92) |
| `LambdaRangeTaskSet` | `public enki::ITaskSet` | [Engine/Core/include/Kite/JobSystem.hpp:127](../../Engine/Core/include/Kite/JobSystem.hpp#L127) |
| `Layer` | `—` | [Engine/Core/include/Kite/Layer.hpp:9](../../Engine/Core/include/Kite/Layer.hpp#L9) |
| `LayerStack` | `—` | [Engine/Core/include/Kite/LayerStack.hpp:8](../../Engine/Core/include/Kite/LayerStack.hpp#L8) |
| `Log` | `—` | [Engine/Core/include/Kite/Log.hpp:7](../../Engine/Core/include/Kite/Log.hpp#L7) |
| `PackageHeader` | `—` | [Engine/Core/include/Kite/Package.hpp:14](../../Engine/Core/include/Kite/Package.hpp#L14) |
| `PackageEntry` | `—` | [Engine/Core/include/Kite/Package.hpp:26](../../Engine/Core/include/Kite/Package.hpp#L26) |
| `Package` | `—` | [Engine/Core/include/Kite/Package.hpp:37](../../Engine/Core/include/Kite/Package.hpp#L37) |
| `PackageWriter` | `—` | [Engine/Core/include/Kite/Package.hpp:74](../../Engine/Core/include/Kite/Package.hpp#L74) |
| `PendingEntry` | `—` | [Engine/Core/include/Kite/Package.hpp:87](../../Engine/Core/include/Kite/Package.hpp#L87) |
| `Timestep` | `—` | [Engine/Core/include/Kite/Timestep.hpp:6](../../Engine/Core/include/Kite/Timestep.hpp#L6) |
| `UUID` | `—` | [Engine/Core/include/Kite/UUID.hpp:6](../../Engine/Core/include/Kite/UUID.hpp#L6) |
| `JobSystemData` | `—` | [Engine/Core/src/JobSystem.cpp:10](../../Engine/Core/src/JobSystem.cpp#L10) |
| `AsyncLambdaTask` | `public enki::ITaskSet` | [Engine/Core/src/JobSystem.cpp:143](../../Engine/Core/src/JobSystem.cpp#L143) |
| `CharacterControllerSettings` | `—` | [Engine/Physics/include/Kite/CharacterController.hpp:21](../../Engine/Physics/include/Kite/CharacterController.hpp#L21) |
| `CharacterController` | `—` | [Engine/Physics/include/Kite/CharacterController.hpp:36](../../Engine/Physics/include/Kite/CharacterController.hpp#L36) |
| `CharacterContactListenerImpl` | `public JPH::CharacterContactListener` | [Engine/Physics/include/Kite/CharacterController.hpp:100](../../Engine/Physics/include/Kite/CharacterController.hpp#L100) |
| `JobSystemEnkiTS` | `public JPH::JobSystemWithBarrier` | [Engine/Physics/include/Kite/JobSystemEnkiTS.hpp:21](../../Engine/Physics/include/Kite/JobSystemEnkiTS.hpp#L21) |
| `EnkiJob` | `public Job` | [Engine/Physics/include/Kite/JobSystemEnkiTS.hpp:41](../../Engine/Physics/include/Kite/JobSystemEnkiTS.hpp#L41) |
| `EnkiTask` | `public enki::ITaskSet` | [Engine/Physics/include/Kite/JobSystemEnkiTS.hpp:47](../../Engine/Physics/include/Kite/JobSystemEnkiTS.hpp#L47) |
| `DebugLineVertex` | `—` | [Engine/PhysicsDebug/include/Kite/PhysicsDebugRenderer.hpp:17](../../Engine/PhysicsDebug/include/Kite/PhysicsDebugRenderer.hpp#L17) |
| `PhysicsDebugRenderer` | `public JPH::DebugRendererSimple` | [Engine/PhysicsDebug/include/Kite/PhysicsDebugRenderer.hpp:23](../../Engine/PhysicsDebug/include/Kite/PhysicsDebugRenderer.hpp#L23) |
| `PhysicsEngine` | `—` | [Engine/Physics/include/Kite/PhysicsEngine.hpp:6](../../Engine/Physics/include/Kite/PhysicsEngine.hpp#L6) |
| `ObjectLayerPairFilterImpl` | `public JPH::ObjectLayerPairFilter` | [Engine/Physics/include/Kite/PhysicsLayers.hpp:22](../../Engine/Physics/include/Kite/PhysicsLayers.hpp#L22) |
| `BPLayerInterfaceImpl` | `public JPH::BroadPhaseLayerInterface` | [Engine/Physics/include/Kite/PhysicsLayers.hpp:38](../../Engine/Physics/include/Kite/PhysicsLayers.hpp#L38) |
| `ObjectVsBroadPhaseLayerFilterImpl` | `public JPH::ObjectVsBroadPhaseLayerFilter` | [Engine/Physics/include/Kite/PhysicsLayers.hpp:69](../../Engine/Physics/include/Kite/PhysicsLayers.hpp#L69) |
| `PhysicsMaterial` | `—` | [Engine/Physics/include/Kite/PhysicsMaterial.hpp:13](../../Engine/Physics/include/Kite/PhysicsMaterial.hpp#L13) |
| `PhysicsSettings` | `—` | [Engine/Physics/include/Kite/PhysicsScene.hpp:25](../../Engine/Physics/include/Kite/PhysicsScene.hpp#L25) |
| `RayCastHit` | `—` | [Engine/Physics/include/Kite/PhysicsScene.hpp:34](../../Engine/Physics/include/Kite/PhysicsScene.hpp#L34) |
| `BoxBodyProps` | `—` | [Engine/Physics/include/Kite/PhysicsScene.hpp:40](../../Engine/Physics/include/Kite/PhysicsScene.hpp#L40) |
| `SphereBodyProps` | `—` | [Engine/Physics/include/Kite/PhysicsScene.hpp:51](../../Engine/Physics/include/Kite/PhysicsScene.hpp#L51) |
| `CylinderBodyProps` | `—` | [Engine/Physics/include/Kite/PhysicsScene.hpp:62](../../Engine/Physics/include/Kite/PhysicsScene.hpp#L62) |
| `ConeBodyProps` | `—` | [Engine/Physics/include/Kite/PhysicsScene.hpp:74](../../Engine/Physics/include/Kite/PhysicsScene.hpp#L74) |
| `PlaneBodyProps` | `—` | [Engine/Physics/include/Kite/PhysicsScene.hpp:86](../../Engine/Physics/include/Kite/PhysicsScene.hpp#L86) |
| `PhysicsDrawSettings` | `—` | [Engine/Physics/include/Kite/PhysicsScene.hpp:95](../../Engine/Physics/include/Kite/PhysicsScene.hpp#L95) |
| `PhysicsScene` | `—` | [Engine/Physics/include/Kite/PhysicsScene.hpp:105](../../Engine/Physics/include/Kite/PhysicsScene.hpp#L105) |
| `RHIDebugLineVertex` | `—` | [Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp:24](../../Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp#L24) |
| `RHIPhysicsDebugConstants` | `—` | [Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp:33](../../Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp#L33) |
| `JoltInitHelper` | `—` | [Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp:41](../../Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp#L41) |
| `RHIPhysicsDebugRenderer` | `private Internal::JoltInitHelper, public JPH::DebugRendererSimple` | [Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp:49](../../Engine/PhysicsDebug/include/Kite/RHIPhysicsDebugRenderer.hpp#L49) |
| `WindowResizeEvent` | `—` | [Engine/Platform/include/Kite/Events.hpp:8](../../Engine/Platform/include/Kite/Events.hpp#L8) |
| `WindowCloseEvent` | `—` | [Engine/Platform/include/Kite/Events.hpp:13](../../Engine/Platform/include/Kite/Events.hpp#L13) |
| `KeyPressedEvent` | `—` | [Engine/Platform/include/Kite/Events.hpp:16](../../Engine/Platform/include/Kite/Events.hpp#L16) |
| `KeyReleasedEvent` | `—` | [Engine/Platform/include/Kite/Events.hpp:21](../../Engine/Platform/include/Kite/Events.hpp#L21) |
| `MouseMovedEvent` | `—` | [Engine/Platform/include/Kite/Events.hpp:26](../../Engine/Platform/include/Kite/Events.hpp#L26) |
| `MouseScrolledEvent` | `—` | [Engine/Platform/include/Kite/Events.hpp:31](../../Engine/Platform/include/Kite/Events.hpp#L31) |
| `MouseButtonPressedEvent` | `—` | [Engine/Platform/include/Kite/Events.hpp:36](../../Engine/Platform/include/Kite/Events.hpp#L36) |
| `MouseButtonReleasedEvent` | `—` | [Engine/Platform/include/Kite/Events.hpp:40](../../Engine/Platform/include/Kite/Events.hpp#L40) |
| `InputContext` | `—` | [Engine/Platform/include/Kite/Input.hpp:9](../../Engine/Platform/include/Kite/Input.hpp#L9) |
| `Input` | `—` | [Engine/Platform/include/Kite/Input.hpp:22](../../Engine/Platform/include/Kite/Input.hpp#L22) |
| `FileDialogs` | `—` | [Engine/Platform/include/Kite/PlatformUtils.hpp:6](../../Engine/Platform/include/Kite/PlatformUtils.hpp#L6) |
| `WindowProps` | `—` | [Engine/Platform/include/Kite/Window.hpp:18](../../Engine/Platform/include/Kite/Window.hpp#L18) |
| `Window` | `—` | [Engine/Platform/include/Kite/Window.hpp:27](../../Engine/Platform/include/Kite/Window.hpp#L27) |
| `WindowData` | `—` | [Engine/Platform/include/Kite/Window.hpp:85](../../Engine/Platform/include/Kite/Window.hpp#L85) |
| `ProjectConfig` | `—` | [Engine/Project/include/Kite/Project.hpp:9](../../Engine/Project/include/Kite/Project.hpp#L9) |
| `Project` | `—` | [Engine/Project/include/Kite/Project.hpp:16](../../Engine/Project/include/Kite/Project.hpp#L16) |
| `ProjectSerializer` | `—` | [Engine/Project/include/Kite/ProjectSerializer.hpp:8](../../Engine/Project/include/Kite/ProjectSerializer.hpp#L8) |
| `BufferElement` | `—` | [Engine/Renderer/include/Kite/Buffer.hpp:34](../../Engine/Renderer/include/Kite/Buffer.hpp#L34) |
| `BufferLayout` | `—` | [Engine/Renderer/include/Kite/Buffer.hpp:60](../../Engine/Renderer/include/Kite/Buffer.hpp#L60) |
| `VertexBuffer` | `—` | [Engine/Renderer/include/Kite/Buffer.hpp:87](../../Engine/Renderer/include/Kite/Buffer.hpp#L87) |
| `IndexBuffer` | `—` | [Engine/Renderer/include/Kite/Buffer.hpp:106](../../Engine/Renderer/include/Kite/Buffer.hpp#L106) |
| `CubemapSpecification` | `—` | [Engine/Renderer/include/Kite/Cubemap.hpp:11](../../Engine/Renderer/include/Kite/Cubemap.hpp#L11) |
| `IBLMaps` | `—` | [Engine/Renderer/include/Kite/Cubemap.hpp:18](../../Engine/Renderer/include/Kite/Cubemap.hpp#L18) |
| `Cubemap` | `—` | [Engine/Renderer/include/Kite/Cubemap.hpp:25](../../Engine/Renderer/include/Kite/Cubemap.hpp#L25) |
| `FramebufferSpecification` | `—` | [Engine/Renderer/include/Kite/Framebuffer.hpp:7](../../Engine/Renderer/include/Kite/Framebuffer.hpp#L7) |
| `Framebuffer` | `—` | [Engine/Renderer/include/Kite/Framebuffer.hpp:14](../../Engine/Renderer/include/Kite/Framebuffer.hpp#L14) |
| `Material` | `—` | [Engine/Renderer/include/Kite/Material.hpp:14](../../Engine/Renderer/include/Kite/Material.hpp#L14) |
| `PerspectiveCamera` | `—` | [Engine/Renderer/include/Kite/PerspectiveCamera.hpp:12](../../Engine/Renderer/include/Kite/PerspectiveCamera.hpp#L12) |
| `PerspectiveCameraController` | `—` | [Engine/Renderer/include/Kite/PerspectiveCameraController.hpp:9](../../Engine/Renderer/include/Kite/PerspectiveCameraController.hpp#L9) |
| `MeshInfo` | `—` | [Engine/Renderer/include/Kite/PrimitiveMesh.hpp:9](../../Engine/Renderer/include/Kite/PrimitiveMesh.hpp#L9) |
| `PrimitiveMesh` | `—` | [Engine/Renderer/include/Kite/PrimitiveMesh.hpp:15](../../Engine/Renderer/include/Kite/PrimitiveMesh.hpp#L15) |
| `RenderCommand` | `—` | [Engine/Renderer/include/Kite/RenderCommand.hpp:11](../../Engine/Renderer/include/Kite/RenderCommand.hpp#L11) |
| `Shader` | `—` | [Engine/Renderer/include/Kite/Shader.hpp:9](../../Engine/Renderer/include/Kite/Shader.hpp#L9) |
| `ShadowMapSpecification` | `—` | [Engine/Renderer/include/Kite/ShadowMap.hpp:12](../../Engine/Renderer/include/Kite/ShadowMap.hpp#L12) |
| `ShadowMap` | `—` | [Engine/Renderer/include/Kite/ShadowMap.hpp:23](../../Engine/Renderer/include/Kite/ShadowMap.hpp#L23) |
| `SkinningPipeline` | `—` | [Engine/Renderer/include/Kite/SkinningPipeline.hpp:11](../../Engine/Renderer/include/Kite/SkinningPipeline.hpp#L11) |
| `SkyboxSpecification` | `—` | [Engine/Renderer/include/Kite/Skybox.hpp:18](../../Engine/Renderer/include/Kite/Skybox.hpp#L18) |
| `Skybox` | `—` | [Engine/Renderer/include/Kite/Skybox.hpp:36](../../Engine/Renderer/include/Kite/Skybox.hpp#L36) |
| `TextureSpecification` | `—` | [Engine/Renderer/include/Kite/Texture2D.hpp:28](../../Engine/Renderer/include/Kite/Texture2D.hpp#L28) |
| `Texture2D` | `—` | [Engine/Renderer/include/Kite/Texture2D.hpp:41](../../Engine/Renderer/include/Kite/Texture2D.hpp#L41) |
| `VertexArray` | `—` | [Engine/Renderer/include/Kite/VertexArray.hpp:8](../../Engine/Renderer/include/Kite/VertexArray.hpp#L8) |
| `OpenGLFramebuffer` | `public Framebuffer` | [Engine/Renderer/src/Framebuffer.cpp:7](../../Engine/Renderer/src/Framebuffer.cpp#L7) |
| `RHITextureBarrier` | `—` | [Engine/RHI/include/Kite/RHI/RHIBarrier.hpp:127](../../Engine/RHI/include/Kite/RHI/RHIBarrier.hpp#L127) |
| `RHIBufferBarrier` | `—` | [Engine/RHI/include/Kite/RHI/RHIBarrier.hpp:179](../../Engine/RHI/include/Kite/RHI/RHIBarrier.hpp#L179) |
| `RHIGlobalBarrier` | `—` | [Engine/RHI/include/Kite/RHI/RHIBarrier.hpp:201](../../Engine/RHI/include/Kite/RHI/RHIBarrier.hpp#L201) |
| `RHIBarrierGroup` | `—` | [Engine/RHI/include/Kite/RHI/RHIBarrier.hpp:224](../../Engine/RHI/include/Kite/RHI/RHIBarrier.hpp#L224) |
| `RHIBufferState` | `—` | [Engine/RHI/include/Kite/RHI/RHIBarrier.hpp:289](../../Engine/RHI/include/Kite/RHI/RHIBarrier.hpp#L289) |
| `RHIResourceStateTracker` | `—` | [Engine/RHI/include/Kite/RHI/RHIBarrier.hpp:294](../../Engine/RHI/include/Kite/RHI/RHIBarrier.hpp#L294) |
| `RHIBindlessRegistry` | `—` | [Engine/RHI/include/Kite/RHI/RHIBindless.hpp:18](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L18) |
| `RHIBufferDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIBuffer.hpp:60](../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L60) |
| `RHIBuffer` | `—` | [Engine/RHI/include/Kite/RHI/RHIBuffer.hpp:120](../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L120) |
| `RHIVideoMemoryInfo` | `—` | [Engine/RHI/include/Kite/RHI/RHIBuffer.hpp:175](../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L175) |
| `RHIMemoryManager` | `—` | [Engine/RHI/include/Kite/RHI/RHIBuffer.hpp:183](../../Engine/RHI/include/Kite/RHI/RHIBuffer.hpp#L183) |
| `RHICommandBuffer` | `—` | [Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp:21](../../Engine/RHI/include/Kite/RHI/RHICommandBuffer.hpp#L21) |
| `RHIAdapterInfo` | `—` | [Engine/RHI/include/Kite/RHI/RHICommon.hpp:38](../../Engine/RHI/include/Kite/RHI/RHICommon.hpp#L38) |
| `RHIDeviceCapabilities` | `—` | [Engine/RHI/include/Kite/RHI/RHICommon.hpp:52](../../Engine/RHI/include/Kite/RHI/RHICommon.hpp#L52) |
| `RHIDeviceDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHICommon.hpp:80](../../Engine/RHI/include/Kite/RHI/RHICommon.hpp#L80) |
| `RHIDescriptorPoolDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIDescriptorPool.hpp:15](../../Engine/RHI/include/Kite/RHI/RHIDescriptorPool.hpp#L15) |
| `RHIDescriptorPool` | `—` | [Engine/RHI/include/Kite/RHI/RHIDescriptorPool.hpp:38](../../Engine/RHI/include/Kite/RHI/RHIDescriptorPool.hpp#L38) |
| `NRIInterfaces` | `—` | [Engine/RHI/include/Kite/RHI/RHIDevice.hpp:16](../../Engine/RHI/include/Kite/RHI/RHIDevice.hpp#L16) |
| `RHIDevice` | `—` | [Engine/RHI/include/Kite/RHI/RHIDevice.hpp:24](../../Engine/RHI/include/Kite/RHI/RHIDevice.hpp#L24) |
| `GPUInstanceData` | `—` | [Engine/Renderer/include/Kite/RHIECSStreamer.hpp:26](../../Engine/Renderer/include/Kite/RHIECSStreamer.hpp#L26) |
| `GPUIndirectDrawCommand` | `—` | [Engine/Renderer/include/Kite/RHIECSStreamer.hpp:39](../../Engine/Renderer/include/Kite/RHIECSStreamer.hpp#L39) |
| `GPUIndirectDrawIndexedCommand` | `—` | [Engine/Renderer/include/Kite/RHIECSStreamer.hpp:47](../../Engine/Renderer/include/Kite/RHIECSStreamer.hpp#L47) |
| `RHIECSStreamResult` | `—` | [Engine/Renderer/include/Kite/RHIECSStreamer.hpp:57](../../Engine/Renderer/include/Kite/RHIECSStreamer.hpp#L57) |
| `RHIMeshBatchKey` | `—` | [Engine/Renderer/include/Kite/RHIECSStreamer.hpp:67](../../Engine/Renderer/include/Kite/RHIECSStreamer.hpp#L67) |
| `RHIMultiMeshBatch` | `—` | [Engine/Renderer/include/Kite/RHIECSStreamer.hpp:75](../../Engine/Renderer/include/Kite/RHIECSStreamer.hpp#L75) |
| `RHIECSStreamer` | `—` | [Engine/Renderer/include/Kite/RHIECSStreamer.hpp:80](../../Engine/Renderer/include/Kite/RHIECSStreamer.hpp#L80) |
| `RHIDirectionalLight` | `—` | [Engine/RHI/include/Kite/RHI/RHILight.hpp:37](../../Engine/RHI/include/Kite/RHI/RHILight.hpp#L37) |
| `RHIPointLight` | `—` | [Engine/RHI/include/Kite/RHI/RHILight.hpp:66](../../Engine/RHI/include/Kite/RHI/RHILight.hpp#L66) |
| `RHISpotLight` | `—` | [Engine/RHI/include/Kite/RHI/RHILight.hpp:102](../../Engine/RHI/include/Kite/RHI/RHILight.hpp#L102) |
| `RHIGPUDirectionalLight` | `—` | [Engine/RHI/include/Kite/RHI/RHILight.hpp:155](../../Engine/RHI/include/Kite/RHI/RHILight.hpp#L155) |
| `RHIGPUPointLight` | `—` | [Engine/RHI/include/Kite/RHI/RHILight.hpp:163](../../Engine/RHI/include/Kite/RHI/RHILight.hpp#L163) |
| `RHIGPUSpotLight` | `—` | [Engine/RHI/include/Kite/RHI/RHILight.hpp:171](../../Engine/RHI/include/Kite/RHI/RHILight.hpp#L171) |
| `RHIMultiLightBufferData` | `—` | [Engine/RHI/include/Kite/RHI/RHILight.hpp:179](../../Engine/RHI/include/Kite/RHI/RHILight.hpp#L179) |
| `RHIMultiLightBuffer` | `—` | [Engine/RHI/include/Kite/RHI/RHILight.hpp:196](../../Engine/RHI/include/Kite/RHI/RHILight.hpp#L196) |
| `RHIMaterialDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIMaterial.hpp:42](../../Engine/RHI/include/Kite/RHI/RHIMaterial.hpp#L42) |
| `RHIMaterial` | `—` | [Engine/RHI/include/Kite/RHI/RHIMaterial.hpp:68](../../Engine/RHI/include/Kite/RHI/RHIMaterial.hpp#L68) |
| `RHISubmesh` | `—` | [Engine/RHI/include/Kite/RHI/RHIMesh.hpp:16](../../Engine/RHI/include/Kite/RHI/RHIMesh.hpp#L16) |
| `RHIMesh` | `—` | [Engine/RHI/include/Kite/RHI/RHIMesh.hpp:26](../../Engine/RHI/include/Kite/RHI/RHIMesh.hpp#L26) |
| `RHIPipelineLayout` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:20](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L20) |
| `RHIRasterizerDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:58](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L58) |
| `RHIDepthStencilDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:68](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L68) |
| `RHIBlendAttachmentDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:77](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L77) |
| `RHIInputAssemblyDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:130](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L130) |
| `RHIVertexLayoutAttribute` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:136](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L136) |
| `RHIVertexStream` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:145](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L145) |
| `RHIVertexInputDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:151](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L151) |
| `RHIGraphicsPipelineDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:156](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L156) |
| `RHIComputePipelineDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:168](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L168) |
| `RHIPipelineCache` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:185](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L185) |
| `PipelineEntry` | `—` | [Engine/RHI/include/Kite/RHI/RHIPipeline.hpp:227](../../Engine/RHI/include/Kite/RHI/RHIPipeline.hpp#L227) |
| `RHISamplerDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHISampler.hpp:76](../../Engine/RHI/include/Kite/RHI/RHISampler.hpp#L76) |
| `RHISampler` | `—` | [Engine/RHI/include/Kite/RHI/RHISampler.hpp:167](../../Engine/RHI/include/Kite/RHI/RHISampler.hpp#L167) |
| `RHIShaderMacro` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:37](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L37) |
| `RHIShaderCompileDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:42](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L42) |
| `RHIShaderBytecode` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:58](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L58) |
| `RHIShaderVariable` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:92](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L92) |
| `RHIShaderConstantBuffer` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:98](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L98) |
| `RHIShaderResourceBinding` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:106](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L106) |
| `RHIVertexAttribute` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:115](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L115) |
| `RHIAutoPipelineLayout` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:122](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L122) |
| `DescriptorSetStorage` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:127](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L127) |
| `RHIShaderReflection` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:141](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L141) |
| `RHIShaderCompileResult` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:171](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L171) |
| `RHIShaderCompiler` | `—` | [Engine/RHI/include/Kite/RHI/RHIShader.hpp:181](../../Engine/RHI/include/Kite/RHI/RHIShader.hpp#L181) |
| `RHIStreamerDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIStreamer.hpp:26](../../Engine/RHI/include/Kite/RHI/RHIStreamer.hpp#L26) |
| `RHIStreamedBuffer` | `—` | [Engine/RHI/include/Kite/RHI/RHIStreamer.hpp:40](../../Engine/RHI/include/Kite/RHI/RHIStreamer.hpp#L40) |
| `RHIStreamChunk` | `—` | [Engine/RHI/include/Kite/RHI/RHIStreamer.hpp:48](../../Engine/RHI/include/Kite/RHI/RHIStreamer.hpp#L48) |
| `RHIStreamTextureDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHIStreamer.hpp:53](../../Engine/RHI/include/Kite/RHI/RHIStreamer.hpp#L53) |
| `RHIStreamer` | `—` | [Engine/RHI/include/Kite/RHI/RHIStreamer.hpp:71](../../Engine/RHI/include/Kite/RHI/RHIStreamer.hpp#L71) |
| `RHISurface` | `—` | [Engine/RHI/include/Kite/RHI/RHISurface.hpp:12](../../Engine/RHI/include/Kite/RHI/RHISurface.hpp#L12) |
| `RHISwapChainDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHISwapChain.hpp:11](../../Engine/RHI/include/Kite/RHI/RHISwapChain.hpp#L11) |
| `SwapChainTextureEntry` | `—` | [Engine/RHI/include/Kite/RHI/RHISwapChain.hpp:20](../../Engine/RHI/include/Kite/RHI/RHISwapChain.hpp#L20) |
| `FrameInFlight` | `—` | [Engine/RHI/include/Kite/RHI/RHISwapChain.hpp:26](../../Engine/RHI/include/Kite/RHI/RHISwapChain.hpp#L26) |
| `RHISwapChain` | `—` | [Engine/RHI/include/Kite/RHI/RHISwapChain.hpp:31](../../Engine/RHI/include/Kite/RHI/RHISwapChain.hpp#L31) |
| `RHIBackendConfig` | `—` | [Engine/RHI/include/Kite/RHI/RHISwitcher.hpp:11](../../Engine/RHI/include/Kite/RHI/RHISwitcher.hpp#L11) |
| `RHISwitcher` | `—` | [Engine/RHI/include/Kite/RHI/RHISwitcher.hpp:19](../../Engine/RHI/include/Kite/RHI/RHISwitcher.hpp#L19) |
| `RHITextureDesc` | `—` | [Engine/RHI/include/Kite/RHI/RHITexture.hpp:78](../../Engine/RHI/include/Kite/RHI/RHITexture.hpp#L78) |
| `RHITexture` | `—` | [Engine/RHI/include/Kite/RHI/RHITexture.hpp:134](../../Engine/RHI/include/Kite/RHI/RHITexture.hpp#L134) |
| `RHIObjectPushConstants` | `—` | [Engine/RHI/include/Kite/RHI/RHITransform.hpp:18](../../Engine/RHI/include/Kite/RHI/RHITransform.hpp#L18) |
| `RHISceneConstants` | `—` | [Engine/RHI/include/Kite/RHI/RHITransform.hpp:41](../../Engine/RHI/include/Kite/RHI/RHITransform.hpp#L41) |
| `RHIVertex3D` | `—` | [Engine/RHI/include/Kite/RHI/RHIVertexLayout.hpp:13](../../Engine/RHI/include/Kite/RHI/RHIVertexLayout.hpp#L13) |
| `RHISkinnedVertex3D` | `—` | [Engine/RHI/include/Kite/RHI/RHIVertexLayout.hpp:31](../../Engine/RHI/include/Kite/RHI/RHIVertexLayout.hpp#L31) |
| `FaceDef` | `—` | [Engine/RHI/src/RHIMesh.cpp:215](../../Engine/RHI/src/RHIMesh.cpp#L215) |
| `SmoothingGroup` | `—` | [Engine/RHI/src/RHIMesh.cpp:693](../../Engine/RHI/src/RHIMesh.cpp#L693) |
| `AssemblyNode` | `—` | [Engine/Scene/include/Kite/AssemblySerializer.hpp:17](../../Engine/Scene/include/Kite/AssemblySerializer.hpp#L17) |
| `AssemblyData` | `—` | [Engine/Scene/include/Kite/AssemblySerializer.hpp:31](../../Engine/Scene/include/Kite/AssemblySerializer.hpp#L31) |
| `AssemblySerializer` | `—` | [Engine/Scene/include/Kite/AssemblySerializer.hpp:38](../../Engine/Scene/include/Kite/AssemblySerializer.hpp#L38) |
| `CharacterVFXConfig` | `—` | [Engine/Scene/include/Kite/CharacterVFX.hpp:15](../../Engine/Scene/include/Kite/CharacterVFX.hpp#L15) |
| `CharacterVFX` | `—` | [Engine/Scene/include/Kite/CharacterVFX.hpp:37](../../Engine/Scene/include/Kite/CharacterVFX.hpp#L37) |
| `IDComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:39](../../Engine/Scene/include/Kite/Components.hpp#L39) |
| `TagComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:47](../../Engine/Scene/include/Kite/Components.hpp#L47) |
| `TransformComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:55](../../Engine/Scene/include/Kite/Components.hpp#L55) |
| `MeshInstance3D` | `—` | [Engine/Scene/include/Kite/Components.hpp:82](../../Engine/Scene/include/Kite/Components.hpp#L82) |
| `MaterialComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:108](../../Engine/Scene/include/Kite/Components.hpp#L108) |
| `CollisionShape3D` | `—` | [Engine/Scene/include/Kite/Components.hpp:639](../../Engine/Scene/include/Kite/Components.hpp#L639) |
| `RigidBody3D` | `—` | [Engine/Scene/include/Kite/Components.hpp:685](../../Engine/Scene/include/Kite/Components.hpp#L685) |
| `HierarchyComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:705](../../Engine/Scene/include/Kite/Components.hpp#L705) |
| `NativeScriptComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:719](../../Engine/Scene/include/Kite/Components.hpp#L719) |
| `VehicleComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:758](../../Engine/Scene/include/Kite/Components.hpp#L758) |
| `WheelComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:810](../../Engine/Scene/include/Kite/Components.hpp#L810) |
| `DirectionalLightComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:846](../../Engine/Scene/include/Kite/Components.hpp#L846) |
| `PointLightComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:887](../../Engine/Scene/include/Kite/Components.hpp#L887) |
| `SpotLightComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:898](../../Engine/Scene/include/Kite/Components.hpp#L898) |
| `CameraComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:913](../../Engine/Scene/include/Kite/Components.hpp#L913) |
| `SkyboxComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:929](../../Engine/Scene/include/Kite/Components.hpp#L929) |
| `AssemblyComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1005](../../Engine/Scene/include/Kite/Components.hpp#L1005) |
| `AudioListenerComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1015](../../Engine/Scene/include/Kite/Components.hpp#L1015) |
| `AudioSourceComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1023](../../Engine/Scene/include/Kite/Components.hpp#L1023) |
| `VehicleAudioComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1109](../../Engine/Scene/include/Kite/Components.hpp#L1109) |
| `SkeletalMeshComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1199](../../Engine/Scene/include/Kite/Components.hpp#L1199) |
| `AnimatorComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1216](../../Engine/Scene/include/Kite/Components.hpp#L1216) |
| `CharacterControllerComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1260](../../Engine/Scene/include/Kite/Components.hpp#L1260) |
| `ParticleEmitterStack` | `—` | [Engine/Scene/include/Kite/Components.hpp:1326](../../Engine/Scene/include/Kite/Components.hpp#L1326) |
| `ParticleEmitterComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1351](../../Engine/Scene/include/Kite/Components.hpp#L1351) |
| `VehicleVFXComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1523](../../Engine/Scene/include/Kite/Components.hpp#L1523) |
| `CharacterVFXComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1554](../../Engine/Scene/include/Kite/Components.hpp#L1554) |
| `UICanvasComponent` | `—` | [Engine/Scene/include/Kite/Components.hpp:1587](../../Engine/Scene/include/Kite/Components.hpp#L1587) |
| `Entity` | `—` | [Engine/Scene/include/Kite/Entity.hpp:14](../../Engine/Scene/include/Kite/Entity.hpp#L14) |
| `ParallelECS` | `—` | [Engine/Scene/include/Kite/ParallelECS.hpp:17](../../Engine/Scene/include/Kite/ParallelECS.hpp#L17) |
| `CommandBuffer` | `—` | [Engine/Scene/include/Kite/ParallelECS.hpp:146](../../Engine/Scene/include/Kite/ParallelECS.hpp#L146) |
| `always_false` | `std::false_type` | [Engine/Scene/include/Kite/ParallelECS.hpp:214](../../Engine/Scene/include/Kite/ParallelECS.hpp#L214) |
| `RHIMeshRegistry` | `—` | [Engine/Scene/include/Kite/RHIMeshRegistry.hpp:12](../../Engine/Scene/include/Kite/RHIMeshRegistry.hpp#L12) |
| `RHIObjectIDPushConstants` | `—` | [Engine/Scene/include/Kite/RHIObjectPicker.hpp:22](../../Engine/Scene/include/Kite/RHIObjectPicker.hpp#L22) |
| `RHIObjectPicker` | `—` | [Engine/Scene/include/Kite/RHIObjectPicker.hpp:32](../../Engine/Scene/include/Kite/RHIObjectPicker.hpp#L32) |
| `RHISkyboxConstants` | `—` | [Engine/Scene/include/Kite/RHISceneRenderer.hpp:32](../../Engine/Scene/include/Kite/RHISceneRenderer.hpp#L32) |
| `RHIToneMappingConstants` | `—` | [Engine/Scene/include/Kite/RHISceneRenderer.hpp:45](../../Engine/Scene/include/Kite/RHISceneRenderer.hpp#L45) |
| `RHIFXAAConstants` | `—` | [Engine/Scene/include/Kite/RHISceneRenderer.hpp:53](../../Engine/Scene/include/Kite/RHISceneRenderer.hpp#L53) |
| `RHISceneRenderer` | `—` | [Engine/Scene/include/Kite/RHISceneRenderer.hpp:60](../../Engine/Scene/include/Kite/RHISceneRenderer.hpp#L60) |
| `RuntimeVehicleData` | `—` | [Engine/Scene/include/Kite/Scene.hpp:27](../../Engine/Scene/include/Kite/Scene.hpp#L27) |
| `Scene` | `—` | [Engine/Scene/include/Kite/Scene.hpp:33](../../Engine/Scene/include/Kite/Scene.hpp#L33) |
| `SceneRenderSettings` | `—` | [Engine/Scene/include/Kite/SceneRenderer.hpp:20](../../Engine/Scene/include/Kite/SceneRenderer.hpp#L20) |
| `SceneRenderer` | `—` | [Engine/Scene/include/Kite/SceneRenderer.hpp:40](../../Engine/Scene/include/Kite/SceneRenderer.hpp#L40) |
| `SceneSerializerContext` | `—` | [Engine/Scene/include/Kite/SceneSerializer.hpp:16](../../Engine/Scene/include/Kite/SceneSerializer.hpp#L16) |
| `SceneSerializer` | `—` | [Engine/Scene/include/Kite/SceneSerializer.hpp:27](../../Engine/Scene/include/Kite/SceneSerializer.hpp#L27) |
| `ScriptableEntity` | `—` | [Engine/Scene/include/Kite/ScriptableEntity.hpp:7](../../Engine/Scene/include/Kite/ScriptableEntity.hpp#L7) |
| `CompilerDiagnostic` | `—` | [Engine/Scene/include/Kite/ScriptCompiler.hpp:21](../../Engine/Scene/include/Kite/ScriptCompiler.hpp#L21) |
| `CompilationResult` | `—` | [Engine/Scene/include/Kite/ScriptCompiler.hpp:32](../../Engine/Scene/include/Kite/ScriptCompiler.hpp#L32) |
| `ScriptCompiler` | `—` | [Engine/Scene/include/Kite/ScriptCompiler.hpp:48](../../Engine/Scene/include/Kite/ScriptCompiler.hpp#L48) |
| `ScriptField` | `—` | [Engine/Scene/include/Kite/ScriptField.hpp:22](../../Engine/Scene/include/Kite/ScriptField.hpp#L22) |
| `ScriptFieldRegistry` | `—` | [Engine/Scene/include/Kite/ScriptField.hpp:41](../../Engine/Scene/include/Kite/ScriptField.hpp#L41) |
| `HotReloadResult` | `—` | [Engine/Scene/include/Kite/ScriptHotReloadManager.hpp:12](../../Engine/Scene/include/Kite/ScriptHotReloadManager.hpp#L12) |
| `ScriptHotReloadManager` | `—` | [Engine/Scene/include/Kite/ScriptHotReloadManager.hpp:28](../../Engine/Scene/include/Kite/ScriptHotReloadManager.hpp#L28) |
| `ScriptMetadata` | `—` | [Engine/Scene/include/Kite/ScriptModule.hpp:22](../../Engine/Scene/include/Kite/ScriptModule.hpp#L22) |
| `ScriptModuleRegistry` | `—` | [Engine/Scene/include/Kite/ScriptModule.hpp:35](../../Engine/Scene/include/Kite/ScriptModule.hpp#L35) |
| `ScriptRegistry` | `—` | [Engine/Scene/include/Kite/ScriptRegistry.hpp:14](../../Engine/Scene/include/Kite/ScriptRegistry.hpp#L14) |
| `RawAssemblyEntity` | `—` | [Engine/Scene/src/AssemblySerializer.cpp:377](../../Engine/Scene/src/AssemblySerializer.cpp#L377) |
| `VSInput` | `—` | [Engine/Scene/src/RHISceneRenderer.cpp:44](../../Engine/Scene/src/RHISceneRenderer.cpp#L44) |
| `PSInput` | `—` | [Engine/Scene/src/RHISceneRenderer.cpp:52](../../Engine/Scene/src/RHISceneRenderer.cpp#L52) |
| `DrawItem` | `—` | [Engine/Scene/src/RHISceneRenderer.cpp:1250](../../Engine/Scene/src/RHISceneRenderer.cpp#L1250) |
| `PointLight` | `—` | [Engine/Scene/src/SceneRenderer.cpp:105](../../Engine/Scene/src/SceneRenderer.cpp#L105) |
| `SpotLight` | `—` | [Engine/Scene/src/SceneRenderer.cpp:111](../../Engine/Scene/src/SceneRenderer.cpp#L111) |
| `PendingHierarchy` | `—` | [Engine/Scene/src/SceneSerializer.cpp:573](../../Engine/Scene/src/SceneSerializer.cpp#L573) |
| `AssemblyEditorPanel` | `—` | [Engine/UI/include/Kite/AssemblyEditorPanel.hpp:15](../../Engine/UI/include/Kite/AssemblyEditorPanel.hpp#L15) |
| `AssetPreviewPanel` | `—` | [Engine/UI/include/Kite/AssetPreviewPanel.hpp:24](../../Engine/UI/include/Kite/AssetPreviewPanel.hpp#L24) |
| `AssetCachedMeta` | `—` | [Engine/UI/include/Kite/AssetThumbnailManager.hpp:19](../../Engine/UI/include/Kite/AssetThumbnailManager.hpp#L19) |
| `AssetThumbnailManager` | `—` | [Engine/UI/include/Kite/AssetThumbnailManager.hpp:34](../../Engine/UI/include/Kite/AssetThumbnailManager.hpp#L34) |
| `ConsoleMessage` | `—` | [Engine/UI/include/Kite/ConsolePanel.hpp:11](../../Engine/UI/include/Kite/ConsolePanel.hpp#L11) |
| `EditorConsoleSink` | `public spdlog::sinks::base_sink<std::mutex>` | [Engine/UI/include/Kite/ConsolePanel.hpp:18](../../Engine/UI/include/Kite/ConsolePanel.hpp#L18) |
| `ConsolePanel` | `—` | [Engine/UI/include/Kite/ConsolePanel.hpp:35](../../Engine/UI/include/Kite/ConsolePanel.hpp#L35) |
| `ContentBrowserPanel` | `—` | [Engine/UI/include/Kite/ContentBrowserPanel.hpp:13](../../Engine/UI/include/Kite/ContentBrowserPanel.hpp#L13) |
| `CurveEditorWidget` | `—` | [Engine/UI/include/Kite/CurveEditorWidget.hpp:8](../../Engine/UI/include/Kite/CurveEditorWidget.hpp#L8) |
| `TelemetryData` | `—` | [Engine/UI/include/Kite/DebugPanel.hpp:7](../../Engine/UI/include/Kite/DebugPanel.hpp#L7) |
| `DebugPanel` | `—` | [Engine/UI/include/Kite/DebugPanel.hpp:43](../../Engine/UI/include/Kite/DebugPanel.hpp#L43) |
| `HLSLStudioPanel` | `—` | [Engine/UI/include/Kite/HLSLStudioPanel.hpp:18](../../Engine/UI/include/Kite/HLSLStudioPanel.hpp#L18) |
| `ImGuiLayer` | `public ApplicationUIContext` | [Engine/UI/include/Kite/ImGuiLayer.hpp:38](../../Engine/UI/include/Kite/ImGuiLayer.hpp#L38) |
| `RHIViewportDesc` | `—` | [Engine/UI/include/Kite/RHIViewportDescriptor.hpp:11](../../Engine/UI/include/Kite/RHIViewportDescriptor.hpp#L11) |
| `RHIViewportDescriptor` | `—` | [Engine/UI/include/Kite/RHIViewportDescriptor.hpp:20](../../Engine/UI/include/Kite/RHIViewportDescriptor.hpp#L20) |
| `SceneHierarchyPanel` | `—` | [Engine/UI/include/Kite/SceneHierarchyPanel.hpp:28](../../Engine/UI/include/Kite/SceneHierarchyPanel.hpp#L28) |
| `Canvas2DStats` | `—` | [Engine/UI/include/Kite/UI/Canvas2D.hpp:11](../../Engine/UI/include/Kite/UI/Canvas2D.hpp#L11) |
| `Canvas2D` | `—` | [Engine/UI/include/Kite/UI/Canvas2D.hpp:18](../../Engine/UI/include/Kite/UI/Canvas2D.hpp#L18) |
| `RectTransform` | `—` | [Engine/UI/include/Kite/UI/RectTransform.hpp:11](../../Engine/UI/include/Kite/UI/RectTransform.hpp#L11) |
| `RectTransformGizmoSettings` | `—` | [Engine/UI/include/Kite/UI/RectTransformGizmo.hpp:27](../../Engine/UI/include/Kite/UI/RectTransformGizmo.hpp#L27) |
| `RectTransformGizmo` | `—` | [Engine/UI/include/Kite/UI/RectTransformGizmo.hpp:45](../../Engine/UI/include/Kite/UI/RectTransformGizmo.hpp#L45) |
| `UIDataContext` | `—` | [Engine/UI/include/Kite/UI/UIDataContext.hpp:14](../../Engine/UI/include/Kite/UI/UIDataContext.hpp#L14) |
| `UIPropertyBinding` | `—` | [Engine/UI/include/Kite/UI/UIDocument.hpp:17](../../Engine/UI/include/Kite/UI/UIDocument.hpp#L17) |
| `UIDocument` | `—` | [Engine/UI/include/Kite/UI/UIDocument.hpp:31](../../Engine/UI/include/Kite/UI/UIDocument.hpp#L31) |
| `GlyphMetrics` | `—` | [Engine/UI/include/Kite/UI/UIFont.hpp:10](../../Engine/UI/include/Kite/UI/UIFont.hpp#L10) |
| `UIFont` | `—` | [Engine/UI/include/Kite/UI/UIFont.hpp:17](../../Engine/UI/include/Kite/UI/UIFont.hpp#L17) |
| `UINode` | `—` | [Engine/UI/include/Kite/UI/UINode.hpp:13](../../Engine/UI/include/Kite/UI/UINode.hpp#L13) |
| `UICanvasNode` | `public UINode` | [Engine/UI/include/Kite/UI/UINode.hpp:56](../../Engine/UI/include/Kite/UI/UINode.hpp#L56) |
| `UIRectangleNode` | `public UINode` | [Engine/UI/include/Kite/UI/UINode.hpp:74](../../Engine/UI/include/Kite/UI/UINode.hpp#L74) |
| `UITextNode` | `public UINode` | [Engine/UI/include/Kite/UI/UINode.hpp:84](../../Engine/UI/include/Kite/UI/UINode.hpp#L84) |
| `UIImageNode` | `public UINode` | [Engine/UI/include/Kite/UI/UINode.hpp:99](../../Engine/UI/include/Kite/UI/UINode.hpp#L99) |
| `UIProgressBarNode` | `public UINode` | [Engine/UI/include/Kite/UI/UINode.hpp:110](../../Engine/UI/include/Kite/UI/UINode.hpp#L110) |
| `UIRadialGaugeNode` | `public UINode` | [Engine/UI/include/Kite/UI/UINode.hpp:124](../../Engine/UI/include/Kite/UI/UINode.hpp#L124) |
| `UIBoxContainerNode` | `public UINode` | [Engine/UI/include/Kite/UI/UINode.hpp:140](../../Engine/UI/include/Kite/UI/UINode.hpp#L140) |
| `UIButtonNode` | `public UIRectangleNode` | [Engine/UI/include/Kite/UI/UINode.hpp:155](../../Engine/UI/include/Kite/UI/UINode.hpp#L155) |
| `UIParser` | `—` | [Engine/UI/include/Kite/UI/UIParser.hpp:8](../../Engine/UI/include/Kite/UI/UIParser.hpp#L8) |
| `UIRect` | `—` | [Engine/UI/include/Kite/UI/UITypes.hpp:31](../../Engine/UI/include/Kite/UI/UITypes.hpp#L31) |
| `UIStyle` | `—` | [Engine/UI/include/Kite/UI/UITypes.hpp:52](../../Engine/UI/include/Kite/UI/UITypes.hpp#L52) |
| `UIVertex` | `—` | [Engine/UI/include/Kite/UI/UITypes.hpp:59](../../Engine/UI/include/Kite/UI/UITypes.hpp#L59) |
| `UICanvasDesignerPanel` | `—` | [Engine/UI/include/Kite/UICanvasDesignerPanel.hpp:12](../../Engine/UI/include/Kite/UICanvasDesignerPanel.hpp#L12) |
| `UICanvasMapping` | `—` | [Engine/UI/include/Kite/UICanvasImGuiRenderer.hpp:8](../../Engine/UI/include/Kite/UICanvasImGuiRenderer.hpp#L8) |
| `UICanvasImGuiRenderer` | `—` | [Engine/UI/include/Kite/UICanvasImGuiRenderer.hpp:22](../../Engine/UI/include/Kite/UICanvasImGuiRenderer.hpp#L22) |
| `UIWidgetDescriptor` | `—` | [Engine/UI/include/Kite/UIPalettePanel.hpp:25](../../Engine/UI/include/Kite/UIPalettePanel.hpp#L25) |
| `UIPalettePanel` | `—` | [Engine/UI/include/Kite/UIPalettePanel.hpp:35](../../Engine/UI/include/Kite/UIPalettePanel.hpp#L35) |
| `VFXEditorPanel` | `—` | [Engine/UI/include/Kite/VFXEditorPanel.hpp:21](../../Engine/UI/include/Kite/VFXEditorPanel.hpp#L21) |
| `GLStateScope` | `—` | [Engine/UI/src/AssetThumbnailManager.cpp:485](../../Engine/UI/src/AssetThumbnailManager.cpp#L485) |
| `DisplayEntry` | `—` | [Engine/UI/src/ConsolePanel.cpp:177](../../Engine/UI/src/ConsolePanel.cpp#L177) |
| `AssetVisualMeta` | `—` | [Engine/UI/src/ContentBrowserPanel.cpp:59](../../Engine/UI/src/ContentBrowserPanel.cpp#L59) |
| `AvailableItem` | `—` | [Engine/UI/src/EntityInspector.cpp:2500](../../Engine/UI/src/EntityInspector.cpp#L2500) |
| `TextEditCallbackData` | `—` | [Engine/UI/src/HLSLStudioPanel.cpp:375](../../Engine/UI/src/HLSLStudioPanel.cpp#L375) |
| `VulkanDispatchTable` | `—` | [Engine/UI/src/ImGuiLayer.cpp:47](../../Engine/UI/src/ImGuiLayer.cpp#L47) |
| `ImGuiLoaderContext` | `—` | [Engine/UI/src/ImGuiLayer.cpp:486](../../Engine/UI/src/ImGuiLayer.cpp#L486) |
| `CanvasViewportMapping` | `—` | [Engine/UI/src/RectTransformGizmo.cpp:16](../../Engine/UI/src/RectTransformGizmo.cpp#L16) |
| `Vehicle` | `—` | `Engine/Vehicle/include/Kite/Vehicle.hpp:18` (historical path; unavailable in this checkout) |
| `VehicleAudioConfig` | `—` | `Engine/Vehicle/include/Kite/VehicleAudio.hpp:14` (historical path; unavailable in this checkout) |
| `VehicleAudio` | `—` | `Engine/Vehicle/include/Kite/VehicleAudio.hpp:47` (historical path; unavailable in this checkout) |
| `WheelConfig` | `—` | `Engine/Vehicle/include/Kite/VehicleConfig.hpp:17` (historical path; unavailable in this checkout) |
| `VehicleConfig` | `—` | `Engine/Vehicle/include/Kite/VehicleConfig.hpp:33` (historical path; unavailable in this checkout) |
| `WheelTelemetryData` | `—` | `Engine/Vehicle/include/Kite/VehicleTelemetry.hpp:7` (historical path; unavailable in this checkout) |
| `VehicleTelemetryData` | `—` | `Engine/Vehicle/include/Kite/VehicleTelemetry.hpp:17` (historical path; unavailable in this checkout) |
| `VehicleVFXConfig` | `—` | `Engine/Vehicle/include/Kite/VehicleVFX.hpp:26` (historical path; unavailable in this checkout) |
| `VehicleVFX` | `—` | `Engine/Vehicle/include/Kite/VehicleVFX.hpp:62` (historical path; unavailable in this checkout) |
| `CurlNoiseConfig` | `—` | [Engine/VFX/include/Kite/CurlNoise.hpp:8](../../Engine/VFX/include/Kite/CurlNoise.hpp#L8) |
| `CurlNoise` | `—` | [Engine/VFX/include/Kite/CurlNoise.hpp:18](../../Engine/VFX/include/Kite/CurlNoise.hpp#L18) |
| `ParticleCollisionPlane` | `—` | [Engine/VFX/include/Kite/ParticleCollision.hpp:10](../../Engine/VFX/include/Kite/ParticleCollision.hpp#L10) |
| `ParticleCollisionBox` | `—` | [Engine/VFX/include/Kite/ParticleCollision.hpp:28](../../Engine/VFX/include/Kite/ParticleCollision.hpp#L28) |
| `ParticleCollisionConfig` | `—` | [Engine/VFX/include/Kite/ParticleCollision.hpp:49](../../Engine/VFX/include/Kite/ParticleCollision.hpp#L49) |
| `ParticleCollisionSolver` | `—` | [Engine/VFX/include/Kite/ParticleCollision.hpp:62](../../Engine/VFX/include/Kite/ParticleCollision.hpp#L62) |
| `ParticleEmitterShape` | `—` | [Engine/VFX/include/Kite/ParticleEmitter.hpp:11](../../Engine/VFX/include/Kite/ParticleEmitter.hpp#L11) |
| `ParticleEmitterConfig` | `—` | [Engine/VFX/include/Kite/ParticleEmitter.hpp:23](../../Engine/VFX/include/Kite/ParticleEmitter.hpp#L23) |
| `ParticleEmitterSerializer` | `—` | [Engine/VFX/include/Kite/ParticleEmitterSerializer.hpp:9](../../Engine/VFX/include/Kite/ParticleEmitterSerializer.hpp#L9) |
| `ParticleForceField` | `—` | [Engine/VFX/include/Kite/ParticleForceField.hpp:22](../../Engine/VFX/include/Kite/ParticleForceField.hpp#L22) |
| `ParticleForceFieldManager` | `—` | [Engine/VFX/include/Kite/ParticleForceField.hpp:57](../../Engine/VFX/include/Kite/ParticleForceField.hpp#L57) |
| `ParticleSpawnData` | `—` | [Engine/VFX/include/Kite/ParticlePool.hpp:9](../../Engine/VFX/include/Kite/ParticlePool.hpp#L9) |
| `ParticlePool` | `—` | [Engine/VFX/include/Kite/ParticlePool.hpp:25](../../Engine/VFX/include/Kite/ParticlePool.hpp#L25) |
| `ParticleInstanceVertex` | `—` | [Engine/VFX/include/Kite/ParticleRenderer.hpp:17](../../Engine/VFX/include/Kite/ParticleRenderer.hpp#L17) |
| `ParticlePointLight` | `—` | [Engine/VFX/include/Kite/ParticleRenderer.hpp:28](../../Engine/VFX/include/Kite/ParticleRenderer.hpp#L28) |
| `ParticleLightEnvironment` | `—` | [Engine/VFX/include/Kite/ParticleRenderer.hpp:35](../../Engine/VFX/include/Kite/ParticleRenderer.hpp#L35) |
| `ParticleRenderer` | `—` | [Engine/VFX/include/Kite/ParticleRenderer.hpp:42](../../Engine/VFX/include/Kite/ParticleRenderer.hpp#L42) |
| `ParticleSystem` | `—` | [Engine/VFX/include/Kite/ParticleSystem.hpp:11](../../Engine/VFX/include/Kite/ParticleSystem.hpp#L11) |
| `RHIParticleConstants` | `—` | [Engine/VFX/include/Kite/RHIParticleRenderer.hpp:29](../../Engine/VFX/include/Kite/RHIParticleRenderer.hpp#L29) |
| `RHIParticleRenderer` | `—` | [Engine/VFX/include/Kite/RHIParticleRenderer.hpp:53](../../Engine/VFX/include/Kite/RHIParticleRenderer.hpp#L53) |
| `FloatRange` | `—` | [Engine/VFX/include/Kite/VFXCommon.hpp:42](../../Engine/VFX/include/Kite/VFXCommon.hpp#L42) |
| `ParticleBurst` | `—` | [Engine/VFX/include/Kite/VFXCommon.hpp:56](../../Engine/VFX/include/Kite/VFXCommon.hpp#L56) |
| `CurveKeyframe` | `—` | [Engine/VFX/include/Kite/VFXCommon.hpp:96](../../Engine/VFX/include/Kite/VFXCommon.hpp#L96) |
| `FloatCurve` | `—` | [Engine/VFX/include/Kite/VFXCommon.hpp:101](../../Engine/VFX/include/Kite/VFXCommon.hpp#L101) |
| `GradientColorKey` | `—` | [Engine/VFX/include/Kite/VFXCommon.hpp:184](../../Engine/VFX/include/Kite/VFXCommon.hpp#L184) |
| `GradientAlphaKey` | `—` | [Engine/VFX/include/Kite/VFXCommon.hpp:189](../../Engine/VFX/include/Kite/VFXCommon.hpp#L189) |
| `ColorGradient` | `—` | [Engine/VFX/include/Kite/VFXCommon.hpp:194](../../Engine/VFX/include/Kite/VFXCommon.hpp#L194) |
| `SubEmitterConfig` | `—` | [Engine/VFX/include/Kite/VFXCommon.hpp:326](../../Engine/VFX/include/Kite/VFXCommon.hpp#L326) |
| `VFXRandom` | `—` | [Engine/VFX/include/Kite/VFXCommon.hpp:339](../../Engine/VFX/include/Kite/VFXCommon.hpp#L339) |
| `SplineNode` | `—` | [Plugins/Spline/include/KiteSpline/Curve3D.hpp:16](../../Plugins/Spline/include/KiteSpline/Curve3D.hpp#L16) |
| `SplineFrame` | `—` | [Plugins/Spline/include/KiteSpline/Curve3D.hpp:30](../../Plugins/Spline/include/KiteSpline/Curve3D.hpp#L30) |
| `ArcLengthSample` | `—` | [Plugins/Spline/include/KiteSpline/Curve3D.hpp:40](../../Plugins/Spline/include/KiteSpline/Curve3D.hpp#L40) |
| `Curve3D` | `—` | [Plugins/Spline/include/KiteSpline/Curve3D.hpp:46](../../Plugins/Spline/include/KiteSpline/Curve3D.hpp#L46) |
| `SplineComponent` | `—` | [Plugins/Spline/include/KiteSpline/SplineComponent.hpp:11](../../Plugins/Spline/include/KiteSpline/SplineComponent.hpp#L11) |
| `SplineEditor` | `—` | [Plugins/Spline/include/KiteSpline/SplineEditor.hpp:9](../../Plugins/Spline/include/KiteSpline/SplineEditor.hpp#L9) |
| `SplinePlugin` | `—` | [Plugins/Spline/include/KiteSpline/SplinePlugin.hpp:6](../../Plugins/Spline/include/KiteSpline/SplinePlugin.hpp#L6) |
| `SplineSerializer` | `—` | [Plugins/Spline/include/KiteSpline/SplineSerializer.hpp:9](../../Plugins/Spline/include/KiteSpline/SplineSerializer.hpp#L9) |
| `TrackMeshData` | `—` | [Plugins/Spline/include/KiteSpline/TrackGenerator.hpp:13](../../Plugins/Spline/include/KiteSpline/TrackGenerator.hpp#L13) |
| `TrackGenerator` | `—` | [Plugins/Spline/include/KiteSpline/TrackGenerator.hpp:23](../../Plugins/Spline/include/KiteSpline/TrackGenerator.hpp#L23) |
| `ProfilePoint` | `—` | [Plugins/Spline/src/TrackGenerator.cpp:15](../../Plugins/Spline/src/TrackGenerator.cpp#L15) |
| `TerrainVertex` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainChunk.hpp:11](../../Plugins/Terrain/include/KiteTerrain/TerrainChunk.hpp#L11) |
| `TerrainChunk` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainChunk.hpp:18](../../Plugins/Terrain/include/KiteTerrain/TerrainChunk.hpp#L18) |
| `TerrainCollider` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainCollider.hpp:9](../../Plugins/Terrain/include/KiteTerrain/TerrainCollider.hpp#L9) |
| `TerrainComponent` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainComponent.hpp:13](../../Plugins/Terrain/include/KiteTerrain/TerrainComponent.hpp#L13) |
| `TerrainSplatLayers` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainData.hpp:10](../../Plugins/Terrain/include/KiteTerrain/TerrainData.hpp#L10) |
| `TerrainData` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainData.hpp:17](../../Plugins/Terrain/include/KiteTerrain/TerrainData.hpp#L17) |
| `TerrainEditor` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainEditor.hpp:10](../../Plugins/Terrain/include/KiteTerrain/TerrainEditor.hpp#L10) |
| `TerrainMesh` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainMesh.hpp:11](../../Plugins/Terrain/include/KiteTerrain/TerrainMesh.hpp#L11) |
| `TerrainPlugin` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainPlugin.hpp:8](../../Plugins/Terrain/include/KiteTerrain/TerrainPlugin.hpp#L8) |
| `SculptSettings` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainSculptor.hpp:25](../../Plugins/Terrain/include/KiteTerrain/TerrainSculptor.hpp#L25) |
| `SculptResult` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainSculptor.hpp:34](../../Plugins/Terrain/include/KiteTerrain/TerrainSculptor.hpp#L34) |
| `TerrainSculptor` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainSculptor.hpp:40](../../Plugins/Terrain/include/KiteTerrain/TerrainSculptor.hpp#L40) |
| `TerrainSerializer` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainSerializer.hpp:9](../../Plugins/Terrain/include/KiteTerrain/TerrainSerializer.hpp#L9) |
| `CarveSettings` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainSplineCarver.hpp:9](../../Plugins/Terrain/include/KiteTerrain/TerrainSplineCarver.hpp#L9) |
| `TerrainSplineCarver` | `—` | [Plugins/Terrain/include/KiteTerrain/TerrainSplineCarver.hpp:16](../../Plugins/Terrain/include/KiteTerrain/TerrainSplineCarver.hpp#L16) |
| `CanvasItem` | `—` | [Runtime/src/RuntimeLayer.cpp:380](../../Runtime/src/RuntimeLayer.cpp#L380) |
| `RuntimeLayer` | `public Layer` | [Runtime/src/RuntimeLayer.hpp:23](../../Runtime/src/RuntimeLayer.hpp#L23) |
| `CarController` | `public Kite::ScriptableEntity` | `Samples/TestProject/assets/scripts/CarController.hpp:11` (historical path; unavailable in this checkout) |
| `RacingHUD` | `public Kite::ScriptableEntity` | `Samples/TestProject/assets/scripts/RacingHUD.hpp:16` (historical path; unavailable in this checkout) |
| `VehicleChaseCamera` | `public Kite::ScriptableEntity` | `Samples/TestProject/assets/scripts/VehicleChaseCamera.hpp:23` (historical path; unavailable in this checkout) |
