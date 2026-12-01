#pragma once

#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Log.hpp>

#include <glm/glm.hpp>
#include <cmath>
#include <cstdint>
#include <string>

// M20-D1.1 canonical C++ gameplay driver script.
// Deliberately avoids Engine/VFX headers (KITE_SCRIPT_ABI_VERSION == 5, Scripts links 0 Kite::VFX).
class VFXShowcaseDriverScript : public Kite::ScriptableEntity {
public:
    float OrbitRadius = 2.0f;
    float OrbitSpeed = 2.5f;
    int32_t CollisionCallbackCount = 0;
    int32_t ImpactBurstsTriggered = 0;

    static void RegisterFields(Kite::ScriptFieldRegistry& reg) {
        reg.AddField("VFXDriver.OrbitRadius", &VFXShowcaseDriverScript::OrbitRadius);
        reg.AddField("VFXDriver.OrbitSpeed", &VFXShowcaseDriverScript::OrbitSpeed);
        reg.AddField("VFXDriver.CollisionCallbackCount", &VFXShowcaseDriverScript::CollisionCallbackCount);
        reg.AddField("VFXDriver.ImpactBurstsTriggered", &VFXShowcaseDriverScript::ImpactBurstsTriggered);
    }

    void OnCreate() override {
        m_Elapsed = 0.0f;
        m_DidTeleportCut = false;
        m_SubscriptionId = SubscribeEvent("OnVFXCollision", [this](const Kite::SceneEvent&) {
            ++CollisionCallbackCount;
            KITE_INFO("M20_SHOWCASE_ON_VFX_COLLISION count={0}", CollisionCallbackCount);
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

    void OnUpdate(Kite::Timestep ts) override {
        m_Elapsed += ts.GetSeconds();
        if (!IsVFXHandleValid(m_SelfHandle)) {
            m_SelfHandle = GetEntityVFXHandle();
        }
        if (HasAnimationEvents()) {
            const auto* animEvents = GetAnimationEvents();
            if (animEvents) {
                for (const auto& ev : animEvents->Events) {
                    if (ev.EventName == "VFXImpact" && ImpactBurstsTriggered < 4) {
                        const glm::vec3 pos = GetEntity().GetComponent<Kite::TransformComponent>().Translation;
                        SpawnVFXAtWorld("vfx/SocketImpactDebris.kiteasset", pos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), true);
                        ++ImpactBurstsTriggered;
                    }
                }
            }
        }
        if (!m_DidTeleportCut && m_Elapsed >= 1.0f && IsVFXHandleValid(m_SelfHandle)) {
            NotifyVFXTeleportCut(m_SelfHandle);
            auto& xf = GetEntity().GetComponent<Kite::TransformComponent>();
            xf.Translation.x += 25.0f;
            m_DidTeleportCut = true;
        } else if (IsVFXHandleValid(m_SelfHandle)) {
            auto& xf = GetEntity().GetComponent<Kite::TransformComponent>();
            const float angle = m_Elapsed * OrbitSpeed;
            xf.Translation.x = 1.5f + std::cos(angle) * OrbitRadius;
            xf.Translation.z = std::sin(angle) * OrbitRadius;
        }
    }

private:
    float m_Elapsed = 0.0f;
    bool m_DidTeleportCut = false;
    Kite::u64 m_SubscriptionId = 0;
    Kite::ScriptVFXHandle m_SelfHandle{};
};

KITE_REGISTER_SCRIPT(VFXShowcaseDriverScript)
