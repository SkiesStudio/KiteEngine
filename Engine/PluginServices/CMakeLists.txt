add_library(KitePluginServices STATIC
    src/PluginServices.cpp
    src/ProceduralGeometryService.cpp
    src/ProceduralGeometryService_Nanite.cpp
    src/ProceduralGeometryService_Staging.cpp
    src/AssetIOService.cpp
    src/PhysicsServiceExtensions.cpp
    src/NavigationServiceExtensions.cpp
    src/PluginBusService.cpp
    src/WorldQueryService.cpp
    src/EditorViewportToolService.cpp
    src/EditorPanelService.cpp)
add_library(Kite::PluginServices ALIAS KitePluginServices)
target_include_directories(KitePluginServices PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(KitePluginServices PRIVATE "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
target_link_libraries(KitePluginServices PUBLIC Kite::Engine Kite::RuntimeHost)
if(MSVC)
    target_compile_options(KitePluginServices PRIVATE /bigobj /FS)
endif()
