#include <Kite/MaterialTextureCache.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/Log.hpp>

#include <algorithm>
#include <vector>

namespace Kite {
    namespace {
        bool FileStatMatches(const FileSystem::FileStatResult& a, const FileSystem::FileStatResult& b) noexcept {
            return a.Exists == b.Exists &&
                   a.IsRegularFile == b.IsRegularFile &&
                   a.Size == b.Size &&
                   a.LastWriteTicks == b.LastWriteTicks &&
                   a.WriteRevision == b.WriteRevision;
        }

        uint64_t EstimateTextureBytes(const RHI::RHITexture* tex) noexcept {
            if (!tex || !tex->IsValid()) return 0ull;
            const auto& desc = tex->GetDesc();
            const uint32_t mips = (std::max)(1u, desc.MipLevels);
            const uint32_t layers = (std::max)(1u, desc.ArrayLayers);
            const uint32_t depth = (std::max)(1u, desc.Depth);
            uint64_t total = 0ull;
            uint32_t w = (std::max)(1u, desc.Width);
            uint32_t h = (std::max)(1u, desc.Height);
            for (uint32_t m = 0u; m < mips; ++m) {
                total += RHI::ComputeTextureSliceSizeBytes(desc.Format, w, h) * layers * depth;
                w = (std::max)(1u, w >> 1u);
                h = (std::max)(1u, h >> 1u);
            }
            return total;
        }
    }

    void MaterialTextureCache::BeginFrame() noexcept {
        ++m_FrameCounter;
        RetireCompleted({});
        if (m_UnusedTTLFrames > 0ull) {
            (void)EvictUnused(m_UnusedTTLFrames, {});
        }
        EnforceBudgetWithLRU({}, false, {});
    }

    void MaterialTextureCache::SetBudgetBytes(uint64_t budgetBytes) {
        m_BudgetBytes = budgetBytes;
        EnforceBudgetWithLRU({}, false, {});
    }

    uint64_t MaterialTextureCache::GetBudgetBytes() const noexcept {
        if (m_BudgetBytes > 0ull) {
            return m_BudgetBytes;
        }
        return RHI::RHIDevice::Get().IsNativeReady()
            ? ImageTextureCache::GetVRAMBudgetBytes()
            : (512ull << 20);
    }

    void MaterialTextureCache::SetUnusedTTLFrames(uint64_t ttlFrames) noexcept {
        m_UnusedTTLFrames = ttlFrames;
    }

    void MaterialTextureCache::RetireEntry(Entry& entry, RHI::RHICompletionToken retireToken) {
        const uint64_t lifetime = (m_FrameCounter >= entry.FirstUsedFrame)
            ? (m_FrameCounter - entry.FirstUsedFrame)
            : 0ull;
        m_MaxRequestLifetimeFrames = (std::max)(m_MaxRequestLifetimeFrames, lifetime);
        m_ResidentBytes = (m_ResidentBytes >= entry.ByteSize) ? (m_ResidentBytes - entry.ByteSize) : 0ull;
        ++m_EvictionCount;
        if (entry.Texture) {
            m_RetiredTextures.push_back(RetiredTexture{
                std::move(entry.Texture),
                retireToken,
                m_FrameCounter
            });
        }
    }

    void MaterialTextureCache::RetireCompleted(RHI::RHICompletionToken lastSubmittedToken) noexcept {
        auto& device = RHI::RHIDevice::Get();
        const bool nativeReady = device.IsNativeReady();
        const uint64_t epoch = nativeReady ? device.GetEpoch() : 0ull;
        for (auto& item : m_RetiredTextures) {
            if (!item.Token && lastSubmittedToken && item.RetiredAtFrame == m_FrameCounter) {
                item.Token = lastSubmittedToken;
            }
        }
        for (auto it = m_RetiredTextures.begin(); it != m_RetiredTextures.end(); ) {
            const bool epochMismatch = it->Texture && (it->Texture->GetHandle().Generation != 0u) && !nativeReady;
            const bool tokenReady = it->Token && (!nativeReady || it->Token.Epoch != epoch || device.IsCompleted(it->Token));
            const bool ageExpired = (!it->Token && m_FrameCounter >= it->RetiredAtFrame + 4ull);
            if (!nativeReady || epochMismatch || tokenReady || ageExpired || !it->Texture) {
                it = m_RetiredTextures.erase(it);
            } else {
                ++it;
            }
        }
    }

    uint64_t MaterialTextureCache::EvictUnused(uint64_t maxAgeFrames, RHI::RHICompletionToken retireToken) {
        if (maxAgeFrames == 0ull || m_Entries.empty()) {
            return 0ull;
        }
        uint64_t evicted = 0ull;
        for (auto it = m_Entries.begin(); it != m_Entries.end(); ) {
            if (it->second.LastUsedFrame != m_FrameCounter &&
                m_FrameCounter >= it->second.LastUsedFrame + maxAgeFrames) {
                RetireEntry(it->second, retireToken);
                it = m_Entries.erase(it);
                ++evicted;
            } else {
                ++it;
            }
        }
        return evicted;
    }

    void MaterialTextureCache::EnforceBudgetWithLRU(std::string_view protectedPath,
                                                   bool protectedColor,
                                                   RHI::RHICompletionToken retireToken) {
        const uint64_t budget = GetBudgetBytes();
        if (budget == 0ull || m_ResidentBytes <= budget) {
            return;
        }
        std::vector<decltype(m_Entries)::iterator> candidates;
        candidates.reserve(m_Entries.size());
        for (auto it = m_Entries.begin(); it != m_Entries.end(); ++it) {
            if (!protectedPath.empty() &&
                it->first.Color == protectedColor &&
                it->first.Path == protectedPath) {
                continue;
            }
            if (it->second.LastUsedFrame == m_FrameCounter) {
                continue;
            }
            candidates.push_back(it);
        }
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            if (a->second.LastUsedFrame != b->second.LastUsedFrame) {
                return a->second.LastUsedFrame < b->second.LastUsedFrame;
            }
            return a->second.ByteSize > b->second.ByteSize;
        });
        for (auto it : candidates) {
            if (m_ResidentBytes <= budget) {
                break;
            }
            RetireEntry(it->second, retireToken);
            m_Entries.erase(it);
        }
    }

    MaterialTextureCacheStats MaterialTextureCache::GetStats() const noexcept {
        MaterialTextureCacheStats stats{};
        stats.EntryCount = static_cast<uint64_t>(m_Entries.size());
        stats.ResidentBytes = m_ResidentBytes;
        stats.BudgetBytes = GetBudgetBytes();
        stats.FastPathHits = m_FastPathHits;
        stats.DecodeMisses = m_DecodeMisses;
        stats.EvictionCount = m_EvictionCount;
        stats.PendingRetirements = static_cast<uint64_t>(m_RetiredTextures.size());
        stats.MaxRequestLifetimeFrames = m_MaxRequestLifetimeFrames;
        return stats;
    }

    void MaterialTextureCache::Clear() {
        m_Entries.clear();
        m_RetiredTextures.clear();
        m_WarnedSelfSampleTargets.clear();
        m_ResidentBytes = 0ull;
    }

    void MaterialTextureCache::ResetStats() noexcept {
        m_FastPathHits = 0ull;
        m_DecodeMisses = 0ull;
        m_EvictionCount = 0ull;
        m_MaxRequestLifetimeFrames = 0ull;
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
                    entry.LastUsedFrame = m_FrameCounter;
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
            const bool isNew = (found == m_Entries.end());
            if (isNew) {
                found = m_Entries.emplace(StoredKey{ path, color }, Entry{}).first;
            }
            Entry& entry = found->second;
            if (!isNew && entry.Texture && entry.Texture.get() != texture.get()) {
                m_RetiredTextures.push_back(RetiredTexture{ entry.Texture, {}, m_FrameCounter });
            }
            m_ResidentBytes = (m_ResidentBytes >= entry.ByteSize) ? (m_ResidentBytes - entry.ByteSize) : 0ull;
            const uint64_t newBytes = EstimateTextureBytes(texture.get());
            entry.SourceGeneration = currentSourceGen;
            entry.ContentRevision = currentContentRev;
            entry.DeviceEpoch = currentEpoch;
            entry.LastCheckedFrame = m_FrameCounter;
            if (isNew) {
                entry.FirstUsedFrame = m_FrameCounter;
            }
            entry.LastUsedFrame = m_FrameCounter;
            entry.ByteSize = newBytes;
            m_ResidentBytes += newBytes;
            entry.ResolvedPath = resolvedPath;
            entry.SourcePath = source.SourcePath;
            entry.ResolvedStat = resolvedStat;
            entry.SourceStat = (!source.SourcePath.empty() && source.SourcePath != resolvedPath)
                ? FileSystem::StatFile(source.SourcePath)
                : resolvedStat;
            entry.Texture = texture;
            entry.LastDiagnostic = localDiagnostic;
            EnforceBudgetWithLRU(path, color, {});
            return texture;
        }
        return (found != m_Entries.end() && found->second.Texture && found->second.Texture->IsValid())
            ? found->second.Texture
            : nullptr;
    }
}
