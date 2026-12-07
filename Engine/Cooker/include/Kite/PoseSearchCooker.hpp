#pragma once

#include <Kite/CryptoHash.hpp>
#include <Kite/PoseSearchDatabase.hpp>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    class PoseSearchCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = kPoseSearchSchemaVersion;

        static SHA256Digest ComputePoseSearchProductKey(uint64_t canonicalUUID,
                                                          std::string_view normalizedPath,
                                                          const SHA256Digest& sourceContentHash,
                                                          const SHA256Digest& cookProfileHash);

        static bool CookPoseSearchDatabaseBinary(const std::filesystem::path& dbAssetPath,
                                                 const SHA256Digest& productKey,
                                                 std::vector<uint8_t>& outKtdcBytes,
                                                 std::string& outError);
    };

} // namespace Kite
