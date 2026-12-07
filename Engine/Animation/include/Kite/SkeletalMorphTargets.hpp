#pragma once

#include <Kite/Export.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/VertexPacking.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct SkeletalVertex;

    inline constexpr uint32_t kSkeletalMorphSchemaVersion = 1u;
    inline constexpr char kSkeletalMorphSectionFourCC[4] = { 'M', 'R', 'P', 'H' };
    inline constexpr uint32_t kMaxActiveMorphTargetsPerDraw = 32u;
    inline constexpr uint32_t kMaxMorphTargetsPerMesh = 256u;
    inline constexpr float kMorphDeltaEpsilon = 1e-5f;

    inline constexpr uint32_t kMorphDeltaFlagHasNormal = 1u << 16;
    inline constexpr uint32_t kMorphDeltaFlagHasTangent = 1u << 17;

    struct SkeletalMorphTargetMeta {
        std::string Name;
        float DefaultWeight = 0.0f;
        glm::vec3 MaxAbsPosDelta{ 0.0f };
        uint32_t AffectedVertexCount = 0u;

        bool operator==(const SkeletalMorphTargetMeta&) const = default;
    };

    /// Byte-locked 32-byte Vertex-Indexed CSR morph delta entry (SM 6.0 compatible, matches RHIMorphCSRDelta).
    struct alignas(16) SkeletalMorphCSRDelta {
        glm::vec3 DeltaPos{ 0.0f };           // offset  0
        uint32_t  TargetIndexAndFlags = 0u;   // offset 12: [0..15] TargetIndex, bit 16 HasNormal, bit 17 HasTangent
        uint32_t  DeltaNormalXY = 0u;         // offset 16: snorm16x2 of clamp(DeltaNormal.xy * 0.5f, -1, 1)
        uint32_t  DeltaNormalZTangentX = 0u;  // offset 20: snorm16x2 of clamp({DeltaNormal.z, DeltaTangent.x} * 0.5f, -1, 1)
        uint32_t  DeltaTangentYZ = 0u;        // offset 24: snorm16x2 of clamp(DeltaTangent.yz * 0.5f, -1, 1)
        uint32_t  Reserved = 0u;              // offset 28

        uint32_t GetTargetIndex() const noexcept { return TargetIndexAndFlags & 0xFFFFu; }
        bool HasNormal() const noexcept { return (TargetIndexAndFlags & kMorphDeltaFlagHasNormal) != 0u; }
        bool HasTangent() const noexcept { return (TargetIndexAndFlags & kMorphDeltaFlagHasTangent) != 0u; }

        void SetEncodedVectors(uint32_t targetIndex,
                               const glm::vec3& deltaNormal,
                               bool hasNormal,
                               const glm::vec3& deltaTangent,
                               bool hasTangent) noexcept {
            TargetIndexAndFlags = (targetIndex & 0xFFFFu) |
                                  (hasNormal ? kMorphDeltaFlagHasNormal : 0u) |
                                  (hasTangent ? kMorphDeltaFlagHasTangent : 0u);
            const auto packPair = [](float a, float b) noexcept -> uint32_t {
                const uint16_t lo = static_cast<uint16_t>(VertexPacking::PackSnorm16(a * 0.5f));
                const uint16_t hi = static_cast<uint16_t>(VertexPacking::PackSnorm16(b * 0.5f));
                return static_cast<uint32_t>(lo) | (static_cast<uint32_t>(hi) << 16u);
            };
            const glm::vec3 dn = hasNormal ? deltaNormal : glm::vec3(0.0f);
            const glm::vec3 dt = hasTangent ? deltaTangent : glm::vec3(0.0f);
            DeltaNormalXY = packPair(dn.x, dn.y);
            DeltaNormalZTangentX = packPair(dn.z, dt.x);
            DeltaTangentYZ = packPair(dt.y, dt.z);
        }

        glm::vec3 DecodeDeltaNormal() const noexcept {
            if (!HasNormal()) return glm::vec3(0.0f);
            const auto unpackPair = [](uint32_t packed, float& outA, float& outB) noexcept {
                const int16_t lo = static_cast<int16_t>(packed & 0xFFFFu);
                const int16_t hi = static_cast<int16_t>(packed >> 16u);
                outA = VertexPacking::UnpackSnorm16(lo) * 2.0f;
                outB = VertexPacking::UnpackSnorm16(hi) * 2.0f;
            };
            float nx = 0.0f, ny = 0.0f, nz = 0.0f, unused = 0.0f;
            unpackPair(DeltaNormalXY, nx, ny);
            unpackPair(DeltaNormalZTangentX, nz, unused);
            return glm::vec3(nx, ny, nz);
        }

        glm::vec3 DecodeDeltaTangent() const noexcept {
            if (!HasTangent()) return glm::vec3(0.0f);
            const auto unpackPair = [](uint32_t packed, float& outA, float& outB) noexcept {
                const int16_t lo = static_cast<int16_t>(packed & 0xFFFFu);
                const int16_t hi = static_cast<int16_t>(packed >> 16u);
                outA = VertexPacking::UnpackSnorm16(lo) * 2.0f;
                outB = VertexPacking::UnpackSnorm16(hi) * 2.0f;
            };
            float unused = 0.0f, tx = 0.0f, ty = 0.0f, tz = 0.0f;
            unpackPair(DeltaNormalZTangentX, unused, tx);
            unpackPair(DeltaTangentYZ, ty, tz);
            return glm::vec3(tx, ty, tz);
        }

        bool operator==(const SkeletalMorphCSRDelta&) const = default;
    };
    static_assert(sizeof(SkeletalMorphCSRDelta) == 32u, "SkeletalMorphCSRDelta must be 32 bytes");

    struct SkeletalMorphVertexDelta {
        uint32_t VertexIndex = 0u;
        glm::vec3 DeltaPos{ 0.0f };
        glm::vec3 DeltaNormal{ 0.0f };
        glm::vec3 DeltaTangent{ 0.0f };
        bool HasNormal = false;
        bool HasTangent = false;
    };

    struct SkeletalMorphTargetInput {
        std::string Name;
        float DefaultWeight = 0.0f;
        std::vector<SkeletalMorphVertexDelta> Deltas;
    };

    /// Packs vertex-indexed CSR span into SkeletalVertex::MorphVertexIndexOrAux:
    /// bits [0..23] = start CSR delta index, bits [24..31] = delta count for this vertex (0..255).
    inline constexpr uint32_t PackMorphVertexAux(uint32_t spanStart, uint32_t count) noexcept {
        return (count == 0u) ? 0u : ((spanStart & 0x00FFFFFFu) | ((count & 0xFFu) << 24u));
    }

    inline constexpr uint32_t UnpackMorphVertexSpanStart(uint32_t aux) noexcept {
        return aux & 0x00FFFFFFu;
    }

    inline constexpr uint32_t UnpackMorphVertexSpanCount(uint32_t aux) noexcept {
        return (aux >> 24u) & 0xFFu;
    }

    struct SkeletalMorphTargetData {
        uint32_t SchemaVersion = kSkeletalMorphSchemaVersion;
        uint32_t SourceVertexCount = 0u;
        std::vector<SkeletalMorphTargetMeta> Targets;
        std::vector<SkeletalMorphCSRDelta> CSRDeltas;

        KITE_API static bool BuildFromSparseInput(uint32_t vertexCount,
                                                  std::span<const SkeletalMorphTargetInput> targets,
                                                  std::span<SkeletalVertex> ioVertices,
                                                  SkeletalMorphTargetData& outData,
                                                  std::string* outDiagnostic = nullptr);

        KITE_API int32_t FindTargetIndex(std::string_view name) const noexcept;
        KITE_API glm::vec3 ComputeConservativeMaxAbsDelta(std::span<const float> weights) const noexcept;

        KITE_API bool Validate(uint32_t vertexCount,
                               std::span<const SkeletalVertex> vertices,
                               std::string* outDiagnostic = nullptr) const;

        KITE_API static bool SerializeMRPHSection(const SkeletalMorphTargetData& data,
                                                  std::vector<uint8_t>& outBytes,
                                                  std::string* outDiagnostic = nullptr);

        KITE_API static bool DeserializeMRPHSection(std::span<const uint8_t> bytes,
                                                    SkeletalMorphTargetData& outData,
                                                    std::string* outDiagnostic = nullptr);

        KITE_API static bool MakeMRPHSectionInput(const SkeletalMorphTargetData& data,
                                                  SectionedBinaryWriter::SectionInput& outSection,
                                                  std::string* outDiagnostic = nullptr);

        bool operator==(const SkeletalMorphTargetData&) const = default;
    };

} // namespace Kite
