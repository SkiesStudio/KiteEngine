#pragma once
#include <Kite/Export.hpp>
#include <Kite/WindComponents.hpp>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Kite {

    class Scene;

    struct WindSample {
        glm::vec3 Velocity{0.0f};
        glm::vec3 Direction{1.0f, 0.0f, 0.0f};
        float Speed = 0.0f;
    };

    struct WeatherWindOverride {
        uint64_t OwnerId = 0;
        glm::vec3 Direction{1.0f, 0.0f, 0.0f};
        float BaseSpeed = 0.0f;
        float GustStrength = 0.0f;
        float GustFrequency = 0.25f;
        float TurbulenceStrength = 0.0f;
        float TurbulenceFrequency = 0.75f;
        bool Enabled = true;
    };

    struct WindZoneSnapshot {
        uint64_t EntityUUID = 0;
        glm::vec3 WorldPos{0.0f};
        glm::vec3 WorldDir{1.0f, 0.0f, 0.0f};
        glm::vec3 HalfExtents{5.0f};
        float Radius = 10.0f;
        float Strength = 0.0f;
        float Turbulence = 0.0f;
        float GustFrequency = 0.4f;
        float GustAmplitude = 0.0f;
        int32_t Priority = 0;
        uint32_t AffectLayerMask = 0xFFFFFFFFu;
        uint32_t Shape = static_cast<uint32_t>(WindZoneShape::Spherical);
        uint32_t Mode = static_cast<uint32_t>(WindZoneMode::Additive);
        uint32_t Falloff = static_cast<uint32_t>(WindFalloff::Linear);
    };

    class KITE_API WindField {
    public:
        void Reset();
        void SyncFromScene(const Scene& scene);

        void SetWeatherOverride(const WeatherWindOverride& desc);
        bool ClearWeatherOverride(uint64_t ownerId);
        void ClearAllWeatherOverrides();

        [[nodiscard]] GlobalWindComponent GetEffectiveGlobalWind() const noexcept;
        [[nodiscard]] bool HasWeatherOverride() const noexcept { return !m_WeatherOverrides.empty(); }
        [[nodiscard]] const std::vector<WindZoneSnapshot>& GetSortedZones() const noexcept { return m_Zones; }
        [[nodiscard]] size_t GetActiveZoneCount() const noexcept { return m_Zones.size(); }

        [[nodiscard]] WindSample Sample(const glm::vec3& worldPos,
                                          double simTimeSeconds,
                                          uint32_t layerMask = 0xFFFFFFFFu) const noexcept;

        void BatchSample(const float* positionsXYZ,
                         float* outVelocitiesXYZ,
                         uint32_t count,
                         double simTimeSeconds,
                         uint32_t layerMask = 0xFFFFFFFFu) const noexcept;

    private:
        GlobalWindComponent m_GlobalWind{};
        bool m_HasSceneGlobalWind = false;
        std::vector<WindZoneSnapshot> m_Zones;
        std::vector<WeatherWindOverride> m_WeatherOverrides;
    };

} // namespace Kite
