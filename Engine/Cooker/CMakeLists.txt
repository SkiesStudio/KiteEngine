add_library(KiteCookerLib STATIC
    src/AnimationClipCooker.cpp
    src/AnimationImporter.cpp
    src/AssetImportCommon.cpp
    src/AssetImporter.cpp
    src/AssetLinter.cpp
    src/AssetLinter_Animation.cpp
    src/AssetLinter_Atmosphere.cpp
    src/AssetLinter_OpenWorld.cpp
    src/AssetLinter_Material.cpp
    src/AssetLinter_Nanite.cpp
    src/AssetLinter_RayTracing.cpp
    src/AssetLinter_Terrain.cpp
    src/AssetLinter_Water.cpp
    src/AssetLinter_VFX.cpp
    src/CookGraphBuilder.cpp
    src/DerivedCacheStore.cpp
    src/FoliageCooker.cpp
    src/FoliageImpostorBaker.cpp
    src/GeometryCooker.cpp
    src/HeightFromNormalSolver.cpp
    src/MaterialImporter.cpp
    src/MediaImporter.cpp
    src/ModelImporter.cpp
    src/NavigationCooker.cpp
    src/NavigationGeometryAdapter.cpp
    src/PhysicsShapeCooker.cpp
    src/PoseSearchCooker.cpp
    src/ProjectCooker.cpp
    src/WorldPartitionBuilder.cpp
    src/WorldProxyBuilder.cpp
    src/StaticMeshHLODBaker.cpp
    src/ShaderPrewarmer.cpp
    src/ShaderPrewarmer_OpenWorld.cpp
    src/ShaderPrewarmer_Material.cpp
    src/ShaderPrewarmer_RayTracing.cpp
    src/ShaderPrewarmer_Terrain.cpp
    src/ShaderPrewarmer_Water.cpp
    src/SplineCooker.cpp
    src/TerrainCooker.cpp
    src/TerrainCooker_Nanite.cpp
    src/TextureCooker.cpp
    src/VectorFieldCooker.cpp
    src/WaterCooker.cpp
)
add_library(Kite::Cooker ALIAS KiteCookerLib)

target_include_directories(KiteCookerLib PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(KiteCookerLib
    PUBLIC
        Kite::Engine
    PRIVATE
        KiteBCnEncode
)

if(MSVC)
    target_compile_options(KiteCookerLib PRIVATE /FS)
endif()

kite_target_pch(KiteCookerLib CORE)
