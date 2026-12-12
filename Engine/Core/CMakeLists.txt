add_library(KiteCore OBJECT
    src/Log.cpp
    src/EngineSubsystem.cpp
    src/MemoryTelemetry.cpp
    src/Profiler.cpp
    src/Profiler_BenchmarkExport.cpp
    src/FileSystem.cpp
    src/BlockText.cpp
    src/UUID.cpp
    src/JobSystem.cpp
    src/Package.cpp
    src/Compression.cpp
    src/CryptoHash.cpp
    src/SectionedBinaryContainer.cpp
    src/WorldPartitionContainer.cpp
    src/StaticHLODContainer.cpp
    src/Compression.cpp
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

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteCore PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
if(KITE_ENABLE_PROFILER)
    target_compile_definitions(KiteCore PUBLIC KITE_ENABLE_PROFILER=1)
endif()
