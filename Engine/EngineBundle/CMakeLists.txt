# ==============================================================================
# KiteEngine Bundle (Unified Dual-Mode L0-L4 Facade)
# ==============================================================================
if(KITE_BUILD_SHARED_ENGINE)
    add_library(KiteEngine SHARED
        src/EngineBundle.cpp
    )
    target_compile_definitions(KiteEngine
        PRIVATE
            KITE_BUILDING_ENGINE_DLL
        INTERFACE
            KITE_USE_ENGINE_DLL
    )
else()
    add_library(KiteEngine STATIC
        src/EngineBundle.cpp
    )
    target_compile_definitions(KiteEngine
        PUBLIC
            SPDLOG_COMPILED_LIB
    )
endif()

add_library(Kite::Engine ALIAS KiteEngine)

if(KITE_ENABLE_PROFILER)
    target_compile_definitions(KiteEngine PUBLIC KITE_ENABLE_PROFILER=1)
endif()

target_link_libraries(KiteEngine
    PRIVATE
        Kite::Core
        Kite::SceneData
        Kite::Platform
        Kite::RHI
        Kite::Audio
        Kite::Physics
        Kite::Navigation
        Kite::Asset
        Kite::Renderer
        Kite::Animation
        Kite::VFX
        Kite::Project
        Kite::UI2D
        Kite::MaterialGraphCompiler
        Kite::Plugin
        Kite::PluginRuntime
        Kite::Scene
        Kite::PhysicsDebug
        Kite::SceneRendering
)

target_include_directories(KiteEngine
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/EngineBundle/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Core/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/SceneData/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Platform/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/RHI/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Audio/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Physics/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Navigation/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Asset/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Renderer/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Animation/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/VFX/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Project/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/UI2D/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/MaterialGraphCompiler/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Plugin/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/PluginRuntime/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/Scene/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/PhysicsDebug/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/SceneRendering/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/spdlog/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/enkiTS/src>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glfw/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/entt/src>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/NRI/Include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/dxc/inc>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/miniaudio>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/cgltf>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/ufbx>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/stb>
)

# Expose ABI-sensitive definitions without leaking SPDLOG_COMPILED_LIB so external
# consumers compile spdlog/fmt header-only and link cleanly against KiteEngine.
target_compile_definitions(KiteEngine
    PUBLIC
        ENKITS_TASK_PRIORITIES_NUM=3
        NRI_ENABLE_AGILITY_SDK_SUPPORT=1
        $<TARGET_PROPERTY:Jolt,INTERFACE_COMPILE_DEFINITIONS>
)

if(MSVC)
    target_compile_options(KiteEngine PRIVATE /FS)
endif()
