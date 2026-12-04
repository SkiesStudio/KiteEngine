if(COMMAND kite_add_plugin_module)
    kite_add_plugin_module(TerrainRuntime runtime
        Runtime/src/TerrainPluginRuntime.cpp
        Runtime/src/TerrainContainer.cpp
        Runtime/src/TerrainHeightmapIO.cpp
        Runtime/src/TerrainMeshBuilder.cpp
        Runtime/src/TerrainQuery.cpp
        Runtime/src/TerrainPhysics.cpp
    )
    if(TARGET TerrainRuntime)
        target_include_directories(TerrainRuntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include")
    endif()
    kite_add_plugin_module(TerrainEditor editor Editor/src/TerrainPluginEditor.cpp)
    if(TARGET TerrainEditor)
        target_link_libraries(TerrainEditor PRIVATE TerrainRuntime)
    endif()
    return()
endif()
