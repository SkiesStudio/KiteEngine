#include <Kite/MeshCulling.hpp>
#include <Kite/RenderWorld.hpp>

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

    MeshCullStats BeginMeshCullStats(const RenderWorld& world) {
        const auto& extraction = world.MeshExtraction;
        MeshCullStats stats;
        stats.InputInstances = extraction.Active;
        stats.InstancesCulledByBroadphase = extraction.Active - extraction.Candidates;
        stats.UsedReferenceScan = !extraction.UsedGrid;
        stats.ScratchFallback = extraction.ScratchFallback;
        return stats;
    }

    bool SweptMeshBounds(glm::vec3 localMin, glm::vec3 localMax, const glm::mat4& current,
                         const glm::mat4* previous, double margin, MeshCullBounds& out) {
        if (!std::isfinite(margin) || margin < 0.0 || !glm::all(glm::lessThanEqual(localMin, localMax))) return false;
        auto expand = [&](const glm::mat4& pose, MeshCullBounds& box) {
            box = TransformMeshBounds(localMin, localMax, pose);
            for (int i = 0; i < 3; ++i) {
                // Include both world-space offsets and offsets measured in local units.
                const double scale = std::abs(double(pose[0][i])) + std::abs(double(pose[1][i])) +
                                     std::abs(double(pose[2][i]));
                const double pad = margin * std::max(1.0, scale);
                box.Min[i] -= pad;
                box.Max[i] += pad;
                if (!std::isfinite(box.Min[i]) || !std::isfinite(box.Max[i])) return false;
            }
            return true;
        };
        if (!expand(current, out)) return false;
        if (previous) {
            MeshCullBounds old;
            if (!expand(*previous, old)) return false;
            out.Min = glm::min(out.Min, old.Min);
            out.Max = glm::max(out.Max, old.Max);
        }
        return true;
    }

    bool ResolvedMeshBounds(const RenderWorld& world, size_t index, glm::vec3 localMin,
                            glm::vec3 localMax, MeshCullBounds& out) {
        if (index >= world.Meshes.size()) return false;
        const auto& instance = world.Meshes[index];
        double displacement = instance.MaxDisplacementExtent;
        if (displacement < 0 || !std::isfinite(displacement) ||
            !std::isfinite(instance.MaxWPOExtent) || instance.MaxWPOExtent < 0) return false;
        const auto count = std::max<size_t>(1, world.GetSubmeshMaterialCount(instance));
        for (size_t i = 0; i < count; ++i) {
            const auto& material = world.GetSubmeshMaterialRecord(instance, i);
            const double extent = material.MaxDisplacementExtent;
            if (!std::isfinite(extent) || extent < 0 || (material.UsesDisplacement && extent == 0) ||
                (material.UseCustomShader && !instance.MaxWPOExtent)) return false;
            displacement = std::max(displacement, extent);
        }
        // Bound the complete sweep in local space, including offsets and
        // interpolated width/height scales used by VisBufferSplineDeform.
        const auto sourceMin = localMin, sourceMax = localMax;
        for (const auto& spline : world.SplineDeforms) {
            if (spline.WorldMeshIndex != index) continue;
            if (!spline.Samples || spline.Samples->empty()) return false;
            const auto span = sourceMax - sourceMin;
            const int lateral = spline.DeformAxis == 0 ? (span.z >= span.x ? 0 : 2)
                : (spline.DeformAxis <= 2 ? 0 : 2);
            float width = 1.0f, height = 1.0f;
            for (const auto& sample : *spline.Samples) {
                const auto pos = glm::vec3(sample.PositionAndArcLength);
                if (!std::isfinite(sample.UpAndWidthScale.w) || !std::isfinite(sample.RightAndHeightScale.w) ||
                    !std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return false;
                if (spline.ScaleToWidth)
                    width = std::max(width, std::abs(sample.UpAndWidthScale.w) / std::max(0.05f, span[lateral]));
                height = std::max(height, std::abs(sample.RightAndHeightScale.w));
                localMin = glm::min(localMin, pos);
                localMax = glm::max(localMax, pos);
            }
            const auto extent = glm::max(glm::abs(sourceMin), glm::abs(sourceMax));
            const float radius = extent[lateral] * width + extent.y * height +
                std::abs(spline.LateralOffset) + std::abs(spline.VerticalOffset);
            if (!std::isfinite(radius)) return false;
            localMin -= glm::vec3(radius);
            localMax += glm::vec3(radius);
        }
        return SweptMeshBounds(localMin, localMax, instance.WorldTransform,
            instance.HasMotionHistory ? &instance.PrevWorldTransform : nullptr,
            displacement + instance.MaxWPOExtent, out);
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
