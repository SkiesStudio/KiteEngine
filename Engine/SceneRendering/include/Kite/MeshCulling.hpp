#pragma once
#include <Kite/Export.hpp>
#include <glm/glm.hpp>
#include <cstdint>

namespace Kite {
    struct MeshCullBounds {
        glm::dvec3 Min{}, Max{};
    };

    struct MeshCullView {
        // Matrix, camera and bounds must all use the same rebased frame.
        glm::dmat4 ClipZO{1.0};
        glm::dvec3 Camera{};
        glm::uvec2 Viewport{};
        double DefaultMinScreenSizePx = 0.0;
        double DistanceScale = 1.0;
        double ScreenSizeScale = 1.0;
        bool Orthographic = false;
        bool PreserveContributors = false;
    };

    enum class MeshCullReason : uint8_t { Keep, Distance, ScreenSize };

    KITE_API MeshCullBounds TransformMeshBounds(glm::vec3 localMin, glm::vec3 localMax,
                                                const glm::mat4& transform);
    KITE_API MeshCullReason EvaluateMeshCulling(const MeshCullView& view, const MeshCullBounds& bounds,
                                               double maxDrawDistance, double minScreenSizePx);
}
