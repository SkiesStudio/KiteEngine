add_library(KiteAudio STATIC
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
