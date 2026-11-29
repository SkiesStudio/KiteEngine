add_executable(AxleEditor
    src/Main.cpp
    src/EditorLayer.cpp
    src/EditorPreferences.cpp
    src/VisualCapture.cpp
    src/RuntimeBuild.cpp
    src/PluginBuild.cpp
    src/OwnedProcess.cpp
    src/PluginsPanel.cpp
    src/ProjectPluginCreator.cpp
    src/PluginSession.cpp
    src/PluginWorkflow.cpp
    src/PluginWorkflowProbe.cpp
    src/PluginEditorServices.cpp
    src/PluginRestart.cpp
    src/PluginRestartSnapshot.cpp
    src/DocumentGuard.cpp
)

target_include_directories(AxleEditor PRIVATE
    src
)

target_link_libraries(AxleEditor PRIVATE
    Axle::Core
    Axle::Platform
    Axle::RHI
    Axle::Renderer
    Axle::Audio
    Axle::Asset
    Axle::Cooker
    Axle::UI
    Axle::Physics
    Axle::Scene
    Axle::SceneRendering
    Axle::Project
    Axle::Plugin
    Axle::PluginRuntime
    Axle::PluginServices
    Axle::EditorHost
    Axle::ScriptTooling
    Axle::Animation
    Axle::VFX
)

if(MSVC)
    if(AXLE_ENABLE_SCCACHE)
        target_compile_options(AxleEditor PRIVATE "$<$<CONFIG:Release>:/Z7>")
    else()
        target_compile_options(AxleEditor PRIVATE "$<$<CONFIG:Release>:/Zi>")
    endif()
    target_link_options(AxleEditor PRIVATE "$<$<CONFIG:Release>:/DEBUG>" "$<$<CONFIG:Release>:/MAP:AxleEditor.map>")
endif()

axle_target_pch(AxleEditor SCENE)

# ==============================================================================
# User Gameplay Scripts Module (Hot-Reloadable Shared Library)
# ==============================================================================
file(GLOB_RECURSE AXLE_USER_SCRIPT_SOURCES
    "src/Scripts/*.cpp"
    "src/Scripts/*.hpp"
)

# Automatically generate AutoScripts.inc to include all header-only scripts into ScriptsModule.cpp
set(SCRIPT_INCLUDES_CONTENT "// Auto-generated script includes for Header-only scripts\n#pragma once\n")
foreach(SCRIPT_FILE ${AXLE_USER_SCRIPT_SOURCES})
    if(SCRIPT_FILE MATCHES "\\.hpp$")
        get_filename_component(SCRIPT_NAME ${SCRIPT_FILE} NAME)
        if(NOT SCRIPT_NAME STREQUAL "ScriptsModule.hpp")
            file(TO_CMAKE_PATH "${SCRIPT_FILE}" NORMALIZED_SCRIPT_FILE)
            string(APPEND SCRIPT_INCLUDES_CONTENT "#include \"${NORMALIZED_SCRIPT_FILE}\"\n")
        endif()
    endif()
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/AutoScripts.inc" CONTENT "${SCRIPT_INCLUDES_CONTENT}")

add_library(AxleScripts SHARED
    src/Scripts/ScriptsModule.cpp
    ${AXLE_USER_SCRIPT_SOURCES}
)

target_include_directories(AxleScripts PUBLIC
    src
    src/Scripts
    ${CMAKE_CURRENT_BINARY_DIR}
)

target_compile_definitions(AxleScripts PRIVATE
    AXLE_SCRIPTS_DLL
    AXLE_SCRIPT_BUILD_DLL
)

target_link_libraries(AxleScripts PRIVATE
    Axle::Core
    Axle::Platform
    Axle::Renderer
    Axle::Scene
    Axle::Physics
    Axle::UI2D
)

# Synchronize engine resources only; project assets are never bundled into Editor
add_custom_command(TARGET AxleEditor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_SOURCE_DIR}/Engine/Resources
    $<TARGET_FILE_DIR:AxleEditor>/Resources
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll
    $<TARGET_FILE_DIR:AxleEditor>/dxcompiler.dll
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll
    $<TARGET_FILE_DIR:AxleEditor>/dxil.dll
)

add_dependencies(AxleEditor AxleScripts)
add_custom_target(AxleProjectPluginTemplates
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_SOURCE_DIR}/Templates/ProjectPlugin"
    "$<TARGET_FILE_DIR:AxleEditor>/Resources/ProjectPlugin"
    VERBATIM)
add_dependencies(AxleEditor AxleProjectPluginTemplates)
add_dependencies(AxleEditor AxlePluginSDKPackage)
target_include_directories(AxleEditor PRIVATE "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
add_custom_command(TARGET AxleEditor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:AxleRuntimeHost>" "$<TARGET_FILE_DIR:AxleEditor>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:AxleEditorHost>" "$<TARGET_FILE_DIR:AxleEditor>"
    VERBATIM)

# Export configures an isolated Editor-free product from a frozen request.
set(AXLE_RUNTIME_WINDOWS_SDK_VALUE "${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}")
if(NOT AXLE_RUNTIME_WINDOWS_SDK_VALUE AND DEFINED ENV{WindowsSDKVersion})
    string(REGEX REPLACE "[/\\\\]+$" "" AXLE_RUNTIME_WINDOWS_SDK_VALUE "$ENV{WindowsSDKVersion}")
endif()
if(NOT AXLE_RUNTIME_WINDOWS_SDK_VALUE AND CMAKE_SYSTEM_VERSION)
    set(AXLE_RUNTIME_WINDOWS_SDK_VALUE "${CMAKE_SYSTEM_VERSION}")
endif()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/RuntimeBuildConfig.hpp"
    CONTENT "#pragma once\n#define AXLE_RUNTIME_CMAKE R\"axle(${CMAKE_COMMAND})axle\"\n#define AXLE_RUNTIME_BUILD_DIRECTORY R\"axle(${CMAKE_BINARY_DIR})axle\"\n#define AXLE_RUNTIME_EXECUTABLE_DIRECTORY R\"axle()axle\"\n#define AXLE_RUNTIME_SOURCE_DIRECTORY R\"axle(${CMAKE_SOURCE_DIR})axle\"\n#define AXLE_RUNTIME_GENERATOR R\"axle(${CMAKE_GENERATOR})axle\"\n#define AXLE_RUNTIME_TOOLSET R\"axle(${CMAKE_GENERATOR_TOOLSET})axle\"\n#define AXLE_RUNTIME_INSTANCE R\"axle(${CMAKE_GENERATOR_INSTANCE})axle\"\n#define AXLE_RUNTIME_COMPILER R\"axle(${CMAKE_CXX_COMPILER})axle\"\n#define AXLE_RUNTIME_COMPILER_VERSION \"${CMAKE_CXX_COMPILER_VERSION}\"\n#define AXLE_RUNTIME_WINDOWS_SDK \"${AXLE_RUNTIME_WINDOWS_SDK_VALUE}\"\n#define AXLE_RUNTIME_PLATFORM_TOOLSET \"${CMAKE_VS_PLATFORM_TOOLSET}\"\n#define AXLE_RUNTIME_CONFIGURATION \"$<CONFIG>\"\n")
target_include_directories(AxleEditor PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")

file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/ScriptSDK/$<CONFIG>/ScriptSDKConfig.cmake"
    CONTENT "# Generated ImGui-free Script SDK configuration for per-project AxleScripts builds\nset(AXLE_SCRIPTS_MODULE_SOURCE \"${CMAKE_SOURCE_DIR}/Editor/src/Scripts/ScriptsModule.cpp\")\nset(AXLE_SCRIPTS_SDK_INCLUDE_DIRS\n    \"${CMAKE_SOURCE_DIR}/Editor/src\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Core/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Platform/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/RHI/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Renderer/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Audio/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Asset/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Physics/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/MaterialGraphCompiler/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Animation/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/VFX/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/UI/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/SceneData/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Scene/include\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/glm\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/spdlog/include\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/enkiTS/src\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/glfw/include\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/stb\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/entt/src\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/NRI/Include\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/dxc/inc\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/cgltf\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/ufbx\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/miniaudio\"\n)\nset(AXLE_SCRIPTS_SDK_COMPILE_DEFS\n    \"AXLE_SCRIPTS_DLL\"\n    \"AXLE_SCRIPT_BUILD_DLL\"\n    \"SPDLOG_COMPILED_LIB\"\n    \"ENKITS_TASK_PRIORITIES_NUM=3\"\n    \"NRI_ENABLE_AGILITY_SDK_SUPPORT=1\"\n    $<TARGET_PROPERTY:Jolt,INTERFACE_COMPILE_DEFINITIONS>\n)\nset(AXLE_SCRIPTS_SDK_LIBRARIES\n    \"$<TARGET_FILE:AxleScene>\"\n    \"$<TARGET_FILE:AxleSceneData>\"\n    \"$<TARGET_FILE:AxleUI2D>\"\n    \"$<TARGET_FILE:AxleVFX>\"\n    \"$<TARGET_FILE:AxleAnimation>\"\n    \"$<TARGET_FILE:AxleMaterialGraphCompiler>\"\n    \"$<TARGET_FILE:AxlePhysics>\"\n    \"$<TARGET_FILE:Jolt>\"\n    \"$<TARGET_FILE:AxleAudio>\"\n    \"$<TARGET_FILE:AxleAsset>\"\n    \"$<TARGET_FILE:AxleRenderer>\"\n    \"$<TARGET_FILE:AxleRHI>\"\n    \"$<TARGET_FILE:AxlePlatform>\"\n    \"$<TARGET_FILE:AxleCore>\"\n    \"$<TARGET_FILE:NRI>\"\n    \"$<TARGET_FILE:NRI_NONE>\"\n    \"$<TARGET_FILE:NRI_D3D12>\"\n    \"$<TARGET_FILE:NRI_VK>\"\n    \"$<TARGET_FILE:NRI_Validation>\"\n    \"$<TARGET_FILE:NRI_Shared>\"\n    \"$<TARGET_FILE:glad>\"\n    \"$<TARGET_FILE:glfw>\"\n    \"$<TARGET_FILE:spdlog::spdlog>\"\n    \"$<TARGET_FILE:enkiTS>\"\n    \"d3d12\"\n    \"dxgi\"\n    \"dxguid\"\n    \"comdlg32\"\n    \"gdi32\"\n    \"winspool\"\n    \"shell32\"\n    \"ole32\"\n    \"oleaut32\"\n    \"uuid\"\n    \"advapi32\"\n    \"user32\"\n    \"kernel32\"\n)\n")

# Development convenience only. Clear this cache entry for a distributed Editor.
# Follow the renamed built-in sample for existing build trees. Explicit custom
# defaults and an intentionally empty default retain their configured values.
if(AXLE_EDITOR_DEFAULT_PROJECT STREQUAL "${CMAKE_SOURCE_DIR}/Samples/TestProject/TestProject.axleproj")
    set(AXLE_EDITOR_DEFAULT_PROJECT "${CMAKE_SOURCE_DIR}/Samples/Sandbox/Sandbox.axleproj"
        CACHE FILEPATH "Project opened by Editor when no explicit project is supplied (empty disables)" FORCE)
endif()
set(AXLE_EDITOR_DEFAULT_PROJECT "${CMAKE_SOURCE_DIR}/Samples/Sandbox/Sandbox.axleproj"
    CACHE FILEPATH "Project opened by Editor when no explicit project is supplied (empty disables)")
set(AXLE_EDITOR_DEFAULT_PROJECT_PATH "")
if(AXLE_EDITOR_DEFAULT_PROJECT)
    get_filename_component(AXLE_EDITOR_DEFAULT_PROJECT_PATH "${AXLE_EDITOR_DEFAULT_PROJECT}"
        ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    file(TO_CMAKE_PATH "${AXLE_EDITOR_DEFAULT_PROJECT_PATH}" AXLE_EDITOR_DEFAULT_PROJECT_PATH)
endif()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/EditorStartupConfig.hpp"
    CONTENT "#pragma once\n#define AXLE_EDITOR_DEFAULT_PROJECT R\"axle(${AXLE_EDITOR_DEFAULT_PROJECT_PATH})axle\"\n#define AXLE_ENGINE_PLUGIN_ROOT R\"axle(${CMAKE_SOURCE_DIR}/Plugins)axle\"\n")
