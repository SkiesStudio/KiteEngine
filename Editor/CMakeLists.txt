add_executable(KiteEditor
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

target_include_directories(KiteEditor PRIVATE
    src
)

target_link_libraries(KiteEditor PRIVATE
    Kite::Core
    Kite::Platform
    Kite::RHI
    Kite::Renderer
    Kite::Audio
    Kite::Asset
    Kite::Cooker
    Kite::UI
    Kite::Physics
    Kite::Scene
    Kite::SceneRendering
    Kite::Project
    Kite::Plugin
    Kite::PluginRuntime
    Kite::PluginServices
    Kite::EditorHost
    Kite::ScriptTooling
    Kite::Animation
    Kite::VFX
)

if(MSVC)
    target_compile_options(KiteEditor PRIVATE /bigobj)
    if(KITE_ENABLE_SCCACHE)
        target_compile_options(KiteEditor PRIVATE "$<$<CONFIG:Release>:/Z7>")
    else()
        target_compile_options(KiteEditor PRIVATE "$<$<CONFIG:Release>:/Zi>")
    endif()
    target_link_options(KiteEditor PRIVATE "$<$<CONFIG:Release>:/DEBUG>" "$<$<CONFIG:Release>:/MAP:KiteEditor.map>")
endif()

kite_target_pch(KiteEditor SCENE)

# ==============================================================================
# User Gameplay Scripts Module (Hot-Reloadable Shared Library)
# ==============================================================================
file(GLOB_RECURSE KITE_USER_SCRIPT_SOURCES
    "src/Scripts/*.cpp"
    "src/Scripts/*.hpp"
)

# Automatically generate AutoScripts.inc to include all header-only scripts into ScriptsModule.cpp
set(SCRIPT_INCLUDES_CONTENT "// Auto-generated script includes for Header-only scripts\n#pragma once\n")
foreach(SCRIPT_FILE ${KITE_USER_SCRIPT_SOURCES})
    if(SCRIPT_FILE MATCHES "\\.hpp$")
        get_filename_component(SCRIPT_NAME ${SCRIPT_FILE} NAME)
        if(NOT SCRIPT_NAME STREQUAL "ScriptsModule.hpp")
            file(TO_CMAKE_PATH "${SCRIPT_FILE}" NORMALIZED_SCRIPT_FILE)
            string(APPEND SCRIPT_INCLUDES_CONTENT "#include \"${NORMALIZED_SCRIPT_FILE}\"\n")
        endif()
    endif()
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/AutoScripts.inc" CONTENT "${SCRIPT_INCLUDES_CONTENT}")

add_library(KiteScripts SHARED
    src/Scripts/ScriptsModule.cpp
    ${KITE_USER_SCRIPT_SOURCES}
)

target_include_directories(KiteScripts PUBLIC
    src
    src/Scripts
    ${CMAKE_CURRENT_BINARY_DIR}
)

target_compile_definitions(KiteScripts PRIVATE
    KITE_SCRIPTS_DLL
    KITE_SCRIPT_BUILD_DLL
)

target_link_libraries(KiteScripts PRIVATE
    Kite::Core
    Kite::Platform
    Kite::Renderer
    Kite::Scene
    Kite::Physics
    Kite::UI2D
)

# Synchronize engine resources only; project assets are never bundled into Editor
add_custom_command(TARGET KiteEditor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_SOURCE_DIR}/Engine/Resources
    $<TARGET_FILE_DIR:KiteEditor>/Resources
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll
    $<TARGET_FILE_DIR:KiteEditor>/dxcompiler.dll
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll
    $<TARGET_FILE_DIR:KiteEditor>/dxil.dll
)

add_dependencies(KiteEditor KiteScripts)
add_custom_target(KiteProjectPluginTemplates
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_SOURCE_DIR}/Templates/ProjectPlugin"
    "$<TARGET_FILE_DIR:KiteEditor>/Resources/ProjectPlugin"
    VERBATIM)
add_dependencies(KiteEditor KiteProjectPluginTemplates)
add_dependencies(KiteEditor KitePluginSDKPackage)
target_include_directories(KiteEditor PRIVATE "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
add_custom_command(TARGET KiteEditor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:KiteRuntimeHost>" "$<TARGET_FILE_DIR:KiteEditor>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:KiteEditorHost>" "$<TARGET_FILE_DIR:KiteEditor>"
    VERBATIM)

# Export configures an isolated Editor-free product from a frozen request.
set(KITE_RUNTIME_WINDOWS_SDK_VALUE "${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}")
if(NOT KITE_RUNTIME_WINDOWS_SDK_VALUE AND DEFINED ENV{WindowsSDKVersion})
    string(REGEX REPLACE "[/\\\\]+$" "" KITE_RUNTIME_WINDOWS_SDK_VALUE "$ENV{WindowsSDKVersion}")
endif()
if(NOT KITE_RUNTIME_WINDOWS_SDK_VALUE AND CMAKE_SYSTEM_VERSION)
    set(KITE_RUNTIME_WINDOWS_SDK_VALUE "${CMAKE_SYSTEM_VERSION}")
endif()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/RuntimeBuildConfig.hpp"
    CONTENT "#pragma once\n#define KITE_RUNTIME_CMAKE R\"kite(${CMAKE_COMMAND})kite\"\n#define KITE_RUNTIME_BUILD_DIRECTORY R\"kite(${CMAKE_BINARY_DIR})kite\"\n#define KITE_RUNTIME_EXECUTABLE_DIRECTORY R\"kite()kite\"\n#define KITE_RUNTIME_SOURCE_DIRECTORY R\"kite(${CMAKE_SOURCE_DIR})kite\"\n#define KITE_RUNTIME_GENERATOR R\"kite(${CMAKE_GENERATOR})kite\"\n#define KITE_RUNTIME_TOOLSET R\"kite(${CMAKE_GENERATOR_TOOLSET})kite\"\n#define KITE_RUNTIME_INSTANCE R\"kite(${CMAKE_GENERATOR_INSTANCE})kite\"\n#define KITE_RUNTIME_COMPILER R\"kite(${CMAKE_CXX_COMPILER})kite\"\n#define KITE_RUNTIME_COMPILER_VERSION \"${CMAKE_CXX_COMPILER_VERSION}\"\n#define KITE_RUNTIME_WINDOWS_SDK \"${KITE_RUNTIME_WINDOWS_SDK_VALUE}\"\n#define KITE_RUNTIME_PLATFORM_TOOLSET \"${CMAKE_VS_PLATFORM_TOOLSET}\"\n#define KITE_RUNTIME_CONFIGURATION \"$<CONFIG>\"\n")
target_include_directories(KiteEditor PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")

file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/ScriptSDK/$<CONFIG>/ScriptSDKConfig.cmake"
    CONTENT "# Generated ImGui-free Script SDK configuration for per-project KiteScripts builds\nset(KITE_SCRIPTS_MODULE_SOURCE \"${CMAKE_SOURCE_DIR}/Editor/src/Scripts/ScriptsModule.cpp\")\nset(KITE_SCRIPTS_SDK_INCLUDE_DIRS\n    \"${CMAKE_SOURCE_DIR}/Editor/src\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Core/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Platform/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/RHI/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Renderer/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Audio/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Asset/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Physics/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/MaterialGraphCompiler/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Animation/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/VFX/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/UI/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/SceneData/include\"\n    \"${CMAKE_SOURCE_DIR}/Engine/Scene/include\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/glm\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/spdlog/include\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/enkiTS/src\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/glfw/include\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/stb\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/entt/src\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/NRI/Include\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/dxc/inc\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/cgltf\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/ufbx\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics\"\n    \"${CMAKE_SOURCE_DIR}/ThirdParty/miniaudio\"\n)\nset(KITE_SCRIPTS_SDK_COMPILE_DEFS\n    \"KITE_SCRIPTS_DLL\"\n    \"KITE_SCRIPT_BUILD_DLL\"\n    \"SPDLOG_COMPILED_LIB\"\n    \"ENKITS_TASK_PRIORITIES_NUM=3\"\n    \"NRI_ENABLE_AGILITY_SDK_SUPPORT=1\"\n    $<TARGET_PROPERTY:Jolt,INTERFACE_COMPILE_DEFINITIONS>\n)\nset(KITE_SCRIPTS_SDK_LIBRARIES\n    \"$<TARGET_FILE:KiteScene>\"\n    \"$<TARGET_FILE:KiteSceneData>\"\n    \"$<TARGET_FILE:KiteUI2D>\"\n    \"$<TARGET_FILE:KiteVFX>\"\n    \"$<TARGET_FILE:KiteAnimation>\"\n    \"$<TARGET_FILE:KiteMaterialGraphCompiler>\"\n    \"$<TARGET_FILE:KitePhysics>\"\n    \"$<TARGET_FILE:Jolt>\"\n    \"$<TARGET_FILE:KiteAudio>\"\n    \"$<TARGET_FILE:KiteAsset>\"\n    \"$<TARGET_FILE:KiteRenderer>\"\n    \"$<TARGET_FILE:KiteRHI>\"\n    \"$<TARGET_FILE:KitePlatform>\"\n    \"$<TARGET_FILE:KiteCore>\"\n    \"$<TARGET_FILE:NRI>\"\n    \"$<TARGET_FILE:NRI_NONE>\"\n    \"$<TARGET_FILE:NRI_D3D12>\"\n    \"$<TARGET_FILE:NRI_VK>\"\n    \"$<TARGET_FILE:NRI_Validation>\"\n    \"$<TARGET_FILE:NRI_Shared>\"\n    \"$<TARGET_FILE:glfw>\"\n    \"$<TARGET_FILE:spdlog::spdlog>\"\n    \"$<TARGET_FILE:enkiTS>\"\n    \"d3d12\"\n    \"dxgi\"\n    \"dxguid\"\n    \"comdlg32\"\n    \"gdi32\"\n    \"winspool\"\n    \"shell32\"\n    \"ole32\"\n    \"oleaut32\"\n    \"uuid\"\n    \"advapi32\"\n    \"user32\"\n    \"kernel32\"\n)\n")

# Development convenience only. Clear this cache entry for a distributed Editor.
# Follow the renamed built-in sample for existing build trees. Explicit custom
# defaults and an intentionally empty default retain their configured values.
if(KITE_EDITOR_DEFAULT_PROJECT STREQUAL "${CMAKE_SOURCE_DIR}/Samples/TestProject/TestProject.kiteproj")
    set(KITE_EDITOR_DEFAULT_PROJECT "${CMAKE_SOURCE_DIR}/Samples/Sandbox/Sandbox.kiteproj"
        CACHE FILEPATH "Project opened by Editor when no explicit project is supplied (empty disables)" FORCE)
endif()
set(KITE_EDITOR_DEFAULT_PROJECT "${CMAKE_SOURCE_DIR}/Samples/Sandbox/Sandbox.kiteproj"
    CACHE FILEPATH "Project opened by Editor when no explicit project is supplied (empty disables)")
set(KITE_EDITOR_DEFAULT_PROJECT_PATH "")
if(KITE_EDITOR_DEFAULT_PROJECT)
    get_filename_component(KITE_EDITOR_DEFAULT_PROJECT_PATH "${KITE_EDITOR_DEFAULT_PROJECT}"
        ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    file(TO_CMAKE_PATH "${KITE_EDITOR_DEFAULT_PROJECT_PATH}" KITE_EDITOR_DEFAULT_PROJECT_PATH)
endif()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/EditorStartupConfig.hpp"
    CONTENT "#pragma once\n#define KITE_EDITOR_DEFAULT_PROJECT R\"kite(${KITE_EDITOR_DEFAULT_PROJECT_PATH})kite\"\n#define KITE_ENGINE_PLUGIN_ROOT R\"kite(${CMAKE_SOURCE_DIR}/Plugins)kite\"\n")
