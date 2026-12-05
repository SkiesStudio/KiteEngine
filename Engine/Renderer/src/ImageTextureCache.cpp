#include <Kite/ImageTextureCache.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Log.hpp>
#include <algorithm>
#include <cstring>
#include <list>
#include <unordered_map>
#include <unordered_set>

namespace Kite {
    namespace {
        constexpr size_t kMaxImageTextureEntries = 16384u;
        constexpr uint64_t kMinAutoBudgetBytes = 256ull << 20;
        constexpr uint64_t kDefaultAutoBudgetBytes = 512ull << 20;
        constexpr uint64_t kMaxAutoBudgetBytes = 2048ull << 20;

        struct Entry {
            uint64_t Epoch = 0, Revision = 0, ByteSize = 0;
            std::shared_ptr<RHI::RHITexture> Native;
            std::list<std::string>::iterator LruIt{};
            bool InLru = false;
        };
        struct Cache {
            std::list<std::string> LruOrder;
            std::unordered_map<std::string, Entry> Entries;
            std::unordered_set<uint64_t> NativeOwners;
            std::unordered_map<std::string, std::weak_ptr<RHI::RHITexture>> NativeLastGood;
            ImageTextureCache::SourceResolver Resolver;
            uint64_t ConfiguredBudgetBytes = 0;
            uint64_t ResidentBytes = 0;
            uint64_t CacheHits = 0;
            uint64_t UploadCount = 0;
            uint64_t EvictionCount = 0;
            uint32_t TelemetryDomainId = UINT32_MAX;
        };
        Cache& State() { static Cache cache; return cache; }
        uint64_t EffectiveBudgetBytes(const Cache& cache) {
            if (cache.ConfiguredBudgetBytes > 0ull) return cache.ConfiguredBudgetBytes;
            const auto vram = RHI::RHIMemoryManager::QueryVRAMInfo(RHI::RHIMemoryLocation::Device);
            if (vram.BudgetBytes > 0ull) {
                return std::clamp<uint64_t>(vram.BudgetBytes / 4ull, kMinAutoBudgetBytes, kMaxAutoBudgetBytes);
            }
            return kDefaultAutoBudgetBytes;
        }
        void UpdateTelemetryLocked(Cache& cache) {
            if (cache.TelemetryDomainId == UINT32_MAX ||
                MemoryTelemetryRegistry::Get().GetDomainStats(cache.TelemetryDomainId).Name != "ImageTextureCache") {
                cache.TelemetryDomainId = MemoryTelemetryRegistry::Get().RegisterCustomDomain(
                    "ImageTextureCache", MemoryDomainKind::LogicalBreakdown);
            }
            if (cache.TelemetryDomainId != UINT32_MAX) {
                MemoryTelemetryRegistry::Get().SetGauge(cache.TelemetryDomainId, cache.ResidentBytes);
            }
        }
        uint64_t ComputeImageByteSize(const DecodedImage& image) {
            const CookedPixelFormat fmt = image.EffectiveFormat();
            uint64_t total = 0ull;
            for (const auto& mip : image.Mips) {
                total += ComputeSliceSizeBytes(fmt, mip.Width, mip.Height);
            }
            return total;
        }
        void TouchLruLocked(Cache& cache, Entry& entry, const std::string& key) {
            if (entry.InLru) {
                cache.LruOrder.splice(cache.LruOrder.begin(), cache.LruOrder, entry.LruIt);
            } else {
                cache.LruOrder.push_front(key);
                entry.LruIt = cache.LruOrder.begin();
                entry.InLru = true;
            }
        }
        template<class T> std::shared_ptr<T> Last(const std::unordered_map<std::string, std::weak_ptr<T>>& aliases, const std::string& key) {
            auto found = aliases.find(key); return found == aliases.end() ? nullptr : found->second.lock();
        }
        template<class T> void Remember(std::unordered_map<std::string, std::weak_ptr<T>>& aliases, const std::string& key, const std::shared_ptr<T>& resource) {
            aliases[key] = resource;
            if (aliases.size() > kMaxImageTextureEntries) {
                for (auto it = aliases.begin(); it != aliases.end();) {
                    if (it->second.expired()) it = aliases.erase(it); else ++it;
                }
            }
            if (aliases.size() > kMaxImageTextureEntries) {
                for (auto it = aliases.begin(); it != aliases.end(); ++it) {
                    if (it->first != key) { aliases.erase(it); break; }
                }
            }
        }
        std::string Key(const ImageSourceData& source) {
            return source.SourceKey + "|" + source.ImportKey + "|" + ImageInterpretationKey(source.Image->Options) +
                "|" + std::to_string(static_cast<int>(source.Image->EffectiveFormat()));
        }
        bool Valid(const ImageSourceData& source) {
            if (!source.Image || source.SourceKey.empty() || source.Image->Mips.empty()) return false;
            const CookedPixelFormat fmt = source.Image->EffectiveFormat();
            uint32_t width = source.Image->Mips.front().Width, height = source.Image->Mips.front().Height;
            if (!width || !height) return false;
            for (const auto& mip : source.Image->Mips) {
                const uint64_t expectedSlice = ComputeSliceSizeBytes(fmt, width, height);
                if (mip.Width != width || mip.Height != height || expectedSlice == 0 ||
                    mip.Pixels.size() != expectedSlice || mip.Pixels.size() > UINT32_MAX) return false;
                width = (std::max)(1u, width / 2); height = (std::max)(1u, height / 2);
            }
            return true;
        }
        void RetireOwner(uint64_t epoch) {
            auto& cache = State();
            for (auto it = cache.Entries.begin(); it != cache.Entries.end();) {
                if (it->second.Epoch == epoch && it->second.Native) {
                    cache.ResidentBytes = (cache.ResidentBytes >= it->second.ByteSize)
                        ? (cache.ResidentBytes - it->second.ByteSize) : 0ull;
                    if (it->second.InLru) cache.LruOrder.erase(it->second.LruIt);
                    it = cache.Entries.erase(it);
                } else {
                    ++it;
                }
            }
            cache.NativeOwners.erase(epoch);
            const auto prefix = std::to_string(epoch) + ":";
            for (auto it = cache.NativeLastGood.begin(); it != cache.NativeLastGood.end();)
                if (it->first.starts_with(prefix)) it = cache.NativeLastGood.erase(it); else ++it;
            UpdateTelemetryLocked(cache);
        }
        void EvictIfOverBudgetLocked(Cache& cache, const std::string& current, uint64_t budgetBytes) {
            while ((cache.Entries.size() > kMaxImageTextureEntries || cache.ResidentBytes > budgetBytes) &&
                   !cache.LruOrder.empty()) {
                auto lruIt = std::prev(cache.LruOrder.end());
                if (*lruIt == current) {
                    if (cache.LruOrder.size() <= 1u) break;
                    --lruIt;
                }
                const auto entryIt = cache.Entries.find(*lruIt);
                cache.LruOrder.erase(lruIt);
                if (entryIt != cache.Entries.end()) {
                    cache.ResidentBytes = (cache.ResidentBytes >= entryIt->second.ByteSize)
                        ? (cache.ResidentBytes - entryIt->second.ByteSize) : 0ull;
                    cache.Entries.erase(entryIt);
                    ++cache.EvictionCount;
                }
            }
        }
    }
    void ImageTextureCache::SetSourceResolver(SourceResolver resolver) { State().Resolver = std::move(resolver); }
    ImageSourceData ImageTextureCache::Resolve(const std::filesystem::path& path, const ImageDecodeOptions& options) {
        return State().Resolver ? State().Resolver(path, options) : LoadRawImageSource(path, options);
    }
    std::shared_ptr<RHI::RHITexture> ImageTextureCache::GetNative(const ImageSourceData& source) {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) return {};
        const auto epoch = device.GetEpoch(); auto& cache = State();
        const auto request = std::to_string(epoch) + ":" + (source.RequestKey.empty() ? source.SourceKey : source.RequestKey);
        auto previous = Last(cache.NativeLastGood, request);
        if (!Valid(source)) return previous && previous->IsValid() ? previous : nullptr;
        if (cache.NativeOwners.insert(epoch).second)
            device.GetResources().BeforeDeviceClose([epoch] { RetireOwner(epoch); });
        const auto key = "N:" + std::to_string(epoch) + ":" + Key(source);
        auto [it, inserted] = cache.Entries.try_emplace(key);
        Entry& entry = it->second;
        TouchLruLocked(cache, entry, key);
        if (entry.Native && entry.Native->IsValid() && entry.Revision == source.Revision) {
            ++cache.CacheHits;
            Remember(cache.NativeLastGood, request, entry.Native);
            return entry.Native;
        }
        const auto& image = *source.Image;
        const CookedPixelFormat fmt = image.EffectiveFormat();
        auto texture = std::make_shared<RHI::RHITexture>();
        RHI::RHITextureDesc desc; desc.Width = image.Mips.front().Width; desc.Height = image.Mips.front().Height;
        desc.MipLevels = static_cast<uint32_t>(image.Mips.size()); desc.Usage = RHI::RHITextureUsage::ShaderResource;
        desc.Format = ToRHIFormat(fmt);
        desc.DebugName = source.SourceKey;
        bool success = texture->Init(desc);
        if (success) {
            std::vector<nri::TextureSubresourceUploadDesc> levels;
            levels.reserve(image.Mips.size());
            for (const auto& mip : image.Mips) {
                const uint32_t rowPitch = ComputeRowPitchBytes(fmt, mip.Width);
                const uint32_t slicePitch = static_cast<uint32_t>(ComputeSliceSizeBytes(fmt, mip.Width, mip.Height));
                levels.push_back({mip.Pixels.data(), 1, rowPitch, slicePitch});
            }
            nri::TextureUploadDesc upload{}; upload.texture = texture->GetNative(); upload.subresources = levels.data(); upload.planes = nri::PlaneBits::COLOR;
            upload.after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL};
            success = device.UploadData(&upload, 1, nullptr, 0) == nri::Result::SUCCESS;
        }
        if (success) {
            const uint64_t newBytes = ComputeImageByteSize(image);
            cache.ResidentBytes = (cache.ResidentBytes >= entry.ByteSize)
                ? (cache.ResidentBytes - entry.ByteSize) : 0ull;
            entry.Native = std::move(texture);
            entry.Revision = source.Revision;
            entry.Epoch = epoch;
            entry.ByteSize = newBytes;
            cache.ResidentBytes += newBytes;
            ++cache.UploadCount;
        } else if (!entry.Native || !entry.Native->IsValid()) {
            cache.ResidentBytes = (cache.ResidentBytes >= entry.ByteSize)
                ? (cache.ResidentBytes - entry.ByteSize) : 0ull;
            if (entry.InLru) cache.LruOrder.erase(entry.LruIt);
            cache.Entries.erase(it);
            UpdateTelemetryLocked(cache);
            return previous && previous->IsValid() ? previous : nullptr;
        }
        auto result = entry.Native && entry.Native->IsValid() ? entry.Native : previous && previous->IsValid() ? previous : nullptr;
        if (result) Remember(cache.NativeLastGood, request, result);
        EvictIfOverBudgetLocked(cache, key, EffectiveBudgetBytes(cache));
        UpdateTelemetryLocked(cache);
        return result;
    }
    RHI::RHITextureFormat ImageTextureCache::ToRHIFormat(CookedPixelFormat fmt) {
        switch (fmt) {
            case CookedPixelFormat::RGBA8_UNORM:  return RHI::RHITextureFormat::RGBA8_UNORM;
            case CookedPixelFormat::RGBA8_SRGB:   return RHI::RHITextureFormat::RGBA8_SRGB;
            case CookedPixelFormat::RGBA16_FLOAT: return RHI::RHITextureFormat::RGBA16_FLOAT;
            case CookedPixelFormat::RGBA32_FLOAT: return RHI::RHITextureFormat::RGBA32_FLOAT;
            case CookedPixelFormat::BC1_UNORM:    return RHI::RHITextureFormat::BC1_UNORM;
            case CookedPixelFormat::BC1_SRGB:     return RHI::RHITextureFormat::BC1_SRGB;
            case CookedPixelFormat::BC3_UNORM:    return RHI::RHITextureFormat::BC3_UNORM;
            case CookedPixelFormat::BC3_SRGB:     return RHI::RHITextureFormat::BC3_SRGB;
            case CookedPixelFormat::BC4_UNORM:    return RHI::RHITextureFormat::BC4_UNORM;
            case CookedPixelFormat::BC5_UNORM:    return RHI::RHITextureFormat::BC5_UNORM;
            case CookedPixelFormat::BC6H_UFLOAT:  return RHI::RHITextureFormat::BC6H_UFLOAT;
            case CookedPixelFormat::BC7_UNORM:    return RHI::RHITextureFormat::BC7_UNORM;
            case CookedPixelFormat::BC7_SRGB:     return RHI::RHITextureFormat::BC7_SRGB;
            default:                              return RHI::RHITextureFormat::RGBA8_UNORM;
        }
    }
    void ImageTextureCache::SetVRAMBudgetBytes(uint64_t budgetBytes) {
        auto& cache = State();
        cache.ConfiguredBudgetBytes = budgetBytes;
        EvictIfOverBudgetLocked(cache, std::string{}, EffectiveBudgetBytes(cache));
        UpdateTelemetryLocked(cache);
    }
    uint64_t ImageTextureCache::GetVRAMBudgetBytes() {
        return EffectiveBudgetBytes(State());
    }
    ImageTextureCacheStats ImageTextureCache::GetStats() {
        const auto& cache = State();
        ImageTextureCacheStats stats{};
        stats.EntryCount = static_cast<uint64_t>(cache.Entries.size());
        stats.ResidentBytes = cache.ResidentBytes;
        stats.BudgetBytes = EffectiveBudgetBytes(cache);
        stats.CacheHits = cache.CacheHits;
        stats.UploadCount = cache.UploadCount;
        stats.EvictionCount = cache.EvictionCount;
        return stats;
    }
    void ImageTextureCache::ResetStats() {
        auto& cache = State();
        cache.CacheHits = 0ull;
        cache.UploadCount = 0ull;
        cache.EvictionCount = 0ull;
    }
    void ImageTextureCache::Clear() {
        auto& cache = State();
        cache.Entries.clear();
        cache.LruOrder.clear();
        cache.NativeLastGood.clear();
        cache.ResidentBytes = 0ull;
        UpdateTelemetryLocked(cache);
    }
}
