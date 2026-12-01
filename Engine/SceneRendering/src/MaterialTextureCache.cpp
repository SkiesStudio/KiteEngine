#include <Kite/MaterialTextureCache.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>

namespace Kite {
    std::shared_ptr<RHI::RHITexture> MaterialTextureCache::Get(const std::string& path, bool color, std::string* diagnostic) {
        if (diagnostic) diagnostic->clear();
        if (path.empty()) return {};
        if (RuntimeRenderTargetRegistry::IsRuntimeTargetPath(path)) {
            const std::string targetId = RuntimeRenderTargetRegistry::NormalizeTargetId(path);
            if (!m_ActiveTargetId.empty() && targetId == m_ActiveTargetId) {
                if (m_WarnedSelfSampleTargets.insert(targetId).second) {
                    KITE_CORE_WARN("MaterialTextureCache: blocked self-sampling cycle for runtime render target 'rt://{0}'", targetId);
                }
                if (diagnostic) {
                    *diagnostic = "RUNTIME_TARGET_CYCLE_GUARD: rt://" + targetId + " cannot be sampled while rendering into itself";
                }
                return RHI::RHIMaterial::GetDefaultWhiteTexture();
            }
            if (auto rt = RuntimeRenderTargetRegistry::Get().FindNativeColor(targetId)) {
                return rt;
            }
            return RHI::RHIMaterial::GetDefaultWhiteTexture();
        }
        ImageDecodeOptions options; options.FlipVertically = true; options.SRGB = color; options.GenerateMips = true;
        options.UsageHint = color ? ImageUsageHint::Color_sRGB : ImageUsageHint::Auto;
        const auto source = LoadImageSource(path, options);
        auto texture = ImageTextureCache::GetNative(source);
        if (diagnostic && (source.UsedLastGood || !source.Error.empty() || !texture))
            *diagnostic = "SURFACE_TEXTURE_FALLBACK: " + path + ": " +
                (source.Error.empty() ? "native image publication unavailable; retaining last good or neutral texture" : source.Error);
        const auto key = std::to_string(FileSystem::GetSourceGeneration()) + ":" + path + (color ? "|sRGB" : "|linear");
        if (texture) m_Entries[key].Texture = texture;
        auto found = m_Entries.find(key);
        return texture ? texture : found != m_Entries.end() && found->second.Texture && found->second.Texture->IsValid() ? found->second.Texture : nullptr;
    }
}
