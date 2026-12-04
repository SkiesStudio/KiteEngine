add_library(KiteNavigation OBJECT
    src/NavigationModule.cpp
    src/NavGeometryBuilder.cpp
    src/NavMeshTileCache.cpp
    src/NavigationWorld.cpp
    src/NavMeshBaker.cpp
    src/NavMeshSerializer.cpp
)
add_library(Kite::Navigation ALIAS KiteNavigation)

target_include_directories(KiteNavigation PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(KiteNavigation
    PUBLIC
        Kite::Core
    PRIVATE
        KiteRecastNavigation
)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteNavigation PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
if(KITE_ENABLE_PROFILER)
    target_compile_definitions(KiteNavigation PUBLIC KITE_ENABLE_PROFILER=1)
endif()
if(MSVC)
    target_compile_options(KiteNavigation PRIVATE /FS)
endif()
