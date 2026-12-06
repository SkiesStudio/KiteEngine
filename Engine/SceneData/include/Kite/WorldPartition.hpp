#pragma once
#include <Kite/WorldPartitionContainer.hpp>

#include <glm/glm.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

namespace Kite {

    struct WorldOriginFrame {
        glm::dvec3 OriginD{ 0.0 };
        uint64_t Generation = 1ull;

        glm::vec3 ToLocalFloat(const glm::dvec3& worldD) const noexcept {
            return glm::vec3(worldD - OriginD);
        }

        glm::dvec3 ToWorldDouble(const glm::vec3& localF) const noexcept {
            return OriginD + glm::dvec3(localF);
        }
    };

    struct WorldTileCoord {
        int32_t X = 0;
        int32_t Z = 0;

        bool operator==(const WorldTileCoord& other) const noexcept {
            return X == other.X && Z == other.Z;
        }

        bool operator<(const WorldTileCoord& other) const noexcept {
            if (X != other.X) return X < other.X;
            return Z < other.Z;
        }

        static WorldTileCoord FromWorldPosition(const glm::dvec3& posD, double cellSizeMeters) noexcept {
            const double inv = (cellSizeMeters > 1e-6) ? (1.0 / cellSizeMeters) : (1.0 / 256.0);
            return WorldTileCoord{
                static_cast<int32_t>(std::floor(posD.x * inv)),
                static_cast<int32_t>(std::floor(posD.z * inv))
            };
        }
    };

    struct WorldTileCoordHash {
        size_t operator()(const WorldTileCoord& c) const noexcept {
            const uint64_t x = static_cast<uint32_t>(c.X);
            const uint64_t z = static_cast<uint32_t>(c.Z);
            uint64_t h = (x << 32) ^ z;
            h ^= (h >> 33);
            h *= 0xff51afd7ed558ccduLL;
            h ^= (h >> 33);
            h *= 0xc4ceb9fe1a85ec53uLL;
            h ^= (h >> 33);
            return static_cast<size_t>(h);
        }
    };

    struct WorldPartitionConfig {
        bool Enabled = false;
        double CellSizeMeters = 256.0;
        double StreamInRadiusMeters = 512.0;
        double StreamOutRadiusMeters = 640.0;
        uint32_t MaxConcurrentLoads = 4u;
        uint32_t MaxActivationsPerTick = 4u;
        uint64_t RamBudgetBytes = 256ull * 1024ull * 1024ull;
        std::string CellDirectory = "world_cells";
    };

    struct WorldStreamingSourceComponent {
        bool Enabled = true;
        float RadiusScale = 1.0f;
        int32_t Priority = 0;
        bool FollowMainCamera = true;
    };

    enum class WorldCellResidencyState : uint8_t {
        Unloaded = 0,
        Loading = 1,
        Loaded = 2
    };

    struct WorldCellRecord {
        WorldTileCoord Coord{};
        std::string VirtualPath;
        WorldCellResidencyState State = WorldCellResidencyState::Unloaded;
        uint64_t LastUsedTick = 0ull;
        uint64_t EstimatedRamBytes = 0ull;
    };

} // namespace Kite
