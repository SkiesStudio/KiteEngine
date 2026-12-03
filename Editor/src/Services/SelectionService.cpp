#include "EditorServicePreamble.hpp"

bool EditorLayer::ComputeEntitySelectionBounds(Kite::Entity entity, glm::vec3& outCenter, float& outRadius) const {
    if (!m_Scene || !entity || !m_Scene->GetRegistry().valid(static_cast<entt::entity>(entity))) return false;
    auto& reg = m_Scene->GetRegistry();

    glm::vec3 boundsMin(std::numeric_limits<float>::max());
    glm::vec3 boundsMax(std::numeric_limits<float>::lowest());
    bool any = false;

    std::function<void(entt::entity, int)> visit = [&](entt::entity e, int depth) {
        if (depth > 32 || e == entt::null || !reg.valid(e)) return;
        if (reg.all_of<Kite::TransformComponent>(e)) {
            const glm::mat4 worldMat = m_Scene->GetWorldTransform(e);
            glm::vec3 halfExtents = reg.all_of<Kite::MeshInstance3D>(e)
                ? glm::vec3(0.5f)
                : glm::vec3(0.75f);
            if (reg.all_of<Kite::DecalVolumeComponent>(e)) {
                halfExtents = glm::max(glm::abs(reg.get<Kite::DecalVolumeComponent>(e).BoxExtents) * 0.5f, glm::vec3(0.05f));
            }
            for (int corner = 0; corner < 8; ++corner) {
                const glm::vec3 localPt(
                    (corner & 1) ? halfExtents.x : -halfExtents.x,
                    (corner & 2) ? halfExtents.y : -halfExtents.y,
                    (corner & 4) ? halfExtents.z : -halfExtents.z);
                const glm::vec3 worldPt = glm::vec3(worldMat * glm::vec4(localPt, 1.0f));
                boundsMin = glm::min(boundsMin, worldPt);
                boundsMax = glm::max(boundsMax, worldPt);
                any = true;
            }
        }
        if (reg.all_of<Kite::HierarchyComponent>(e)) {
            for (entt::entity child : reg.get<Kite::HierarchyComponent>(e).Children) {
                visit(child, depth + 1);
            }
        }
    };

    visit(static_cast<entt::entity>(entity), 0);
    if (!any) return false;
    outCenter = (boundsMin + boundsMax) * 0.5f;
    outRadius = std::max(0.5f, glm::length(boundsMax - boundsMin) * 0.5f);
    return true;
}


bool EditorLayer::SelectEntityByName(const std::string& name) {
    if (!m_Scene) return false;
    auto view = m_Scene->GetRegistry().view<Kite::TagComponent>();
    for (auto entityID : view) {
        const auto& tag = view.get<Kite::TagComponent>(entityID).Tag;
        if (tag == name) {
            m_SceneHierarchyPanel.SetSelectedEntity(Kite::Entity{entityID, m_Scene.get()});
            return true;
        }
    }
    return false;
}

bool EditorLayer::SelectAssetByPath(const std::filesystem::path& path) {
    auto resolved = path.is_absolute() ? path : Kite::FileSystem::ResolveAssetPath(path);
    if (!std::filesystem::exists(resolved)) return false;
    m_AssetPreviewPanel.SetAsset(resolved);
    m_SceneHierarchyPanel.SetSelectedAsset(resolved);
    return true;
}

void EditorLayer::SetPreviewMesh(Kite::PreviewMeshType type) {
    m_AssetPreviewPanel.SetPreviewMeshType(type);
}

void EditorLayer::SetPreviewSun(float azimuthDeg, float elevationDeg) {
    m_AssetPreviewPanel.SetSunAzimuth(azimuthDeg);
    m_AssetPreviewPanel.SetSunElevation(elevationDeg);
}

void EditorLayer::SetPreviewEnvironmentMode(Kite::PreviewEnvironmentMode mode) {
    m_AssetPreviewPanel.SetEnvironmentMode(mode);
}

void EditorLayer::SetPreviewMatchScenePolicy(bool enabled) {
    m_AssetPreviewPanel.SetMatchSceneRenderPolicy(enabled);
}

