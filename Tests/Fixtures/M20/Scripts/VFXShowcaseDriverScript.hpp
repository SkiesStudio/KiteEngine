#pragma once

#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Log.hpp>

#include <glm/glm.hpp>
#include <cmath>
#include <cstdint>
#include <string>

// M20-D1.1 canonical C++ gameplay driver script.
// Deliberately avoids Engine/VFX headers (AXLE_SCRIPT_ABI_VERSION == 5, Scripts links 0 Axle::VFX).
class VFXShowcaseDriverScript : public Axle::ScriptableEntity {
public:
    float OrbitRadius = 2.0f;
    float OrbitSpeed = 2.5f;
    int32_t CollisionCallbackCount = 0;
    int32_t ImpactBurstsTriggered = 0;

    static void RegisterFields(Axle::ScriptFieldRegistry& reg) {
        reg.AddField("VFXDriver.OrbitRadius", &VFXShowcaseDriverScript::OrbitRadius);
        reg.AddField("VFXDriver.OrbitSpeed", &VFXShowcaseDriverScript::OrbitSpeed);
        reg.AddField("VFXDriver.CollisionCallbackCount", &VFXShowcaseDriverScript::CollisionCallbackCount);
        reg.AddField("VFXDriver.ImpactBurstsTriggered", &VFXShowcaseDriverScript::ImpactBurstsTriggered);
    }

    void OnCreate() override {
        m_Elapsed = 0.0f;
        m_DidTeleportCut = false;
        m_SubscriptionId = SubscribeEvent("OnVFXCollision", [this](const Axle::SceneEvent&) {
            ++CollisionCallbackCount;
            AXLE_INFO("M20_SHOWCASE_ON_VFX_COLLISION count={0}", CollisionCallbackCount);
        });
        m_SelfHandle = GetEntityVFXHandle();
        if (IsVFXHandleValid(m_SelfHandle)) {
            SetVFXFloat(m_SelfHandle, "Intensity", 1.75f);
            SetVFXColor(m_SelfHandle, "FlameTint", glm::vec4(0.35f, 0.85f, 1.0f, 1.0f));
        }
    }

    void OnDestroy() override {
        if (m_SubscriptionId != 0) {
            UnsubscribeEvent(m_SubscriptionId);
            m_SubscriptionId = 0;
        }
    }

    void OnUpdate(Axle::Timestep ts) override {
        m_Elapsed += ts.GetSeconds();
        if (!IsVFXHandleValid(m_SelfHandle)) {
            m_SelfHandle = GetEntityVFXHandle();
        }
        if (HasAnimationEvents()) {
            const auto* animEvents = GetAnimationEvents();
            if (animEvents) {
                for (const auto& ev : animEvents->Events) {
                    if (ev.EventName == "VFXImpact" && ImpactBurstsTriggered < 4) {
                        const glm::vec3 pos = GetEntity().GetComponent<Axle::TransformComponent>().Translation;
                        SpawnVFXAtWorld("vfx/SocketImpactDebris.axleasset", pos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), true);
                        ++ImpactBurstsTriggered;
                    }
                }
            }
        }
        if (!m_DidTeleportCut && m_Elapsed >= 1.0f && IsVFXHandleValid(m_SelfHandle)) {
            NotifyVFXTeleportCut(m_SelfHandle);
            auto& xf = GetEntity().GetComponent<Axle::TransformComponent>();
            xf.Translation.x += 25.0f;
            m_DidTeleportCut = true;
        } else if (IsVFXHandleValid(m_SelfHandle)) {
            auto& xf = GetEntity().GetComponent<Axle::TransformComponent>();
            const float angle = m_Elapsed * OrbitSpeed;
            xf.Translation.x = 1.5f + std::cos(angle) * OrbitRadius;
            xf.Translation.z = std::sin(angle) * OrbitRadius;
        }
    }

private:
    float m_Elapsed = 0.0f;
    bool m_DidTeleportCut = false;
    Axle::u64 m_SubscriptionId = 0;
    Axle::ScriptVFXHandle m_SelfHandle{};
};

AXLE_REGISTER_SCRIPT(VFXShowcaseDriverScript)
