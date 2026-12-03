#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/AudioClip.hpp>
#include <Kite/AudioSource.hpp>
#include <Kite/AudioListener.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <memory>
#include <vector>
#include <mutex>

struct ma_engine;

namespace Kite {

    struct AudioEngineSpecification {
        u32 SampleRate = 48000;
        u32 Channels = 2;
        f32 MasterVolume = 1.0f;
        bool HeadlessSafe = true;
        bool NoDevice = false;
    };

    class AudioEngine {
    public:
        KITE_API static bool Init(const AudioEngineSpecification& spec = AudioEngineSpecification{});
        KITE_API static void Shutdown();
        KITE_API static bool IsInitialized();
        KITE_API static bool IsHeadless();

        KITE_API static void SetMasterVolume(f32 volume);
        KITE_API static f32 GetMasterVolume();

        KITE_API static void Update();
        KITE_API static bool ReadPCMFrames(float* outFrames, uint64_t frameCount, uint64_t* outFramesRead = nullptr);

        // One-shot audio playback helpers
        KITE_API static void PlayOneShot(const std::string& filepath, f32 volume = 1.0f, f32 pitch = 1.0f);
        KITE_API static void PlayOneShot3D(const std::string& filepath, const glm::vec3& position, f32 volume = 1.0f, f32 pitch = 1.0f);

        // Native miniaudio engine handle access
        KITE_API static ma_engine* GetNativeEngine();

    private:
        static bool s_Initialized;
        static bool s_HeadlessMode;
        static f32 s_MasterVolume;
        static std::unique_ptr<ma_engine> s_NativeEngine;
        static std::vector<std::shared_ptr<AudioSource>> s_ActiveOneShots;
        static std::mutex s_AudioMutex;
    };

}
