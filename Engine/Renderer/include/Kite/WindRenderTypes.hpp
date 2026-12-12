#pragma once
#include <glm/glm.hpp>
#include <array>
#include <cstdint>

namespace Kite {

    static constexpr uint32_t kMaxRenderWindZones = 16u;
    static constexpr uint32_t kMaxRenderMaterialCollections = 4u;

    struct alignas(16) RenderMaterialCollectionSlotGPU {
        std::array<glm::vec4, 8> Scalars{};
        std::array<glm::vec4, 32> Vectors{};
    };
    static_assert(sizeof(RenderMaterialCollectionSlotGPU) == 640);

    struct alignas(16) RenderWindZoneGPU {
        glm::vec4 WorldPosAndRadius{ 0.0f, 0.0f, 0.0f, 10.0f };
        glm::vec4 WorldDirAndStrength{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 HalfExtentsAndTurb{ 5.0f, 5.0f, 5.0f, 0.0f };
        float GustFrequency = 0.4f;
        float GustAmplitude = 0.0f;
        uint32_t PackedFlags = 0u; // bits 0..1=Shape, 2..3=Mode, 4..5=Falloff
        uint32_t AffectLayerMask = 0xFFFFFFFFu;
    };
    static_assert(sizeof(RenderWindZoneGPU) == 64);

    struct alignas(16) RenderWindEnvironment {
        glm::vec4 GlobalDirAndSpeed{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 GlobalGustAndTurb{ 0.0f, 0.25f, 0.0f, 0.75f };
        uint32_t Enabled = 0u;
        uint32_t ZoneCount = 0u;
        float WindSimTime = 0.0f;
        float Pad0 = 0.0f;
        std::array<RenderWindZoneGPU, kMaxRenderWindZones> Zones{};
        glm::vec4 GrassBendOriginAndInvCov{ 0.0f, 0.0f, 0.0f, 0.0f };
        glm::uvec4 GrassBendBindlessMeta{ 0xFFFFFFFFu, 1u, 0u, 0u };
        std::array<RenderMaterialCollectionSlotGPU, kMaxRenderMaterialCollections> MaterialCollections{};
    };
    static_assert(sizeof(RenderWindEnvironment) == 3664);

} // namespace Kite
