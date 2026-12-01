add_library(KitePluginRuntime STATIC
    src/PluginRuntime.cpp
)
add_library(Kite::PluginRuntime ALIAS KitePluginRuntime)
target_include_directories(KitePluginRuntime PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(KitePluginRuntime PUBLIC Kite::Plugin Kite::PluginSDK)
if(UNIX AND NOT APPLE)
    target_link_libraries(KitePluginRuntime PRIVATE dl)
endif()
if(MSVC)
    target_compile_options(KitePluginRuntime PRIVATE /W4 /FS)
endif()

