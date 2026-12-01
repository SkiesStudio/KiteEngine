#pragma once

#include <Kite/Framebuffer.hpp>
#include <Kite/ParticleRenderer.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <memory>
#include <string>
#include <vector>

namespace Kite {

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

} // namespace Kite
