add_library(KiteBCnDecode STATIC
    bc7decomp.cpp
    kite_bcn_decode.cpp
)
target_include_directories(KiteBCnDecode PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)
if(MSVC)
    target_compile_options(KiteBCnDecode PRIVATE /W0)
endif()

if(KITE_BUILD_EDITOR OR KITE_BUILD_TESTS OR KITE_BUILD_COOKER)
    add_library(KiteBCnEncode STATIC
        bc7enc.cpp
        rgbcx.cpp
    )
    target_include_directories(KiteBCnEncode PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    )
    if(MSVC)
        target_compile_options(KiteBCnEncode PRIVATE /W0)
    endif()
endif()
