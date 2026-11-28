add_library(AxleLZ4 STATIC
    lz4.c
    lz4hc.c
)
target_include_directories(AxleLZ4 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)
if(MSVC)
    target_compile_options(AxleLZ4 PRIVATE /W0)
endif()
