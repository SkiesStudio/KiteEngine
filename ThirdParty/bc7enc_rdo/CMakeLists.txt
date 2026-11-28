add_library(AxleBCnDecode STATIC
    bc7decomp.cpp
    axle_bcn_decode.cpp
)
target_include_directories(AxleBCnDecode PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)
if(MSVC)
    target_compile_options(AxleBCnDecode PRIVATE /W0)
endif()

if(AXLE_BUILD_EDITOR OR AXLE_BUILD_TESTS OR AXLE_BUILD_COOKER)
    add_library(AxleBCnEncode STATIC
        bc7enc.cpp
        rgbcx.cpp
    )
    target_include_directories(AxleBCnEncode PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    )
    if(MSVC)
        target_compile_options(AxleBCnEncode PRIVATE /W0)
    endif()
endif()
