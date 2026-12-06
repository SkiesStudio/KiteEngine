#pragma once
#include <Kite/Export.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct TextureStreamingStats {
        uint64_t ResidentBytes = 0ull;
        uint64_t BudgetBytes = 0ull;
        uint32_t TrackedTextures = 0u;
        uint32_t PendingReads = 0u;
        uint32_t PendingUploads = 0u;
        uint64_t CompletedReads = 0ull;
        uint64_t CompletedUploads = 0ull;
        uint64_t MipSwaps = 0ull;
        uint64_t Evictions = 0ull;
        uint32_t TelemetryDomainId = 0u;
    };

    class TextureStreamingManager {
    public:
        KITE_API TextureStreamingManager() = default;
        KITE_API ~TextureStreamingManager();

        TextureStreamingManager(const TextureStreamingManager&) = delete;
        TextureStreamingManager& operator=(const TextureStreamingManager&) = delete;

        KITE_API bool Init(uint64_t poolBudgetBytes = 256ull * 1024ull * 1024ull);
        KITE_API void Shutdown();

        KITE_API void SetPoolBudgetBytes(uint64_t budgetBytes);
        uint64_t GetPoolBudgetBytes() const { return m_PoolBudgetBytes; }

        void SetMaxUploadsPerFrame(uint32_t maxUploads) { m_MaxUploadsPerFrame = (maxUploads > 0u) ? maxUploads : 1u; }
        uint32_t GetMaxUploadsPerFrame() const { return m_MaxUploadsPerFrame; }

        // Registers a cooked .kitetex (loose file or store-only KTPK v2 entry), uploads only its <=64x64 resident
        // tail mips, binds a mip-clamped SRV into RHIBindlessRegistry, and updates "TextureStreamingPool".
        KITE_API bool RegisterCookedTexture(const std::filesystem::path& cookedPath,
                                            RHI::BindlessResourceHandle& outBindlessHandle,
                                            std::string* outError = nullptr);

        KITE_API bool UnregisterCookedTexture(const std::filesystem::path& cookedPath);

        KITE_API bool RequestDesiredMip(const std::filesystem::path& cookedPath,
                                        uint32_t desiredMinMip,
                                        uint64_t frameIndex);

        KITE_API static uint32_t ComputeDesiredMipFromCamera(const glm::vec3& cameraPos,
                                                             float fovYRad,
                                                             uint32_t viewportHeight,
                                                             const glm::vec3& objectCenter,
                                                             float boundingRadius,
                                                             uint32_t textureWidth,
                                                             uint32_t textureHeight,
                                                             uint32_t mipCount);

        KITE_API void Tick(uint64_t frameIndex);
        KITE_API void WaitForPendingWork(uint64_t frameIndex);

        KITE_API bool TryGetCurrentMinMip(const std::filesystem::path& cookedPath, uint32_t& outMinMip) const;
        KITE_API bool TryGetResidentTailMip(const std::filesystem::path& cookedPath, uint32_t& outTailMip) const;
        KITE_API TextureStreamingStats GetStats() const;

    private:
        struct PendingReadJob {
            std::string CanonicalKey;
            std::filesystem::path Path;
            CookedTextureStreamHeader Header;
            uint32_t MipLevel = 0u;
            std::shared_ptr<std::vector<uint8_t>> Bytes;
            std::shared_ptr<bool> Success;
            bool InlineCompleted = false;
            JobHandle Handle;
        };

        struct PendingGPUUpload {
            uint32_t MipLevel = 0u;
            RHI::RHICompletionToken Token{};
        };

        struct TrackedTextureEntry {
            std::string Key;
            std::filesystem::path SourcePath;
            CookedTextureStreamHeader Header;
            std::shared_ptr<RHI::RHITexture> Texture;
            RHI::BindlessResourceHandle BindlessHandle{};
            std::vector<bool> MipResident;
            std::vector<bool> MipInFlight;
            std::vector<PendingGPUUpload> PendingUploads;
            uint32_t CurrentMinResidentMip = 0u;
            uint32_t TargetMinResidentMip = 0u;
            uint64_t ResidentBytes = 0ull;
            uint64_t LastUsedFrame = 0ull;
        };

        static std::string NormalizeKey(const std::filesystem::path& p);
        static bool ToRHITextureFormat(CookedPixelFormat cookedFmt, RHI::RHITextureFormat& outFmt);
        void EnforceBudgetWithLRU(const std::string* protectedKey, uint64_t reserveBytes);
        void UpdateTelemetryGauge() const;

        bool m_Initialized = false;
        uint32_t m_TelemetryDomainId = 0u;
        uint64_t m_PoolBudgetBytes = 256ull * 1024ull * 1024ull;
        uint64_t m_CurrentPoolBytes = 0ull;
        uint32_t m_MaxUploadsPerFrame = 8u;
        TextureStreamingStats m_Stats{};
        std::unordered_map<std::string, TrackedTextureEntry> m_Entries;
        std::deque<PendingReadJob> m_PendingReads;
    };

} // namespace Kite
