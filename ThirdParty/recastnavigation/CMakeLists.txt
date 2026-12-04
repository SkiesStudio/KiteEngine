add_library(KiteRecastNavigation STATIC
    Recast/Source/Recast.cpp
    Recast/Source/RecastAlloc.cpp
    Recast/Source/RecastArea.cpp
    Recast/Source/RecastAssert.cpp
    Recast/Source/RecastContour.cpp
    Recast/Source/RecastFilter.cpp
    Recast/Source/RecastLayers.cpp
    Recast/Source/RecastMesh.cpp
    Recast/Source/RecastMeshDetail.cpp
    Recast/Source/RecastRasterization.cpp
    Recast/Source/RecastRegion.cpp
    Detour/Source/DetourAlloc.cpp
    Detour/Source/DetourAssert.cpp
    Detour/Source/DetourCommon.cpp
    Detour/Source/DetourNavMesh.cpp
    Detour/Source/DetourNavMeshBuilder.cpp
    Detour/Source/DetourNavMeshQuery.cpp
    Detour/Source/DetourNode.cpp
    DetourTileCache/Source/DetourTileCache.cpp
    DetourTileCache/Source/DetourTileCacheBuilder.cpp
    DetourCrowd/Source/DetourCrowd.cpp
    DetourCrowd/Source/DetourLocalBoundary.cpp
    DetourCrowd/Source/DetourObstacleAvoidance.cpp
    DetourCrowd/Source/DetourPathCorridor.cpp
    DetourCrowd/Source/DetourPathQueue.cpp
    DetourCrowd/Source/DetourProximityGrid.cpp
)

target_include_directories(KiteRecastNavigation PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Recast/Include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Detour/Include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/DetourTileCache/Include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/DetourCrowd/Include>
)

target_compile_definitions(KiteRecastNavigation PUBLIC
    DT_POLYREF64=1
)

if(MSVC)
    target_compile_options(KiteRecastNavigation PRIVATE /W0 /FS)
endif()
