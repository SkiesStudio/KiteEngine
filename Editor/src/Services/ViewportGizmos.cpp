#include "EditorServicePreamble.hpp"

void EditorLayer::AppendCameraAndRigGizmos(std::vector<Kite::RenderDebugLine>& outLines, float viewportAspect) const {
    if (!m_Scene) return;
    auto& reg = m_Scene->GetRegistry();
    const auto selected = m_SceneHierarchyPanel.GetSelectedEntity();
    const entt::entity selectedHandle = selected ? static_cast<entt::entity>(selected) : entt::null;

    auto safeAxis = [](const glm::vec3& col, const glm::vec3& fb) {
        const float len = glm::length(col);
        return (std::isfinite(len) && len > 1e-5f) ? (col / len) : fb;
    };
    auto emitLine = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec4& col) {
        outLines.push_back(Kite::RenderDebugLine{nullptr, a, b, col});
    };

    auto camView = reg.view<Kite::TransformComponent, Kite::CameraComponent>();
    for (auto ent : camView) {
        if (ent == m_PilotedCameraEntity) continue;
        if (!Kite::IsEntityVisible(reg, ent, false)) continue;

        const auto& cam = camView.get<Kite::CameraComponent>(ent);
        const glm::mat4 worldMat = m_Scene->GetWorldTransform(ent);
        const glm::vec3 pos = glm::vec3(worldMat[3]);
        const glm::vec3 right = safeAxis(glm::vec3(worldMat[0]), {1, 0, 0});
        const glm::vec3 up = safeAxis(glm::vec3(worldMat[1]), {0, 1, 0});
        const glm::vec3 forward = -safeAxis(glm::vec3(worldMat[2]), {0, 0, 1});

        const bool isSelected = (ent == selectedHandle);
        const glm::vec4 col = isSelected
            ? glm::vec4(0.24f, 0.64f, 1.0f, 1.0f)
            : (cam.Primary ? glm::vec4(0.76f, 0.84f, 0.96f, 0.85f) : glm::vec4(0.52f, 0.57f, 0.64f, 0.60f));

        // 1. Stylized Camera Housing & Lens Icon (around entity origin)
        const glm::vec3 bw = right * 0.16f;
        const glm::vec3 bh = up * 0.14f;
        const glm::vec3 bd = forward * 0.34f;
        const glm::vec3 b000 = pos - bw - bh - bd, b100 = pos + bw - bh - bd;
        const glm::vec3 b010 = pos - bw + bh - bd, b110 = pos + bw + bh - bd;
        const glm::vec3 b001 = pos - bw - bh,      b101 = pos + bw - bh;
        const glm::vec3 b011 = pos - bw + bh,      b111 = pos + bw + bh;
        emitLine(b000, b100, col); emitLine(b100, b110, col); emitLine(b110, b010, col); emitLine(b010, b000, col);
        emitLine(b001, b101, col); emitLine(b101, b111, col); emitLine(b111, b011, col); emitLine(b011, b001, col);
        emitLine(b000, b001, col); emitLine(b100, b101, col); emitLine(b110, b111, col); emitLine(b010, b011, col);

        // Dual top film reels (classic camera icon silhouette)
        for (float reelZ : { -0.25f, -0.09f }) {
            const glm::vec3 rc = pos + forward * reelZ + up * 0.21f;
            constexpr int kReelSegs = 12;
            for (int s = 0; s < kReelSegs; ++s) {
                const float a0 = (6.2831853f * s) / kReelSegs;
                const float a1 = (6.2831853f * (s + 1)) / kReelSegs;
                const glm::vec3 p0 = rc + (forward * std::cos(a0) + up * std::sin(a0)) * 0.075f;
                const glm::vec3 p1 = rc + (forward * std::cos(a1) + up * std::sin(a1)) * 0.075f;
                emitLine(p0, p1, col);
            }
        }

        // Matte box lens hood along +forward
        const glm::vec3 lw = right * 0.14f, lh = up * 0.11f, ld = forward * 0.16f;
        const glm::vec3 l0 = pos + ld - lw - lh, l1 = pos + ld + lw - lh;
        const glm::vec3 l2 = pos + ld + lw + lh, l3 = pos + ld - lw + lh;
        emitLine(b001, l0, col); emitLine(b101, l1, col); emitLine(b111, l2, col); emitLine(b011, l3, col);
        emitLine(l0, l1, col);   emitLine(l1, l2, col);   emitLine(l2, l3, col);   emitLine(l3, l0, col);

        // 2. Frustum Wireframe (Perspective pyramid or Orthographic box + Up orientation triangle)
        const float aspect = cam.ResolveAspectRatio(viewportAspect);
        const float nDist = std::clamp(cam.NearClip, 0.15f, 5.0f);
        const float fDist = isSelected ? std::clamp(cam.FarClip, nDist + 0.5f, 18.0f) : std::clamp(cam.FarClip, nDist + 0.5f, 4.0f);
        float nh = 0.0f, nw = 0.0f, fh = 0.0f, fw = 0.0f;
        if (cam.Projection == Kite::CameraProjectionType::Orthographic) {
            nh = fh = cam.OrthoSize * 0.5f;
            nw = fw = nh * aspect;
        } else {
            const float tanHalf = std::tan(glm::radians(std::clamp(cam.FOV, 10.0f, 150.0f) * 0.5f));
            nh = nDist * tanHalf;
            nw = nh * aspect;
            fh = fDist * tanHalf;
            fw = fh * aspect;
        }
        const glm::vec3 nc = pos + forward * nDist;
        const glm::vec3 fc = pos + forward * fDist;
        const glm::vec3 n[4] = {
            nc - right * nw - up * nh, nc + right * nw - up * nh,
            nc + right * nw + up * nh, nc - right * nw + up * nh
        };
        const glm::vec3 f[4] = {
            fc - right * fw - up * fh, fc + right * fw - up * fh,
            fc + right * fw + up * fh, fc - right * fw + up * fh
        };
        for (int i = 0; i < 4; ++i) {
            const int j = (i + 1) & 3;
            emitLine(n[i], n[j], col);
            emitLine(f[i], f[j], col);
            emitLine(n[i], f[i], col);
        }
        // Up-indicator triangle on near plane top edge
        if (isSelected) {
            const glm::vec3 apex = nc + up * (nh * 1.25f);
            emitLine(nc + up * nh - right * (nw * 0.25f), apex, col);
            emitLine(nc + up * nh + right * (nw * 0.25f), apex, col);
        }
    }

    // Selected SpringArm probe boom visualization
    if (selectedHandle != entt::null && reg.valid(selectedHandle) &&
        reg.all_of<Kite::TransformComponent, Kite::SpringArmComponent>(selectedHandle)) {
        const auto& arm = reg.get<Kite::SpringArmComponent>(selectedHandle);
        const glm::mat4 worldMat = m_Scene->GetWorldTransform(selectedHandle);
        const glm::vec3 ax = safeAxis(glm::vec3(worldMat[0]), {1, 0, 0});
        const glm::vec3 ay = safeAxis(glm::vec3(worldMat[1]), {0, 1, 0});
        const glm::vec3 az = safeAxis(glm::vec3(worldMat[2]), {0, 0, 1});
        const glm::vec3 pivot = glm::vec3(worldMat[3]) + arm.TargetOffset;
        const glm::vec3 endPt = pivot + az * arm.EffectiveLength + ax * arm.SocketOffset.x + ay * arm.SocketOffset.y + az * arm.SocketOffset.z;
        const glm::vec4 boomCol(1.0f, 0.72f, 0.25f, 0.9f);
        emitLine(pivot, endPt, boomCol);
        const float r = std::clamp(arm.ProbeRadius, 0.05f, 1.0f);
        emitLine(endPt - ax * r, endPt + ax * r, boomCol);
        emitLine(endPt - ay * r, endPt + ay * r, boomCol);
        emitLine(endPt - az * r, endPt + az * r, boomCol);
    }
}

void EditorLayer::AppendDecalGizmos(std::vector<Kite::RenderDebugLine>& outLines) const {
    if (!m_Scene) return;
    auto& reg = m_Scene->GetRegistry();
    const auto selected = m_SceneHierarchyPanel.GetSelectedEntity();
    const entt::entity selectedHandle = selected ? static_cast<entt::entity>(selected) : entt::null;

    auto decalView = reg.view<Kite::TransformComponent, Kite::DecalVolumeComponent>();
    for (auto ent : decalView) {
        if (!Kite::IsEntityVisible(reg, ent, false)) continue;
        const auto& dvc = decalView.get<Kite::DecalVolumeComponent>(ent);
        const bool isSelected = (ent == selectedHandle);
        const glm::mat4 worldMat = m_Scene->GetWorldTransform(ent);
        const Kite::DecalWireframeGeometry geom =
            Kite::DecalProjectionHelper::BuildWireframeOBBAndArrow(worldMat, dvc.BoxExtents);
        if (!geom.Valid) continue;

        const glm::vec4 boxCol = isSelected
            ? (dvc.Enabled ? glm::vec4(0.24f, 0.88f, 1.0f, 1.0f) : glm::vec4(0.62f, 0.56f, 0.42f, 0.85f))
            : (dvc.Enabled ? glm::vec4(0.24f, 0.78f, 0.92f, 0.45f) : glm::vec4(0.45f, 0.45f, 0.48f, 0.30f));
        const glm::vec4 arrowCol = isSelected
            ? (dvc.Enabled ? glm::vec4(1.0f, 0.78f, 0.22f, 1.0f) : glm::vec4(0.70f, 0.60f, 0.42f, 0.85f))
            : (dvc.Enabled ? glm::vec4(0.95f, 0.72f, 0.25f, 0.50f) : glm::vec4(0.55f, 0.50f, 0.42f, 0.30f));

        for (const auto& edge : geom.BoxEdges) {
            outLines.push_back(Kite::RenderDebugLine{nullptr, edge.first, edge.second, boxCol});
        }
        outLines.push_back(Kite::RenderDebugLine{nullptr, geom.ProjectionShaft.first, geom.ProjectionShaft.second, arrowCol});
        for (const auto& barb : geom.ArrowHead) {
            outLines.push_back(Kite::RenderDebugLine{nullptr, barb.first, barb.second, arrowCol});
        }
    }
}

void EditorLayer::AppendDirectionalLightGizmos(std::vector<Kite::RenderDebugLine>& outLines) const {
    if (!m_Scene) return;

    const Kite::Entity selected = m_SceneHierarchyPanel.GetSelectedEntity();
    const entt::entity selectedHandle = selected
        ? static_cast<entt::entity>(selected)
        : entt::null;

    auto& reg = m_Scene->GetRegistry();
    auto view = reg.view<Kite::DirectionalLightComponent, Kite::TransformComponent>();
    for (auto ent : view) {
        if (reg.all_of<Kite::EntityStateComponent>(ent)) {
            const auto& state = reg.get<Kite::EntityStateComponent>(ent);
            if (!state.EnabledSelf || !state.VisibleSelf) continue;
        }

        const auto& dlc = view.get<Kite::DirectionalLightComponent>(ent);
        const glm::mat4 worldMat = m_Scene->GetWorldTransform(ent);
        const glm::vec3 center = glm::vec3(worldMat[3]);
        const glm::vec3 worldPlusZ = glm::vec3(worldMat[2]);
        const float zLen = glm::length(worldPlusZ);
        const glm::vec3 towardSun = (dlc.DirectionMode == Kite::SunDirectionMode::TransformRotation &&
                                     std::isfinite(zLen) && zLen > 1e-6f)
            ? (worldPlusZ / zLen)
            : dlc.GetDirection();
        const glm::vec3 emitDir = -towardSun;

        const glm::vec3 refUp = (std::abs(emitDir.y) < 0.92f)
            ? glm::vec3(0.0f, 1.0f, 0.0f)
            : glm::vec3(1.0f, 0.0f, 0.0f);
        const glm::vec3 uAxis = glm::normalize(glm::cross(refUp, emitDir));
        const glm::vec3 vAxis = glm::cross(emitDir, uAxis);

        const bool isSelected = (ent == selectedHandle);
        const bool isMoon = (dlc.AtmosphereSunLight && dlc.AtmosphereSunIndex == 1);
        const float alpha = isSelected ? 0.98f : 0.62f;
        const glm::vec4 baseCol = isMoon
            ? glm::vec4(0.62f, 0.82f, 1.0f, alpha)
            : (dlc.AtmosphereSunLight
                ? glm::vec4(1.0f, 0.86f, 0.24f, alpha)
                : glm::vec4(glm::clamp(dlc.Color, glm::vec3(0.35f), glm::vec3(1.0f)), alpha));

        auto emitLine = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec4& c) {
            outLines.push_back(Kite::RenderDebugLine{ nullptr, a, b, c, true });
        };

        constexpr float kTwoPi = 6.28318530718f;
        constexpr int kCircleSegs = 20;
        const float ringRadius = isSelected ? 0.55f : 0.42f;
        for (int i = 0; i < kCircleSegs; ++i) {
            const float a0 = (static_cast<float>(i) / static_cast<float>(kCircleSegs)) * kTwoPi;
            const float a1 = (static_cast<float>(i + 1) / static_cast<float>(kCircleSegs)) * kTwoPi;
            emitLine(
                center + (uAxis * std::cos(a0) + vAxis * std::sin(a0)) * ringRadius,
                center + (uAxis * std::cos(a1) + vAxis * std::sin(a1)) * ringRadius,
                baseCol);
        }

        const float shaftLen = isSelected ? 3.2f : 2.1f;
        const auto emitArrow = [&](const glm::vec3& start, float len, const glm::vec4& col) {
            const glm::vec3 tip = start + emitDir * len;
            emitLine(start, tip, col);
            const float headLen = len * 0.14f;
            const float headWidth = len * 0.06f;
            emitLine(tip, tip - emitDir * headLen + uAxis * headWidth, col);
            emitLine(tip, tip - emitDir * headLen - uAxis * headWidth, col);
            emitLine(tip, tip - emitDir * headLen + vAxis * headWidth, col);
            emitLine(tip, tip - emitDir * headLen - vAxis * headWidth, col);
        };

        emitArrow(center, shaftLen, baseCol);

        constexpr int kOuterRays = 6;
        const float outerRadius = ringRadius * 0.82f;
        const float outerLen = shaftLen * 0.72f;
        const glm::vec4 outerCol(baseCol.r, baseCol.g, baseCol.b, baseCol.a * 0.78f);
        for (int i = 0; i < kOuterRays; ++i) {
            const float ang = (static_cast<float>(i) / static_cast<float>(kOuterRays)) * kTwoPi;
            const glm::vec3 offset = (uAxis * std::cos(ang) + vAxis * std::sin(ang)) * outerRadius;
            emitLine(center + offset, center + offset + emitDir * outerLen, outerCol);
        }
    }
}

void EditorLayer::AppendPhysicsColliderGizmos(std::vector<Kite::RenderDebugLine>& outLines) const {
    if (!m_Scene) return;
    auto& reg = m_Scene->GetRegistry();
    const auto selected = m_SceneHierarchyPanel.GetSelectedEntity();
    const entt::entity selectedHandle = selected ? static_cast<entt::entity>(selected) : entt::null;
    const bool drawAll = (m_ShowPhysicsDebug || m_PhysicsDrawSettings.DrawWireframe) &&
                         !m_PhysicsDrawSettings.DrawCollidersSelectedOnly;

    auto emitLine = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec4& col) {
        outLines.push_back(Kite::RenderDebugLine{nullptr, a, b, col});
    };

    auto safeNormalize = [](const glm::vec3& v, const glm::vec3& fallback) {
        const float len = glm::length(v);
        return (std::isfinite(len) && len > 1e-5f) ? (v / len) : fallback;
    };

    auto decomposeWorld = [&](entt::entity ent, glm::vec3& outPos, glm::quat& outRot, glm::vec3& outScale) {
        const glm::mat4 worldMat = m_Scene->GetWorldTransform(ent);
        outPos = glm::vec3(worldMat[3]);
        const glm::vec3 c0 = glm::vec3(worldMat[0]);
        const glm::vec3 c1 = glm::vec3(worldMat[1]);
        const glm::vec3 c2 = glm::vec3(worldMat[2]);
        outScale = glm::vec3(
            std::max(0.001f, glm::length(c0)),
            std::max(0.001f, glm::length(c1)),
            std::max(0.001f, glm::length(c2)));
        const glm::vec3 ax = safeNormalize(c0, {1, 0, 0});
        const glm::vec3 ay = safeNormalize(c1, {0, 1, 0});
        glm::vec3 az = glm::cross(ax, ay);
        if (glm::length(az) <= 1e-5f) az = safeNormalize(c2, {0, 0, 1});
        else az = glm::normalize(az);
        const glm::vec3 orthoY = glm::normalize(glm::cross(az, ax));
        outRot = glm::normalize(glm::quat_cast(glm::mat3(ax, orthoY, az)));
    };

    auto emitBox = [&](const glm::vec3& center, const glm::quat& rot, const glm::vec3& halfExt, const glm::vec4& col) {
        const glm::vec3 h = glm::max(halfExt, glm::vec3(0.005f));
        glm::vec3 c[8];
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 local((i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z);
            c[i] = center + (rot * local);
        }
        static constexpr int kEdges[12][2] = {
            {0,1},{1,3},{3,2},{2,0},
            {4,5},{5,7},{7,6},{6,4},
            {0,4},{1,5},{2,6},{3,7}
        };
        for (const auto& e : kEdges) emitLine(c[e[0]], c[e[1]], col);
    };

    auto emitCircle = [&](const glm::vec3& center, const glm::vec3& axisU, const glm::vec3& axisV, float r, const glm::vec4& col, int segs = 16) {
        constexpr float kTwoPi = 6.28318530718f;
        for (int i = 0; i < segs; ++i) {
            const float a0 = (static_cast<float>(i) / static_cast<float>(segs)) * kTwoPi;
            const float a1 = (static_cast<float>(i + 1) / static_cast<float>(segs)) * kTwoPi;
            const glm::vec3 p0 = center + (axisU * std::cos(a0) + axisV * std::sin(a0)) * r;
            const glm::vec3 p1 = center + (axisU * std::cos(a1) + axisV * std::sin(a1)) * r;
            emitLine(p0, p1, col);
        }
    };

    auto emitCapsule = [&](const glm::vec3& center, const glm::quat& rot, float radius, float halfHeight, uint8_t axisIdx, const glm::vec4& col) {
        const glm::vec3 localU = (axisIdx == 0) ? glm::vec3(1, 0, 0) : ((axisIdx == 2) ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0));
        const glm::vec3 localA = (axisIdx == 0) ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
        const glm::vec3 localB = (axisIdx == 2) ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, 1);
        const glm::vec3 up = glm::normalize(rot * localU);
        const glm::vec3 right = glm::normalize(rot * localA);
        const glm::vec3 fwd = glm::normalize(rot * localB);
        const float r = std::max(radius, 0.005f);
        const float hh = std::max(halfHeight, 0.005f);
        const glm::vec3 tip = center + up * hh;
        const glm::vec3 base = center - up * hh;

        emitLine(base + right * r, tip + right * r, col);
        emitLine(base - right * r, tip - right * r, col);
        emitLine(base + fwd * r, tip + fwd * r, col);
        emitLine(base - fwd * r, tip - fwd * r, col);
        emitCircle(base, right, fwd, r, col, 16);
        emitCircle(tip, right, fwd, r, col, 16);

        constexpr int kHalfSegs = 8;
        constexpr float kPi = 3.14159265359f;
        for (int i = 0; i < kHalfSegs; ++i) {
            const float t0 = (static_cast<float>(i) / static_cast<float>(kHalfSegs)) * kPi;
            const float t1 = (static_cast<float>(i + 1) / static_cast<float>(kHalfSegs)) * kPi;
            emitLine(tip + (right * std::cos(t0) + up * std::sin(t0)) * r,
                     tip + (right * std::cos(t1) + up * std::sin(t1)) * r, col);
            emitLine(tip + (fwd * std::cos(t0) + up * std::sin(t0)) * r,
                     tip + (fwd * std::cos(t1) + up * std::sin(t1)) * r, col);
            emitLine(base + (right * std::cos(t0) - up * std::sin(t0)) * r,
                     base + (right * std::cos(t1) - up * std::sin(t1)) * r, col);
            emitLine(base + (fwd * std::cos(t0) - up * std::sin(t0)) * r,
                     base + (fwd * std::cos(t1) - up * std::sin(t1)) * r, col);
        }
    };

    auto pickColliderColor = [&](entt::entity ent, bool isTrigger, bool isSelected) -> glm::vec4 {
        const float alpha = isSelected ? 0.95f : 0.72f;
        if (isTrigger) return {1.0f, 0.85f, 0.15f, alpha};
        if (reg.all_of<Kite::RigidBody3D>(ent)) {
            const auto& rb = reg.get<Kite::RigidBody3D>(ent);
            if (rb.MotionType == Kite::BodyMotionType::Kinematic) {
                return {0.25f, 0.78f, 1.0f, alpha};
            }
            if (rb.MotionType == Kite::BodyMotionType::Dynamic || rb.IsDynamic) {
                return isSelected ? glm::vec4{0.35f, 1.0f, 0.55f, alpha} : glm::vec4{0.20f, 0.88f, 0.42f, alpha};
            }
        }
        return {0.72f, 0.76f, 0.84f, alpha};
    };

    auto emitShape = [&](entt::entity ent, const Kite::CollisionShape3D& cs,
                         const glm::vec3& worldPos, const glm::quat& worldRot, const glm::vec3& worldScale,
                         const glm::vec4& col) {
        const glm::vec3 shapePos = worldPos + (worldRot * (cs.Offset * worldScale));
        const glm::quat shapeRot = glm::normalize(worldRot * cs.Rotation);
        const float maxRadial = std::max(worldScale.x, worldScale.z);
        const float maxScale = std::max({worldScale.x, worldScale.y, worldScale.z});

        switch (cs.ShapeType) {
            case Kite::CollisionShapeType::Box:
                emitBox(shapePos, shapeRot, cs.HalfExtent * worldScale, col);
                break;
            case Kite::CollisionShapeType::Sphere: {
                const float r = std::max(0.005f, cs.Radius * maxScale);
                emitCircle(shapePos, shapeRot * glm::vec3(1, 0, 0), shapeRot * glm::vec3(0, 1, 0), r, col);
                emitCircle(shapePos, shapeRot * glm::vec3(1, 0, 0), shapeRot * glm::vec3(0, 0, 1), r, col);
                emitCircle(shapePos, shapeRot * glm::vec3(0, 1, 0), shapeRot * glm::vec3(0, 0, 1), r, col);
                break;
            }
            case Kite::CollisionShapeType::Capsule: {
                const float axS = (cs.CapsuleAxis == 0) ? worldScale.x : ((cs.CapsuleAxis == 2) ? worldScale.z : worldScale.y);
                const float radS = (cs.CapsuleAxis == 0)
                    ? std::max(worldScale.y, worldScale.z)
                    : ((cs.CapsuleAxis == 2) ? std::max(worldScale.x, worldScale.y) : std::max(worldScale.x, worldScale.z));
                emitCapsule(shapePos, shapeRot, cs.Radius * radS, cs.HalfHeight * axS, cs.CapsuleAxis, col);
                break;
            }
            case Kite::CollisionShapeType::Cylinder:
            case Kite::CollisionShapeType::Cone: {
                const glm::vec3 ax = shapeRot * glm::vec3(1, 0, 0);
                const glm::vec3 ay = shapeRot * glm::vec3(0, 1, 0);
                const glm::vec3 az = shapeRot * glm::vec3(0, 0, 1);
                const float r = std::max(0.005f, cs.Radius * maxRadial);
                const float hh = std::max(0.005f, cs.HalfHeight * worldScale.y);
                const glm::vec3 top = shapePos + ay * hh;
                const glm::vec3 bot = shapePos - ay * hh;
                emitCircle(bot, ax, az, r, col);
                if (cs.ShapeType == Kite::CollisionShapeType::Cylinder) {
                    emitCircle(top, ax, az, r, col);
                    emitLine(bot + ax * r, top + ax * r, col);
                    emitLine(bot - ax * r, top - ax * r, col);
                    emitLine(bot + az * r, top + az * r, col);
                    emitLine(bot - az * r, top - az * r, col);
                } else {
                    emitLine(bot + ax * r, top, col);
                    emitLine(bot - ax * r, top, col);
                    emitLine(bot + az * r, top, col);
                    emitLine(bot - az * r, top, col);
                }
                break;
            }
            case Kite::CollisionShapeType::Plane: {
                const glm::vec3 ax = shapeRot * glm::vec3(1, 0, 0);
                const glm::vec3 ay = shapeRot * glm::vec3(0, 1, 0);
                const glm::vec3 az = shapeRot * glm::vec3(0, 0, 1);
                const float hx = std::clamp(cs.HalfExtent.x * worldScale.x, 1.0f, 12.0f);
                const float hz = std::clamp(cs.HalfExtent.z * worldScale.z, 1.0f, 12.0f);
                const glm::vec3 p0 = shapePos - ax * hx - az * hz;
                const glm::vec3 p1 = shapePos + ax * hx - az * hz;
                const glm::vec3 p2 = shapePos + ax * hx + az * hz;
                const glm::vec3 p3 = shapePos - ax * hx + az * hz;
                emitLine(p0, p1, col); emitLine(p1, p2, col); emitLine(p2, p3, col); emitLine(p3, p0, col);
                emitLine(p0, p2, col); emitLine(p1, p3, col);
                emitLine(shapePos, shapePos + ay * 0.75f, col);
                break;
            }
            case Kite::CollisionShapeType::ConvexHull:
            case Kite::CollisionShapeType::Mesh: {
                Kite::CollisionShape3D fitted = cs;
                fitted.ShapeType = Kite::CollisionShapeType::Box;
                if (reg.all_of<Kite::MeshInstance3D>(ent)) {
                    if (auto src = Kite::ResolveMeshSourceCPU(const_cast<Kite::MeshInstance3D&>(reg.get<Kite::MeshInstance3D>(ent)))) {
                        Kite::FitColliderToMeshSource(*src, fitted);
                    }
                }
                const glm::vec3 meshPos = worldPos + (worldRot * (fitted.Offset * worldScale));
                const glm::vec3 h = glm::max(fitted.HalfExtent * worldScale, glm::vec3(0.05f));
                emitBox(meshPos, shapeRot, h, col);
                emitLine(meshPos - shapeRot * h, meshPos + shapeRot * h, col);
                break;
            }
        }
    };

    for (auto ent : reg.view<Kite::TransformComponent>()) {
        if (!drawAll && ent != selectedHandle) continue;
        if (!Kite::IsEntityVisible(reg, ent, false)) continue;

        const bool hasShape = reg.all_of<Kite::CollisionShape3D>(ent);
        const bool hasCompound = reg.all_of<Kite::CompoundCollider3D>(ent);
        const bool hasChar = reg.all_of<Kite::CharacterControllerComponent>(ent);
        const bool hasBody = reg.all_of<Kite::RigidBody3D>(ent);
        if (!hasShape && !hasCompound && !hasChar && !hasBody) continue;

        glm::vec3 worldPos(0.0f), worldScale(1.0f);
        glm::quat worldRot(1.0f, 0.0f, 0.0f, 0.0f);
        decomposeWorld(ent, worldPos, worldRot, worldScale);
        const bool isSelected = (ent == selectedHandle);

        if (hasShape) {
            const auto& cs = reg.get<Kite::CollisionShape3D>(ent);
            emitShape(ent, cs, worldPos, worldRot, worldScale, pickColliderColor(ent, cs.IsTrigger, isSelected));
        }

        if (hasCompound) {
            const auto& compound = reg.get<Kite::CompoundCollider3D>(ent);
            for (const auto& sub : compound.SubShapes) {
                emitShape(ent, sub.ToCollisionShape3D(), worldPos, worldRot, worldScale,
                          pickColliderColor(ent, sub.IsTrigger, isSelected));
            }
        }

        if (hasChar) {
            const auto& cc = reg.get<Kite::CharacterControllerComponent>(ent);
            const glm::vec4 charCol = isSelected ? glm::vec4{0.25f, 1.0f, 0.90f, 0.95f} : glm::vec4{0.18f, 0.85f, 0.78f, 0.72f};
            const float r = std::max(0.05f, cc.Settings.Radius * std::max(worldScale.x, worldScale.z));
            const float hh = std::max(0.05f, cc.Settings.HalfHeight * worldScale.y);
            const glm::vec3 center = worldPos + (worldRot * glm::vec3(0.0f, hh + r, 0.0f));
            emitCapsule(center, worldRot, r, hh, 1, charCol);
        }

        if (hasBody) {
            const auto& rb = reg.get<Kite::RigidBody3D>(ent);
            if (m_PhysicsDrawSettings.DrawCenterOfMass || glm::length(rb.CenterOfMassOffset) > 1e-4f) {
                const glm::vec3 com = worldPos + (worldRot * (rb.CenterOfMassOffset * worldScale));
                const glm::vec4 comCol(1.0f, 0.45f, 0.1f, 0.95f);
                constexpr float cross = 0.14f;
                emitLine(com - glm::vec3(cross, 0, 0), com + glm::vec3(cross, 0, 0), comCol);
                emitLine(com - glm::vec3(0, cross, 0), com + glm::vec3(0, cross, 0), comCol);
                emitLine(com - glm::vec3(0, 0, cross), com + glm::vec3(0, 0, cross), comCol);
            }
        }
    }
}

