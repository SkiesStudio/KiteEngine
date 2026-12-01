add_library(KiteCore STATIC
    src/Log.cpp
    src/FileSystem.cpp
    src/BlockText.cpp
    src/UUID.cpp
    src/JobSystem.cpp
    src/Package.cpp
    src/CryptoHash.cpp
    src/SectionedBinaryContainer.cpp
    src/CookManifest.cpp
    src/CookedTexture.cpp
    src/BuildEnvironment.cpp
    src/DecodedImage.cpp
    src/stb_image.cpp
)
add_library(Kite::Core ALIAS KiteCore)
add_library(Kite::Foundation ALIAS KiteCore)
target_include_directories(KiteCore PRIVATE "${CMAKE_SOURCE_DIR}/ThirdParty/stb")

target_include_directories(KiteCore PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
)

target_link_libraries(KiteCore
    PUBLIC
        spdlog::spdlog
        enkiTS
    PRIVATE
        KiteLZ4
)

set_source_files_properties(src/stb_image.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
kite_target_pch(KiteCore CORE)
