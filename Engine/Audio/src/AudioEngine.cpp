#include <Axle/AudioEngine.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/Path.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <miniaudio.h>
#include <algorithm>
#include <cstring>

namespace Axle {

    namespace {
        struct VFSAudioFile {
            std::vector<uint8_t> Data;
            size_t Cursor = 0;
        };

        ma_result VFSOnOpen(ma_vfs* /*pVFS*/, const char* pFilePath, ma_uint32 openMode, ma_vfs_file* pFile) {
            if (!pFilePath || !pFile) return MA_INVALID_ARGS;
            *pFile = nullptr;
            if ((openMode & MA_OPEN_MODE_WRITE) != 0) return MA_ACCESS_DENIED;

            const std::filesystem::path relPath = PathFromUtf8(pFilePath);
            const std::filesystem::path resolved = FileSystem::ResolveAssetPath(relPath);
            const std::filesystem::path loadPath = (!resolved.empty() && FileSystem::Exists(resolved)) ? resolved : relPath;
            if (loadPath.empty() || !FileSystem::Exists(loadPath)) {
                return MA_DOES_NOT_EXIST;
            }

            std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(loadPath);
            if (bytes.empty()) {
                return MA_DOES_NOT_EXIST;
            }

            auto* handle = new VFSAudioFile{ std::move(bytes), 0 };
            *pFile = static_cast<ma_vfs_file>(handle);
            return MA_SUCCESS;
        }

        ma_result VFSOnOpenW(ma_vfs* pVFS, const wchar_t* pFilePath, ma_uint32 openMode, ma_vfs_file* pFile) {
            if (!pFilePath) return MA_INVALID_ARGS;
            const std::string utf8 = PathToUtf8(std::filesystem::path(pFilePath));
            return VFSOnOpen(pVFS, utf8.c_str(), openMode, pFile);
        }

        ma_result VFSOnClose(ma_vfs* /*pVFS*/, ma_vfs_file file) {
            delete static_cast<VFSAudioFile*>(file);
            return MA_SUCCESS;
        }

        ma_result VFSOnRead(ma_vfs* /*pVFS*/, ma_vfs_file file, void* pDst, size_t sizeInBytes, size_t* pBytesRead) {
            if (pBytesRead) *pBytesRead = 0;
            auto* handle = static_cast<VFSAudioFile*>(file);
            if (!handle || (!pDst && sizeInBytes > 0)) return MA_INVALID_ARGS;
            if (sizeInBytes == 0) return MA_SUCCESS;

            const size_t avail = (handle->Cursor < handle->Data.size())
                ? (handle->Data.size() - handle->Cursor)
                : 0;
            if (avail == 0) {
                return MA_AT_END;
            }

            const size_t toRead = (std::min)(sizeInBytes, avail);
            std::memcpy(pDst, handle->Data.data() + handle->Cursor, toRead);
            handle->Cursor += toRead;
            if (pBytesRead) *pBytesRead = toRead;
            return MA_SUCCESS;
        }

        ma_result VFSOnWrite(ma_vfs* /*pVFS*/, ma_vfs_file /*file*/, const void* /*pSrc*/, size_t /*sizeInBytes*/, size_t* pBytesWritten) {
            if (pBytesWritten) *pBytesWritten = 0;
            return MA_NOT_IMPLEMENTED;
        }

        ma_result VFSOnSeek(ma_vfs* /*pVFS*/, ma_vfs_file file, ma_int64 offset, ma_seek_origin origin) {
            auto* handle = static_cast<VFSAudioFile*>(file);
            if (!handle) return MA_INVALID_ARGS;

            ma_int64 base = 0;
            switch (origin) {
                case ma_seek_origin_start:   base = 0; break;
                case ma_seek_origin_current: base = static_cast<ma_int64>(handle->Cursor); break;
                case ma_seek_origin_end:     base = static_cast<ma_int64>(handle->Data.size()); break;
                default:                     return MA_INVALID_ARGS;
            }
            const ma_int64 target = base + offset;
            if (target < 0 || static_cast<uint64_t>(target) > handle->Data.size()) {
                return MA_BAD_SEEK;
            }
            handle->Cursor = static_cast<size_t>(target);
            return MA_SUCCESS;
        }

        ma_result VFSOnTell(ma_vfs* /*pVFS*/, ma_vfs_file file, ma_int64* pCursor) {
            auto* handle = static_cast<VFSAudioFile*>(file);
            if (!handle || !pCursor) return MA_INVALID_ARGS;
            *pCursor = static_cast<ma_int64>(handle->Cursor);
            return MA_SUCCESS;
        }

        ma_result VFSOnInfo(ma_vfs* /*pVFS*/, ma_vfs_file file, ma_file_info* pInfo) {
            auto* handle = static_cast<VFSAudioFile*>(file);
            if (!handle || !pInfo) return MA_INVALID_ARGS;
            pInfo->sizeInBytes = static_cast<ma_uint64>(handle->Data.size());
            return MA_SUCCESS;
        }

        struct AxleAudioVFS {
            ma_vfs_callbacks Callbacks{};
        };

        ma_vfs* GetAxleAudioVFS() {
            static AxleAudioVFS s_VFS = []() {
                AxleAudioVFS v;
                v.Callbacks.onOpen  = VFSOnOpen;
                v.Callbacks.onOpenW = VFSOnOpenW;
                v.Callbacks.onClose = VFSOnClose;
                v.Callbacks.onRead  = VFSOnRead;
                v.Callbacks.onWrite = VFSOnWrite;
                v.Callbacks.onSeek  = VFSOnSeek;
                v.Callbacks.onTell  = VFSOnTell;
                v.Callbacks.onInfo  = VFSOnInfo;
                return v;
            }();
            return reinterpret_cast<ma_vfs*>(&s_VFS);
        }
    } // namespace

    bool AudioEngine::s_Initialized = false;
    bool AudioEngine::s_HeadlessMode = false;
    f32 AudioEngine::s_MasterVolume = 1.0f;
    std::unique_ptr<ma_engine> AudioEngine::s_NativeEngine = nullptr;
    std::vector<std::shared_ptr<AudioSource>> AudioEngine::s_ActiveOneShots;
    std::mutex AudioEngine::s_AudioMutex;

    bool AudioEngine::Init(const AudioEngineSpecification& spec) {
        if (s_Initialized) return true;

        s_MasterVolume = spec.MasterVolume;
        s_NativeEngine = std::make_unique<ma_engine>();

        ma_engine_config config = ma_engine_config_init();
        config.sampleRate = spec.SampleRate;
        config.channels = spec.Channels;
        config.pResourceManagerVFS = GetAxleAudioVFS();
        if (spec.NoDevice) {
            config.noDevice = MA_TRUE;
        }

        ma_result result = ma_engine_init(&config, s_NativeEngine.get());
        if (result != MA_SUCCESS) {
            if (spec.HeadlessSafe) {
                s_HeadlessMode = true;
                s_Initialized = true;
                s_NativeEngine.reset();
                AXLE_CORE_WARN("AudioEngine: No physical audio device detected or backend error ({0}). Operating in Headless/Mock Audio Mode.", (int)result);
                return true;
            } else {
                AXLE_CORE_CRITICAL("AudioEngine: Failed to initialize miniaudio engine! (error: {0})", (int)result);
                s_NativeEngine.reset();
                s_Initialized = false;
                return false;
            }
        }

        s_HeadlessMode = false;
        s_Initialized = true;
        SetMasterVolume(s_MasterVolume);

        AXLE_CORE_INFO("AudioEngine: Successfully initialized miniaudio subsystem ({0}Hz, {1}ch, Master Volume: {2:.2f})",
            spec.SampleRate, spec.Channels, s_MasterVolume);

        return true;
    }

    void AudioEngine::Shutdown() {
        if (!s_Initialized) return;

        {
            std::lock_guard<std::mutex> lock(s_AudioMutex);
            for (auto& sound : s_ActiveOneShots) {
                if (sound) sound->Unload();
            }
            s_ActiveOneShots.clear();
        }

        if (s_NativeEngine && !s_HeadlessMode) {
            ma_engine_uninit(s_NativeEngine.get());
        }
        s_NativeEngine.reset();

        s_Initialized = false;
        s_HeadlessMode = false;

        AXLE_CORE_INFO("AudioEngine: Audio subsystem shut down successfully.");
    }

    bool AudioEngine::IsInitialized() {
        return s_Initialized;
    }

    bool AudioEngine::IsHeadless() {
        return s_HeadlessMode;
    }

    void AudioEngine::SetMasterVolume(f32 volume) {
        s_MasterVolume = std::clamp(volume, 0.0f, 1.0f);
        if (s_NativeEngine && !s_HeadlessMode) {
            ma_engine_set_volume(s_NativeEngine.get(), s_MasterVolume);
        }
    }

    f32 AudioEngine::GetMasterVolume() {
        return s_MasterVolume;
    }

    void AudioEngine::Update() {
        if (!s_Initialized) return;

        std::lock_guard<std::mutex> lock(s_AudioMutex);
        s_ActiveOneShots.erase(
            std::remove_if(s_ActiveOneShots.begin(), s_ActiveOneShots.end(),
                [](const std::shared_ptr<AudioSource>& src) {
                    return !src || !src->IsPlaying();
                }),
            s_ActiveOneShots.end()
        );
    }

    void AudioEngine::PlayOneShot(const std::string& filepath, f32 volume, f32 pitch) {
        if (!s_Initialized || filepath.empty()) return;

        auto source = AudioSource::Create(filepath, false);
        if (source) {
            source->SetSpatial(false);
            source->SetVolume(volume);
            source->SetPitch(pitch);
            source->SetLooping(false);
            source->Play();

            std::lock_guard<std::mutex> lock(s_AudioMutex);
            s_ActiveOneShots.push_back(source);
        }
    }

    void AudioEngine::PlayOneShot3D(const std::string& filepath, const glm::vec3& position, f32 volume, f32 pitch) {
        if (!s_Initialized || filepath.empty()) return;

        auto source = AudioSource::Create(filepath, false);
        if (source) {
            source->SetSpatial(true);
            source->SetPosition(position);
            source->SetVolume(volume);
            source->SetPitch(pitch);
            source->SetLooping(false);
            source->Play();

            std::lock_guard<std::mutex> lock(s_AudioMutex);
            s_ActiveOneShots.push_back(source);
        }
    }

    ma_engine* AudioEngine::GetNativeEngine() {
        return s_NativeEngine.get();
    }

    bool AudioEngine::ReadPCMFrames(float* outFrames, uint64_t frameCount, uint64_t* outFramesRead) {
        if (outFramesRead) *outFramesRead = 0;
        if (!s_Initialized || s_HeadlessMode || !s_NativeEngine || !outFrames || frameCount == 0) {
            return false;
        }
        ma_uint64 read = 0;
        const ma_result res = ma_engine_read_pcm_frames(s_NativeEngine.get(), outFrames, frameCount, &read);
        if (outFramesRead) *outFramesRead = static_cast<uint64_t>(read);
        return res == MA_SUCCESS;
    }

}
