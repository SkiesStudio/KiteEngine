if(COMMAND kite_add_plugin_module)
    kite_add_plugin_module(WaterRuntime runtime
        Runtime/src/WaterPersistence.cpp
        Runtime/src/WaterSpatialIndex.cpp
        Runtime/src/WaterBuoyancySystem.cpp
        Runtime/src/WaterClipmapBuilder.cpp
        Runtime/src/WaterLakeMeshBuilder.cpp
        Runtime/src/WaterPluginRuntime.cpp
    )
    if(TARGET WaterRuntime)
        target_include_directories(WaterRuntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include")
    endif()
    kite_add_plugin_module(WaterEditor editor
        Editor/src/WaterPluginEditor.cpp
    )
    if(TARGET WaterEditor)
        target_include_directories(WaterEditor PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include"
            "${CMAKE_CURRENT_SOURCE_DIR}/Editor/include"
        )
        target_link_libraries(WaterEditor PRIVATE WaterRuntime)
    endif()
    return()
endif()
