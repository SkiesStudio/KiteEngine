# ==============================================================================
# KiteUI2D Library (Decoupled In-Game UI Subsystem - Level 2)
# ==============================================================================
add_library(KiteUI2D OBJECT
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/UITypes.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/UICanvasMapping.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/RectTransform.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/UILayoutEngine.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/Canvas2D.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/UIFont.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/UINode.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/UIDocumentDef.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/UIInstance.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/UICanvasSession.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/UIDocument.cpp"
    "${CMAKE_SOURCE_DIR}/Engine/UI/src/UI2D/UIParser.cpp"
)
add_library(Kite::UI2D ALIAS KiteUI2D)

target_include_directories(KiteUI2D PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/Engine/UI/include>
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
