#pragma once
#include <Kite/Export.hpp>

#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticlePool.hpp>
#include <Kite/VFXRibbonBuilder.hpp>
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>

namespace Kite {

    // Pure-CPU procedural segmented beam generator outputting a VFXRibbonBuildOutput
    // packed into the native Ribbon render stream without duplicating shader infrastructure.
    class VFXBeamBuilder {
    public:
        KITE_API void Reset();

        KITE_API void Update(const ParticlePool* pool,
                             const ParticleEmitterConfig& config,
                             uint32_t seed,
                             float dt,
                             const glm::mat4& localToWorld = glm::mat4(1.0f));

        const VFXRibbonBuildOutput& GetOutput() const { return m_Output; }
        size_t GetActiveBeamCount() const { return m_ActiveBeamCount; }

    private:
        VFXRibbonBuildOutput m_Output;
        size_t m_ActiveBeamCount = 0u;
        float m_ElapsedTime = 0.0f;
    };

} // namespace Kite
