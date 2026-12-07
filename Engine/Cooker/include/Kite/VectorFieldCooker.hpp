#pragma once

#include <Kite/CryptoHash.hpp>
#include <Kite/ParticleVectorField.hpp>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    class VectorFieldCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = kVFXVectorFieldSchemaVersion;

        static SHA256Digest ComputeVectorFieldProductKey(uint64_t canonicalUUID,
                                                         std::string_view normalizedPath,
                                                         const SHA256Digest& sourceContentHash,
                                                         const SHA256Digest& cookProfileHash);

        static bool CookVectorFieldBinary(const std::filesystem::path& vfPath,
                                          const SHA256Digest& productKey,
                                          std::vector<uint8_t>& outKtdcBytes,
                                          std::string& outError);
    };

} // namespace Kite
