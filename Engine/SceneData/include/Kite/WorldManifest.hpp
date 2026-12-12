#pragma once
#include <Kite/WorldCell.hpp>

namespace Kite {
    struct WorldManifestCodec {
        KITE_API static std::string Path(uint64_t world);
        KITE_API static std::string CellPath(uint64_t world, WorldCellKey key);
        KITE_API static std::string Encode(const WorldManifest& manifest);
        KITE_API static bool Decode(std::string_view data, const WorldPartitionDocument& doc,
                                    WorldManifest& out, std::string& error);
    };
}
