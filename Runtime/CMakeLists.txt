if(KITE_BUILD_EDITOR AND KITE_RUNTIME_PLUGIN_GRAPH)
    message(FATAL_ERROR "Selected shipping composition requires KITE_BUILD_EDITOR=OFF")
endif()
set(composition "${CMAKE_CURRENT_BINARY_DIR}/generated/RuntimeModules.cpp")
if(KITE_RUNTIME_PLUGIN_GRAPH)
    include("${CMAKE_CURRENT_LIST_DIR}/StaticModules.cmake")
    include("${KITE_RUNTIME_PLUGIN_GRAPH}")
    set(composition "${KITE_RUNTIME_COMPOSITION_SOURCE}")
else()
    file(GENERATE OUTPUT "${composition}" CONTENT
        "#include \"RuntimeComposition.hpp\"\nnamespace Kite {\nstd::string CompiledRuntimeSnapshot() { return {}; }\nstd::vector<std::string> CompiledRuntimeSelection() { return {}; }\nvoid RegisterRuntimeModules(PluginRuntime::RegistrationRegistry&, PluginServiceSession&, std::vector<std::unique_ptr<PluginRuntime::NativePlugin>>&) {}\n}\n")
endif()
add_library(KiteRuntimePlayer STATIC
    src/RuntimeLayer.cpp
    src/RuntimeStartup.cpp
    src/RuntimeRenderContext.cpp
    src/RuntimeComposition.cpp
    "${composition}"
)
add_library(Kite::RuntimePlayer ALIAS KiteRuntimePlayer)

add_executable(KiteRuntime EXCLUDE_FROM_ALL src/Main.cpp)
if(KITE_RUNTIME_OUTPUT_DIRECTORY)
    set_target_properties(KiteRuntime PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${KITE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>")
endif()
target_link_libraries(KiteRuntime PRIVATE Kite::RuntimePlayer)

target_include_directories(KiteRuntimePlayer PUBLIC
    src
)
target_include_directories(KiteRuntimePlayer PRIVATE "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")

target_link_libraries(KiteRuntimePlayer PUBLIC
    Kite::Core
    Kite::RHI
    Kite::Platform
    Kite::Renderer
    Kite::Audio
    Kite::Asset
    Kite::Physics
    Kite::Scene
    Kite::SceneRendering
    Kite::Project
    Kite::UI2D
    Kite::Animation
    Kite::VFX
    Kite::PluginServices
)
if(KITE_RUNTIME_PLUGIN_GRAPH)
    kite_link_selected_runtime(KiteRuntimePlayer)
endif()

if(NOT KITE_BUILD_EDITOR)
    set(scriptRegistration "#include <Kite/ScriptRegistry.hpp>\n")
    set(scriptForceDecls "")
    set(scriptForceCalls "")
    set(projectScripts)
    if(KITE_RUNTIME_SCRIPTS_ROOT)
        target_include_directories(KiteRuntimePlayer PRIVATE "${KITE_RUNTIME_SCRIPTS_ROOT}")
        target_include_directories(KiteRuntime PRIVATE "${KITE_RUNTIME_SCRIPTS_ROOT}")
        file(GLOB_RECURSE projectScripts CONFIGURE_DEPENDS
            "${KITE_RUNTIME_SCRIPTS_ROOT}/*.hpp"
            "${KITE_RUNTIME_SCRIPTS_ROOT}/*.h"
            "${KITE_RUNTIME_SCRIPTS_ROOT}/*.cpp")
        list(SORT projectScripts)
    endif()
    foreach(script IN LISTS projectScripts)
        file(READ "${script}" scriptText)
        string(REGEX REPLACE "//[^\n]*" "" scriptText "${scriptText}")
        string(REGEX MATCHALL "KITE_REGISTER_SCRIPT\\([A-Za-z_][A-Za-z0-9_]*\\)" scriptMacros "${scriptText}")
        foreach(macro IN LISTS scriptMacros)
            if(macro MATCHES "KITE_REGISTER_SCRIPT\\(([A-Za-z_][A-Za-z0-9_]*)\\)")
                set(scriptClass "${CMAKE_MATCH_1}")
                string(APPEND scriptForceDecls "namespace Kite::CompiledScripts { extern void (* const ForceRegister_${scriptClass})(); }\n")
                string(APPEND scriptForceCalls "        if (::Kite::CompiledScripts::ForceRegister_${scriptClass}) { ::Kite::CompiledScripts::ForceRegister_${scriptClass}(); }\n")
            endif()
        endforeach()
        if(script MATCHES "\\.(hpp|h)$")
            string(APPEND scriptRegistration "#include \"${script}\"\n")
        else()
            target_sources(KiteRuntimePlayer PRIVATE "${script}")
        endif()
    endforeach()
    string(APPEND scriptRegistration "${scriptForceDecls}namespace Kite {\n    void InitializeCompiledScripts() {\n${scriptForceCalls}    }\n}\n")
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/RuntimeScripts.cpp" CONTENT "${scriptRegistration}")
    target_sources(KiteRuntimePlayer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/RuntimeScripts.cpp")
    target_compile_definitions(KiteRuntimePlayer PUBLIC KITE_SHIPPING)
    if(MSVC)
        target_link_options(KiteRuntime PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/KiteRuntime.map")
    endif()
    return()
endif()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/RuntimeScripts.cpp" CONTENT "namespace Kite { void InitializeCompiledScripts() {} }\n")
target_sources(KiteRuntimePlayer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/RuntimeScripts.cpp")

add_library(KiteRuntimeScripts SHARED EXCLUDE_FROM_ALL "${CMAKE_SOURCE_DIR}/Editor/src/Scripts/ScriptsModule.cpp")
set_target_properties(KiteRuntimeScripts PROPERTIES OUTPUT_NAME KiteScripts
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/AutoScripts.inc"
    CONTENT "// Empty shipping baseline; project scripts are compiled by their declared build.\n")
target_include_directories(KiteRuntimeScripts PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(KiteRuntimeScripts PRIVATE KITE_SCRIPTS_DLL KITE_SCRIPT_BUILD_DLL KITE_SHIPPING)
target_link_libraries(KiteRuntimeScripts PRIVATE
    Kite::Core
    Kite::Platform
    Kite::Renderer
    Kite::Scene
    Kite::Physics
    Kite::UI2D
)
add_dependencies(KiteRuntime KiteRuntimeScripts)

# Stage engine resources and scripts only; project assets are supplied by export
add_custom_command(TARGET KiteRuntime POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:KiteRuntimeScripts>
    $<TARGET_FILE_DIR:KiteRuntime>/$<TARGET_FILE_NAME:KiteRuntimeScripts>
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:KiteRuntimeHost> $<TARGET_FILE_DIR:KiteRuntime>
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll"
    "$<TARGET_FILE_DIR:KiteRuntime>/dxcompiler.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll"
    "$<TARGET_FILE_DIR:KiteRuntime>/dxil.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_SOURCE_DIR}/Engine/Resources
    $<TARGET_FILE_DIR:KiteRuntime>/Resources
    VERBATIM
)
