add_library(KitePluginSDK INTERFACE)
add_library(Kite::PluginSDK ALIAS KitePluginSDK)
target_include_directories(KitePluginSDK INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")

set(KITE_PLUGIN_SDK_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/PluginSDK.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/PluginABI.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/CoreTypes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/SimulationScale.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/Physics.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/Navigation.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/Environment.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/ProceduralGeometry.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/AssetIO.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/PluginBus.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/WorldQuery.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/EditorViewportTool.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/SDK/EditorPanel.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Kite/Contracts/WorldPluginContracts.hpp")

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${KITE_PLUGIN_SDK_HEADERS}
    "${CMAKE_CURRENT_SOURCE_DIR}/src/RuntimeHost.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/EditorHost.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/KitePluginSDK.cmake.in")

set(kAllSdkHeaderHashes "")
foreach(sdkHeader IN LISTS KITE_PLUGIN_SDK_HEADERS)
    file(SHA256 "${sdkHeader}" sdkHeaderHash)
    list(APPEND kAllSdkHeaderHashes "${sdkHeaderHash}")
endforeach()
string(JOIN ";" joinedSdkHeaderHashes ${kAllSdkHeaderHashes})
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/cmake/KitePluginSDK.cmake.in" sdkRecipeHash)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/src/RuntimeHost.cpp" runtimeGatewayHash)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/src/EditorHost.cpp" editorGatewayHash)
string(SHA256 KITE_PLUGIN_SDK_HASH "${joinedSdkHeaderHashes};${sdkRecipeHash};${runtimeGatewayHash};${editorGatewayHash};Windows-x64;CXX20;MD;ABI2")
set(KITE_PLUGIN_TOOLCHAIN_ID "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-MSVC${MSVC_VERSION}-x64-MD")
set(KITE_PLUGIN_SDK_HASH "${KITE_PLUGIN_SDK_HASH}" PARENT_SCOPE)
set(KITE_PLUGIN_TOOLCHAIN_ID "${KITE_PLUGIN_TOOLCHAIN_ID}" PARENT_SCOPE)
set(KITE_PLUGIN_SDK_DIRECTORY "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")

if(KITE_BUILD_EDITOR)
    set(KITE_RUNTIME_HOST_KIND SHARED)
else()
    set(KITE_RUNTIME_HOST_KIND STATIC)
    target_compile_definitions(KitePluginSDK INTERFACE KITE_STATIC_RUNTIME)
endif()
add_library(KiteRuntimeHost ${KITE_RUNTIME_HOST_KIND} src/RuntimeHost.cpp)
add_library(Kite::RuntimeHost ALIAS KiteRuntimeHost)
target_link_libraries(KiteRuntimeHost PUBLIC Kite::PluginSDK)
target_compile_definitions(KiteRuntimeHost PRIVATE KITE_RUNTIME_HOST_EXPORTS
    KITE_PLUGIN_HOST_SDK="${KITE_PLUGIN_SDK_HASH}-$<CONFIG>"
    KITE_PLUGIN_HOST_TOOLCHAIN="${KITE_PLUGIN_TOOLCHAIN_ID}-$<CONFIG>")
if(KITE_BUILD_EDITOR)
add_library(KiteEditorHost SHARED src/EditorHost.cpp)
add_library(Kite::EditorHost ALIAS KiteEditorHost)
target_link_libraries(KiteEditorHost PUBLIC Kite::PluginSDK Kite::RuntimeHost)
target_compile_definitions(KiteEditorHost PRIVATE KITE_EDITOR_HOST_EXPORTS KITE_PLUGIN_HOST_SDK="${KITE_PLUGIN_SDK_HASH}-$<CONFIG>")
endif()

configure_file(cmake/KitePluginSDK.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/KitePluginSDK.cmake.gen" @ONLY)
file(GENERATE OUTPUT "${KITE_PLUGIN_SDK_DIRECTORY}/KitePluginSDK.cmake"
    INPUT "${CMAKE_CURRENT_BINARY_DIR}/KitePluginSDK.cmake.gen")
file(GENERATE OUTPUT "${KITE_PLUGIN_SDK_DIRECTORY}/PluginSDKConfig.hpp"
    CONTENT "#pragma once\n#define KITE_PLUGIN_SDK_DIRECTORY R\"kite(${KITE_PLUGIN_SDK_DIRECTORY})kite\"\n#define KITE_PLUGIN_SDK_FINGERPRINT \"${KITE_PLUGIN_SDK_HASH}-$<CONFIG>\"\n#define KITE_PLUGIN_TOOLCHAIN_FINGERPRINT \"${KITE_PLUGIN_TOOLCHAIN_ID}-$<CONFIG>\"\n#define KITE_PLUGIN_BUILD_CONFIGURATION \"$<CONFIG>\"\n#define KITE_PLUGIN_CMAKE_GENERATOR R\"kite(${CMAKE_GENERATOR})kite\"\n#define KITE_PLUGIN_CMAKE_TOOLSET R\"kite(${CMAKE_GENERATOR_TOOLSET})kite\"\n#define KITE_PLUGIN_CMAKE_INSTANCE R\"kite(${CMAKE_GENERATOR_INSTANCE})kite\"\n")
if(KITE_BUILD_EDITOR)
foreach(host KiteRuntimeHost KiteEditorHost)
    add_custom_command(TARGET ${host} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${KITE_PLUGIN_SDK_DIRECTORY}/lib" "${KITE_PLUGIN_SDK_DIRECTORY}/bin"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/include" "${KITE_PLUGIN_SDK_DIRECTORY}/include"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:${host}>" "${KITE_PLUGIN_SDK_DIRECTORY}/bin/"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_LINKER_FILE:${host}>" "${KITE_PLUGIN_SDK_DIRECTORY}/lib/"
        VERBATIM)
endforeach()
add_custom_target(KitePluginSDKPackage DEPENDS KiteRuntimeHost KiteEditorHost)
endif()
