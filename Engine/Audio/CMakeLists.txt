add_library(KiteAudio OBJECT
    src/miniaudio_impl.cpp
    src/AudioEngine.cpp
    src/AudioClip.cpp
    src/AudioSource.cpp
    src/AudioListener.cpp
)
add_library(Kite::Audio ALIAS KiteAudio)

target_include_directories(KiteAudio PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/miniaudio>
)

target_link_libraries(KiteAudio
    PUBLIC
        Kite::Core
)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteAudio PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
