add_library(KiteLZ4 STATIC
    lz4.c
    lz4hc.c
)
target_include_directories(KiteLZ4 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)
if(MSVC)
    target_compile_options(KiteLZ4 PRIVATE /W0)
endif()
