#pragma once
#include <Kite/Export.hpp>

#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/Timestep.hpp>
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace Kite {

    struct CharacterVFXConfig {
        // Footstep ground impact dust puffs
        float FootstepMinSpeed = 0.8f;         // Minimum movement speed (m/s) to emit footstep dust
        float StrideLength = 1.4f;            // Distance traversed per footstep (m)
        float FootSpread = 0.22f;             // Lateral offset between left and right feet (m)
        uint32_t WalkPuffCount = 8;           // Dust particles per walking step
        uint32_t RunPuffCount = 18;           // Dust particles per running step

        // Landing shockwave dust ripples
        float LandingImpactThreshold = 3.0f;  // Downward speed (m/s) required to trigger landing VFX
        float HeavyLandingThreshold = 7.5f;   // High-impact downward speed threshold
        uint32_t NormalLandingCount = 32;     // Radial dust particles for normal landing
        uint32_t HeavyLandingCount = 72;      // Radial dust particles for high impact landing
        float ShockwaveRadius = 0.5f;         // Initial ring radius (m)

        // Optional authored VFX assets (when empty, inline configs below build default definitions)
        UUID FootstepEffectAsset = 0;
        std::string FootstepEffectPath;
        UUID LandingEffectAsset = 0;
        std::string LandingEffectPath;

        // Default inline emitter configurations
        ParticleEmitterConfig FootstepConfig;
        ParticleEmitterConfig LandingShockwaveConfig;

        KITE_API CharacterVFXConfig();
    };

    struct CharacterVFXTriggerEvent {
        enum class Kind : uint8_t {
            Footstep = 0,
            Landing = 1
        };

        Kind Type = Kind::Footstep;
        glm::vec3 WorldPosition{ 0.0f };
        glm::quat WorldRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        uint32_t BurstCount = 0;
        float ImpactSpeed = 0.0f;
        bool IsRunning = false;
    };

    // Pure trigger/locomotion driver; actual particle simulation lives in SceneVFXSystem.
    class CharacterVFX {
    public:
        KITE_API CharacterVFX();
        KITE_API explicit CharacterVFX(const CharacterVFXConfig& config);
        ~CharacterVFX() = default;

        KITE_API void Init(const CharacterVFXConfig& config);
        KITE_API void Reset();

        // Main update driven by CharacterControllerComponent telemetry; emits trigger commands for SceneVFXSystem.
        KITE_API void Update(Timestep ts,
                    const glm::vec3& characterPos,
                    const glm::quat& characterRot,
                    const glm::vec3& linearVelocity,
                    bool isGrounded,
                    float currentSpeed,
                    const glm::vec3& groundNormal = glm::vec3(0.0f, 1.0f, 0.0f),
                    std::vector<CharacterVFXTriggerEvent>* outEvents = nullptr);

        // Explicit triggers (queued for SceneVFXSystem or returned via ConsumePendingEvents)
        KITE_API void TriggerFootstepPuff(const glm::vec3& footWorldPos, bool isRunning);
        KITE_API void TriggerLandingShockwave(const glm::vec3& groundPos, float impactSpeed);

        KITE_API std::vector<CharacterVFXTriggerEvent> ConsumePendingEvents();
        const std::vector<CharacterVFXTriggerEvent>& PeekPendingEvents() const { return m_PendingEvents; }

        // Default definition builders for inline footstep/landing fallback when no .kiteasset is assigned
        KITE_API static ParticleEffectDefinition BuildDefaultFootstepEffect(const CharacterVFXConfig& config);
        KITE_API static ParticleEffectDefinition BuildDefaultLandingEffect(const CharacterVFXConfig& config);

        // Configuration
        const CharacterVFXConfig& GetConfig() const { return m_Config; }
        CharacterVFXConfig& GetConfig() { return m_Config; }
        KITE_API void SetConfig(const CharacterVFXConfig& config);

        // Telemetry & Metrics
        uint32_t GetFootstepCount() const { return m_FootstepCount; }
        uint32_t GetLandingCount() const { return m_LandingCount; }
        float GetLastImpactSpeed() const { return m_LastImpactSpeed; }
        bool WasJustAirborne() const { return m_WasAirborne; }

    private:
        CharacterVFXConfig m_Config;
        std::vector<CharacterVFXTriggerEvent> m_PendingEvents;

        // Locomotion tracking
        float m_DistanceTravelled = 0.0f;
        bool m_NextFootIsLeft = true;
        uint32_t m_FootstepCount = 0;

        // Airborne & Landing tracking
        bool m_WasAirborne = false;
        float m_PeakDownwardSpeed = 0.0f;
        uint32_t m_LandingCount = 0;
        float m_LastImpactSpeed = 0.0f;

        glm::vec3 m_LastPos{ 0.0f };
        glm::quat m_LastRot{ 1.0f, 0.0f, 0.0f, 0.0f };
    };

} // namespace Kite
