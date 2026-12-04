#pragma once
#include <Kite/NavigationGeometryAdapter.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/Types.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct NavMeshCookResult {
        bool Succeeded = false;
        std::vector<uint8_t> CookedBytes;
        uint64_t SceneGeometryHash = 0;
        uint64_t ExternalProviderHash = 0;
        uint64_t ConfigAndLinksHash = 0;
        uint32_t TotalTiles = 0;
        uint32_t AgentLayerCount = 0;
        std::string ErrorMessage;
    };

    class NavigationCooker {
    public:
        static constexpr u32 ProducerSchemaVersion = 1;
        static constexpr u32 ProducerToolVersion = 1;

        [[nodiscard]] static SHA256Digest ComputeNavMeshProductKey(uint64_t sceneUUID,
                                                                   uint64_t volumeUUID,
                                                                   const std::string& normalizedScenePath,
                                                                   uint64_t sceneGeometryHash,
                                                                   uint64_t configAndLinksHash,
                                                                   const SHA256Digest& cookProfileHash);

        [[nodiscard]] static NavMeshCookResult CookVolumeToKTDC(const ExtractedNavVolume& volume,
                                                                const SHA256Digest* explicitProductKey = nullptr);

        [[nodiscard]] static bool ValidatePrebakedNavMesh(std::span<const uint8_t> ktdcBytes,
                                                          const ExtractedNavVolume& volume,
                                                          bool requireExternalProviders,
                                                          std::string* outError = nullptr);
    };

} // namespace Kite
