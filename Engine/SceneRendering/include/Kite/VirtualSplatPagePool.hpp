#pragma once

#include <Kite/Export.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

namespace Kite {

    namespace RHI {
        class RHITexture;
    }

    struct VirtualSplatPagePoolDesc {
        uint32_t IndirectionWidth = 64u;     // 64x64 = 4,096 logical terrain tiles
        uint32_t IndirectionHeight = 64u;
        uint32_t PhysicalSlotsPerAxis = 16u; // 16x16 = 256 physical splat pages
        uint32_t PageResolution = 32u;       // Texels per splat page edge
    };

    struct VirtualSplatPagePoolStats {
        uint32_t LogicalTileCapacity = 0u;
        uint32_t PhysicalSlotCapacity = 0u;
        uint32_t ResidentPageCount = 0u;
        uint64_t UpsertCount = 0ull;
        uint64_t EvictionCount = 0ull;
        uint64_t BackingBytes = 0ull;
        uint64_t ContentRevision = 0ull;
    };

    struct LayerAtlasInput {
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        const std::vector<uint8_t>* RGBA8 = nullptr;
        std::array<uint8_t, 4> FallbackRGBA{ 255u, 255u, 255u, 255u };
    };

    /**
     * @brief LRU-managed virtual splat page pool + 4x2 2D layer atlas builder.
     *
     * Fits entirely inside the existing space9 g_BindlessTextures2D[] descriptor heap
     * (SplatAtlas0, SplatAtlas1, SplatIndirection + 3 layer atlases = 6 Texture2D slots)
     * with zero root-signature growth.
     */
    class VirtualSplatPagePool {
    public:
        KITE_API static VirtualSplatPagePool& Get();

        KITE_API VirtualSplatPagePool() = default;
        KITE_API ~VirtualSplatPagePool() = default;

        KITE_API bool Init(const VirtualSplatPagePoolDesc& desc = {});
        KITE_API void Shutdown();

        KITE_API bool UpsertPage(
            int32_t tileX,
            int32_t tileZ,
            uint64_t revision,
            uint32_t srcPageRes,
            std::span<const uint8_t> splat0RGBA,
            std::span<const uint8_t> splat1RGBA,
            uint64_t frameTick = 0ull);

        KITE_API bool LookupLogicalTile(
            int32_t tileX,
            int32_t tileZ,
            uint32_t& outSlotX,
            uint32_t& outSlotY,
            uint64_t* outRevision = nullptr) const;

        KITE_API void UploadDirtyToGPU(bool nativeReady, uint64_t deviceEpoch);

        KITE_API std::shared_ptr<const RHI::RHITexture> GetSplatAtlas0Texture() const;
        KITE_API std::shared_ptr<const RHI::RHITexture> GetSplatAtlas1Texture() const;
        KITE_API std::shared_ptr<const RHI::RHITexture> GetIndirectionTexture() const;

        KITE_API VirtualSplatPagePoolStats GetStats() const;

        KITE_API static void BuildLayer2DAtlasRGBA8(
            std::span<const LayerAtlasInput> layers,
            uint32_t cellSize,
            std::vector<uint8_t>& outRGBA,
            uint32_t& outWidth,
            uint32_t& outHeight);

    private:
        struct PhysicalSlot {
            bool Occupied = false;
            int32_t TileX = 0;
            int32_t TileZ = 0;
            uint32_t IndirX = 0u;
            uint32_t IndirY = 0u;
            uint64_t Revision = 0ull;
            uint64_t LastUsedTick = 0ull;
        };

        struct TileKey {
            int32_t X = 0;
            int32_t Z = 0;
            bool operator==(const TileKey&) const = default;
        };

        struct TileKeyHasher {
            size_t operator()(const TileKey& k) const noexcept {
                const uint64_t a = static_cast<uint32_t>(k.X);
                const uint64_t b = static_cast<uint32_t>(k.Z);
                return std::hash<uint64_t>{}((a << 32u) | b);
            }
        };

        uint32_t WrapCoord(int32_t v, uint32_t mod) const noexcept;
        void WriteSlotPixelsLocked(
            uint32_t slotIdx,
            uint32_t srcRes,
            std::span<const uint8_t> splat0RGBA,
            std::span<const uint8_t> splat1RGBA);
        void SetIndirectionLocked(uint32_t ix, uint32_t iy, uint8_t slotX, uint8_t slotY, bool valid);

        mutable std::mutex m_Mutex;
        VirtualSplatPagePoolDesc m_Desc{};
        bool m_Initialized = false;
        std::vector<PhysicalSlot> m_Slots;
        std::unordered_map<TileKey, uint32_t, TileKeyHasher> m_TileToSlot;
        std::vector<uint32_t> m_IndirToSlot;
        std::vector<uint8_t> m_SplatAtlas0RGBA;
        std::vector<uint8_t> m_SplatAtlas1RGBA;
        std::vector<uint8_t> m_IndirectionRGBA;
        bool m_AtlasDirty = false;
        bool m_IndirDirty = false;
        uint64_t m_ContentRevision = 1ull;
        uint64_t m_Clock = 0ull;
        uint64_t m_UpsertCount = 0ull;
        uint64_t m_EvictionCount = 0ull;
        uint64_t m_DeviceEpoch = 0ull;
        std::shared_ptr<RHI::RHITexture> m_SplatAtlas0Tex;
        std::shared_ptr<RHI::RHITexture> m_SplatAtlas1Tex;
        std::shared_ptr<RHI::RHITexture> m_IndirectionTex;
    };

} // namespace Kite
