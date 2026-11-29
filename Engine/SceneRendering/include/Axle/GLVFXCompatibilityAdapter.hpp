#pragma once

#include <Axle/Framebuffer.hpp>
#include <Axle/ParticleRenderer.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/VFXRenderTypes.hpp>
#include <memory>
#include <string>
#include <vector>

namespace Axle {

    struct GLVFXRenderDiagnostics {
        std::vector<std::string> Warnings;
        uint32_t DrawCalls = 0;
        uint32_t RenderedParticles = 0;
    };

    class GLVFXCompatibilityAdapter {
    public:
        static GLVFXRenderDiagnostics RenderSnapshot(
            ParticleRenderer& glRenderer,
            const RenderVFXSnapshot& snapshot,
            const PerspectiveCamera& camera,
            const ParticleLightEnvironment& lightEnv,
            const std::shared_ptr<Framebuffer>& targetFBO = nullptr);
    };

} // namespace Axle
