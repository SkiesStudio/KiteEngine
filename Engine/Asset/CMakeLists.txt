add_library(AxleAsset STATIC
    src/AssetSerializer.cpp
    src/AssetMetadataSerializer.cpp
    src/AssetManager.cpp
    src/AssetDSL.cpp
    src/MaterialGraph.cpp
    src/MaterialNodeRegistry.cpp
    src/BuiltinMaterialNodes.cpp
    src/MaterialGraphHLSL.cpp
    src/MaterialGraphResources.cpp
    src/BuiltinMaterialLowerings.cpp
    src/MaterialGraphSession.cpp
    src/TextureDescriptor.cpp
    src/ImageSource.cpp
    src/TerrainAsset.cpp
    src/StaticMeshLODBuilder.cpp
    src/StaticMeshletBuilder.cpp
    src/StaticClusterDAGBuilder.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/ufbx/ufbx.c
)
add_library(Axle::Asset ALIAS AxleAsset)

target_include_directories(AxleAsset PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/cgltf>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/ufbx>
)

target_link_libraries(AxleAsset
    PUBLIC
        Axle::Core
    PRIVATE
        AxleMeshOptimizer
)

set_source_files_properties(${CMAKE_SOURCE_DIR}/ThirdParty/ufbx/ufbx.c PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
axle_target_pch(AxleAsset CORE)
