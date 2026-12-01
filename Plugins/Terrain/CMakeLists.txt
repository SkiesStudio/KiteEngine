if(COMMAND kite_add_plugin_module)
    kite_add_plugin_module(TerrainRuntime runtime Runtime/src/TerrainPluginRuntime.cpp)
    if(TARGET TerrainRuntime)
        target_include_directories(TerrainRuntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include")
        target_link_libraries(TerrainRuntime PRIVATE SplineRuntime)
    endif()
    kite_add_plugin_module(TerrainEditor editor Editor/src/TerrainPluginEditor.cpp)
    if(TARGET TerrainEditor)
        target_link_libraries(TerrainEditor PRIVATE TerrainRuntime SplineEditor)
    endif()
    return()
endif()

# Development-only domain prototypes; not the selected SDK DLL graph.

cmake_minimum_required(VERSION 3.22)
project(KiteTerrain LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(TERRAIN_RUNTIME_SOURCES
    Runtime/src/TerrainData.cpp
    Runtime/src/TerrainCollider.cpp
    Runtime/src/TerrainMesh.cpp
    Runtime/src/TerrainSerializer.cpp
    Runtime/src/TerrainSplineCarver.cpp
    Runtime/src/TerrainPlugin.cpp
)

set(TERRAIN_RUNTIME_HEADERS
    Runtime/include/KiteTerrain/TerrainComponent.hpp
    Runtime/include/KiteTerrain/TerrainSculptTypes.hpp
    Runtime/include/KiteTerrain/TerrainData.hpp
    Runtime/include/KiteTerrain/TerrainChunk.hpp
    Runtime/include/KiteTerrain/TerrainCollider.hpp
    Runtime/include/KiteTerrain/TerrainMesh.hpp
    Runtime/include/KiteTerrain/TerrainSerializer.hpp
    Runtime/include/KiteTerrain/TerrainSplineCarver.hpp
    Runtime/include/KiteTerrain/TerrainPlugin.hpp
    Runtime/include/KiteTerrain/TerrainPluginRuntime.hpp
)

add_library(KiteTerrainRuntime STATIC EXCLUDE_FROM_ALL
    ${TERRAIN_RUNTIME_SOURCES}
    ${TERRAIN_RUNTIME_HEADERS}
)
add_library(Kite::TerrainRuntime ALIAS KiteTerrainRuntime)
add_library(KiteTerrain ALIAS KiteTerrainRuntime)
add_library(Kite::Terrain ALIAS KiteTerrainRuntime)

target_include_directories(KiteTerrainRuntime PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/entt/src>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/enkiTS/src>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics>
)

target_link_libraries(KiteTerrainRuntime PUBLIC
    Kite::Core
    Kite::Renderer
    Kite::Physics
    Kite::Scene
    Kite::SplineRuntime
)

set(TERRAIN_EDITOR_SOURCES
    Editor/src/TerrainSculptor.cpp
    Editor/src/TerrainEditor.cpp
)

set(TERRAIN_EDITOR_HEADERS
    Editor/include/KiteTerrainEditor/TerrainSculptor.hpp
    Editor/include/KiteTerrainEditor/TerrainEditor.hpp
    Editor/include/KiteTerrainEditor/TerrainPluginEditor.hpp
)

add_library(KiteTerrainEditor STATIC EXCLUDE_FROM_ALL
    ${TERRAIN_EDITOR_SOURCES}
    ${TERRAIN_EDITOR_HEADERS}
)
add_library(Kite::TerrainEditor ALIAS KiteTerrainEditor)

target_include_directories(KiteTerrainEditor PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Editor/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/entt/src>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/imgui>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/ImGuizmo/src>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/enkiTS/src>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics>
)

target_link_libraries(KiteTerrainEditor PUBLIC
    KiteTerrainRuntime
    KiteSplineRuntime
    KiteSplineEditor
    Kite::Core
    Kite::Scene
)
