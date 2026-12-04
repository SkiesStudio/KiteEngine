#pragma once
#include <Kite/PluginSDK.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace KiteSpline {

enum class JunctionTopology : std::uint8_t {
    T = 0u,
    X = 1u,
    Y = 2u,
    Roundabout = 3u
};

struct JunctionArm {
    std::uint64_t SplineEntityUUID = 0u;
    std::uint8_t AttachEnd = 1u; // 0 = spline start, 1 = spline end
    float Width = 8.0f;
    float FallbackAngleDeg = 0.0f;
    float RollDeg = 0.0f;
    bool Crosswalk = true;
};

struct ResolvedJunctionArm {
    std::uint64_t SplineEntityUUID = 0u;
    float OutDirXZ[2]{1.0f, 0.0f};
    float EndPosOffsetY = 0.0f;
    float Width = 8.0f;
    float RollDeg = 0.0f;
    bool Crosswalk = true;
};

struct NativeSplineJunction {
    JunctionTopology Topology = JunctionTopology::T;
    float FilletRadius = 3.0f;
    float InnerIslandRadius = 4.0f;
    float DefaultWidth = 8.0f;
    std::string MaterialPath;
    std::string SurfaceTag = "Asphalt";
    bool GenerateCollider = true;
    bool ExportNavRoad = true;
    std::vector<JunctionArm> Arms;

    // Transient runtime handles (never serialized)
    bool Running = false;
    bool GeometryDirty = true;
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    std::uint64_t RenderProxyId = 0u;
    std::uint64_t PhysicsBodyId = 0u;
    std::uint32_t CachedVertexCount = 0u;
    std::uint32_t CachedIndexCount = 0u;
    float CachedOuterRadius = 8.0f;
    std::array<float, 3> CachedBoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> CachedBoundsMax{0.0f, 0.0f, 0.0f};

    bool Valid() const noexcept;
    bool Read(const std::string& text);
    std::string Write() const;
    void RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) noexcept;
    bool ReferencesSpline(std::uint64_t splineEntityId) const noexcept;
};

struct BuiltJunctionMesh {
    std::vector<Kite::SDK::ProceduralVertexPOD> Vertices;
    std::vector<std::uint32_t> Indices;
    std::vector<float> PhysicsVerticesXYZ;
    std::vector<std::uint32_t> PhysicsIndices;
    std::vector<std::uint32_t> PhysicsSurfaceTagIds;
    float LocalBoundsMin[3]{0.0f, 0.0f, 0.0f};
    float LocalBoundsMax[3]{0.0f, 0.0f, 0.0f};
    float ComputedOuterRadius = 8.0f;
};

struct SplineJunctionBuilder {
    static std::vector<ResolvedJunctionArm> BuildDefaultOrSortedArms(
        const NativeSplineJunction& junction,
        const std::vector<ResolvedJunctionArm>& connectedOverrides);

    static bool Build(const NativeSplineJunction& junction,
                      const std::vector<ResolvedJunctionArm>& sortedArms,
                      std::uint32_t surfaceTagId,
                      BuiltJunctionMesh& outMesh);
};

} // namespace KiteSpline
