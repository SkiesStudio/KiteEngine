#pragma once

#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/Scene.hpp>
#include <cmath>

class VFXOrbiterScript : public Axle::ScriptableEntity {
public:
    float OrbitSpeed = 1.6f;
    float OrbitRadius = 0.65f;

    static void RegisterFields(Axle::ScriptFieldRegistry& reg) {
        reg.AddField("VFXOrbiter.OrbitSpeed", &VFXOrbiterScript::OrbitSpeed);
        reg.AddField("VFXOrbiter.OrbitRadius", &VFXOrbiterScript::OrbitRadius);
    }

    void OnCreate() override {
        m_Origin = GetEntity().GetComponent<Axle::TransformComponent>().Translation;
        m_Handle = GetEntityVFXHandle();
    }

    void OnUpdate(Axle::Timestep ts) override {
        m_Time += ts.GetSeconds();
        if (!IsVFXHandleValid(m_Handle)) m_Handle = GetEntityVFXHandle();
        auto& xf = GetEntity().GetComponent<Axle::TransformComponent>();
        xf.Translation.x = m_Origin.x + std::cos(m_Time * OrbitSpeed) * OrbitRadius;
        xf.Translation.z = m_Origin.z + std::sin(m_Time * OrbitSpeed) * OrbitRadius;
    }

private:
    glm::vec3 m_Origin{0.0f};
    float m_Time = 0.0f;
    Axle::ScriptVFXHandle m_Handle{};
};

AXLE_REGISTER_SCRIPT(VFXOrbiterScript)
