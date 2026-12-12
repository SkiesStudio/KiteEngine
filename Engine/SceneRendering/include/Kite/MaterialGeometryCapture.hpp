#pragma once
#include <Kite/Export.hpp>
#include <glm/glm.hpp>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {
    class RHISceneRenderer;
    class RenderService;
    namespace RHI { class RHITexture; }

    // Opt-in, synchronous readback of an isolated view. Never call in a timed loop.
    struct MaterialGeometryCapture {
        uint32_t Width = 0, Height = 0;
        uint32_t Generated = 0, Rasterized = 0, Written = 0;
        bool HasCounters = false;
        std::vector<float> Depth;
        bool MatchesRoute(std::string_view actual, std::string_view expected, bool tessellated) const {
            return !expected.empty() && actual == expected &&
                   (!tessellated || (HasCounters && Generated && Rasterized && Written));
        }
        KITE_API bool Read(RenderService& service, RHI::RHITexture& target, bool tessellated);
        KITE_API bool Read(RHISceneRenderer& renderer, RHI::RHITexture& target, bool tessellated);
        KITE_API bool Write(const std::filesystem::path& directory, const glm::mat4& projection,
                            const std::string& route, uint32_t materialIndex, bool mapsPresent) const;
        KITE_API bool ProvesDisplacement(const MaterialGeometryCapture& baseline) const;
    };
}
