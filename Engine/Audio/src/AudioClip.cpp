#include <Axle/AudioClip.hpp>
#include <Axle/AudioEngine.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/Path.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <miniaudio.h>
#include <filesystem>

namespace Axle {

    static AudioFormat DetectFormat(const std::filesystem::path& path) {
        std::string ext = PathToUtf8(path.extension());
        for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".wav") return AudioFormat::WAV;
        if (ext == ".mp3") return AudioFormat::MP3;
        if (ext == ".flac") return AudioFormat::FLAC;
        return AudioFormat::Unknown;
    }

    AudioClip::AudioClip(const std::string& filepath, bool streamFromDisk)
        : m_FilePath(filepath), m_StreamFromDisk(streamFromDisk) {

        const std::filesystem::path relPath = PathFromUtf8(filepath);
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(relPath);
        const std::filesystem::path loadPath = (!resolved.empty() && FileSystem::Exists(resolved)) ? resolved : relPath;
        m_Name = PathToUtf8(relPath.stem());
        m_Format = DetectFormat(relPath);

        if (loadPath.empty() || !FileSystem::Exists(loadPath)) {
            AXLE_CORE_WARN("AudioClip: File not found in VFS/filesystem at '{0}'", filepath);
            m_IsLoaded = false;
            return;
        }

        // Read binary strictly through FileSystem VFS and decode header/duration from memory
        auto buffer = FileSystem::ReadBinaryFile(loadPath);
        if (!buffer.empty()) {
            ma_decoder decoder;
            ma_result result = ma_decoder_init_memory(buffer.data(), buffer.size(), nullptr, &decoder);
            if (result == MA_SUCCESS) {
                m_Channels = decoder.outputChannels;
                m_SampleRate = decoder.outputSampleRate;

                ma_uint64 totalFrames = 0;
                if (ma_decoder_get_length_in_pcm_frames(&decoder, &totalFrames) == MA_SUCCESS && m_SampleRate > 0) {
                    m_LengthSeconds = static_cast<f32>(totalFrames) / static_cast<f32>(m_SampleRate);
                }

                ma_decoder_uninit(&decoder);
                m_IsLoaded = true;

                AXLE_CORE_INFO("AudioClip: Loaded '{0}' via VFS ({1}ch, {2}Hz, {3:.2f}s, Stream: {4})",
                    m_Name, m_Channels, m_SampleRate, m_LengthSeconds, m_StreamFromDisk ? "Yes" : "No");
                return;
            }
        }

        AXLE_CORE_WARN("AudioClip: Failed to open or decode audio file '{0}'", filepath);
        m_IsLoaded = false;
    }

    AudioClip::~AudioClip() = default;

    std::shared_ptr<AudioClip> AudioClip::Create(const std::string& filepath, bool streamFromDisk) {
        return std::make_shared<AudioClip>(filepath, streamFromDisk);
    }

}
