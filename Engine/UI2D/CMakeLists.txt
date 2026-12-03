# ==============================================================================
# KiteUI2D Library (Decoupled In-Game UI Subsystem - Level 2)
# ==============================================================================
add_library(KiteUI2D OBJECT
    src/UITypes.cpp
    src/UICanvasMapping.cpp
    src/RectTransform.cpp
    src/UILayoutEngine.cpp
    src/Canvas2D.cpp
    src/UIFont.cpp
    src/UINode.cpp
    src/UIDocumentDef.cpp
    src/UIInstance.cpp
    src/UICanvasSession.cpp
    src/UIDocument.cpp
    src/UIParser.cpp
)
add_library(Kite::UI2D ALIAS KiteUI2D)

target_include_directories(KiteUI2D PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
)

target_link_libraries(KiteUI2D
    PUBLIC
        Kite::Core
        Kite::Platform
        Kite::Renderer
        Kite::RHI
)

kite_target_pch(KiteUI2D CORE)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteUI2D PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
