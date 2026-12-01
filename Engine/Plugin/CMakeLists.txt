add_library(KitePlugin STATIC src/Plugin.cpp src/PluginSelection.cpp src/PluginArtifact.cpp include/Kite/Plugin.hpp include/Kite/PluginSelection.hpp)
add_library(Kite::Plugin ALIAS KitePlugin)
target_include_directories(KitePlugin PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(KitePlugin PUBLIC Kite::Core)
