if(COMMAND kite_add_plugin_module)
    kite_add_plugin_module(SplineRuntime runtime
        Runtime/src/SplineRuntimeCore.cpp
        Runtime/src/SplineRuntimeBusAndQueries.cpp
        Runtime/src/SplineRuntimeJunctionAndWater.cpp
        Runtime/src/SplineRuntimeScatter.cpp
        Runtime/src/SplineRuntimeExports.cpp
        Runtime/src/SplineCurve.cpp
        Runtime/src/SplineExtruder.cpp
        Runtime/src/SplineMeshDeformer.cpp
        Runtime/src/SplineScatter.cpp
        Runtime/src/SplineFollower.cpp
        Runtime/src/SplineJunction.cpp
        Runtime/src/SplineWaterRibbon.cpp
    )
    if(TARGET SplineRuntime)
        target_include_directories(SplineRuntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include")
    endif()
    kite_add_plugin_module(SplineEditor editor
        Editor/src/SplinePluginEditor.cpp
        Editor/src/SplineEditorViewportTool.cpp
        Editor/src/SplineEditorInspectors.cpp
    )
    if(TARGET SplineEditor)
        target_include_directories(SplineEditor PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Runtime/include")
        target_link_libraries(SplineEditor PRIVATE SplineRuntime)
    endif()
    return()
endif()
