#pragma once

#include <Kite/AnimationDefinition.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/QuantizedAnimationClip.hpp>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    class AnimationClipCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = kQuantizedClipSchemaVersion;

        static SHA256Digest ComputeAnimationClipProductKey(uint64_t canonicalUUID,
                                                             std::string_view normalizedPath,
                                                             const SHA256Digest& sourceContentHash,
                                                             const SHA256Digest& cookProfileHash);

        static bool CookAnimationClipBinary(const std::filesystem::path& clipAssetPath,
                                            const SHA256Digest& productKey,
                                            std::vector<uint8_t>& outKtdcBytes,
                                            std::string& outError,
                                            QuantizedClipCompressionStats* outStats = nullptr);

        static bool CookAnimationClipFromDefinition(const AnimationClipDefinition& def,
                                                    const SHA256Digest& productKey,
                                                    std::vector<uint8_t>& outKtdcBytes,
                                                    std::string& outError,
                                                    QuantizedClipCompressionStats* outStats = nullptr);
    };

} // namespace Kite
