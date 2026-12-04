#pragma once
#include <Kite/CryptoHash.hpp>
#include <Kite/Export.hpp>
#include <Kite/Navigation/NavTypes.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite::Navigation {

    class KITE_API NavMeshSerializer {
    public:
        static bool SerializeToKTDC(const NavMeshAssetData& asset,
                                    std::vector<uint8_t>& outBytes,
                                    std::string* outError = nullptr,
                                    const Kite::SHA256Digest* explicitProductKey = nullptr);

        static bool DeserializeFromKTDC(std::span<const uint8_t> bytes,
                                        NavMeshAssetData& outAsset,
                                        std::string* outError = nullptr);

        static bool PeekMetaFromKTDC(std::span<const uint8_t> bytes,
                                     NavMeshMetaV1& outMeta,
                                     std::vector<NavAgentProfile>* outProfiles = nullptr,
                                     std::string* outError = nullptr);
    };

} // namespace Kite::Navigation
