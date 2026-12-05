#pragma once
#include <NRI.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace Kite::RHI {

    enum class RHIDriverPipelineCacheStatus : uint8_t {
        Disabled = 0,
        Unsupported,
        ColdEmpty,
        LoadedFromDisk,
        RecreatedAfterInvalidation,
        Failed
    };

    struct RHIDriverPipelineCacheStats {
        RHIDriverPipelineCacheStatus Status = RHIDriverPipelineCacheStatus::Disabled;
        std::string FilePath;
        uint64_t LoadedPayloadBytes = 0;
        uint64_t SavedPayloadBytes = 0;
        uint64_t SaveCount = 0;
        uint64_t InvalidationRecreateCount = 0;
        bool DriverReturnedOutOfDate = false;
    };

    // External user-local hardware PSO cache backed by nri::PipelineCache
    // (ID3D12PipelineLibrary / VkPipelineCache) under <LocalAppData>/KiteEngine/PSOCache/.
    // Reads and writes OS local disk directly so it stays strictly outside Data.kitepak
    // and is unaffected by FileSystem::SetStrictPackageMode(true).
    class RHIDriverPipelineCache {
    public:
        static constexpr uint32_t kFormatVersion = 1;
        static constexpr uint64_t kMaxPayloadBytes = 256ULL * 1024ULL * 1024ULL;

        #pragma pack(push, 1)
        struct Header {
            char Magic[4] = { 'A', 'P', 'S', 'O' };
            uint32_t FormatVersion = kFormatVersion;
            uint32_t GraphicsAPI = 0;
            uint32_t Vendor = 0;
            uint32_t DeviceId = 0;
            uint32_t DriverVersion = 0;
            uint32_t NriVersion = 0;
            uint32_t Architecture = 0;
            uint64_t AdapterUidLow = 0;
            uint64_t AdapterUidHigh = 0;
            uint64_t PayloadSize = 0;
            uint32_t PayloadCRC32 = 0;
            uint32_t HeaderFlags = 0;
        };
        #pragma pack(pop)
        static_assert(sizeof(Header) == 64, "RHIDriverPipelineCache::Header must stay 64 bytes");

        RHIDriverPipelineCache() = default;
        ~RHIDriverPipelineCache() = default;

        RHIDriverPipelineCache(const RHIDriverPipelineCache&) = delete;
        RHIDriverPipelineCache& operator=(const RHIDriverPipelineCache&) = delete;

        static std::filesystem::path GetDefaultDirectory();
        static std::string BuildCacheFilename(const nri::DeviceDesc& deviceDesc);

        static bool EncodeFile(const nri::DeviceDesc& deviceDesc, const void* payload, uint64_t payloadSize,
                               std::vector<uint8_t>& outFileBytes, uint32_t* outPayloadCRC32 = nullptr);
        static bool DecodeAndValidateFile(const std::vector<uint8_t>& fileBytes, const nri::DeviceDesc& expectedDesc,
                                          std::span<const uint8_t>& outPayload, std::string* outReason = nullptr,
                                          uint32_t* outPayloadCRC32 = nullptr);

        bool Init(nri::Device* device, const nri::CoreInterface& core, bool enabled,
                  const std::filesystem::path& directoryOverride = {});
        bool Save(const nri::CoreInterface& core, bool force = false);
        void Shutdown(const nri::CoreInterface& core);

        void MarkDirty() { m_Dirty.store(true, std::memory_order_release); }
        nri::PipelineCache* GetNative() const { return m_Cache; }
        const RHIDriverPipelineCacheStats& GetStats() const { return m_Stats; }

    private:
        mutable std::mutex m_Mutex;
        nri::PipelineCache* m_Cache = nullptr;
        nri::DeviceDesc m_DeviceDesc{};
        std::filesystem::path m_FilePath;
        RHIDriverPipelineCacheStats m_Stats{};
        uint64_t m_LoadedSize = 0;
        uint32_t m_LoadedCRC32 = 0;
        std::atomic<bool> m_Dirty{false};
    };

} // namespace Kite::RHI
