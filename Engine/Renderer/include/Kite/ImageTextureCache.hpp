#pragma once
#include <Kite/Export.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <cstdint>
#include <functional>
namespace Kite {
    struct ImageTextureCacheStats {
        uint64_t EntryCount = 0;
        uint64_t ResidentBytes = 0;
        uint64_t BudgetBytes = 0;
        uint64_t CacheHits = 0;
        uint64_t UploadCount = 0;
        uint64_t EvictionCount = 0;
    };

    // Render-owner publication only. Asset decoding supplies CPU data; every GPU
    // replacement is a complete candidate and recoverable failure keeps last good.
    class ImageTextureCache {
    public:
        using SourceResolver = std::function<ImageSourceData(const std::filesystem::path&, const ImageDecodeOptions&)>;
        KITE_API static void SetSourceResolver(SourceResolver resolver);
        KITE_API static ImageSourceData Resolve(const std::filesystem::path& path, const ImageDecodeOptions& options);
        KITE_API static std::shared_ptr<RHI::RHITexture> GetNative(const ImageSourceData& source);
        KITE_API static RHI::RHITextureFormat ToRHIFormat(CookedPixelFormat fmt);
        KITE_API static void SetVRAMBudgetBytes(uint64_t budgetBytes);
        KITE_API static uint64_t GetVRAMBudgetBytes();
        KITE_API static ImageTextureCacheStats GetStats();
        KITE_API static void ResetStats();
        KITE_API static void Clear();
    };
}
