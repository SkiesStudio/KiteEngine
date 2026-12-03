#pragma once
#include <Kite/DecodedImage.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <functional>
namespace Kite {
    // Render-owner publication only. Asset decoding supplies CPU data; every GPU
    // replacement is a complete candidate and recoverable failure keeps last good.
    class ImageTextureCache {
    public:
        using SourceResolver = std::function<ImageSourceData(const std::filesystem::path&, const ImageDecodeOptions&)>;
        static void SetSourceResolver(SourceResolver resolver);
        static ImageSourceData Resolve(const std::filesystem::path& path, const ImageDecodeOptions& options);
        static std::shared_ptr<RHI::RHITexture> GetNative(const ImageSourceData& source);
        static RHI::RHITextureFormat ToRHIFormat(CookedPixelFormat fmt);
        static void Clear();
    };
}
