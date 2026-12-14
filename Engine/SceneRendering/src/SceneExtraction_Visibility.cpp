#include "SceneExtraction_Visibility.hpp"
#include <Kite/Scene.hpp>
#include <Kite/MeshCulling.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/SceneRenderSettings.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace Kite::Detail::SceneExtract {
    using Clock = std::chrono::steady_clock;

    bool MeshVisibilityQuery::Eligible(entt::entity e, const MeshInstance3D& mesh) const {
        if (mesh.AssetPath.empty() && !mesh.RHIMeshAsset && !mesh.Source) return false;
        if (m_HasStateComp && m_StateStorage->contains(e) && !m_StateStorage->get(e).IsVisibleInView(m_Gameplay)) {
            return false;
        }
        if (m_CullingAlwaysFail) return false;
        if (!m_CullingAlwaysPass) {
            const uint8_t layer = m_LayerStorage->contains(e) ? LayerComponent::ClampLayer(m_LayerStorage->get(e).Layer) : 0u;
            if ((m_Options.CullingMask & (1u << (layer & 31u))) == 0u) return false;
        }
        return true;
    }

    SpatialMeshEntry MeshVisibilityQuery::Prepare(entt::entity e, const TransformComponent& tc, const MeshInstance3D& mesh) {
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
        // Re-read geometry and presentation poses at extraction time. An
        // unresolved material or procedural bound must not become a point.
        if (!m_Motion.HasAnyRigOrSocket && !m_Motion.HasTransformHistory && m_EntityCache) {
            auto* slotPtr = const_cast<EntityExtractSlot*>(
                AcquireOrUpdateStaticEntityExtractSlot(scene, reg, e, tc, mesh, m_TransformsUpToDate, *m_EntityCache));
            if (slotPtr) {
                    if (!slotPtr->HasValidLocalBounds || mesh.MaxWPOExtent < 0 || !std::isfinite(mesh.MaxWPOExtent)) {
                        return keep();
                    }
                    double displacement = 0;
                    if (m_HasMaterialComp && m_MaterialStorage->contains(e)) {
                        const auto& material = m_MaterialStorage->get(e);
                        if (material.UseMaterialGraph || material.UseCustomShader || material.MaterialAsset ||
                            material.RHIMaterialAsset || !material.AssetPath.empty()) return keep();
                        displacement = material.DisplacementMagnitude;
                    } else if (mesh.RHIMaterialAsset) {
                        displacement = mesh.RHIMaterialAsset->GetDesc().DisplacementMagnitude;
                    }
                    if (!std::isfinite(displacement) || displacement < 0) return keep();
                    const double totalMargin = displacement + mesh.MaxWPOExtent;
                    if (slotPtr->HasCachedSpatialBounds &&
                        slotPtr->CachedMargin == totalMargin &&
                        (!m_Motion.ApplyOrigin || slotPtr->CachedViewOriginD == m_Motion.ViewOriginD) &&
                        (m_Motion.ApplyOrigin || slotPtr->CachedViewOriginD == glm::dvec3(0.0))) {
                        item.Bounds.Min = slotPtr->CachedBoundsMin;
                        item.Bounds.Max = slotPtr->CachedBoundsMax;
                        return item;
                    }
                    glm::mat4 current = slotPtr->RawWorldMatrix;
                    if (m_Motion.ApplyOrigin) {
                        current[3] = glm::vec4(glm::vec3(slotPtr->WorldTranslationD - m_Motion.ViewOriginD), 1.0f);
                    }
                    MeshCullBounds bounds;
                    if (!SweptMeshBounds(slotPtr->LocalMin, slotPtr->LocalMax, current, nullptr, totalMargin, bounds)) {
                        return keep();
                    }
                    for (int axis = 0; axis < 3; ++axis) {
                        const float lo = std::nextafter(float(bounds.Min[axis]), -std::numeric_limits<float>::infinity());
                        const float hi = std::nextafter(float(bounds.Max[axis]), std::numeric_limits<float>::infinity());
                        if (!std::isfinite(lo) || !std::isfinite(hi)) return keep();
                        item.Bounds.Min[axis] = lo;
                        item.Bounds.Max[axis] = hi;
                    }
                    slotPtr->CachedViewOriginD = m_Motion.ApplyOrigin ? m_Motion.ViewOriginD : glm::dvec3(0.0);
                    slotPtr->CachedMargin = totalMargin;
                    slotPtr->CachedBoundsMin = item.Bounds.Min;
                    slotPtr->CachedBoundsMax = item.Bounds.Max;
                    slotPtr->HasCachedSpatialBounds = true;
                    return item;
            }
        }
        glm::vec3 localMin{}, localMax{};
        if (!scene.TryGetEntityLocalBounds(e, localMin, localMax) || localMin == localMax ||
            mesh.MaxWPOExtent < 0 || !std::isfinite(mesh.MaxWPOExtent)) return keep();
        double displacement = 0;
        if (m_HasMaterialComp && m_MaterialStorage->contains(e)) {
            const auto& material = m_MaterialStorage->get(e);
            if (material.UseMaterialGraph || material.UseCustomShader || material.MaterialAsset ||
                material.RHIMaterialAsset || !material.AssetPath.empty()) return keep();
            displacement = material.DisplacementMagnitude;
        } else if (mesh.RHIMaterialAsset) {
            displacement = mesh.RHIMaterialAsset->GetDesc().DisplacementMagnitude;
        }
        if (!std::isfinite(displacement) || displacement < 0) return keep();
        glm::mat4 current, previous;
        bool history = false;
        m_Motion.ResolveMotion(e, current, previous, history);
        MeshCullBounds bounds;
        if (!SweptMeshBounds(localMin, localMax, current, history ? &previous : nullptr,
                             displacement + mesh.MaxWPOExtent, bounds)) return keep();
        for (int axis = 0; axis < 3; ++axis) {
            const float lo = std::nextafter(float(bounds.Min[axis]), -std::numeric_limits<float>::infinity());
            const float hi = std::nextafter(float(bounds.Max[axis]), std::numeric_limits<float>::infinity());
            if (!std::isfinite(lo) || !std::isfinite(hi)) return keep();
            item.Bounds.Min[axis] = lo;
            item.Bounds.Max[axis] = hi;
        }
        return item;
    }

    MeshVisibilityQuery::MeshVisibilityQuery(const SceneExtractionOptions& options,
            const PresentationMotionResolver& motion, bool gameplay, const glm::mat4* clipZO,
            RenderWorld& world, TrackedTempArena& scratch, SceneExtractionMaterialCache* entityCache,
            bool transformsUpToDate)
        : m_Options(options), m_Motion(motion), m_Stats(world.MeshExtraction), m_EntityCache(entityCache),
          m_StateStorage(motion.Registry->storage<EntityStateComponent>()),
          m_LayerStorage(motion.Registry->storage<LayerComponent>()),
          m_MaterialStorage(motion.Registry->storage<MaterialComponent>()),
          m_Gameplay(gameplay), m_TransformsUpToDate(transformsUpToDate),
          m_HasStateComp(m_StateStorage != nullptr && !m_StateStorage->empty()),
          m_HasMaterialComp(m_MaterialStorage != nullptr && !m_MaterialStorage->empty()),
          m_Views(options.MeshViews) {
        const bool hasLayers = (m_LayerStorage != nullptr && !m_LayerStorage->empty());
        if (options.CullingMask == 0xFFFFFFFFu) {
            m_CullingAlwaysPass = true;
        } else if (!hasLayers) {
            m_CullingAlwaysPass = (options.CullingMask & 1u) != 0u;
            m_CullingAlwaysFail = !m_CullingAlwaysPass;
        } else {
            m_CullingAlwaysPass = false;
        }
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
        const size_t bytes = hint * (sizeof(SpatialMeshEntry) + sizeof(entt::entity)) + count * sizeof(SpatialMeshBucket);
        const size_t available = scratch.CapacityBytes() - scratch.UsedBytes();
        if (hint >= UINT32_MAX || bytes + 3 * alignof(std::max_align_t) > std::min(available, options.MeshScratchBudget)) {
            m_Stats.ScratchFallback = true;
            return;
        }
        const auto start = Clock::now();
        const auto initial = scratch.UsedBytes();
        auto* entries = scratch.AllocateArray<SpatialMeshEntry>(hint);
        auto* entities = scratch.AllocateArray<entt::entity>(hint);
        for (auto e : meshes) {
            const auto& mesh = meshes.get<MeshInstance3D>(e);
            if (Eligible(e, mesh)) {
                entries[m_Stats.Active] = Prepare(e, meshes.get<TransformComponent>(e), mesh);
                entities[m_Stats.Active] = e;
                ++m_Stats.Active;
            }
        }
        m_Entries = { entries, m_Stats.Active };
        m_Entities = { entities, m_Stats.Active };
        m_Prepared = true;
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

    uint32_t MeshVisibilityQuery::Next(entt::entity e, const TransformComponent& tc, const MeshInstance3D& mesh) {
        uint32_t mask = UINT32_MAX;
        if (!m_Entries.empty()) {
            mask = m_Entries[m_Index++].Mask;
        } else {
            ++m_Stats.Active;
            if (m_Stats.RequestedMask) {
                auto item = Prepare(e, tc, mesh);
                mask = item.Mask | SceneSpatialGrid::QueryViewMask(item.Bounds, m_Motion.ViewOriginD, m_Views);
            }
        }
        if (mask) ++m_Stats.Candidates;
        return mask;
    }
}
