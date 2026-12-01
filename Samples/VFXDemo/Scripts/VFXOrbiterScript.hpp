#pragma once

#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/Scene.hpp>
#include <cmath>

class VFXOrbiterScript : public Kite::ScriptableEntity {
public:
    float OrbitSpeed = 1.6f;
    float OrbitRadius = 0.65f;

    static void RegisterFields(Kite::ScriptFieldRegistry& reg) {
        reg.AddField("VFXOrbiter.OrbitSpeed", &VFXOrbiterScript::OrbitSpeed);
        reg.AddField("VFXOrbiter.OrbitRadius", &VFXOrbiterScript::OrbitRadius);
    }

    void OnCreate() override {
        m_Origin = GetEntity().GetComponent<Kite::TransformComponent>().Translation;
        m_Handle = GetEntityVFXHandle();
    }

    void OnUpdate(Kite::Timestep ts) override {
        m_Time += ts.GetSeconds();
        if (!IsVFXHandleValid(m_Handle)) m_Handle = GetEntityVFXHandle();
        auto& xf = GetEntity().GetComponent<Kite::TransformComponent>();
        xf.Translation.x = m_Origin.x + std::cos(m_Time * OrbitSpeed) * OrbitRadius;
        xf.Translation.z = m_Origin.z + std::sin(m_Time * OrbitSpeed) * OrbitRadius;
    }

private:
    glm::vec3 m_Origin{0.0f};
    float m_Time = 0.0f;
    Kite::ScriptVFXHandle m_Handle{};
};

KITE_REGISTER_SCRIPT(VFXOrbiterScript)
