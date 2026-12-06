#pragma once

#include <Kite/CryptoHash.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/Project.hpp>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct TextureCookRequest {
        std::string AuthoredRef;              // Normalized ref for manifest / ProductKey
        std::string UsageTag = "Color_sRGB";  // "Color_sRGB" | "NormalMap" | "Data_Linear" | "HDR" | "UI"
        std::string CompressionHint;          // Optional TextureDescriptor::Compression ("BC7", "BC5", "BC4", "BC3", "BC1", "None")
        bool GenerateMips = true;
        bool FlipVertically = false;          // Matches runtime MaterialTextureCache/MaterialGraph UV orientation when set
        bool AlphaWeightedMips = false;
        uint32_t DescriptorMaxResolution = 0; // Optional TextureDescriptor::MaxResolution
        bool HighQualityBC7 = false;          // Development fast vs Shipping quality preset
        ProjectCookProfileConfig Profile{};
        SHA256Digest ProfileHash{};
        uint64_t SourceUUID = 0;
    };

    struct TextureCookResult {
        bool Success = false;
        CookedPixelFormat PixelFormat = CookedPixelFormat::RGBA8_UNORM;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t Depth = 1;
        uint32_t MipCount = 0;
        uint64_t SourceRevision = 0;
        SHA256Digest ProductKey{};
        std::string DerivedPath;              // e.g. "derived/tex/<hash16>.kitetex"
        std::vector<uint8_t> KiteTexBytes;
        std::string ErrorMessage;
    };

    // Offline CPU texture compressor producing .kitetex (KTDC TEX2) payloads using ThirdParty/bc7enc_rdo.
    // Linked PRIVATE to Engine/Cooker only; excluded from shipping KiteRuntime.
    class TextureCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = 1;
        static constexpr uint32_t ProducerToolVersion = 1;
        static constexpr uint32_t kCookedIESLUTWidth = 128u;
        static constexpr uint32_t kCookedIESLUTHeight = 32u;
        static constexpr uint32_t kCookedColorLUTSize = 32u;

        static SHA256Digest ComputeTextureProductKey(const TextureCookRequest& request,
                                                     const SHA256Digest& sourceFileHash);

        static CookedPixelFormat SelectTargetFormat(const std::string& usageTag,
                                                    const std::string& compressionHint,
                                                    const ProjectCookProfileConfig& profile,
                                                    uint32_t width,
                                                    uint32_t height,
                                                    uint32_t sourceChannels,
                                                    bool hasNonOpaqueAlpha,
                                                    bool isHDR);

        static TextureCookResult CookImageBytes(std::span<const uint8_t> rawImageBytes,
                                                const TextureCookRequest& request,
                                                const SHA256Digest* precomputedSourceHash = nullptr);

        static TextureCookResult CookIESBytes(std::span<const uint8_t> rawIESBytes,
                                              const TextureCookRequest& request,
                                              const SHA256Digest* precomputedSourceHash = nullptr);

        static TextureCookResult CookCubeLUTBytes(std::span<const uint8_t> rawCubeBytes,
                                                  const TextureCookRequest& request,
                                                  const SHA256Digest* precomputedSourceHash = nullptr);

        static TextureCookResult CookFile(const std::filesystem::path& filePath,
                                          const TextureCookRequest& request);
    };

} // namespace Kite
