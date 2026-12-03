add_library(KiteProject OBJECT
    src/Project.cpp
    src/ProjectSerializer.cpp
)
add_library(Kite::Project ALIAS KiteProject)

target_include_directories(KiteProject PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(KiteProject
    PUBLIC
        Kite::Core
)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteProject PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
