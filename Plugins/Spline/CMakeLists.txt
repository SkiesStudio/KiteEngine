if(COMMAND kite_add_plugin_module)
    kite_add_plugin_module(SplineRuntime runtime
        Runtime/src/SplinePluginRuntime.cpp
        Runtime/src/SplineCurve.cpp
        Runtime/src/SplineExtruder.cpp
        Runtime/src/SplineMeshDeformer.cpp
        Runtime/src/SplineFollower.cpp
        Runtime/src/SplineJunction.cpp
        Runtime/src/SplineWaterRibbon.cpp
    )
    if(TARGET SplineRuntime)
        target_include_directories(SplineRuntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include")
    endif()
    kite_add_plugin_module(SplineEditor editor Editor/src/SplinePluginEditor.cpp)
    if(TARGET SplineEditor)
        target_include_directories(SplineEditor PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include")
        target_link_libraries(SplineEditor PRIVATE SplineRuntime)
    endif()
    return()
endif()
