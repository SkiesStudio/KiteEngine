add_library(KiteAsset OBJECT
    src/AssetSerializer.cpp
    src/BuiltinMeshSource.cpp
    src/AssetMetadataSerializer.cpp
    src/AssetManager.cpp
    src/AssetDSL.cpp
    src/MaterialGraph.cpp
    src/MaterialNodeRegistry.cpp
    src/BuiltinMaterialNodes.cpp
    src/MaterialGraphHLSL.cpp
    src/MaterialGraphResources.cpp
    src/BuiltinMaterialLowerings.cpp
    src/BuiltinMaterialLowerings_Terrain.cpp
    src/MaterialGraphSession.cpp
    src/MaterialInstance.cpp
    src/MaterialFunction.cpp
    src/MaterialLayer.cpp
    src/MaterialParameterCollection.cpp
    src/BuiltinMasterMaterials.cpp
    src/TextureDescriptor.cpp
    src/ImageSource.cpp
    src/TerrainAsset.cpp
    src/FoliageSpeciesAsset.cpp
    src/StaticMeshLODBuilder.cpp
    src/StaticHLODSimplifier.cpp
    src/StaticMeshletBuilder.cpp
    src/StaticClusterDAGBuilder.cpp
    src/StaticClusterDAGBuilder_Foliage.cpp
    src/StaticClusterDAGBuilder_Helpers.cpp
    src/StaticClusterDAGBuilder_Validate.cpp
    src/StaticClusterDAGBuilder_Serialize.cpp
    src/StaticClusterDAGBuilder_Pack.cpp
    src/VirtualGeometryPageBuilder.cpp
    src/StaticRTFallbackProxy.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/ufbx/ufbx.c
)
add_library(Kite::Asset ALIAS KiteAsset)

target_include_directories(KiteAsset PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/cgltf>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/ufbx>
)

target_link_libraries(KiteAsset
    PUBLIC
        Kite::Core
    PRIVATE
        KiteMeshOptimizer
)

set_source_files_properties(${CMAKE_SOURCE_DIR}/ThirdParty/ufbx/ufbx.c PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
kite_target_pch(KiteAsset CORE)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteAsset PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
