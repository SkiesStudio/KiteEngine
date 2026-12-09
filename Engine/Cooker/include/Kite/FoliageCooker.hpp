#pragma once

#include <Kite/CryptoHash.hpp>
#include <Kite/Project.hpp>
#include <Kite/Types.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct ParsedPassiveFoliageVolume {
        bool Visible = true;
        bool EnableStreaming = false;
        float StreamInRadius = 250.0f;
        float StreamOutRadius = 280.0f;
        float CellSizeMeters = 64.0f;
        float TrunkCollisionRadiusMeters = 45.0f;
        std::string DataPath;
    };

    struct ParsedFoliageCellEntry {
        int32_t CellX = 0;
        int32_t CellZ = 0;
        uint32_t SpeciesCount = 0u;
        uint32_t InstanceCount = 0u;
        uint64_t CombinedSpecHash = 0ull;
        std::array<float, 3> BoundsMin{ 0.0f, 0.0f, 0.0f };
        std::array<float, 3> BoundsMax{ 64.0f, 32.0f, 64.0f };
    };

    struct ParsedFoliageKtdc {
        float CellSizeMeters = 64.0f;
        uint32_t CellCount = 0u;
        uint32_t TotalInstanceCount = 0u;
        SHA256Digest PayloadHash{};
        std::vector<ParsedFoliageCellEntry> Cells;
        std::vector<std::string> ReferencedMaterialPaths;
        std::vector<std::string> ReferencedMeshPaths;
    };

    struct FoliageCookResult {
        bool Success = false;
        SHA256Digest ProductKey{};
        std::vector<uint8_t> CookedBytes;
        std::string ErrorMessage;
    };

    // Pure headless cooker and validator for passive kite.foliage/FoliageVolume components,
    // KTDC FOLI cell containers (.kitefoliagecells), and FoliageSpecies .kiteasset descriptors.
    class FoliageCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = 1u;
        static constexpr uint32_t ProducerToolVersion = 1u;

        static bool ParsePassiveFoliageVolumePayload(std::string_view payloadText,
                                                    ParsedPassiveFoliageVolume& out);

        static bool ParseFoliageKtdc(std::span<const uint8_t> bytes,
                                     ParsedFoliageKtdc& out,
                                     std::string* outError = nullptr);

        static SHA256Digest ComputeFoliageProductKey(uint64_t canonicalAssetUUID,
                                                     const std::string& normalizedDataPath,
                                                     const SHA256Digest& sourceFileHash,
                                                     const SHA256Digest& profileHash);

        static bool CookFoliageKtdcBinary(const ParsedFoliageKtdc& parsed,
                                           const SHA256Digest& productKey,
                                           FoliageCookResult& outResult);
    };

} // namespace Kite
