add_library(KiteProject STATIC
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
