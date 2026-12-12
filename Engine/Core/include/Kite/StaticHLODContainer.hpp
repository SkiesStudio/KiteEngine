#pragma once
#include <Kite/CryptoHash.hpp>
#include <glm/glm.hpp>
#include <array>
#include <compare>
#include <vector>

namespace Kite {
    struct StaticHLODMember {
        uint64_t Entity = 0;
        uint32_t Submesh = 0;
        auto operator<=>(const StaticHLODMember&) const = default;
    };

    struct StaticHLODVertex {
        glm::vec3 Position{};
        glm::vec3 Normal{0, 0, 1};
        glm::vec4 Tangent{1, 0, 0, 1};
        glm::vec2 UV{};
    };
    static_assert(sizeof(StaticHLODVertex) == 48);

    struct StaticHLOD {
        uint64_t World = 0;
        int32_t X = 0, Z = 0;
        uint32_t Layer = 0;
        bool CastShadow = true;
        glm::dvec3 Origin{};
        glm::vec3 Min{}, Max{};
        float ErrorMeters = 0;
        SHA256Digest Coverage{}, Revision{};
        std::vector<StaticHLODMember> Members;
        std::vector<StaticHLODVertex> Vertices;
        std::vector<uint32_t> Indices;
        // Albedo, tangent-space normal, occlusion/roughness/metallic.
        std::array<SHA256Digest, 3> Pages{};
        KITE_API SHA256Digest CoverageKey() const;
        KITE_API std::string Path() const;
        KITE_API std::string PagePath(size_t page) const;
    };

    struct StaticHLODContainer {
        KITE_API static bool Encode(const StaticHLOD&, std::vector<uint8_t>&, std::string&);
        KITE_API static bool Decode(std::span<const uint8_t>, StaticHLOD&, std::string&);
    };
}
