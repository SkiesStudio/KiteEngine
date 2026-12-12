#include <Kite/MeshCulling.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace Kite {
    MeshCullBounds TransformMeshBounds(glm::vec3 localMin, glm::vec3 localMax, const glm::mat4& transform) {
        MeshCullBounds result{glm::dvec3(transform[3]), glm::dvec3(transform[3])};
        for (int i = 0; i < 3; ++i) {
            const auto a = glm::dvec3(transform[i]) * double(localMin[i]);
            const auto b = glm::dvec3(transform[i]) * double(localMax[i]);
            result.Min += glm::min(a, b);
            result.Max += glm::max(a, b);
        }
        return result;
    }

    MeshCullReason EvaluateMeshCulling(const MeshCullView& view, const MeshCullBounds& bounds,
                                       double maxDrawDistance, double minScreenSizePx) {
        if (view.PreserveContributors) return MeshCullReason::Keep;
        const double threshold = (minScreenSizePx == 0 ? view.DefaultMinScreenSizePx : minScreenSizePx)
            * view.ScreenSizeScale;
        const double limit = maxDrawDistance * view.DistanceScale;
        const bool distance = maxDrawDistance > 0 && limit > 0 && std::isfinite(limit);
        const bool screen = !view.Orthographic && minScreenSizePx >= 0 && view.ScreenSizeScale > 0 &&
            threshold > 0 && std::isfinite(threshold) && view.Viewport.x && view.Viewport.y;
        if (!distance && !screen) return MeshCullReason::Keep;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(bounds.Min[i]) || !std::isfinite(bounds.Max[i]) || bounds.Min[i] > bounds.Max[i] ||
                !std::isfinite(view.Camera[i])) return MeshCullReason::Keep;
        constexpr double tolerance = 16.0 * std::numeric_limits<float>::epsilon();
        if (distance) {
            const auto nearest = glm::clamp(view.Camera, bounds.Min, bounds.Max);
            const double nearestDistance = glm::length(nearest - view.Camera);
            if (std::isfinite(nearestDistance) && nearestDistance > limit + tolerance * std::max(1.0, limit))
                return MeshCullReason::Distance;
        }
        if (!screen) return MeshCullReason::Keep;

        glm::dvec2 low(std::numeric_limits<double>::max()), high(-low);
        for (unsigned corner = 0; corner < 8; ++corner) {
            const glm::dvec4 p((corner & 1) ? bounds.Max.x : bounds.Min.x,
                               (corner & 2) ? bounds.Max.y : bounds.Min.y,
                               (corner & 4) ? bounds.Max.z : bounds.Min.z, 1.0);
            const auto clip = view.ClipZO * p;
            // Reverse Z puts the near plane at w. Preserve both depth boundaries
            // so the same contract also works with ordinary ZO projections.
            if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z) ||
                !std::isfinite(clip.w) || clip.w <= tolerance ||
                clip.z <= 0.0 || clip.z >= clip.w * (1.0 - tolerance)) return MeshCullReason::Keep;
            const glm::dvec2 ndc = glm::dvec2(clip) / clip.w;
            const auto error = tolerance * (glm::abs(ndc) + 1.0);
            low = glm::min(low, ndc - error);
            high = glm::max(high, ndc + error);
        }
        const auto pixels = 0.5 * glm::dvec2(view.Viewport) * (high - low);
        return std::max(pixels.x, pixels.y) < threshold ? MeshCullReason::ScreenSize : MeshCullReason::Keep;
    }
}
