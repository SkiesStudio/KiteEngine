#include <Kite/MaterialTextureCache.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/Log.hpp>

namespace Kite {
    namespace {
        bool FileStatMatches(const FileSystem::FileStatResult& a, const FileSystem::FileStatResult& b) noexcept {
            return a.Exists == b.Exists &&
                   a.IsRegularFile == b.IsRegularFile &&
                   a.Size == b.Size &&
                   a.LastWriteTicks == b.LastWriteTicks &&
                   a.WriteRevision == b.WriteRevision;
        }
    }

    void MaterialTextureCache::BeginFrame() noexcept {
        ++m_FrameCounter;
    }

    void MaterialTextureCache::Clear() {
        m_Entries.clear();
        m_WarnedSelfSampleTargets.clear();
    }

    void MaterialTextureCache::ResetStats() noexcept {
        m_FastPathHits = 0ull;
        m_DecodeMisses = 0ull;
    }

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

        const auto& device = RHI::RHIDevice::Get();
        const uint64_t currentEpoch = device.GetEpoch();
        const uint64_t currentSourceGen = FileSystem::GetSourceGeneration();
        const uint64_t currentContentRev = FileSystem::GetContentRevision();

        auto found = m_Entries.find(LookupKey{ path, color });
        if (found != m_Entries.end()) {
            Entry& entry = found->second;
            if (entry.Texture && entry.Texture->IsValid() &&
                entry.DeviceEpoch == currentEpoch &&
                entry.SourceGeneration == currentSourceGen &&
                entry.ContentRevision == currentContentRev) {
                bool fresh = (m_FrameCounter > 0ull && entry.LastCheckedFrame == m_FrameCounter);
                if (!fresh) {
                    const auto curResolvedStat = FileSystem::StatFile(entry.ResolvedPath);
                    fresh = FileStatMatches(curResolvedStat, entry.ResolvedStat);
                    if (fresh && !entry.SourcePath.empty() && entry.SourcePath != entry.ResolvedPath) {
                        const auto curSourceStat = FileSystem::StatFile(entry.SourcePath);
                        fresh = FileStatMatches(curSourceStat, entry.SourceStat);
                    }
                    if (fresh) {
                        entry.LastCheckedFrame = m_FrameCounter;
                    }
                }
                if (fresh) {
                    ++m_FastPathHits;
                    if (diagnostic && !entry.LastDiagnostic.empty()) {
                        *diagnostic = entry.LastDiagnostic;
                    }
                    return entry.Texture;
                }
            }
        }

        ++m_DecodeMisses;
        ImageDecodeOptions options; options.FlipVertically = true; options.SRGB = color; options.GenerateMips = true;
        options.UsageHint = color ? ImageUsageHint::Color_sRGB : ImageUsageHint::Auto;
        const std::filesystem::path resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(path));
        const FileSystem::FileStatResult resolvedStat = FileSystem::StatFile(resolvedPath);
        const auto source = LoadImageSource(path, options);
        auto texture = ImageTextureCache::GetNative(source);
        std::string localDiagnostic;
        if (source.UsedLastGood || !source.Error.empty() || !texture) {
            localDiagnostic = "SURFACE_TEXTURE_FALLBACK: " + path + ": " +
                (source.Error.empty() ? "native image publication unavailable; retaining last good or neutral texture" : source.Error);
            if (diagnostic) *diagnostic = localDiagnostic;
        }
        if (texture && texture->IsValid()) {
            if (found == m_Entries.end()) {
                found = m_Entries.emplace(StoredKey{ path, color }, Entry{}).first;
            }
            Entry& entry = found->second;
            entry.SourceGeneration = currentSourceGen;
            entry.ContentRevision = currentContentRev;
            entry.DeviceEpoch = currentEpoch;
            entry.LastCheckedFrame = m_FrameCounter;
            entry.ResolvedPath = resolvedPath;
            entry.SourcePath = source.SourcePath;
            entry.ResolvedStat = resolvedStat;
            entry.SourceStat = (!source.SourcePath.empty() && source.SourcePath != resolvedPath)
                ? FileSystem::StatFile(source.SourcePath)
                : resolvedStat;
            entry.Texture = texture;
            entry.LastDiagnostic = localDiagnostic;
            return texture;
        }
        return (found != m_Entries.end() && found->second.Texture && found->second.Texture->IsValid())
            ? found->second.Texture
            : nullptr;
    }
}
