#include <Kite/CharacterVFX.hpp>
#include <algorithm>
#include <cmath>

namespace Kite {

    CharacterVFXConfig::CharacterVFXConfig() {
        // Footstep ground impact dust puffs
        FootstepConfig.Name = "CharacterFootstepDust";
        FootstepConfig.SimulationSpace = ParticleSimulationSpace::World;
        FootstepConfig.EmissionRate = 0.0f; // Bursts per footstep
        FootstepConfig.MaxParticles = 600;
        FootstepConfig.Lifetime = FloatRange(0.35f, 0.65f);
        FootstepConfig.InitialSpeed = FloatRange(0.6f, 1.8f);
        FootstepConfig.StartSize = FloatRange(0.12f, 0.22f);
        FootstepConfig.EndSize = FloatRange(0.45f, 0.75f);
        FootstepConfig.ConstantAcceleration = glm::vec3(0.0f);
        FootstepConfig.GravityModifier = 0.05f;
        FootstepConfig.Drag = 1.2f;
        FootstepConfig.ColorOverLifetime = ColorGradient(
            glm::vec4(0.65f, 0.60f, 0.52f, 0.65f),
            glm::vec4(0.70f, 0.65f, 0.58f, 0.0f)
        );
        FootstepConfig.Shape.Type = ParticleEmitterShapeType::Sphere;
        FootstepConfig.Shape.Radius = 0.12f;
        FootstepConfig.Shape.Direction = glm::vec3(0.0f, 1.0f, 0.0f);

        // Landing shockwave radial dust ripple
        LandingShockwaveConfig.Name = "CharacterLandingShockwave";
        LandingShockwaveConfig.SimulationSpace = ParticleSimulationSpace::World;
        LandingShockwaveConfig.EmissionRate = 0.0f; // Bursts on impact
        LandingShockwaveConfig.MaxParticles = 1000;
        LandingShockwaveConfig.Lifetime = FloatRange(0.50f, 0.90f);
        LandingShockwaveConfig.InitialSpeed = FloatRange(2.2f, 4.8f);
        LandingShockwaveConfig.StartSize = FloatRange(0.18f, 0.32f);
        LandingShockwaveConfig.EndSize = FloatRange(0.85f, 1.50f);
        LandingShockwaveConfig.ConstantAcceleration = glm::vec3(0.0f);
        LandingShockwaveConfig.GravityModifier = 0.02f;
        LandingShockwaveConfig.Drag = 1.5f;
        LandingShockwaveConfig.ColorOverLifetime = ColorGradient(
            glm::vec4(0.72f, 0.66f, 0.56f, 0.80f),
            glm::vec4(0.76f, 0.70f, 0.60f, 0.0f)
        );
        LandingShockwaveConfig.Shape.Type = ParticleEmitterShapeType::Hemisphere;
        LandingShockwaveConfig.Shape.Radius = 0.40f;
        LandingShockwaveConfig.Shape.Direction = glm::vec3(0.0f, 1.0f, 0.0f);
    }

    CharacterVFX::CharacterVFX() {
        Init(CharacterVFXConfig());
    }

    CharacterVFX::CharacterVFX(const CharacterVFXConfig& config) {
        Init(config);
    }

    void CharacterVFX::Init(const CharacterVFXConfig& config) {
        m_Config = config;
        Reset();
    }

    void CharacterVFX::Reset() {
        m_PendingEvents.clear();
        m_DistanceTravelled = 0.0f;
        m_NextFootIsLeft = true;
        m_FootstepCount = 0;

        m_WasAirborne = false;
        m_PeakDownwardSpeed = 0.0f;
        m_LandingCount = 0;
        m_LastImpactSpeed = 0.0f;
    }

    void CharacterVFX::SetConfig(const CharacterVFXConfig& config) {
        Init(config);
    }

    void CharacterVFX::TriggerFootstepPuff(const glm::vec3& footWorldPos, bool isRunning) {
        const uint32_t count = isRunning ? m_Config.RunPuffCount : m_Config.WalkPuffCount;
        CharacterVFXTriggerEvent ev;
        ev.Type = CharacterVFXTriggerEvent::Kind::Footstep;
        ev.WorldPosition = footWorldPos;
        ev.WorldRotation = m_LastRot;
        ev.BurstCount = count;
        ev.IsRunning = isRunning;
        m_PendingEvents.push_back(ev);
        ++m_FootstepCount;
    }

    void CharacterVFX::TriggerLandingShockwave(const glm::vec3& groundPos, float impactSpeed) {
        const bool isHeavy = (impactSpeed >= m_Config.HeavyLandingThreshold);
        const uint32_t count = isHeavy ? m_Config.HeavyLandingCount : m_Config.NormalLandingCount;
        CharacterVFXTriggerEvent ev;
        ev.Type = CharacterVFXTriggerEvent::Kind::Landing;
        ev.WorldPosition = groundPos;
        ev.WorldRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        ev.BurstCount = count;
        ev.ImpactSpeed = impactSpeed;
        m_PendingEvents.push_back(ev);
        ++m_LandingCount;
        m_LastImpactSpeed = impactSpeed;
    }

    std::vector<CharacterVFXTriggerEvent> CharacterVFX::ConsumePendingEvents() {
        std::vector<CharacterVFXTriggerEvent> out;
        out.swap(m_PendingEvents);
        return out;
    }

    ParticleEffectDefinition CharacterVFX::BuildDefaultFootstepEffect(const CharacterVFXConfig& config) {
        ParticleEffectDefinition def;
        def.SchemaVersion = 3;
        def.Name = "CharacterFootstep";
        def.Seed = 101;
        EmitterDefinition em;
        em.Id = "footstep";
        em.Name = config.FootstepConfig.Name.empty() ? "CharacterFootstepDust" : config.FootstepConfig.Name;
        em.Config = config.FootstepConfig;
        em.Config.EmissionRate = 0.0f;
        em.Config.PlayOnAwake = false;
        def.Emitters.push_back(std::move(em));
        return def;
    }

    ParticleEffectDefinition CharacterVFX::BuildDefaultLandingEffect(const CharacterVFXConfig& config) {
        ParticleEffectDefinition def;
        def.SchemaVersion = 3;
        def.Name = "CharacterLanding";
        def.Seed = 202;
        EmitterDefinition em;
        em.Id = "landing";
        em.Name = config.LandingShockwaveConfig.Name.empty() ? "CharacterLandingShockwave" : config.LandingShockwaveConfig.Name;
        em.Config = config.LandingShockwaveConfig;
        em.Config.EmissionRate = 0.0f;
        em.Config.PlayOnAwake = false;
        em.Config.Shape.Radius = std::max(0.05f, config.ShockwaveRadius);
        def.Emitters.push_back(std::move(em));
        return def;
    }

    void CharacterVFX::Update(Timestep ts,
                              const glm::vec3& characterPos,
                              const glm::quat& characterRot,
                              const glm::vec3& linearVelocity,
                              bool isGrounded,
                              float currentSpeed,
                              const glm::vec3& /*groundNormal*/,
                              std::vector<CharacterVFXTriggerEvent>* outEvents) {
        const float dt = ts.GetSeconds();
        if (dt <= 0.0f) return;

        m_LastPos = characterPos;
        m_LastRot = characterRot;

        const size_t startEventIdx = m_PendingEvents.size();

        // 1. Airborne & Freefall Tracking vs Landing Detection
        if (!isGrounded) {
            m_WasAirborne = true;
            if (linearVelocity.y < 0.0f) {
                m_PeakDownwardSpeed = std::max(m_PeakDownwardSpeed, -linearVelocity.y);
            }
            m_DistanceTravelled = 0.0f;
        } else {
            if (m_WasAirborne) {
                if (m_PeakDownwardSpeed >= m_Config.LandingImpactThreshold) {
                    TriggerLandingShockwave(characterPos, m_PeakDownwardSpeed);
                }
                m_WasAirborne = false;
                m_PeakDownwardSpeed = 0.0f;
            }

            // 2. Footstep Cadence Tracking while Grounded
            if (currentSpeed >= m_Config.FootstepMinSpeed) {
                m_DistanceTravelled += currentSpeed * dt;
                if (m_DistanceTravelled >= m_Config.StrideLength) {
                    m_DistanceTravelled -= m_Config.StrideLength;

                    const glm::vec3 rightDir = characterRot * glm::vec3(1.0f, 0.0f, 0.0f);
                    const float footSign = m_NextFootIsLeft ? -1.0f : 1.0f;
                    const glm::vec3 footPos = characterPos + (rightDir * (footSign * m_Config.FootSpread));

                    const bool isRunning = (currentSpeed > 5.0f);
                    TriggerFootstepPuff(footPos, isRunning);
                    m_NextFootIsLeft = !m_NextFootIsLeft;
                }
            } else {
                m_DistanceTravelled = 0.0f;
            }
        }

        if (outEvents && m_PendingEvents.size() > startEventIdx) {
            outEvents->insert(outEvents->end(), m_PendingEvents.begin() + static_cast<ptrdiff_t>(startEventIdx), m_PendingEvents.end());
        }
    }

} // namespace Kite
