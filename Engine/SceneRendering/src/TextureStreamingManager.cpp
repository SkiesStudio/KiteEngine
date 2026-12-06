#include <Kite/TextureStreamingManager.hpp>

#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIDevice.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace Kite {

    TextureStreamingManager::~TextureStreamingManager() {
        Shutdown();
    }

    std::string TextureStreamingManager::NormalizeKey(const std::filesystem::path& p) {
        std::string s = PathToUtf8(p.lexically_normal());
        std::replace(s.begin(), s.end(), '\\', '/');
        while (s.size() >= 2 && s[0] == '.' && s[1] == '/') {
            s.erase(0, 2);
        }
        return s;
    }

    bool TextureStreamingManager::ToRHITextureFormat(CookedPixelFormat cookedFmt, RHI::RHITextureFormat& outFmt) {
        switch (cookedFmt) {
            case CookedPixelFormat::RGBA8_UNORM:  outFmt = RHI::RHITextureFormat::RGBA8_UNORM; return true;
            case CookedPixelFormat::RGBA8_SRGB:   outFmt = RHI::RHITextureFormat::RGBA8_SRGB; return true;
            case CookedPixelFormat::RGBA16_FLOAT: outFmt = RHI::RHITextureFormat::RGBA16_FLOAT; return true;
            case CookedPixelFormat::RGBA32_FLOAT: outFmt = RHI::RHITextureFormat::RGBA32_FLOAT; return true;
            case CookedPixelFormat::BC1_UNORM:    outFmt = RHI::RHITextureFormat::BC1_UNORM; return true;
            case CookedPixelFormat::BC1_SRGB:     outFmt = RHI::RHITextureFormat::BC1_SRGB; return true;
            case CookedPixelFormat::BC3_UNORM:    outFmt = RHI::RHITextureFormat::BC3_UNORM; return true;
            case CookedPixelFormat::BC3_SRGB:     outFmt = RHI::RHITextureFormat::BC3_SRGB; return true;
            case CookedPixelFormat::BC4_UNORM:    outFmt = RHI::RHITextureFormat::BC4_UNORM; return true;
            case CookedPixelFormat::BC5_UNORM:    outFmt = RHI::RHITextureFormat::BC5_UNORM; return true;
            case CookedPixelFormat::BC7_UNORM:    outFmt = RHI::RHITextureFormat::BC7_UNORM; return true;
            case CookedPixelFormat::BC7_SRGB:     outFmt = RHI::RHITextureFormat::BC7_SRGB; return true;
            default:                              return false;
        }
    }

    bool TextureStreamingManager::Init(uint64_t poolBudgetBytes) {
        Shutdown();
        m_PoolBudgetBytes = (std::max)(poolBudgetBytes, 64ull * 1024ull);
        m_CurrentPoolBytes = 0ull;
        m_Stats = {};
        m_Stats.BudgetBytes = m_PoolBudgetBytes;
        m_TelemetryDomainId = MemoryTelemetryRegistry::Get().RegisterCustomDomain(
            "TextureStreamingPool", MemoryDomainKind::PhysicalBacking);
        m_Stats.TelemetryDomainId = m_TelemetryDomainId;
        m_Initialized = true;
        UpdateTelemetryGauge();
        return true;
    }

    void TextureStreamingManager::Shutdown() {
        for (auto& job : m_PendingReads) {
            if (job.Handle.IsValid()) {
                job.Handle.Wait();
            }
        }
        m_PendingReads.clear();

        auto& device = RHI::RHIDevice::Get();
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (device.IsNativeReady()) {
            device.WaitIdle();
            if (bindless.IsInitialized()) {
                for (auto& [key, entry] : m_Entries) {
                    (void)key;
                    if (entry.BindlessHandle.IsValid()) {
                        (void)bindless.UnregisterTextureDeferred(entry.BindlessHandle);
                    }
                }
            }
        }
        m_Entries.clear();
        m_CurrentPoolBytes = 0ull;
        if (m_TelemetryDomainId != 0u || m_Initialized) {
            MemoryTelemetryRegistry::Get().SetGauge(m_TelemetryDomainId, 0ull);
        }
        m_Stats = {};
        m_Initialized = false;
    }

    void TextureStreamingManager::SetPoolBudgetBytes(uint64_t budgetBytes) {
        m_PoolBudgetBytes = (std::max)(budgetBytes, 1024ull);
        m_Stats.BudgetBytes = m_PoolBudgetBytes;
        EnforceBudgetWithLRU(nullptr, 0ull);
        UpdateTelemetryGauge();
    }

    void TextureStreamingManager::UpdateTelemetryGauge() const {
        if (m_Initialized) {
            MemoryTelemetryRegistry::Get().SetGauge(m_TelemetryDomainId, m_CurrentPoolBytes);
        }
    }

    uint32_t TextureStreamingManager::ComputeDesiredMipFromCamera(const glm::vec3& cameraPos,
                                                                  float fovYRad,
                                                                  uint32_t viewportHeight,
                                                                  const glm::vec3& objectCenter,
                                                                  float boundingRadius,
                                                                  uint32_t textureWidth,
                                                                  uint32_t textureHeight,
                                                                  uint32_t mipCount) {
        if (mipCount <= 1u) {
            return 0u;
        }
        const float dist = (std::max)(glm::length(objectCenter - cameraPos), 0.05f);
        const float halfTan = std::tan((std::max)(fovYRad, 0.05f) * 0.5f);
        const float projectedPx = (boundingRadius / (dist * (std::max)(halfTan, 1e-4f))) *
                                  static_cast<float>((std::max)(viewportHeight, 1u));
        const float texMaxDim = static_cast<float>((std::max)(textureWidth, textureHeight));
        if (projectedPx <= 1.0f || texMaxDim <= 1.0f) {
            return mipCount - 1u;
        }
        const float ratio = texMaxDim / projectedPx;
        if (ratio <= 1.0f) {
            return 0u;
        }
        const int mip = static_cast<int>(std::floor(std::log2(ratio)));
        return static_cast<uint32_t>(std::clamp(mip, 0, static_cast<int>(mipCount - 1u)));
    }

    bool TextureStreamingManager::RegisterCookedTexture(const std::filesystem::path& cookedPath,
                                                        RHI::BindlessResourceHandle& outBindlessHandle,
                                                        std::string* outError) {
        outBindlessHandle = {};
        if (!m_Initialized && !Init(m_PoolBudgetBytes)) {
            if (outError) *outError = "TextureStreamingManager initialization failed";
            return false;
        }

        const std::string key = NormalizeKey(cookedPath);
        if (auto it = m_Entries.find(key); it != m_Entries.end()) {
            outBindlessHandle = it->second.BindlessHandle;
            return outBindlessHandle.IsValid();
        }

        CookedTextureStreamHeader hdr{};
        if (!CookedTextureCodec::ReadStreamHeaderFromFile(cookedPath, hdr, outError)) {
            return false;
        }
        RHI::RHITextureFormat rhiFmt{};
        if (!ToRHITextureFormat(static_cast<CookedPixelFormat>(hdr.Meta.Format), rhiFmt)) {
            if (outError) *outError = "Unsupported cooked pixel format for TextureStreamingManager";
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (!device.CanCreateResources() || !bindless.IsInitialized()) {
            if (outError) *outError = "RHIDevice or RHIBindlessRegistry not ready";
            return false;
        }

        RHI::RHITextureDesc texDesc{};
        texDesc.Width = hdr.Meta.Width;
        texDesc.Height = hdr.Meta.Height;
        texDesc.MipLevels = hdr.Meta.MipCount;
        texDesc.Format = rhiFmt;
        texDesc.Usage = RHI::RHITextureUsage::ShaderResource;
        texDesc.DebugName = "StreamedTex_" + key;
        auto tex = std::make_shared<RHI::RHITexture>();
        if (!tex->Init(texDesc)) {
            if (outError) *outError = "Failed to allocate full-mip RHITexture for streaming";
            return false;
        }

        std::vector<bool> mipResident(hdr.Meta.MipCount, false);
        std::vector<bool> mipInFlight(hdr.Meta.MipCount, false);
        uint64_t tailBytes = 0ull;
        std::vector<RHI::RHICompletionToken> tailTokens;
        for (uint32_t m = hdr.ResidentTailMip; m < hdr.Meta.MipCount; ++m) {
            std::vector<uint8_t> sliceBytes;
            if (!CookedTextureCodec::ReadMipSliceFromFile(cookedPath, hdr, m, sliceBytes, outError)) {
                return false;
            }
            RHI::RHICompletionToken tok{};
            if (!tex->UploadMipSubresourceAsync(m, sliceBytes.data(), sliceBytes.size(),
                                                hdr.Mips[m].RowPitchBytes, tok, 0u)) {
                if (outError) *outError = "Failed uploading resident mip tail slice";
                return false;
            }
            tailTokens.push_back(tok);
            mipResident[m] = true;
            tailBytes += hdr.Mips[m].SizeBytes;
        }
        for (const auto& tok : tailTokens) {
            if (tok) {
                (void)device.WaitForCompletion(tok, 2000u);
            }
        }

        nri::Descriptor* tailSRV = tex->GetOrCreateMipClampedSRV(hdr.ResidentTailMip);
        if (!tailSRV) {
            if (outError) *outError = "Failed creating resident tail mip-clamped SRV";
            return false;
        }
        const RHI::BindlessResourceHandle handle = bindless.RegisterTextureHandle(tailSRV);
        if (!handle.IsValid()) {
            if (outError) *outError = "Failed registering streamed texture in RHIBindlessRegistry";
            return false;
        }

        TrackedTextureEntry entry{};
        entry.Key = key;
        entry.SourcePath = cookedPath;
        entry.Header = std::move(hdr);
        entry.Texture = std::move(tex);
        entry.BindlessHandle = handle;
        entry.MipResident = std::move(mipResident);
        entry.MipInFlight = std::move(mipInFlight);
        entry.CurrentMinResidentMip = entry.Header.ResidentTailMip;
        entry.TargetMinResidentMip = entry.Header.ResidentTailMip;
        entry.ResidentBytes = tailBytes;
        entry.LastUsedFrame = 0ull;

        m_CurrentPoolBytes += tailBytes;
        outBindlessHandle = handle;
        m_Entries.emplace(key, std::move(entry));
        UpdateTelemetryGauge();
        return true;
    }

    bool TextureStreamingManager::UnregisterCookedTexture(const std::filesystem::path& cookedPath) {
        const std::string key = NormalizeKey(cookedPath);
        auto it = m_Entries.find(key);
        if (it == m_Entries.end()) {
            return false;
        }
        for (auto jit = m_PendingReads.begin(); jit != m_PendingReads.end();) {
            if (jit->CanonicalKey == key) {
                if (jit->Handle.IsValid()) {
                    jit->Handle.Wait();
                }
                jit = m_PendingReads.erase(jit);
            } else {
                ++jit;
            }
        }
        if (it->second.BindlessHandle.IsValid() && RHI::RHIBindlessRegistry::Get().IsInitialized()) {
            (void)RHI::RHIBindlessRegistry::Get().UnregisterTextureDeferred(it->second.BindlessHandle);
        }
        if (m_CurrentPoolBytes >= it->second.ResidentBytes) {
            m_CurrentPoolBytes -= it->second.ResidentBytes;
        } else {
            m_CurrentPoolBytes = 0ull;
        }
        m_Entries.erase(it);
        UpdateTelemetryGauge();
        return true;
    }

    bool TextureStreamingManager::RequestDesiredMip(const std::filesystem::path& cookedPath,
                                                      uint32_t desiredMinMip,
                                                      uint64_t frameIndex) {
        const std::string key = NormalizeKey(cookedPath);
        auto it = m_Entries.find(key);
        if (it == m_Entries.end()) {
            return false;
        }
        auto& e = it->second;
        e.TargetMinResidentMip = (std::min)(desiredMinMip, e.Header.ResidentTailMip);
        e.LastUsedFrame = frameIndex;
        return true;
    }

    void TextureStreamingManager::EnforceBudgetWithLRU(const std::string* protectedKey, uint64_t reserveBytes) {
        if (m_CurrentPoolBytes + reserveBytes <= m_PoolBudgetBytes) {
            return;
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        std::vector<TrackedTextureEntry*> candidates;
        candidates.reserve(m_Entries.size());
        for (auto& [key, entry] : m_Entries) {
            if (protectedKey && key == *protectedKey) {
                continue;
            }
            if (entry.CurrentMinResidentMip < entry.Header.ResidentTailMip) {
                candidates.push_back(&entry);
            }
        }
        std::sort(candidates.begin(), candidates.end(), [](const TrackedTextureEntry* a, const TrackedTextureEntry* b) {
            return a->LastUsedFrame < b->LastUsedFrame;
        });

        for (TrackedTextureEntry* entry : candidates) {
            while (m_CurrentPoolBytes + reserveBytes > m_PoolBudgetBytes &&
                   entry->CurrentMinResidentMip < entry->Header.ResidentTailMip) {
                const uint32_t evictMip = entry->CurrentMinResidentMip;
                const uint64_t sliceBytes = entry->Header.Mips[evictMip].SizeBytes;
                entry->MipResident[evictMip] = false;
                ++entry->CurrentMinResidentMip;
                entry->TargetMinResidentMip = (std::max)(entry->TargetMinResidentMip, entry->CurrentMinResidentMip);
                entry->ResidentBytes = (entry->ResidentBytes >= sliceBytes) ? (entry->ResidentBytes - sliceBytes) : 0ull;
                m_CurrentPoolBytes = (m_CurrentPoolBytes >= sliceBytes) ? (m_CurrentPoolBytes - sliceBytes) : 0ull;
                if (bindless.IsInitialized()) {
                    if (nri::Descriptor* coarseSRV = entry->Texture->GetOrCreateMipClampedSRV(entry->CurrentMinResidentMip)) {
                        if (bindless.UpdateTextureSRV(entry->BindlessHandle, coarseSRV)) {
                            ++m_Stats.MipSwaps;
                        }
                    }
                }
                ++m_Stats.Evictions;
            }
            if (m_CurrentPoolBytes + reserveBytes <= m_PoolBudgetBytes) {
                break;
            }
        }
    }

    void TextureStreamingManager::Tick(uint64_t frameIndex) {
        if (!m_Initialized) {
            return;
        }
        auto& device = RHI::RHIDevice::Get();
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (device.IsNativeReady()) {
            device.PollCompletedSubmissions();
        }

        // 1. Poll completed enkiTS byte-range reads and kick off async GPU uploads
        uint32_t uploadsThisFrame = 0u;
        for (auto it = m_PendingReads.begin(); it != m_PendingReads.end();) {
            if (!it->InlineCompleted && !it->Handle.IsComplete()) {
                ++it;
                continue;
            }
            if (uploadsThisFrame >= m_MaxUploadsPerFrame) {
                ++it;
                continue;
            }
            auto eit = m_Entries.find(it->CanonicalKey);
            if (eit == m_Entries.end()) {
                it = m_PendingReads.erase(it);
                continue;
            }
            auto& entry = eit->second;
            ++m_Stats.CompletedReads;
            const bool readOk = it->Success && *it->Success && it->Bytes && !it->Bytes->empty();
            if (readOk && !entry.MipResident[it->MipLevel] && it->MipLevel < entry.Header.Mips.size()) {
                RHI::RHICompletionToken uploadTok{};
                if (entry.Texture->UploadMipSubresourceAsync(
                        it->MipLevel,
                        it->Bytes->data(),
                        it->Bytes->size(),
                        entry.Header.Mips[it->MipLevel].RowPitchBytes,
                        uploadTok,
                        0u)) {
                    entry.PendingUploads.push_back({ it->MipLevel, uploadTok });
                    ++uploadsThisFrame;
                } else {
                    entry.MipInFlight[it->MipLevel] = false;
                }
            } else {
                entry.MipInFlight[it->MipLevel] = false;
            }
            it = m_PendingReads.erase(it);
        }

        // 2. Poll GPU completion tokens before swapping bindless SRVs
        for (auto& [key, entry] : m_Entries) {
            (void)key;
            for (auto uIt = entry.PendingUploads.begin(); uIt != entry.PendingUploads.end();) {
                if (!device.IsNativeReady() || (uIt->Token && !device.IsCompleted(uIt->Token))) {
                    ++uIt;
                    continue;
                }
                const uint32_t m = uIt->MipLevel;
                entry.MipInFlight[m] = false;
                if (!entry.MipResident[m] && m < entry.Header.Mips.size()) {
                    entry.MipResident[m] = true;
                    const uint64_t sz = entry.Header.Mips[m].SizeBytes;
                    entry.ResidentBytes += sz;
                    m_CurrentPoolBytes += sz;
                    ++m_Stats.CompletedUploads;
                }
                uIt = entry.PendingUploads.erase(uIt);
            }

            uint32_t newMinMip = entry.Header.ResidentTailMip;
            while (newMinMip > 0u && entry.MipResident[newMinMip - 1u]) {
                --newMinMip;
            }
            if (newMinMip < entry.CurrentMinResidentMip && bindless.IsInitialized()) {
                if (nri::Descriptor* finerSRV = entry.Texture->GetOrCreateMipClampedSRV(newMinMip)) {
                    if (bindless.UpdateTextureSRV(entry.BindlessHandle, finerSRV)) {
                        entry.CurrentMinResidentMip = newMinMip;
                        ++m_Stats.MipSwaps;
                    }
                }
            }
        }

        // 3. Enforce physical streaming budget via LRU eviction (never below ResidentTailMip)
        EnforceBudgetWithLRU(nullptr, 0ull);

        // 4. Dispatch new enkiTS byte-range reads (coarse-to-fine, newest/nearest requests first)
        std::vector<TrackedTextureEntry*> wantStream;
        for (auto& [key, entry] : m_Entries) {
            (void)key;
            if (entry.TargetMinResidentMip < entry.CurrentMinResidentMip) {
                wantStream.push_back(&entry);
            }
        }
        std::sort(wantStream.begin(), wantStream.end(), [](const TrackedTextureEntry* a, const TrackedTextureEntry* b) {
            return a->LastUsedFrame > b->LastUsedFrame;
        });

        for (TrackedTextureEntry* entry : wantStream) {
            uint32_t nextMip = entry->CurrentMinResidentMip;
            while (nextMip > entry->TargetMinResidentMip &&
                   (entry->MipResident[nextMip - 1u] || entry->MipInFlight[nextMip - 1u])) {
                --nextMip;
            }
            if (nextMip <= entry->TargetMinResidentMip) {
                continue;
            }
            const uint32_t fetchMip = nextMip - 1u;
            const uint64_t fetchBytes = entry->Header.Mips[fetchMip].SizeBytes;
            EnforceBudgetWithLRU(&entry->Key, fetchBytes);
            if (m_CurrentPoolBytes + fetchBytes > m_PoolBudgetBytes) {
                continue;
            }

            entry->MipInFlight[fetchMip] = true;
            PendingReadJob job{};
            job.CanonicalKey = entry->Key;
            job.Path = entry->SourcePath;
            job.Header = entry->Header;
            job.MipLevel = fetchMip;
            job.Bytes = std::make_shared<std::vector<uint8_t>>();
            job.Success = std::make_shared<bool>(false);

            auto pathCopy = job.Path;
            auto hdrCopy = job.Header;
            auto bytesPtr = job.Bytes;
            auto okPtr = job.Success;
            if (JobSystem::IsInitialized()) {
                job.Handle = JobSystem::Dispatch([pathCopy, hdrCopy, fetchMip, bytesPtr, okPtr]() {
                    std::string err;
                    *okPtr = CookedTextureCodec::ReadMipSliceFromFile(pathCopy, hdrCopy, fetchMip, *bytesPtr, &err);
                });
            } else {
                std::string err;
                *okPtr = CookedTextureCodec::ReadMipSliceFromFile(pathCopy, hdrCopy, fetchMip, *bytesPtr, &err);
                job.InlineCompleted = true;
            }
            m_PendingReads.push_back(std::move(job));
        }

        (void)frameIndex;
        UpdateTelemetryGauge();
    }

    void TextureStreamingManager::WaitForPendingWork(uint64_t frameIndex) {
        if (!m_Initialized) {
            return;
        }
        auto& device = RHI::RHIDevice::Get();
        for (int pass = 0; pass < 16; ++pass) {
            for (auto& job : m_PendingReads) {
                if (job.Handle.IsValid()) {
                    job.Handle.Wait();
                }
            }
            Tick(frameIndex);
            bool anyGpuPending = !m_PendingReads.empty();
            for (const auto& [key, entry] : m_Entries) {
                (void)key;
                if (!entry.PendingUploads.empty()) {
                    for (const auto& u : entry.PendingUploads) {
                        if (u.Token && device.IsNativeReady()) {
                            (void)device.WaitForCompletion(u.Token, 2000u);
                        }
                    }
                    anyGpuPending = true;
                }
            }
            Tick(frameIndex);
            bool anyRemaining = !m_PendingReads.empty();
            for (const auto& [key, entry] : m_Entries) {
                (void)key;
                if (!entry.PendingUploads.empty()) {
                    anyRemaining = true;
                    break;
                }
            }
            if (!anyRemaining && !anyGpuPending) {
                break;
            }
        }
        UpdateTelemetryGauge();
    }

    bool TextureStreamingManager::TryGetCurrentMinMip(const std::filesystem::path& cookedPath, uint32_t& outMinMip) const {
        const auto it = m_Entries.find(NormalizeKey(cookedPath));
        if (it == m_Entries.end()) {
            return false;
        }
        outMinMip = it->second.CurrentMinResidentMip;
        return true;
    }

    bool TextureStreamingManager::TryGetResidentTailMip(const std::filesystem::path& cookedPath, uint32_t& outTailMip) const {
        const auto it = m_Entries.find(NormalizeKey(cookedPath));
        if (it == m_Entries.end()) {
            return false;
        }
        outTailMip = it->second.Header.ResidentTailMip;
        return true;
    }

    TextureStreamingStats TextureStreamingManager::GetStats() const {
        TextureStreamingStats out = m_Stats;
        out.ResidentBytes = m_CurrentPoolBytes;
        out.BudgetBytes = m_PoolBudgetBytes;
        out.TrackedTextures = static_cast<uint32_t>(m_Entries.size());
        out.PendingReads = static_cast<uint32_t>(m_PendingReads.size());
        uint32_t pendingUploads = 0u;
        for (const auto& [key, entry] : m_Entries) {
            (void)key;
            pendingUploads += static_cast<uint32_t>(entry.PendingUploads.size());
        }
        out.PendingUploads = pendingUploads;
        out.TelemetryDomainId = m_TelemetryDomainId;
        return out;
    }

} // namespace Kite
