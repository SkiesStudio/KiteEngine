#pragma once
#include <Kite/Export.hpp>
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>

namespace Kite {
    class RenderWorld;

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

    // One classification per authored static mesh, before submesh expansion.
    struct MeshCullStats {
        uint32_t InputInstances = 0;
        uint32_t InstancesCulledByBroadphase = 0;
        uint32_t InstancesCulledByDistance = 0;
        uint32_t InstancesCulledByScreenSize = 0;
        uint32_t InstancesCulledByFrustum = 0;
        uint32_t InstancesUnresolved = 0;
        uint32_t InstancesRetained = 0;
        bool UsedReferenceScan = false;
        bool ScratchFallback = false;

        void Record(MeshCullReason reason, bool intersects) {
            if (reason == MeshCullReason::Distance) ++InstancesCulledByDistance;
            else if (reason == MeshCullReason::ScreenSize) ++InstancesCulledByScreenSize;
            else if (!intersects) ++InstancesCulledByFrustum;
            else ++InstancesRetained;
        }
        bool Reconciles() const {
            return InputInstances == InstancesCulledByBroadphase + InstancesCulledByDistance +
                InstancesCulledByScreenSize + InstancesCulledByFrustum + InstancesUnresolved + InstancesRetained;
        }
    };

    KITE_API bool SweptMeshBounds(glm::vec3 localMin, glm::vec3 localMax, const glm::mat4& current,
                                  const glm::mat4* previous, double margin, MeshCullBounds& out);
    KITE_API bool ResolvedMeshBounds(const RenderWorld& world, size_t index, glm::vec3 localMin,
                                     glm::vec3 localMax, MeshCullBounds& out);
    KITE_API MeshCullStats BeginMeshCullStats(const RenderWorld& world);

    KITE_API MeshCullBounds TransformMeshBounds(glm::vec3 localMin, glm::vec3 localMax,
                                                const glm::mat4& transform);
    KITE_API MeshCullReason EvaluateMeshCulling(const MeshCullView& view, const MeshCullBounds& bounds,
                                               double maxDrawDistance, double minScreenSizePx);
}
