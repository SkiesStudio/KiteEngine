#pragma once
#include <Kite/Export.hpp>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct WorldPartitionCellPayload {
        int32_t TileX = 0;
        int32_t TileZ = 0;
        double CellSizeMeters = 256.0;
        std::string SceneDeltaText;
        std::vector<std::string> TerrainTilePaths;
        std::vector<std::string> FoliageCellPaths;
        std::vector<uint64_t> EmbeddedSplineUUIDs;
    };

    /**
     * @brief Binary KTDC "WPAR" (.kitecell) container serialization and worker-safe VFS loading.
     */
    class WorldPartitionContainer {
    public:
        static constexpr char kDomainFourCC[4] = { 'W', 'P', 'A', 'R' };
        static constexpr char kMetaFourCC[4] = { 'M', 'E', 'T', 'A' };
        static constexpr char kDataFourCC[4] = { 'D', 'A', 'T', 'A' };
        static constexpr uint32_t kFormatVersion = 1u;

        KITE_API static bool SerializeCell(const WorldPartitionCellPayload& payload,
                                           std::vector<uint8_t>& outBytes,
                                           std::string* outError = nullptr);

        KITE_API static bool DeserializeCell(std::span<const uint8_t> bytes,
                                             WorldPartitionCellPayload& outPayload,
                                             std::string* outError = nullptr);

        KITE_API static bool WriteCellFile(const std::filesystem::path& diskPath,
                                           const WorldPartitionCellPayload& payload,
                                           std::string* outError = nullptr);

        KITE_API static bool LoadCellFromVfs(std::string_view virtualPath,
                                             WorldPartitionCellPayload& outPayload,
                                             std::string* outError = nullptr);
    };

} // namespace Kite
