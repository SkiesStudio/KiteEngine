#pragma once
#include <Kite/WorldPartitionDocument.hpp>
#include <Kite/CryptoHash.hpp>

namespace Kite {
    // World and revision belong to the enclosing manifest.
    struct WorldCellKey {
        WorldTileCoord Tile;
        uint8_t Layer = 0;
        bool operator==(const WorldCellKey&) const = default;
        bool operator<(const WorldCellKey& b) const {
            return Tile == b.Tile ? Layer < b.Layer : Tile < b.Tile;
        }
    };

    struct WorldDependency {
        std::string Path;
        uint64_t Bytes = 0;
        bool Required = true;
        bool operator==(const WorldDependency&) const = default;
    };

    struct WorldCellSpec {
        WorldCellKey Key;
        glm::dvec3 Min{}, Max{};
        std::string Path;
        uint64_t Bytes = 0, ExpandedBytes = 0;
        // Per-cell source revision permits reuse across world manifest revisions.
        uint64_t ContentRevision = 0;
        SHA256Digest Hash;
        std::vector<WorldDependency> Dependencies;
        std::vector<uint64_t> Roots;
    };

    struct WorldManifest {
        WorldPartitionDocument Document;
        uint64_t Revision = 0;
        std::vector<WorldCellSpec> Cells;
    };
}
