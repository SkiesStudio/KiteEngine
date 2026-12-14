#pragma once
#include "SceneExtractionInternal.hpp"
#include <Kite/SceneSpatialGrid.hpp>
#include <Kite/TrackedTempArena.hpp>

namespace Kite::Detail::SceneExtract {
    class MeshVisibilityQuery {
    public:
        MeshVisibilityQuery(const SceneExtractionOptions& options, const PresentationMotionResolver& motion,
                            bool gameplay, const glm::mat4* clipZO, RenderWorld& world, TrackedTempArena& scratch,
                            SceneExtractionMaterialCache* entityCache = nullptr);
        bool Eligible(entt::entity e, const MeshInstance3D& mesh) const;
        uint32_t Next(entt::entity e, const MeshInstance3D& mesh);
    private:
        SpatialMeshEntry Prepare(entt::entity e, const MeshInstance3D& mesh);
        const SceneExtractionOptions& m_Options;
        const PresentationMotionResolver& m_Motion;
        MeshExtractionStats& m_Stats;
        SceneExtractionMaterialCache* m_EntityCache = nullptr;
        bool m_Gameplay;
        std::array<SpatialView, 2> m_AutoViews{};
        std::span<const SpatialView> m_Views;
        std::span<SpatialMeshEntry> m_Entries;
        size_t m_Index = 0;
    };
}
