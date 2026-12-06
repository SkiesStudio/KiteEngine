#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Kite {
    struct RenderWorld;

    // Resolves and caches .ies photometric LUTs (128x32 RGBA16F) and cookie Texture2D assets
    // into RHIBindlessRegistry Texture2D slots (space9 t2048). Returns 0 on failure so shaders
    // treat missing/invalid slots cleanly as a 1.0 neutral multiplier.
    class LightTextureCache {
    public:
        LightTextureCache() = default;
        KITE_API ~LightTextureCache();

        LightTextureCache(const LightTextureCache&) = delete;
        LightTextureCache& operator=(const LightTextureCache&) = delete;

        KITE_API uint32_t ResolveIESFile(const std::string& path);
        KITE_API uint32_t ResolveCookieFile(const std::string& path);

        // Explicit in-memory registration (deterministic tests and runtime tooling).
        KITE_API uint32_t RegisterIESFromText(const std::string& key, std::string_view iesText);
        KITE_API uint32_t RegisterCookieRGBA8(const std::string& key, uint32_t width, uint32_t height, const uint8_t* rgbaPixels);

        KITE_API void ResolveRenderWorldLights(RenderWorld& world);
        KITE_API void Shutdown();

    private:
        struct Entry {
            uint64_t DeviceEpoch = 0ull;
            uint64_t BindlessInitGen = 0ull;
            std::shared_ptr<RHI::RHITexture> Texture;
            RHI::BindlessResourceHandle BindlessHandle{};
            uint32_t BindlessIndex = 0u;
        };

        void ValidateEpoch();
        uint32_t RegisterTextureEntry(std::unordered_map<std::string, Entry>& map,
                                      const std::string& key,
                                      std::shared_ptr<RHI::RHITexture> texture);

        uint64_t m_DeviceEpoch = 0ull;
        uint64_t m_BindlessInitGen = 0ull;
        std::unordered_map<std::string, Entry> m_IESEntries;
        std::unordered_map<std::string, Entry> m_CookieEntries;
    };
} // namespace Kite
