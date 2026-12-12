#pragma once
#include <Kite/WorldPartitionContainer.hpp>
#include <Kite/CryptoHash.hpp>

namespace Kite {
    // WPAR v2 carries the v1 scene/terrain/foliage/spline payload in a
    // checksummed section. Only a matching manifest may activate the result.
    struct LiveWorldCell {
        uint64_t World = 0, Revision = 0;
        uint32_t Layer = 0;
        double Min[3]{}, Max[3]{};
        SHA256Digest Source;
        std::string HLODAssetPath;
        std::vector<uint64_t> Roots;
        std::vector<std::string> Dependencies;
        WorldPartitionCellPayload Payload;
    };

    struct WorldCellContainer {
        KITE_API static bool Encode(const LiveWorldCell&, std::vector<uint8_t>&, std::string& error);
        KITE_API static bool Decode(std::span<const uint8_t>, LiveWorldCell&, std::string& error);
    };
}
