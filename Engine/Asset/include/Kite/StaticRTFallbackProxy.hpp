#pragma once

#include <Kite/Export.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct KiteMeshSource;

    inline constexpr uint32_t kStaticRTFallbackProxyMagic = 0x52505452u; // 'RTPR'
    inline constexpr uint32_t kStaticRTFallbackProxySchemaVersion = 1u;
    inline constexpr uint32_t kStaticRTFallbackProxyDefaultMaxTriangles = 2048u;

    struct StaticRTFallbackProxyProfile {
        float TargetTriangleRatio = 0.08f;
        uint32_t MinTriangleCount = 12u;
        uint32_t MaxTriangleCount = kStaticRTFallbackProxyDefaultMaxTriangles;
        float MaxRelativeError = 0.08f;
        bool OptimizeVertexFetch = true;

        bool operator==(const StaticRTFallbackProxyProfile&) const = default;
    };

    struct StaticRTFallbackProxyData {
        uint32_t SchemaVersion = kStaticRTFallbackProxySchemaVersion;
        uint32_t SourceTriangleCount = 0u;
        uint32_t SourceVertexCount = 0u;
        float RelativeError = 0.0f;
        float ObjectSpaceError = 0.0f;
        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        SHA256Digest SourceGeometryHash{};
        std::vector<glm::vec3> Positions;
        std::vector<uint32_t> Indices;

        bool IsValid() const noexcept {
            return !Positions.empty() && !Indices.empty() && (Indices.size() % 3u) == 0u;
        }

        uint32_t TriangleCount() const noexcept {
            return static_cast<uint32_t>(Indices.size() / 3u);
        }

        bool operator==(const StaticRTFallbackProxyData&) const = default;
    };

    struct StaticRTFallbackProxyBuildResult {
        bool Success = false;
        StaticRTFallbackProxyData Data;
        std::string ErrorMessage;
    };

    /// Coarse fallback triangle proxy builder for future deferred M16 Ray Tracing BLAS cooking (`KTDC RTPR`).
    class StaticRTFallbackProxyBuilder {
    public:
        KITE_API static SHA256Digest ComputeProfileHash(const StaticRTFallbackProxyProfile& profile);
        KITE_API static SHA256Digest ComputeSourceGeometryHash(const KiteMeshSource& source);

        KITE_API static StaticRTFallbackProxyBuildResult Build(
            const KiteMeshSource& source,
            const StaticRTFallbackProxyProfile& profile = {});

        KITE_API static bool Validate(const StaticRTFallbackProxyData& proxy,
                                      const KiteMeshSource* expectedSource = nullptr,
                                      std::string* outError = nullptr);

        KITE_API static bool SerializeRTProxySection(const StaticRTFallbackProxyData& proxy,
                                                     std::vector<uint8_t>& outPayload,
                                                     std::string* outError = nullptr);

        KITE_API static bool DeserializeRTProxySection(std::span<const uint8_t> payload,
                                                       StaticRTFallbackProxyData& outProxy,
                                                       std::string* outError = nullptr);

        KITE_API static bool MakeKTDCSection(const StaticRTFallbackProxyData& proxy,
                                             SectionedBinaryWriter::SectionInput& outSection,
                                             std::string* outError = nullptr);
    };

} // namespace Kite
