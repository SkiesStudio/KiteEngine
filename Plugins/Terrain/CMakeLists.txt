if(COMMAND kite_add_plugin_module)
    kite_add_plugin_module(TerrainRuntime runtime
        Runtime/src/TerrainPluginRuntime.cpp
        Runtime/src/TerrainRuntimeCore.cpp
        Runtime/src/TerrainRuntimeQueries.cpp
        Runtime/src/TerrainRuntimeAuthoringApi.cpp
        Runtime/src/TerrainContainer.cpp
        Runtime/src/TerrainContainerStream.cpp
        Runtime/src/TerrainErosion.cpp
        Runtime/src/TerrainHeightmapIO.cpp
        Runtime/src/TerrainLayerStack.cpp
        Runtime/src/TerrainMeshBuilder.cpp
        Runtime/src/TerrainMaterialAssetSync.cpp
        Runtime/src/TerrainMaterialSync.cpp
        Runtime/src/TerrainQuery.cpp
        Runtime/src/TerrainPhysics.cpp
        Runtime/src/TerrainSplineCarver.cpp
        Runtime/src/TerrainBasinCarver.cpp
        Runtime/src/TerrainJunctionCarver.cpp
        Runtime/src/TerrainStreamPager.cpp
        Runtime/src/TerrainWorldGrid.cpp
        Runtime/src/TerrainHeightfieldAtlas.cpp
        Runtime/src/TerrainDeformCoupling.cpp
        Runtime/src/TerrainHLOD.cpp
        Runtime/src/TerrainNaniteBridge.cpp
    )
    if(TARGET TerrainRuntime)
        target_include_directories(TerrainRuntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include")
    endif()
    kite_add_plugin_module(TerrainEditor editor
        Editor/src/TerrainPluginEditor.cpp
        Editor/src/TerrainEditorViewport.cpp
        Editor/src/TerrainCreationWizard.cpp
        Editor/src/TerrainMaterialAssetImport.cpp
        Editor/src/TerrainMaterialEditorPanel.cpp
        Editor/src/TerrainSplineCarvePanel.cpp
        Editor/src/TerrainBrushes.cpp
        Editor/src/TerrainAutoSplat.cpp
        Editor/src/TerrainLayerPanel.cpp
    )
    if(TARGET TerrainEditor)
        target_include_directories(TerrainEditor PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include"
            "${CMAKE_CURRENT_SOURCE_DIR}/Editor/include"
        )
        target_link_libraries(TerrainEditor PRIVATE TerrainRuntime)
    endif()
    return()
endif()
