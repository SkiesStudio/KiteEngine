#pragma once

#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/ScriptField.hpp>

#include <glm/glm.hpp>

class SoldierControlScript : public Kite::ScriptableEntity {
public:
    bool AutoPatrol = true;
    float WalkSpeed = 2.2f;
    float RunSpeed = 5.4f;
    float TurnSpeed = 10.0f;
    float MouseSensitivity = 0.18f;
    bool MeshFacesNegZ = true;

    static void RegisterFields(Kite::ScriptFieldRegistry& reg);

    void OnCreate() override;
    void OnFixedUpdate(Kite::Timestep ts) override;

private:
    float m_PatrolTime = 0.0f;
    glm::vec3 m_CurrentDesiredDir{ -0.55f, 0.0f, -0.835f };
};

