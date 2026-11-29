add_library(AxleScene STATIC
    src/Scene.cpp
    src/ScriptableEntity.cpp
    src/RuntimeEntity.cpp
    src/RuntimeComponentCodec.cpp
    src/SceneComponentCodecs.cpp
    src/ScenePhysicsBridge.cpp
    src/SceneAudioBridge.cpp
    src/SceneScriptBridge.cpp
    src/SceneCharacterBridge.cpp
    src/SceneAnimationSystem.cpp
    src/SceneUISystem.cpp
    src/CameraDirector.cpp
    src/MeshResourceResolver.cpp
    src/AnimationSceneBinding.cpp
    src/SceneSerializer.cpp
    src/PrefabSerializer.cpp
    src/PrefabComposer.cpp
    src/SceneTransactionHistory.cpp
    src/MaterialComponentCodec.cpp
    src/ScriptRegistry.cpp
    src/ScriptHotReloadManager.cpp
    src/CharacterVFX.cpp
    src/SceneVFXSystem.cpp
    src/VFXSceneBinding.cpp
    src/SimulationClock.cpp
    src/SimulationInput.cpp
    src/SimulationDriver.cpp
    src/SceneSpatialGrid.cpp
    src/SceneSignificance.cpp
    src/SceneScheduler.cpp
    src/SceneInterpolation.cpp
)
add_library(Axle::Scene ALIAS AxleScene)

target_include_directories(AxleScene PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/entt/src>
)

target_link_libraries(AxleScene
    PUBLIC
        Axle::SceneData
        Axle::Core
        Axle::RHI
        Axle::Renderer
        Axle::MaterialGraphCompiler
        Axle::Animation
        Axle::Physics
        Axle::Asset
        Axle::Audio
        Axle::VFX
        Axle::UI2D
)

if (MSVC)
    target_compile_options(AxleScene PRIVATE /FS /bigobj)
endif()

axle_target_pch(AxleScene SCENE)
