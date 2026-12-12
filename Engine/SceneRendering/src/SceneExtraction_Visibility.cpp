#include "SceneExtraction_Visibility.hpp"
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace Kite::Detail::SceneExtract {
    using Clock = std::chrono::steady_clock;

    bool MeshVisibilityQuery::Eligible(entt::entity e, const MeshInstance3D& mesh) const {
        const auto& reg = *m_Motion.Registry;
        return (!mesh.AssetPath.empty() || mesh.RHIMeshAsset || mesh.Source) &&
            IsEntityVisible(reg, e, m_Gameplay) && PassesCullingMask(reg, e, m_Options.CullingMask);
    }

    SpatialMeshEntry MeshVisibilityQuery::Prepare(entt::entity e, const MeshInstance3D& mesh) {
        SpatialMeshEntry item;
        if (m_Options.EditorSelection == static_cast<uint32_t>(e) ||
            (m_Options.SelectedEntities && m_Options.SelectedEntities->contains(static_cast<uint32_t>(e))))
            item.Mask = MeshView::Selection;
        auto keep = [&] {
            ++m_Stats.AlwaysIncluded;
            item.Mask |= m_Stats.RequestedMask;
            return item;
        };
        const auto& scene = *m_Motion.ScenePtr;
        const auto& reg = *m_Motion.Registry;
        // Until complete deformation limits are available, never use a
        // simulation point or the undeformed box as a render bound.
        if (mesh.MaxWPOExtent != 0 || mesh.RHIMaterialAsset || reg.any_of<MaterialComponent,
                AnimatorComponent, BoneSocketComponent>(e) || scene.GetTransformHistoryCount() ||
                m_Motion.HasInterpolatedRigAncestor(e)) return keep();
        const auto bounds = scene.ComputeEntityWorldBounds(e);
        if (bounds.Min == bounds.Max) return keep();
        const auto& transform = reg.get<TransformComponent>(e);
        const glm::dvec3 raw(transform.WorldMatrix[3]);
        const auto relative = m_Motion.ApplyOrigin ? transform.GetWorldTranslationD() - m_Motion.ViewOriginD : raw;
        for (int i = 0; i < 3; ++i) {
            const double pad = 8.0 * std::numeric_limits<float>::epsilon() *
                (1.0 + std::abs(raw[i]) + std::abs(relative[i]));
            const float lo = static_cast<float>(bounds.Min[i] - raw[i] + relative[i] - pad);
            const float hi = static_cast<float>(bounds.Max[i] - raw[i] + relative[i] + pad);
            if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi) return keep();
            item.Bounds.Min[i] = lo;
            item.Bounds.Max[i] = hi;
        }
        return item;
    }

    MeshVisibilityQuery::MeshVisibilityQuery(const SceneExtractionOptions& options,
            const PresentationMotionResolver& motion, bool gameplay, const glm::mat4* clipZO,
            RenderWorld& world, TrackedTempArena& scratch)
        : m_Options(options), m_Motion(motion), m_Stats(world.MeshExtraction), m_Gameplay(gameplay),
          m_Views(options.MeshViews) {
        const auto* settings = options.Settings;
        const bool enabled = settings && settings->EnableSpatialGridExtraction;
        if (m_Views.empty()) {
            if (!enabled || !clipZO) return;
            m_AutoViews[0] = SpatialView::FromClipZO(MeshView::Main, glm::dmat4(*clipZO), world.ViewOriginD);
            // These passes may need contributors outside the camera. Preserve
            // their entire eligible set until a tighter volume is supplied.
            auto& other = m_AutoViews[1].Mask;
            if (options.SharedCameraSnapshot) other |= MeshView::Capture;
            if (settings->EnableShadows && (world.DirectionalLight || !world.AdditionalDirectionalLights.empty() ||
                    !world.PointLights.empty() || !world.SpotLights.empty())) other |= MeshView::Shadow;
            if (settings->EnableDDGI || world.DDGIProbeGrid) other |= MeshView::Probe;
            if (!world.ReflectionProbes.empty() || !world.PlanarReflectors.empty()) other |= MeshView::Reflection;
            if (settings->EnableRayTracing) other |= MeshView::RayTracing;
            m_Views = std::span(m_AutoViews).first(other ? 2 : 1);
        }
        for (const auto& view : m_Views) m_Stats.RequestedMask |= view.Mask;
        if (!m_Stats.RequestedMask || !enabled || options.ForceMeshReferenceScan) return;

        const auto meshes = motion.Registry->view<TransformComponent, MeshInstance3D>();
        const auto hint = meshes.size_hint();
        const size_t threshold = std::max(0, settings->SpatialGridExtractionThreshold);
        if (hint <= threshold) return;
        const size_t count = std::clamp<size_t>(hint / 8, 16, 16384);
        const size_t bytes = hint * sizeof(SpatialMeshEntry) + count * sizeof(SpatialMeshBucket);
        const size_t available = scratch.CapacityBytes() - scratch.UsedBytes();
        if (hint >= UINT32_MAX || bytes + 2 * alignof(std::max_align_t) > std::min(available, options.MeshScratchBudget)) {
            m_Stats.ScratchFallback = true;
            return;
        }
        const auto start = Clock::now();
        const auto initial = scratch.UsedBytes();
        auto* entries = scratch.AllocateArray<SpatialMeshEntry>(hint);
        for (auto e : meshes) {
            const auto& mesh = meshes.get<MeshInstance3D>(e);
            if (Eligible(e, mesh)) entries[m_Stats.Active++] = Prepare(e, mesh);
        }
        m_Entries = { entries, m_Stats.Active };
        const auto built = Clock::now();
        if (m_Stats.Active > threshold) {
            auto* buckets = scratch.AllocateArray<SpatialMeshBucket>(count);
            SceneSpatialGrid::GatherViewMasks(m_Entries, {buckets, count}, motion.ViewOriginD, m_Views);
            m_Stats.UsedGrid = true;
        } else {
            for (auto& item : m_Entries)
                item.Mask |= SceneSpatialGrid::QueryViewMask(item.Bounds, motion.ViewOriginD, m_Views);
        }
        m_Stats.ScratchBytes = static_cast<uint32_t>(scratch.UsedBytes() - initial);
        m_Stats.BoundsTimeNs = std::chrono::duration_cast<std::chrono::nanoseconds>(built - start).count();
        m_Stats.QueryTimeNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - built).count();
    }

    uint32_t MeshVisibilityQuery::Next(entt::entity e, const MeshInstance3D& mesh) {
        uint32_t mask = UINT32_MAX;
        if (!m_Entries.empty()) {
            mask = m_Entries[m_Index++].Mask;
        } else {
            ++m_Stats.Active;
            if (m_Stats.RequestedMask) {
                auto item = Prepare(e, mesh);
                mask = item.Mask | SceneSpatialGrid::QueryViewMask(item.Bounds, m_Motion.ViewOriginD, m_Views);
            }
        }
        if (mask) ++m_Stats.Candidates;
        return mask;
    }
}
