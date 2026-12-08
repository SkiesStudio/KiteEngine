#include "EditorServicePreamble.hpp"
#include <Kite/AtmosphereMath.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

    float WrapDegrees360(float deg) {
        float w = std::fmod(deg, 360.0f);
        if (w < 0.0f) w += 360.0f;
        return w;
    }

    Kite::Entity FindSunOrbitTargetEntity(Kite::Scene& scene, Kite::Entity selectedEntity) {
        if (selectedEntity && selectedEntity.HasComponent<Kite::DirectionalLightComponent>()) {
            return selectedEntity;
        }
        auto& reg = scene.GetRegistry();
        auto view = reg.view<Kite::DirectionalLightComponent>();
        entt::entity bestFallback = entt::null;
        entt::entity bestSun = entt::null;
        for (auto ent : view) {
            const auto& dlc = view.get<Kite::DirectionalLightComponent>(ent);
            if (dlc.AtmosphereSunLight && dlc.AtmosphereSunIndex == 0) {
                bestSun = ent;
                break;
            }
            if (bestFallback == entt::null) {
                bestFallback = ent;
            }
        }
        const entt::entity chosen = (bestSun != entt::null) ? bestSun : bestFallback;
        return (chosen != entt::null) ? Kite::Entity(chosen, &scene) : Kite::Entity{};
    }

    glm::quat RotationFromDirectionTowardSun(const glm::vec3& dirTowardSun) {
        const float lenSq = glm::dot(dirTowardSun, dirTowardSun);
        const glm::vec3 d = (lenSq > 1e-8f) ? (dirTowardSun / std::sqrt(lenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 localForward(0.0f, 0.0f, 1.0f);
        const float cosTheta = glm::clamp(glm::dot(localForward, d), -1.0f, 1.0f);
        if (cosTheta > 0.9999f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        if (cosTheta < -0.9999f) return glm::angleAxis(glm::radians(180.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::vec3 axis = glm::normalize(glm::cross(localForward, d));
        return glm::angleAxis(std::acos(cosTheta), axis);
    }

    void DirectionToAzimuthElevation(const glm::vec3& dir, float& outAzDeg, float& outElDeg) {
        const float lenSq = glm::dot(dir, dir);
        const glm::vec3 d = (lenSq > 1e-8f) ? (dir / std::sqrt(lenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);
        outElDeg = glm::degrees(std::asin(glm::clamp(d.y, -1.0f, 1.0f)));
        outAzDeg = WrapDegrees360(glm::degrees(std::atan2(d.x, d.z)));
    }

} // namespace

void EditorLayer::HandleViewportSunOrbit(const ImVec2& viewportMin, const ImVec2& viewportMax) {
    const float vpW = viewportMax.x - viewportMin.x;
    const float vpH = viewportMax.y - viewportMin.y;

    auto finishTransaction = [&]() {
        if (m_SunOrbitTransactionActive && m_Scene) {
            if (m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false)) {
                UpdateWindowTitle();
            }
        }
        m_SunOrbitTransactionActive = false;
        m_SunOrbitActive = false;
        m_SunOrbitEntityUUID = 0ull;
    };

    if (!m_Scene || m_SceneState != SceneState::Edit || WorkFrozen() || IsStudioWorkspaceActive()) {
        finishTransaction();
        return;
    }

    const bool ctrlDown = Kite::Input::IsKeyPressed(Kite::KeyCode::LeftControl) ||
                          Kite::Input::IsKeyPressed(Kite::KeyCode::RightControl);
    const bool lDown = Kite::Input::IsKeyPressed(Kite::KeyCode::L);
    const bool wantOrbit = ctrlDown && lDown &&
                           !ImGui::GetIO().WantTextInput &&
                           !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
                           (m_ViewportHovered || m_SunOrbitActive);

    if (!wantOrbit) {
        finishTransaction();
        return;
    }

    Kite::Entity target = FindSunOrbitTargetEntity(*m_Scene, m_SceneHierarchyPanel.GetSelectedEntity());
    if (!target || !target.HasComponent<Kite::DirectionalLightComponent>()) {
        finishTransaction();
        return;
    }

    const ImVec2 mouseNow = ImGui::GetMousePos();
    if (!m_SunOrbitActive || m_SunOrbitEntityUUID != static_cast<uint64_t>(target.GetUUID())) {
        if (m_SunOrbitTransactionActive) {
            finishTransaction();
        }
        m_SceneHistory.BeginEntityTransaction(
            *m_Scene,
            target,
            "Sun Orbit (Ctrl+L)",
            std::to_string(static_cast<Kite::u64>(target.GetUUID())) + "|DirectionalLightComponent|SunOrbit",
            m_PhysicsScene.get(),
            &m_SerializerContext);
        m_SunOrbitTransactionActive = true;
        m_SunOrbitActive = true;
        m_SunOrbitEntityUUID = static_cast<uint64_t>(target.GetUUID());
        m_SunOrbitLastMouse = glm::vec2(mouseNow.x, mouseNow.y);
    }

    auto& dlc = target.GetComponent<Kite::DirectionalLightComponent>();
    float azDeg = dlc.Azimuth;
    float elDeg = dlc.Elevation;
    if (dlc.DirectionMode == Kite::SunDirectionMode::TransformRotation && target.HasComponent<Kite::TransformComponent>()) {
        const glm::mat4 wm = m_Scene->GetWorldTransform(target);
        DirectionToAzimuthElevation(glm::mat3(wm) * glm::vec3(0.0f, 0.0f, 1.0f), azDeg, elDeg);
    }

    const float dx = mouseNow.x - m_SunOrbitLastMouse.x;
    const float dy = mouseNow.y - m_SunOrbitLastMouse.y;
    m_SunOrbitLastMouse = glm::vec2(mouseNow.x, mouseNow.y);

    if (std::abs(dx) > 0.0f || std::abs(dy) > 0.0f) {
        azDeg = WrapDegrees360(azDeg + dx * 0.28f);
        elDeg = std::clamp(elDeg - dy * 0.22f, -89.0f, 89.0f);
        dlc.Azimuth = azDeg;
        dlc.Elevation = elDeg;

        if (dlc.DirectionMode == Kite::SunDirectionMode::TransformRotation && target.HasComponent<Kite::TransformComponent>()) {
            auto& tc = target.GetComponent<Kite::TransformComponent>();
            tc.Rotation = RotationFromDirectionTowardSun(dlc.GetDirection());
            target.RecomputeWorldTransform();
        }
    }

    if (vpW >= 240.0f && vpH >= 140.0f) {
        const glm::vec3 dirTowardLight = (dlc.DirectionMode == Kite::SunDirectionMode::TransformRotation && target.HasComponent<Kite::TransformComponent>())
            ? glm::normalize(glm::mat3(m_Scene->GetWorldTransform(target)) * glm::vec3(0.0f, 0.0f, 1.0f))
            : dlc.GetDirection();

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 center(viewportMin.x + vpW * 0.5f, viewportMin.y + vpH * 0.5f);

        if (m_CameraController) {
            const auto& cam = m_CameraController->GetCamera();
            const glm::vec3 camForward = cam.GetOrientation() * glm::vec3(0.0f, 0.0f, -1.0f);
            const glm::vec3 worldStart = cam.GetPosition() + camForward * 4.0f;
            const glm::vec3 worldEnd = worldStart + dirTowardLight * 1.4f;
            const glm::mat4 vp = cam.GetProjectionMatrixZO() * cam.GetViewMatrix();
            auto project = [&](const glm::vec3& p, ImVec2& outPt) {
                const glm::vec4 c = vp * glm::vec4(p, 1.0f);
                if (c.w <= 1e-4f) return false;
                const glm::vec3 ndc = glm::vec3(c) / c.w;
                outPt.x = viewportMin.x + (ndc.x * 0.5f + 0.5f) * vpW;
                outPt.y = viewportMin.y + (0.5f - ndc.y * 0.5f) * vpH;
                return true;
            };
            ImVec2 p0, p1;
            if (project(worldStart, p0) && project(worldEnd, p1)) {
                const ImU32 rayCol = (dlc.AtmosphereSunIndex == 1)
                    ? IM_COL32(150, 195, 255, 230)
                    : IM_COL32(255, 196, 86, 240);
                dl->AddCircle(p0, 5.0f, IM_COL32(255, 255, 255, 160), 16, 1.5f);
                dl->AddLine(p0, p1, rayCol, 2.5f);
                dl->AddCircleFilled(p1, 6.5f, rayCol, 16);
            }
        }

        const char* bodyName = (dlc.AtmosphereSunIndex == 1) ? "Moon Orbit" : "Sun Orbit";
        char hudBuf[160]{};
        std::snprintf(hudBuf, sizeof(hudBuf),
                      "%s (Ctrl+L): Az %.1f deg | El %.1f deg | Disk %.2f deg%s",
                      bodyName, azDeg, elDeg, dlc.SourceAngleDeg,
                      dlc.UseTemperature ? "" : "");
        const ImVec2 textSize = ImGui::CalcTextSize(hudBuf);
        const ImVec2 savedPos = ImGui::GetCursorScreenPos();
        ImGui::PushClipRect(viewportMin, viewportMax, true);
        ImGui::SetCursorScreenPos(ImVec2(center.x - textSize.x * 0.5f - 8.0f, viewportMax.y - 44.0f));
        ImDrawListSplitter splitter;
        Kite::EditorWidgets::BeginFloatingHudPill(splitter, ImVec2(10.0f, 5.0f));
        ImGui::TextColored(Kite::EditorTheme::CompileCyan, "%s", hudBuf);
        Kite::EditorWidgets::EndFloatingHudPill(splitter, ImVec2(10.0f, 5.0f), 6.0f);
        ImGui::PopClipRect();
        ImGui::SetCursorScreenPos(savedPos);
    }
}

bool EditorLayer::ApplySunAngles(
    float azimuthDeg,
    float elevationDeg,
    std::optional<float> tempK,
    std::optional<float> sourceAngleDeg,
    std::optional<float> intensity) {
    if (!m_Scene) return false;
    Kite::Entity target = FindSunOrbitTargetEntity(*m_Scene, m_SceneHierarchyPanel.GetSelectedEntity());
    if (!target || !target.HasComponent<Kite::DirectionalLightComponent>()) {
        return false;
    }
    auto& dlc = target.GetComponent<Kite::DirectionalLightComponent>();
    dlc.Azimuth = WrapDegrees360(azimuthDeg);
    dlc.Elevation = std::clamp(elevationDeg, -89.9f, 89.9f);
    if (tempK.has_value()) {
        dlc.UseTemperature = true;
        dlc.TemperatureK = std::clamp(*tempK, 1500.0f, 15000.0f);
    }
    if (sourceAngleDeg.has_value()) {
        dlc.SourceAngleDeg = std::clamp(*sourceAngleDeg, 0.0f, 15.0f);
    }
    if (intensity.has_value()) {
        dlc.Intensity = std::max(0.0f, *intensity);
    }
    if (dlc.DirectionMode == Kite::SunDirectionMode::TransformRotation && target.HasComponent<Kite::TransformComponent>()) {
        target.GetComponent<Kite::TransformComponent>().Rotation = RotationFromDirectionTowardSun(dlc.GetDirection());
        target.RecomputeWorldTransform();
    }
    return true;
}

bool EditorLayer::ApplySkyAtmosphereForCapture(
    int skyType,
    const glm::vec3& mieScatter,
    float aerialDistKm,
    float aerialStartKm,
    float aerialIntensity,
    std::optional<float> cloudCoverage,
    bool lowerHemiSolid,
    const glm::vec3& lowerHemiColor) {
    if (!m_Scene) return false;
    auto skyView = m_Scene->GetRegistry().view<Kite::SkyboxComponent>();
    bool updated = false;
    for (auto ent : skyView) {
        auto& sc = skyView.get<Kite::SkyboxComponent>(ent);
        sc.Enabled = true;
        sc.EnvironmentLighting = true;
        sc.SyncWithSun = true;
        sc.Type = static_cast<Kite::SkyboxType>(std::clamp(skyType, 0, 2));
        sc.MieScatteringCoeff = glm::max(mieScatter, glm::vec3(0.0f));
        sc.AerialPerspectiveDistanceKm = std::max(0.5f, aerialDistKm);
        sc.AerialPerspectiveStartDistanceKm = std::max(0.0f, aerialStartKm);
        sc.AerialPerspectiveIntensity = std::max(0.0f, aerialIntensity);
        sc.LowerHemisphereIsSolidColor = lowerHemiSolid;
        sc.LowerHemisphereColor = glm::max(lowerHemiColor, glm::vec3(0.0f));
        updated = true;
    }
    if (cloudCoverage.has_value()) {
        auto cloudView = m_Scene->GetRegistry().view<Kite::VolumetricCloudComponent>();
        bool hasClouds = false;
        for (auto ent : cloudView) {
            auto& cc = cloudView.get<Kite::VolumetricCloudComponent>(ent);
            cc.Enabled = (*cloudCoverage > 0.001f);
            cc.Coverage = std::clamp(*cloudCoverage, 0.0f, 1.0f);
            hasClouds = true;
        }
        if (!hasClouds && *cloudCoverage > 0.001f) {
            auto cloudEnt = m_Scene->CreateEntity("CaptureVolumetricClouds");
            auto& cc = cloudEnt.AddComponent<Kite::VolumetricCloudComponent>();
            cc.Enabled = true;
            cc.Coverage = std::clamp(*cloudCoverage, 0.0f, 1.0f);
        }
    }
    return updated;
}

bool EditorLayer::ApplyMoonAnglesForCapture(
    float azimuthDeg,
    float elevationDeg,
    float intensity,
    std::optional<float> sourceAngleDeg) {
    if (!m_Scene) return false;
    auto& reg = m_Scene->GetRegistry();
    auto view = reg.view<Kite::DirectionalLightComponent>();
    entt::entity moonEnt = entt::null;
    for (auto ent : view) {
        const auto& dlc = view.get<Kite::DirectionalLightComponent>(ent);
        if (dlc.AtmosphereSunLight && dlc.AtmosphereSunIndex == 1) {
            moonEnt = ent;
            break;
        }
    }
    Kite::Entity moon = (moonEnt != entt::null)
        ? Kite::Entity(moonEnt, m_Scene.get())
        : m_Scene->CreateEntity("CaptureMoon");
    auto& dlc = moon.HasComponent<Kite::DirectionalLightComponent>()
        ? moon.GetComponent<Kite::DirectionalLightComponent>()
        : moon.AddComponent<Kite::DirectionalLightComponent>();
    dlc.AtmosphereSunLight = true;
    dlc.AtmosphereSunIndex = 1;
    dlc.Color = glm::vec3(0.84f, 0.90f, 1.0f);
    dlc.Intensity = std::max(0.0f, intensity);
    dlc.Azimuth = WrapDegrees360(azimuthDeg);
    dlc.Elevation = std::clamp(elevationDeg, -89.9f, 89.9f);
    dlc.SourceAngleDeg = sourceAngleDeg.has_value() ? std::clamp(*sourceAngleDeg, 0.1f, 15.0f) : 2.2f;
    dlc.CastShadows = false;
    return true;
}
