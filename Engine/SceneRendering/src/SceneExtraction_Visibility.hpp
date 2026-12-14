#pragma once
#include "SceneExtractionInternal.hpp"
#include <Kite/SceneSpatialGrid.hpp>
#include <Kite/TrackedTempArena.hpp>

namespace Kite::Detail::SceneExtract {
    class MeshVisibilityQuery {
    public:
        MeshVisibilityQuery(const SceneExtractionOptions& options, const PresentationMotionResolver& motion,
                            bool gameplay, const glm::mat4* clipZO, RenderWorld& world, TrackedTempArena& scratch,
                            SceneExtractionMaterialCache* entityCache = nullptr, bool transformsUpToDate = false);
        bool Eligible(entt::entity e, const MeshInstance3D& mesh) const;
        uint32_t Next(entt::entity e, const TransformComponent& tc, const MeshInstance3D& mesh);

        bool WasPrepared() const noexcept { return m_Prepared; }
        size_t PreparedCount() const noexcept { return m_Entries.size(); }
        entt::entity PreparedEntity(size_t index) const noexcept { return m_Entities[index]; }
        uint32_t PreparedMask(size_t index) const noexcept { return m_Entries[index].Mask; }
        void RecordCandidate() noexcept { ++m_Stats.Candidates; }
    private:
        SpatialMeshEntry Prepare(entt::entity e, const TransformComponent& tc, const MeshInstance3D& mesh);
        const SceneExtractionOptions& m_Options;
        const PresentationMotionResolver& m_Motion;
        MeshExtractionStats& m_Stats;
        SceneExtractionMaterialCache* m_EntityCache = nullptr;
        bool m_Gameplay;
        bool m_TransformsUpToDate = false;
        bool m_Prepared = false;
        std::array<SpatialView, 2> m_AutoViews{};
        std::span<const SpatialView> m_Views;
        std::span<SpatialMeshEntry> m_Entries;
        std::span<entt::entity> m_Entities;
        size_t m_Index = 0;
    };
}
