#pragma once
#include <Kite/Export.hpp>

#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    inline constexpr char kVFXVectorFieldKTDCDomain[4] = { 'V', 'F', 'L', 'D' };
    inline constexpr char kVFXVectorFieldSectionFourCC[4] = { 'G', 'R', 'I', 'D' };
    inline constexpr uint32_t kVFXVectorFieldSchemaVersion = 1u;
    inline constexpr uint32_t kVFXVectorFieldMaxDim = 256u;
    inline constexpr uint64_t kVFXVectorFieldMaxVoxels = 16777216ull;

    struct alignas(4) VFXVectorFieldGridHeader {
        uint32_t SizeX = 0u;
        uint32_t SizeY = 0u;
        uint32_t SizeZ = 0u;
        float BoundsMin[3]{ -1.0f, -1.0f, -1.0f };
        float BoundsMax[3]{  1.0f,  1.0f,  1.0f };
    };
    static_assert(sizeof(VFXVectorFieldGridHeader) == 36u, "VFXVectorFieldGridHeader ABI must be 36 bytes");

    /// Pure-CPU 3D velocity vector field resource (.fga / KTDC VFLD GRID v1).
    /// Strictly RHI-free and Physics-free; tracks CPU backing under MemoryDomain::VFXVectorFields.
    struct ParticleVectorFieldData {
        uint32_t SizeX = 0u;
        uint32_t SizeY = 0u;
        uint32_t SizeZ = 0u;
        glm::vec3 BoundsMin{ -1.0f, -1.0f, -1.0f };
        glm::vec3 BoundsMax{  1.0f,  1.0f,  1.0f };
        std::vector<glm::vec3> Vectors;
        std::vector<uint16_t> PackedRGBA16F; // 4 * SizeX * SizeY * SizeZ IEEE-754 half-float words
        uint64_t ContentHash = 0ull;

        KITE_API ParticleVectorFieldData() = default;
        KITE_API ~ParticleVectorFieldData();
        KITE_API ParticleVectorFieldData(const ParticleVectorFieldData& other);
        KITE_API ParticleVectorFieldData& operator=(const ParticleVectorFieldData& other);
        KITE_API ParticleVectorFieldData(ParticleVectorFieldData&& other) noexcept;
        KITE_API ParticleVectorFieldData& operator=(ParticleVectorFieldData&& other) noexcept;

        bool IsValid() const noexcept {
            const uint64_t voxelCount = static_cast<uint64_t>(SizeX) * SizeY * SizeZ;
            return SizeX > 0u && SizeY > 0u && SizeZ > 0u &&
                   Vectors.size() == voxelCount &&
                   PackedRGBA16F.size() == voxelCount * 4ull;
        }

        KITE_API void Clear();

        /// Quantizes Vectors into PackedRGBA16F, decodes back to Vectors for bit-close CPU/GPU parity,
        /// updates ContentHash, and registers CPU memory telemetry under MemoryDomain::VFXVectorFields.
        KITE_API void FinalizeFromVectors();

        /// Trilinear lookup matching GPU Texture3D Clamp-to-Edge sampling. Returns zero outside bounds if !tiled.
        KITE_API glm::vec3 SampleTrilinear(const glm::vec3& localPos, bool tiled = false) const noexcept;

        KITE_API static bool ParseFGA(std::string_view fgaText,
                                      ParticleVectorFieldData& outData,
                                      std::string* outError = nullptr);

        KITE_API static bool SerializeToKTDC(const ParticleVectorFieldData& data,
                                             const std::array<uint8_t, 32>& productKey,
                                             std::vector<uint8_t>& outBytes,
                                             std::string* outError = nullptr);

        KITE_API static bool DeserializeFromKTDC(std::span<const uint8_t> ktdcBytes,
                                                 ParticleVectorFieldData& outData,
                                                 std::string* outError = nullptr);

        /// Loads from Strict-VFS or host filesystem: supports KTDC VFLD binary, AssetKind::VectorField DSL, and .fga ASCII.
        KITE_API static bool LoadFromFile(const std::string& path,
                                          ParticleVectorFieldData& outData,
                                          std::string* outError = nullptr);

        KITE_API static std::shared_ptr<const ParticleVectorFieldData> AcquireCached(
            const std::string& path,
            std::string* outError = nullptr);

        KITE_API static void ClearCache();

    private:
        void UpdateTrackedMemoryBytes(size_t newBytes) noexcept;
        size_t m_TrackedMemoryBytes = 0u;
    };

} // namespace Kite
