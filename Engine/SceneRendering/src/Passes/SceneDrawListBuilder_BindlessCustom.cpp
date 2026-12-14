#include "SceneDrawListBuilderInternal.hpp"

#include <cstring>

namespace Kite::Passes {
    using namespace RHI;

    namespace {
        uint64_t HashBytesFNV1a(const uint8_t* data, size_t size, uint64_t seed = 14695981039346656037ull) {
            uint64_t h = seed;
            for (size_t i = 0u; i < size; ++i) {
                h ^= data[i];
                h *= 1099511628211ull;
            }
            return h;
        }

        uint64_t MakeBindlessParamCacheKey(uint64_t generationID,
                                           entt::entity entity,
                                           uint32_t submeshIndex,
                                           UUID stableUUID) {
            uint64_t key = 14695981039346656037ull;
            RHI::HashCombine64(key, generationID);
            RHI::HashCombine64(key, static_cast<uint64_t>(static_cast<uint32_t>(entity)));
            RHI::HashCombine64(key, static_cast<uint64_t>(submeshIndex));
            RHI::HashCombine64(key, static_cast<uint64_t>(stableUUID));
            return key;
        }
    } // namespace

    void SceneDrawListBuilder::CleanupBindlessCustomParamCache(bool releaseFromRegistry) {
        if (releaseFromRegistry) {
            auto& bindlessReg = RHIBindlessRegistry::Get();
            const uint64_t devEpoch = RHIDevice::Get().CanCreateResources() ? RHIDevice::Get().GetEpoch() : 0ull;
            if (bindlessReg.IsInitialized() &&
                m_BindlessParamCacheEpoch == devEpoch &&
                m_BindlessParamCacheInitGen == bindlessReg.GetInitGeneration()) {
                for (auto& [key, entry] : m_BindlessParamBlockCache) {
                    (void)key;
                    if (entry.ParamHandle.IsValid()) {
                        (void)bindlessReg.FreeMaterialGraphParamBlock(entry.ParamHandle);
                    }
                }
            }
        }
        m_BindlessParamBlockCache.clear();
        m_BindlessParamCacheEpoch = 0ull;
        m_BindlessParamCacheInitGen = 0ull;
    }

    bool SceneDrawListBuilder::PrepareBindlessCustomParamBlock(const CustomReadyGeneration& generation,
                                                               const uint32_t* texIndices8,
                                                               const uint32_t* smpIndices8,
                                                               const PackedMaterialResultData& packedConstants,
                                                               bool hasTextureRequests,
                                                               entt::entity entity,
                                                               uint32_t submeshIndex,
                                                               UUID stableUUID,
                                                               uint32_t& outParamByteOffset,
                                                               bool& outNeedsHeapFlush) {
        outParamByteOffset = 0u;
        auto& bindlessReg = RHIBindlessRegistry::Get();
        if (!bindlessReg.IsInitialized()) {
            return false;
        }

        const uint64_t devEpoch = RHIDevice::Get().GetEpoch();
        const uint64_t initGen = bindlessReg.GetInitGeneration();
        if (m_BindlessParamCacheEpoch != devEpoch || m_BindlessParamCacheInitGen != initGen) {
            m_BindlessParamBlockCache.clear();
            m_BindlessParamCacheEpoch = devEpoch;
            m_BindlessParamCacheInitGen = initGen;
        }

        const bool usesHeap = hasTextureRequests || !generation.BindlessParamLayout.empty();
        if (!usesHeap) {
            return true;
        }

        const uint32_t payloadBytes = std::max<uint32_t>(64u, generation.BindlessParamPayloadBytes);
        std::array<uint8_t, 512> inlinePayload{};
        std::vector<uint8_t> overflowPayload;
        uint8_t* dst = nullptr;
        if (payloadBytes <= inlinePayload.size()) {
            inlinePayload.fill(0u);
            dst = inlinePayload.data();
        } else {
            overflowPayload.assign(payloadBytes, 0u);
            dst = overflowPayload.data();
        }

        if (texIndices8) {
            std::memcpy(dst + 0u, texIndices8, 32u);
        }
        if (smpIndices8) {
            std::memcpy(dst + 32u, smpIndices8, 32u);
        }
        if (payloadBytes > 64u) {
            for (const auto& cb : packedConstants.Buffers) {
                if (cb.Address == ShaderAddress{ 0u, 2u } && !cb.Bytes.empty()) {
                    const size_t copyBytes = std::min<size_t>(cb.Bytes.size(), payloadBytes - 64u);
                    std::memcpy(dst + 64u, cb.Bytes.data(), copyBytes);
                    break;
                }
            }
        }

        const uint64_t payloadHash = HashBytesFNV1a(dst, payloadBytes);
        const uint64_t key = MakeBindlessParamCacheKey(generation.GenerationID, entity, submeshIndex, stableUUID);
        auto it = m_BindlessParamBlockCache.find(key);
        if (it != m_BindlessParamBlockCache.end()) {
            auto& entry = it->second;
            entry.LastUsedFrame = m_BindlessParamFrameSeq;
            if (entry.ParamHandle.IsValid() && entry.PayloadBytes == payloadBytes) {
                if (entry.PayloadHash == payloadHash) {
                    outParamByteOffset = entry.ParamHandle.Index;
                    return true;
                }
                if (bindlessReg.UpdateMaterialGraphParamBlock(entry.ParamHandle, dst, payloadBytes)) {
                    entry.PayloadHash = payloadHash;
                    outParamByteOffset = entry.ParamHandle.Index;
                    outNeedsHeapFlush = true;
                    return true;
                }
            }
            if (entry.ParamHandle.IsValid()) {
                (void)bindlessReg.FreeMaterialGraphParamBlock(entry.ParamHandle);
                entry.ParamHandle = {};
            }
        }

        const BindlessResourceHandle handle = bindlessReg.AllocateMaterialGraphParamBlock(dst, payloadBytes);
        if (!handle.IsValid()) {
            return false;
        }
        m_BindlessParamBlockCache[key] = BindlessParamHeapEntry{
            handle, payloadBytes, payloadHash, m_BindlessParamFrameSeq
        };
        outParamByteOffset = handle.Index;
        outNeedsHeapFlush = true;

        if ((m_BindlessParamFrameSeq & 63ull) == 0ull && !m_BindlessParamBlockCache.empty()) {
            for (auto cacheIt = m_BindlessParamBlockCache.begin(); cacheIt != m_BindlessParamBlockCache.end();) {
                if (m_BindlessParamFrameSeq > cacheIt->second.LastUsedFrame + 180ull) {
                    if (cacheIt->second.ParamHandle.IsValid()) {
                        (void)bindlessReg.FreeMaterialGraphParamBlock(cacheIt->second.ParamHandle);
                    }
                    cacheIt = m_BindlessParamBlockCache.erase(cacheIt);
                } else {
                    ++cacheIt;
                }
            }
        }
        return true;
    }

} // namespace Kite::Passes
