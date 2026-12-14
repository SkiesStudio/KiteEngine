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
                                           UUID stableUUID,
                                           uint32_t drawFallbackIndex = 0u) {
            uint64_t key = 14695981039346656037ull;
            RHI::HashCombine64(key, generationID);
            RHI::HashCombine64(key, static_cast<uint64_t>(static_cast<uint32_t>(entity)));
            RHI::HashCombine64(key, static_cast<uint64_t>(submeshIndex));
            RHI::HashCombine64(key, static_cast<uint64_t>(stableUUID));
            if (entity == entt::null && stableUUID == 0u) {
                RHI::HashCombine64(key, static_cast<uint64_t>(drawFallbackIndex));
            }
            return key;
        }

        template <typename CacheMap>
        bool PrepareCachedHeapBlock(
            CacheMap& cache,
            RHIBindlessRegistry& bindlessReg,
            uint64_t frameSeq,
            uint64_t key,
            const void* data,
            uint32_t payloadBytes,
            uint32_t& outByteOffset,
            bool& outNeedsHeapFlush) {
            const uint64_t payloadHash = HashBytesFNV1a(static_cast<const uint8_t*>(data), payloadBytes);
            auto it = cache.find(key);
            if (it != cache.end()) {
                auto& entry = it->second;
                entry.LastUsedFrame = frameSeq;
                if (entry.ParamHandle.IsValid() && entry.PayloadBytes == payloadBytes) {
                    if (entry.PayloadHash == payloadHash) {
                        outByteOffset = entry.ParamHandle.Index;
                        return true;
                    }
                    if (bindlessReg.UpdateMaterialGraphParamBlock(entry.ParamHandle, data, payloadBytes)) {
                        entry.PayloadHash = payloadHash;
                        outByteOffset = entry.ParamHandle.Index;
                        outNeedsHeapFlush = true;
                        return true;
                    }
                }
                if (entry.ParamHandle.IsValid()) {
                    (void)bindlessReg.FreeMaterialGraphParamBlock(entry.ParamHandle);
                    entry.ParamHandle = {};
                }
            }

            const BindlessResourceHandle handle = bindlessReg.AllocateMaterialGraphParamBlock(data, payloadBytes);
            if (!handle.IsValid()) {
                return false;
            }
            cache[key] = typename CacheMap::mapped_type{
                handle, payloadBytes, payloadHash, frameSeq
            };
            outByteOffset = handle.Index;
            outNeedsHeapFlush = true;

            if ((frameSeq & 63ull) == 0ull && !cache.empty()) {
                for (auto cacheIt = cache.begin(); cacheIt != cache.end();) {
                    if (frameSeq > cacheIt->second.LastUsedFrame + 180ull) {
                        if (cacheIt->second.ParamHandle.IsValid()) {
                            (void)bindlessReg.FreeMaterialGraphParamBlock(cacheIt->second.ParamHandle);
                        }
                        cacheIt = cache.erase(cacheIt);
                    } else {
                        ++cacheIt;
                    }
                }
            }
            return true;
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
                for (auto& [key, entry] : m_BindlessInstanceRecordCache) {
                    (void)key;
                    if (entry.ParamHandle.IsValid()) {
                        (void)bindlessReg.FreeMaterialGraphParamBlock(entry.ParamHandle);
                    }
                }
                for (auto& [key, entry] : m_BindlessInstanceTableCache) {
                    (void)key;
                    if (entry.ParamHandle.IsValid()) {
                        (void)bindlessReg.FreeMaterialGraphParamBlock(entry.ParamHandle);
                    }
                }
            }
        }
        m_BindlessParamBlockCache.clear();
        m_BindlessInstanceRecordCache.clear();
        m_BindlessInstanceTableCache.clear();
        m_BindlessIndirectArgSlots.clear();
        m_BindlessIndirectArgCursor = 0u;
        m_BindlessInstanceSlotBuffer.Shutdown();
        m_BindlessInstanceSlotCapacity = 0u;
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
            m_BindlessInstanceRecordCache.clear();
            m_BindlessInstanceTableCache.clear();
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

        const uint64_t key = MakeBindlessParamCacheKey(generation.GenerationID, entity, submeshIndex, stableUUID);
        return PrepareCachedHeapBlock(
            m_BindlessParamBlockCache, bindlessReg, m_BindlessParamFrameSeq,
            key, dst, payloadBytes, outParamByteOffset, outNeedsHeapFlush);
    }

    bool SceneDrawListBuilder::PrepareBindlessCustomInstanceRecord(const CustomDrawResources::BindlessDrawInstanceRecord& record,
                                                                   uint64_t generationID,
                                                                   entt::entity entity,
                                                                   uint32_t submeshIndex,
                                                                   UUID stableUUID,
                                                                   uint32_t drawFallbackIndex,
                                                                   uint32_t& outRecordByteOffset,
                                                                   bool& outNeedsHeapFlush) {
        outRecordByteOffset = 0u;
        auto& bindlessReg = RHIBindlessRegistry::Get();
        if (!bindlessReg.IsInitialized()) {
            return false;
        }

        const uint64_t devEpoch = RHIDevice::Get().GetEpoch();
        const uint64_t initGen = bindlessReg.GetInitGeneration();
        if (m_BindlessParamCacheEpoch != devEpoch || m_BindlessParamCacheInitGen != initGen) {
            m_BindlessParamBlockCache.clear();
            m_BindlessInstanceRecordCache.clear();
            m_BindlessInstanceTableCache.clear();
            m_BindlessParamCacheEpoch = devEpoch;
            m_BindlessParamCacheInitGen = initGen;
        }

        const uint64_t key = MakeBindlessParamCacheKey(generationID, entity, submeshIndex, stableUUID, drawFallbackIndex);
        return PrepareCachedHeapBlock(
            m_BindlessInstanceRecordCache, bindlessReg, m_BindlessParamFrameSeq,
            key, &record, sizeof(record), outRecordByteOffset, outNeedsHeapFlush);
    }

    bool SceneDrawListBuilder::PrepareBindlessCustomInstanceTable(const CustomDrawResources::BindlessDrawInstanceRecord* records,
                                                                  uint32_t count,
                                                                  uint64_t generationID,
                                                                  entt::entity firstEntity,
                                                                  uint64_t batchSalt,
                                                                  uint32_t& outTableByteOffset,
                                                                  bool& outNeedsHeapFlush) {
        outTableByteOffset = 0u;
        if (!records || count == 0u) return false;
        auto& bindlessReg = RHIBindlessRegistry::Get();
        if (!bindlessReg.IsInitialized()) return false;

        const uint64_t devEpoch = RHIDevice::Get().GetEpoch();
        const uint64_t initGen = bindlessReg.GetInitGeneration();
        if (m_BindlessParamCacheEpoch != devEpoch || m_BindlessParamCacheInitGen != initGen) {
            m_BindlessParamBlockCache.clear();
            m_BindlessInstanceRecordCache.clear();
            m_BindlessInstanceTableCache.clear();
            m_BindlessParamCacheEpoch = devEpoch;
            m_BindlessParamCacheInitGen = initGen;
        }

        uint64_t key = 14695981039346656037ull;
        RHI::HashCombine64(key, generationID);
        RHI::HashCombine64(key, static_cast<uint64_t>(static_cast<uint32_t>(firstEntity)));
        RHI::HashCombine64(key, static_cast<uint64_t>(count));
        RHI::HashCombine64(key, batchSalt);

        const uint32_t totalBytes = count * static_cast<uint32_t>(sizeof(CustomDrawResources::BindlessDrawInstanceRecord));
        return PrepareCachedHeapBlock(
            m_BindlessInstanceTableCache, bindlessReg, m_BindlessParamFrameSeq,
            key, records, totalBytes, outTableByteOffset, outNeedsHeapFlush);
    }

    bool SceneDrawListBuilder::EnsureBindlessInstanceSlotBuffer(uint32_t minInstances) {
        if (minInstances == 0u) return true;
        if (m_BindlessInstanceSlotBuffer.IsValid() && m_BindlessInstanceSlotCapacity >= minInstances) {
            return true;
        }
        uint32_t cap = 64u;
        while (cap < minInstances) cap *= 2u;
        m_BindlessInstanceSlotBuffer.Shutdown();
        m_BindlessInstanceSlotCapacity = 0u;
        if (!m_BindlessInstanceSlotBuffer.Init(RHIBufferDesc::Vertex(
                static_cast<uint64_t>(cap) * sizeof(uint32_t), RHIMemoryLocation::HostUpload, "BindlessInstanceSlotLUT"))) {
            return false;
        }
        std::vector<uint32_t> indices(cap);
        for (uint32_t i = 0u; i < cap; ++i) indices[i] = i;
        if (!m_BindlessInstanceSlotBuffer.UpdateData(indices.data(), indices.size() * sizeof(uint32_t))) {
            m_BindlessInstanceSlotBuffer.Shutdown();
            return false;
        }
        m_BindlessInstanceSlotCapacity = cap;
        return true;
    }

    RHIBuffer* SceneDrawListBuilder::PrepareBindlessIndirectArgBuffer(const nri::DrawIndexedDesc* args, uint32_t count) {
        if (!args || count == 0u) return nullptr;
        const size_t ringSlot = m_CustomDescriptorRing.GetActiveSlotIndex();
        if (ringSlot >= m_BindlessIndirectArgSlots.size()) {
            m_BindlessIndirectArgSlots.resize(ringSlot + 1u);
        }
        auto& slots = m_BindlessIndirectArgSlots[ringSlot];
        const size_t idx = m_BindlessIndirectArgCursor++;
        if (idx >= slots.size()) {
            slots.resize(idx + 1u);
        }
        auto& entry = slots[idx];
        const size_t byteSize = static_cast<size_t>(count) * sizeof(nri::DrawIndexedDesc);
        const uint64_t argsHash = HashBytesFNV1a(reinterpret_cast<const uint8_t*>(args), byteSize);
        if (!entry.Buffer || !entry.Buffer->IsValid() || entry.CapacityDraws < count) {
            uint32_t cap = std::max(16u, count);
            RHIBufferDesc desc;
            desc.Size = static_cast<uint64_t>(cap) * sizeof(nri::DrawIndexedDesc);
            desc.Usage = RHIBufferUsage::Argument;
            desc.MemoryLocation = RHIMemoryLocation::HostUpload;
            desc.DebugName = "BindlessCustomIndirectArgs";
            entry.Buffer = std::make_unique<RHIBuffer>();
            if (!entry.Buffer->Init(desc)) {
                entry.Buffer.reset();
                entry.CapacityDraws = 0u;
                entry.DescHash = 0ull;
                return nullptr;
            }
            entry.CapacityDraws = cap;
            entry.DescHash = 0ull;
        }
        if (entry.DescHash != argsHash) {
            if (!entry.Buffer->UpdateData(args, byteSize)) {
                return nullptr;
            }
            entry.DescHash = argsHash;
        }
        return entry.Buffer.get();
    }

    bool SceneDrawListBuilder::TryBuildBindlessCustomBatch(size_t startIndex,
                                                           SceneDrawList& list,
                                                           size_t& outEndIndex,
                                                           OpaqueBatch& outBatch) {
        const size_t total = list.OpaqueQueue.size();
        if (startIndex >= total) return false;
        const auto& first = list.OpaqueQueue[startIndex];
        if (!first.UseCustomShader || !first.UseBindlessMaterialGraph ||
            !first.CustomGeneration || !first.PreparedPipeline || first.IsSkinned ||
            first.HandledByVisibilityBuffer || first.HandledByGPUIndirect) {
            return false;
        }
        const auto* firstRes = GetCustomDraw(first.DrawResourceIndex);
        if (!firstRes) return false;

        size_t end = startIndex + 1u;
        while (end < total) {
            const auto& cand = list.OpaqueQueue[end];
            if (cand.HandledByVisibilityBuffer || cand.HandledByGPUIndirect ||
                !cand.UseCustomShader || !cand.UseBindlessMaterialGraph || cand.IsSkinned ||
                cand.CustomGeneration != first.CustomGeneration ||
                cand.PreparedPipeline != first.PreparedPipeline ||
                cand.CullMode != first.CullMode || cand.DepthWrite != first.DepthWrite ||
                cand.SurfaceType != first.SurfaceType || cand.RenderQueue != first.RenderQueue ||
                cand.SkipStage1OrDepthPrepass != first.SkipStage1OrDepthPrepass) {
                break;
            }
            const auto* candRes = GetCustomDraw(cand.DrawResourceIndex);
            if (!candRes || candRes->Sets != firstRes->Sets || candRes->Stage1Sets != firstRes->Stage1Sets ||
                candRes->Stage1Pipeline != firstRes->Stage1Pipeline ||
                candRes->Stage1UsesBindless != firstRes->Stage1UsesBindless ||
                candRes->Stage1UsesFallback != firstRes->Stage1UsesFallback) {
                break;
            }
            ++end;
        }

        const uint32_t count = static_cast<uint32_t>(end - startIndex);
        if (count <= 1u) {
            return false;
        }

        bool sameMesh = (first.Mesh && first.Mesh->IsValid());
        if (sameMesh) {
            for (size_t k = startIndex + 1u; k < end; ++k) {
                const auto& cand = list.OpaqueQueue[k];
                if (!cand.Mesh || !cand.Mesh->IsValid() ||
                    cand.Mesh->GetVertexHandle() != first.Mesh->GetVertexHandle() ||
                    cand.Mesh->GetIndexHandle() != first.Mesh->GetIndexHandle() ||
                    cand.LODIndex != first.LODIndex ||
                    cand.SubmeshIndex != first.SubmeshIndex) {
                    sameMesh = false;
                    break;
                }
            }
        }

        auto& scratch = GetFrameScratch();
        auto& records = scratch.BindlessInstanceRecordsScratch;
        records.resize(count);
        uint64_t batchSalt = 14695981039346656037ull;
        for (uint32_t k = 0u; k < count; ++k) {
            const auto& item = list.OpaqueQueue[startIndex + k];
            records[k].Model = item.PushConsts.Model;
            records[k].DrawMeta = glm::uvec4(
                item.BindlessParamByteOffset,
                item.DecalReceiverMask,
                item.IsSkinned ? 2u : 1u,
                0u);
            RHI::HashCombine64(batchSalt, static_cast<uint64_t>(static_cast<uint32_t>(item.DiagnosticEntity)));
            RHI::HashCombine64(batchSalt, static_cast<uint64_t>(item.SubmeshIndex));
            RHI::HashCombine64(batchSalt, static_cast<uint64_t>(item.StableUUID));
        }

        if (sameMesh) {
            uint32_t tableOffset = 0u;
            bool needFlush = false;
            if (!PrepareBindlessCustomInstanceTable(
                    records.data(), count, first.CustomGeneration->GenerationID,
                    first.DiagnosticEntity, batchSalt, tableOffset, needFlush)) {
                return false;
            }
            if (needFlush) {
                (void)RHIBindlessRegistry::Get().FlushMaterialHeap();
            }
            outBatch = OpaqueBatch{};
            outBatch.StartIndex = static_cast<uint32_t>(startIndex);
            outBatch.Count = count;
            outBatch.BindlessMode = BindlessCustomBatchMode::InstancedSameMesh;
            outBatch.BindlessInstanceTableByteOffset = tableOffset;
            list.Stats.BindlessCustomBatchedDrawCalls += 1u;
            list.Stats.BindlessCustomCollapsedDraws += (count - 1u);
            outEndIndex = end;
            return true;
        }

        if (!m_GeometryArena || !m_GeometryArena->IsValid() || !firstRes->BindlessIndirectPipeline ||
            !first.CustomGeneration->HasBindlessIndirectVS) {
            return false;
        }

        auto& args = scratch.BindlessIndirectArgsScratch;
        args.resize(count);
        for (uint32_t k = 0u; k < count; ++k) {
            const auto& item = list.OpaqueQueue[startIndex + k];
            if (!item.Mesh || !item.Mesh->IsValid()) return false;
            const ArenaGeometryHandle handle = m_GeometryArena->AdmitMeshView(item.Mesh, nullptr);
            if (!handle.Valid) return false;
            uint32_t indexNum = 0u;
            uint32_t idxOff = 0u;
            uint32_t vertOff = 0u;
            const auto& submeshes = item.Mesh->GetSubmeshes();
            if (!submeshes.empty() && item.SubmeshIndex < submeshes.size() &&
                (item.SubmeshIndex > 0u || item.Mesh->GetSubmeshCount() > 1u)) {
                const auto& sub = submeshes[item.SubmeshIndex];
                indexNum = sub.IndexCount;
                idxOff = sub.IndexOffset;
                vertOff = sub.VertexOffset;
            } else {
                const auto& slice = item.Mesh->GetLODSlice(item.LODIndex);
                if (slice.IndexCount > 0u) {
                    indexNum = slice.IndexCount;
                    idxOff = slice.IndexOffset;
                    vertOff = slice.VertexOffset;
                } else {
                    indexNum = item.Mesh->GetIndexCount();
                }
            }
            if (indexNum == 0u) return false;
            nri::DrawIndexedDesc desc{};
            desc.indexNum = indexNum;
            desc.instanceNum = 1u;
            desc.baseIndex = handle.BaseIndex + idxOff;
            desc.baseVertex = handle.BaseVertex + static_cast<int32_t>(vertOff);
            desc.baseInstance = k;
            args[k] = desc;
        }

        if (!EnsureBindlessInstanceSlotBuffer(count)) {
            return false;
        }
        RHIBuffer* argBuf = PrepareBindlessIndirectArgBuffer(args.data(), count);
        if (!argBuf) {
            return false;
        }

        uint32_t tableOffset = 0u;
        bool needFlush = false;
        if (!PrepareBindlessCustomInstanceTable(
                records.data(), count, first.CustomGeneration->GenerationID,
                first.DiagnosticEntity, batchSalt, tableOffset, needFlush)) {
            return false;
        }
        if (needFlush) {
            (void)RHIBindlessRegistry::Get().FlushMaterialHeap();
        }

        outBatch = OpaqueBatch{};
        outBatch.StartIndex = static_cast<uint32_t>(startIndex);
        outBatch.Count = count;
        outBatch.BindlessMode = BindlessCustomBatchMode::IndirectArena;
        outBatch.BindlessInstanceTableByteOffset = tableOffset;
        outBatch.IndirectArgBuffer = argBuf;
        outBatch.InstanceSlotBuffer = &m_BindlessInstanceSlotBuffer;
        outBatch.GeometryArena = m_GeometryArena;
        outBatch.IndirectPipeline = firstRes->BindlessIndirectPipeline;
        outBatch.Stage1IndirectPipeline = firstRes->Stage1BindlessIndirectPipeline;
        list.Stats.BindlessCustomBatchedDrawCalls += 1u;
        list.Stats.BindlessCustomCollapsedDraws += (count - 1u);
        outEndIndex = end;
        return true;
    }

} // namespace Kite::Passes
