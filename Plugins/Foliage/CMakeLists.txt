if(COMMAND kite_add_plugin_module)
    kite_add_plugin_module(FoliageRuntime runtime
        Runtime/src/FoliagePluginRuntime.cpp
        Runtime/src/FoliageContainer.cpp
        Runtime/src/FoliagePersistence.cpp
        Runtime/src/FoliageVolumeDsl.cpp
        Runtime/src/FoliageScatterEngine.cpp
        Runtime/src/FoliageProceduralGrass.cpp
        Runtime/src/FoliageCellManager.cpp
        Runtime/src/FoliagePhysicsPool.cpp
    )
    if(TARGET FoliageRuntime)
        target_include_directories(FoliageRuntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include")
    endif()
    kite_add_plugin_module(FoliageEditor editor
        Editor/src/FoliagePluginEditor.cpp
        Editor/src/FoliageSpeciesPalettePanel.cpp
        Editor/src/FoliageBrushes.cpp
        Editor/src/FoliageSelection.cpp
    )
    if(TARGET FoliageEditor)
        target_include_directories(FoliageEditor PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include"
            "${CMAKE_CURRENT_SOURCE_DIR}/Editor/include"
        )
        target_link_libraries(FoliageEditor PRIVATE FoliageRuntime)
    endif()
    return()
endif()
