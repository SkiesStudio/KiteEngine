#pragma once
#include <Kite/Export.hpp>
#include <Kite/ParticleEmitter.hpp>

namespace Kite {
    enum class ParticleModule { Main, Emission, Shape, Size, Speed, Color, Alpha, Rotation,
                                Forces, Noise, Collision, SubEmitters, TextureSheet, Renderer };
    KITE_API const char* GetParticleModuleName(ParticleModule module);
    // Null for always-present Main and Renderer. Disabled modules retain their authored values.
    KITE_API bool* GetParticleModuleToggle(ParticleEmitterConfig& config, ParticleModule module);
    KITE_API void CopyParticleModule(ParticleEmitterConfig& target, const ParticleEmitterConfig& source,
                            ParticleModule module);
    KITE_API void ResetParticleModule(ParticleEmitterConfig& target, ParticleModule module);
}
