#pragma once
#include <Kite/StaticHLODContainer.hpp>
#include <map>

namespace Kite {
    // Only surfaces with an explicit, time-invariant opaque material may merge.
    enum class HLODSurface { Opaque, Movable, Interactive, Skinned, Translucent, Animated, Unsupported, Terrain };
    struct HLODSource {
        StaticHLODMember Member;
        glm::dmat4 Model{1};
        std::vector<StaticHLODVertex> Vertices;
        std::vector<uint32_t> Indices;
        HLODSurface Surface = HLODSurface::Unsupported;
        bool CastShadow = true;
        glm::vec3 LinearColor{1};
        float Roughness = 0.5f, Metallic = 0;
        SHA256Digest MaterialRevision{};
    };

    struct HLODBakeRequest {
        uint64_t World = 0;
        int32_t X = 0, Z = 0;
        uint32_t Layer = 0;
        glm::dvec3 Origin{};
        uint32_t MaxTriangles = 4000;
        float SwitchMeters = 256, FocalPixels = 935;
        std::vector<HLODSource> Sources;
    };

    struct HLODBakeResult {
        StaticHLOD Proxy;
        std::map<StaticHLODMember, HLODSurface> Excluded;
        std::map<std::string, std::vector<uint8_t>> Files;
        bool Reused = false;
    };

    class DerivedCacheStore;
    class StaticMeshHLODBaker {
    public:
        static bool Bake(const HLODBakeRequest&, HLODBakeResult&, std::string&, DerivedCacheStore* = nullptr);
        static bool Geometry(const HLODBakeRequest&, HLODBakeResult&, std::string&);
    };
}
