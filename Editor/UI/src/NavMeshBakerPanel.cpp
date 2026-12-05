#include <Kite/NavMeshBakerPanel.hpp>
#include <Kite/Components.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Navigation/NavGeometryBuilder.hpp>
#include <Kite/Navigation/NavMeshBaker.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/Path.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneNavigationBridge.hpp>

#include <glm/gtc/type_ptr.hpp>
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace Kite {

    namespace {

        const char* AreaNameForId(uint32_t areaId) noexcept {
            switch (static_cast<Navigation::NavAreaId>(areaId)) {
                case Navigation::NavAreaId::Null:     return "Null (Blocked)";
                case Navigation::NavAreaId::Walkable: return "Walkable";
                case Navigation::NavAreaId::Road:     return "Road";
                case Navigation::NavAreaId::Grass:    return "Grass";
                case Navigation::NavAreaId::Mud:      return "Mud";
                case Navigation::NavAreaId::Water:    return "Water";
                case Navigation::NavAreaId::Jump:     return "Jump";
                case Navigation::NavAreaId::Door:     return "Door";
                default:                              return "Custom";
            }
        }

        void CopyToBuf(const std::string& src, char* dst, size_t dstSize) noexcept {
            if (!dst || dstSize == 0) return;
            const size_t n = std::min(src.size(), dstSize - 1);
            if (n > 0) std::memcpy(dst, src.data(), n);
            dst[n] = '\0';
        }

    } // namespace

    void NavMeshBakerPanel::OnImGuiRender(Scene* scene, bool* pOpen) {
        if (!ImGui::Begin("NavMesh Baker", pOpen)) {
            ImGui::End();
            return;
        }

        if (!scene) {
            ImGui::TextDisabled("No active scene loaded.");
            ImGui::End();
            return;
        }

        auto& reg = scene->GetRegistry();
        auto view = reg.view<NavMeshVolumeComponent>();
        std::vector<entt::entity> volumes;
        for (entt::entity e : view) {
            volumes.push_back(e);
        }

        if (m_SelectedVolume == entt::null || !reg.valid(m_SelectedVolume) || !reg.all_of<NavMeshVolumeComponent>(m_SelectedVolume)) {
            m_SelectedVolume = volumes.empty() ? entt::null : volumes.front();
        }

        if (volumes.empty()) {
            ImGui::TextWrapped("Scene has no NavMeshVolumeComponent entities.");
            if (ImGui::Button("Create NavMesh Volume")) {
                Entity volEnt = scene->CreateEntity("NavMeshVolume");
                volEnt.AddComponent<NavMeshVolumeComponent>();
                scene->PropagateEntityState();
                scene->UpdateWorldTransforms();
                m_SelectedVolume = static_cast<entt::entity>(volEnt);
            }
            ImGui::End();
            return;
        }

        auto labelFor = [&](entt::entity e) -> std::string {
            std::string name = "NavMeshVolume";
            if (const auto* tag = reg.try_get<TagComponent>(e)) {
                name = tag->Tag;
            }
            return name + " (Entity " + std::to_string(static_cast<uint32_t>(e)) + ")";
        };

        const std::string preview = labelFor(m_SelectedVolume);
        if (ImGui::BeginCombo("Active Volume", preview.c_str())) {
            for (entt::entity e : volumes) {
                const bool selected = (e == m_SelectedVolume);
                if (ImGui::Selectable(labelFor(e).c_str(), selected)) {
                    m_SelectedVolume = e;
                    m_HasStaleCheck = false;
                }
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }

        auto& vol = reg.get<NavMeshVolumeComponent>(m_SelectedVolume);
        const uint64_t volUuid = reg.all_of<IDComponent>(m_SelectedVolume)
            ? static_cast<uint64_t>(reg.get<IDComponent>(m_SelectedVolume).ID)
            : 0u;

        ImGui::Separator();
        ImGui::DragFloat3("Half Extents", glm::value_ptr(vol.HalfExtents), 0.25f, 0.5f, 2048.0f);
        ImGui::DragInt("Priority", &vol.Priority, 1.0f, -100, 100);
        ImGui::Checkbox("Enable Dynamic Obstacles", &vol.EnableDynamicObstacles);
        int rebuildBudget = static_cast<int>(vol.MaxTileRebuildsPerTick);
        if (ImGui::SliderInt("Max Tile Rebuilds / Tick", &rebuildBudget, 1, 32)) {
            vol.MaxTileRebuildsPerTick = static_cast<uint32_t>(rebuildBudget);
        }

        if (ImGui::CollapsingHeader("Geometry Sources", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto bitToggle = [&](const char* label, uint32_t maskBit) {
                bool on = (vol.GeometrySourceMask & maskBit) != 0u;
                if (ImGui::Checkbox(label, &on)) {
                    if (on) vol.GeometrySourceMask |= maskBit;
                    else vol.GeometrySourceMask &= ~maskBit;
                }
            };
            bitToggle("Meshes", NavGeoSource_Meshes);
            ImGui::SameLine();
            bitToggle("Colliders", NavGeoSource_Colliders);
            ImGui::SameLine();
            bitToggle("External Providers (Plugins)", NavGeoSource_ExternalProviders);
        }

        char assetBuf[512]{};
        CopyToBuf(vol.BakedAssetPath, assetBuf, sizeof(assetBuf));
        if (ImGui::InputText("Baked Asset (.kitenav)", assetBuf, sizeof(assetBuf))) {
            vol.BakedAssetPath = assetBuf;
        }

        if (ImGui::CollapsingHeader("Agent Profiles")) {
            if (ImGui::Button("+ Add Agent Profile")) {
                Navigation::NavAgentProfile next{};
                next.AgentTypeId = static_cast<uint32_t>(vol.AgentProfiles.size());
                next.Name = "Agent_" + std::to_string(next.AgentTypeId);
                vol.AgentProfiles.push_back(std::move(next));
            }
            for (size_t i = 0; i < vol.AgentProfiles.size(); ++i) {
                auto& p = vol.AgentProfiles[i];
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::TreeNode(p.Name.empty() ? "Profile" : p.Name.c_str())) {
                    char nameBuf[128]{};
                    CopyToBuf(p.Name, nameBuf, sizeof(nameBuf));
                    if (ImGui::InputText("Name", nameBuf, sizeof(nameBuf))) {
                        p.Name = nameBuf;
                    }
                    int typeId = static_cast<int>(p.AgentTypeId);
                    if (ImGui::InputInt("AgentTypeId", &typeId)) {
                        p.AgentTypeId = static_cast<uint32_t>(std::max(0, typeId));
                    }
                    ImGui::DragFloat("Radius", &p.Radius, 0.02f, 0.05f, 10.0f);
                    ImGui::DragFloat("Height", &p.Height, 0.05f, 0.2f, 20.0f);
                    ImGui::DragFloat("Max Climb", &p.MaxClimb, 0.02f, 0.0f, 5.0f);
                    ImGui::DragFloat("Max Slope (deg)", &p.MaxSlopeDeg, 0.5f, 1.0f, 89.0f);
                    ImGui::DragFloat("Cell Size", &p.CellSize, 0.01f, 0.05f, 2.0f);
                    ImGui::DragFloat("Cell Height", &p.CellHeight, 0.01f, 0.05f, 2.0f);
                    ImGui::DragInt("Tile Size (voxels)", &p.TileSizeVoxels, 1.0f, 16, 128);
                    int maxAgents = static_cast<int>(p.MaxAgents);
                    if (ImGui::InputInt("Max Crowd Agents", &maxAgents)) {
                        p.MaxAgents = static_cast<uint32_t>(std::clamp(maxAgents, 1, 4096));
                    }
                    if (vol.AgentProfiles.size() > 1 && ImGui::SmallButton("Remove Profile")) {
                        vol.AgentProfiles.erase(vol.AgentProfiles.begin() + static_cast<ptrdiff_t>(i));
                        ImGui::TreePop();
                        ImGui::PopID();
                        break;
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
        }

        if (ImGui::CollapsingHeader("Surface Tag Rules & Area Costs")) {
            if (ImGui::Button("+ Add Surface Rule")) {
                vol.SurfaceAreaRules.push_back(NavSurfaceAreaMapping{ "Terrain", static_cast<uint32_t>(Navigation::NavAreaId::Grass) });
            }
            for (size_t i = 0; i < vol.SurfaceAreaRules.size(); ++i) {
                auto& rule = vol.SurfaceAreaRules[i];
                ImGui::PushID(1000 + static_cast<int>(i));
                char tagBuf[128]{};
                CopyToBuf(rule.SurfaceTag, tagBuf, sizeof(tagBuf));
                ImGui::SetNextItemWidth(140.0f);
                if (ImGui::InputText("SurfaceTag", tagBuf, sizeof(tagBuf))) {
                    rule.SurfaceTag = tagBuf;
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(130.0f);
                int areaIdx = static_cast<int>(rule.AreaId < 8u ? rule.AreaId : 1u);
                if (ImGui::Combo("Area", &areaIdx,
                    "Null\0Walkable\0Road\0Grass\0Mud\0Water\0Jump\0Door\0")) {
                    rule.AreaId = static_cast<uint32_t>(areaIdx);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("X")) {
                    vol.SurfaceAreaRules.erase(vol.SurfaceAreaRules.begin() + static_cast<ptrdiff_t>(i));
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            ImGui::Separator();
            for (uint32_t a = 1; a <= 7; ++a) {
                ImGui::DragFloat(AreaNameForId(a), &vol.AreaCosts[a], 0.05f, 0.1f, 100.0f);
            }
        }

        ImGui::Separator();
        const bool baking = scene->IsNavMeshBakeInProgress();
        if (!baking) {
            if (ImGui::Button("Bake NavMesh")) {
                {
                    std::lock_guard lock(m_StatusMutex);
                    m_StatusMessage = "Baking NavMesh...";
                }
                const bool started = SceneNavigationBridge::StartAsyncBakeForVolume(
                    *scene,
                    m_SelectedVolume,
                    [this](bool ok, const std::string& msg) {
                        std::lock_guard lock(m_StatusMutex);
                        m_LastBakeSucceeded = ok;
                        m_StatusMessage = msg;
                        m_HasStaleCheck = false;
                    });
                if (!started) {
                    std::lock_guard lock(m_StatusMutex);
                    m_LastBakeSucceeded = false;
                    m_StatusMessage = "Failed to start async NavMesh bake";
                }
            }
        } else {
            if (ImGui::Button("Cancel Bake")) {
                scene->CancelActiveNavMeshBake();
                std::lock_guard lock(m_StatusMutex);
                m_LastBakeSucceeded = false;
                m_StatusMessage = "Bake cancelled";
            }
            if (const auto progress = scene->GetActiveNavBakeProgress()) {
                const uint32_t total = progress->TotalTiles.load(std::memory_order_relaxed);
                const uint32_t done = progress->CompletedTiles.load(std::memory_order_relaxed);
                const float frac = total > 0u ? std::clamp(static_cast<float>(done) / static_cast<float>(total), 0.0f, 1.0f) : 0.0f;
                ImGui::SameLine();
                ImGui::ProgressBar(frac, ImVec2(160.0f, 0.0f));
            }
        }

        ImGui::SameLine();
        if (ImGui::Button("Rebuild Dirty Tiles") && !baking) {
            std::string err;
            const bool ok = SceneNavigationBridge::RebuildDirtyVolumeTiles(*scene, m_SelectedVolume, &err);
            std::lock_guard lock(m_StatusMutex);
            m_LastBakeSucceeded = ok;
            m_StatusMessage = ok ? "Dirty tiles rebuilt" : (err.empty() ? "Rebuild failed" : err);
        }

        ImGui::SameLine();
        if (ImGui::Button("Save .kitenav") && !baking && !vol.BakedAssetPath.empty()) {
            std::string err;
            const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(vol.BakedAssetPath));
            const bool ok = SceneNavigationBridge::SaveVolumeBakedAsset(*scene, m_SelectedVolume, resolved, &err);
            std::lock_guard lock(m_StatusMutex);
            m_LastBakeSucceeded = ok;
            m_StatusMessage = ok ? ("Saved " + vol.BakedAssetPath) : (err.empty() ? "Save failed" : err);
        }

        ImGui::SameLine();
        if (ImGui::Button("Clear") && !baking) {
            vol.BakedNavBytes.reset();
            vol.RuntimeMounted = false;
            vol.LastLoadedSceneHash = 0;
            vol.LastLoadedExternalHash = 0;
            vol.LastLoadedConfigHash = 0;
            if (Navigation::NavigationWorld* world = scene->GetNavigationWorld(); world && volUuid != 0u) {
                world->UnmountVolume(volUuid);
            }
            m_HasStaleCheck = false;
            std::lock_guard lock(m_StatusMutex);
            m_LastBakeSucceeded = true;
            m_StatusMessage = "Cleared NavMesh volume";
        }

        // Split-Hash Stale Diagnostics
        if (ImGui::Button("Check Stale Status")) {
            Navigation::NavGeometryInput geomInput;
            std::string err;
            if (SceneNavigationBridge::ExtractVolumeGeometry(*scene, m_SelectedVolume, geomInput, &err)) {
                m_CurrentSceneHash = geomInput.SceneGeometryHash;
                m_CurrentExternalHash = geomInput.ExternalProviderHash;
                m_CurrentConfigHash = geomInput.ConfigAndLinksHash;
                m_HasExternalGeometry = geomInput.HasExternalProviders;
                m_LastExtractedTriangles = static_cast<uint32_t>(geomInput.GetTriangleCount());
                m_CheckedVolumeUuid = volUuid;
                m_HasStaleCheck = true;
            }
        }

        ImGui::Separator();
        if (!vol.BakedNavBytes || vol.BakedNavBytes->empty()) {
            ImGui::TextColored(EditorTheme::WarningAmber, "State: Not Baked");
        } else {
            ImGui::Text("Baked Bytes: %.2f KB | SceneHash: 0x%llX | ConfigHash: 0x%llX",
                        static_cast<double>(vol.BakedNavBytes->size()) / 1024.0,
                        static_cast<unsigned long long>(vol.LastLoadedSceneHash),
                        static_cast<unsigned long long>(vol.LastLoadedConfigHash));
        }

        if (m_HasStaleCheck && m_CheckedVolumeUuid == volUuid) {
            const bool staleScene = (vol.LastLoadedSceneHash != m_CurrentSceneHash);
            const bool staleConfig = (vol.LastLoadedConfigHash != m_CurrentConfigHash);
            const bool staleExt = (vol.LastLoadedExternalHash != m_CurrentExternalHash);
            if (staleScene || staleConfig || staleExt) {
                ImGui::TextColored(EditorTheme::WarningAmber,
                                   "Stale Bake Detected (%s%s%s) | Extracted Tris: %u",
                                   staleScene ? "Scene " : "",
                                   staleConfig ? "Config/Links " : "",
                                   staleExt ? "ExternalProviders" : "",
                                   m_LastExtractedTriangles);
            } else {
                ImGui::TextColored(EditorTheme::CompileCyan,
                                   "Bake Up-to-date | Extracted Tris: %u | External Providers: %s",
                                   m_LastExtractedTriangles,
                                   m_HasExternalGeometry ? "Yes" : "No");
            }
        }

        if (const Navigation::NavigationWorld* world = scene->GetNavigationWorld()) {
            ImGui::Text("Mounted Volumes: %zu | Active Crowd Agents: %zu | Nav Tiles RAM: %.2f KB",
                        world->GetMountedVolumeCount(),
                        world->GetActiveCrowdAgentCount(),
                        static_cast<double>(world->GetTotalResidentMemoryBytes()) / 1024.0);
        }

        {
            std::lock_guard lock(m_StatusMutex);
            ImGui::TextColored(m_LastBakeSucceeded ? EditorTheme::CompileCyan : EditorTheme::ErrorRed,
                               "Status: %s", m_StatusMessage.c_str());
        }

        ImGui::End();
    }

} // namespace Kite
