#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Kite::RHI {

    bool RHISkinningPalettePool::ValidateJointCount(uint32_t jointCount, std::string* outDiagnostic) {
        if (jointCount == 0) {
            if (outDiagnostic) *outDiagnostic = "SKIN_JOINT_LIMIT: jointCount must be >= 1";
            return false;
        }
        if (jointCount > kMaxSupportedJointsPerActor) {
            if (outDiagnostic) *outDiagnostic = "SKIN_JOINT_LIMIT: jointCount exceeds maximum supported 1024 joints";
            return false;
        }
        if (outDiagnostic) outDiagnostic->clear();
        return true;
    }

    bool RHISkinningPalettePool::Init(const RHISkinningPalettePoolDesc& desc) {
        Shutdown();
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }

        m_Desc = desc;
        m_Desc.MinSlots = std::max(1u, desc.MinSlots);
        m_Desc.MaxSlots = std::max(m_Desc.MinSlots, desc.MaxSlots);
        m_Desc.InitialJointCapacity = std::max<uint32_t>(kMaxSupportedJointsPerActor, desc.InitialJointCapacity);
        m_Desc.InitialDrawCapacity = std::max<uint32_t>(16u, desc.InitialDrawCapacity);
        if (m_Desc.DebugName.empty()) {
            m_Desc.DebugName = "SkinningPalettePool";
        }

        m_DeviceEpoch = device.GetEpoch();
        m_Slots.resize(m_Desc.MinSlots);
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            if (!InitSlotBuffers(i, m_Desc.InitialJointCapacity, m_Desc.InitialDrawCapacity)) {
                Shutdown();
                return false;
            }
        }

        m_ActiveSlot = 0;
        m_Initialized = true;
        ResetStaging();
        return true;
    }

    void RHISkinningPalettePool::Shutdown() {
        for (auto& slot : m_Slots) {
            slot.PaletteBuffer.Shutdown();
            slot.DrawConstantsBuffer.Shutdown();
            slot.MorphWeightsBuffer.Shutdown();
            slot.JointCapacity = 0;
            slot.DrawCapacity = 0;
            slot.MorphWeightCapacity = 0;
            slot.Generation = 0;
            slot.LastUsedToken = {};
            slot.NeedsCompletionStamp = false;
        }
        m_Slots.clear();
        m_ActiveSlot = 0;
        m_DeviceEpoch = 0;
        m_Initialized = false;
        m_StagingFloat4s.clear();
        m_StagingDrawBytes.clear();
        m_StagingMorphWeights.clear();
        m_StagedDrawCount = 0;
    }

    bool RHISkinningPalettePool::IsValid() const {
        if (!m_Initialized || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        return slot.PaletteBuffer.IsValid() && slot.DrawConstantsBuffer.IsValid() &&
               slot.MorphWeightsBuffer.IsValid() &&
               RHIDevice::Get().GetEpoch() == m_DeviceEpoch;
    }

    bool RHISkinningPalettePool::InitSlotBuffers(size_t slotIndex, uint32_t jointCap, uint32_t drawCap, uint32_t morphWeightCap) {
        if (slotIndex >= m_Slots.size()) return false;
        auto& slot = m_Slots[slotIndex];

        const uint32_t safeJointCap = std::max(jointCap, m_Desc.InitialJointCapacity);
        const uint32_t safeDrawCap = std::max(drawCap, m_Desc.InitialDrawCapacity);
        const uint32_t safeMorphCap = std::max<uint32_t>(std::max<uint32_t>(morphWeightCap, 256u), safeDrawCap * 8u);

        const uint64_t float4Count = static_cast<uint64_t>(safeJointCap) * kFloat4sPerJoint;
        RHIBufferDesc paletteDesc = RHIBufferDesc::Structured(
            float4Count, sizeof(glm::vec4), false, RHIMemoryLocation::HostUpload,
            m_Desc.DebugName + "_Palette_Slot" + std::to_string(slotIndex));

        RHIBufferDesc drawDesc = RHIBufferDesc::DynamicConstantPool(
            safeDrawCap, kDrawConstantSliceBytes, RHIMemoryLocation::HostUpload,
            m_Desc.DebugName + "_DrawCB_Slot" + std::to_string(slotIndex));

        RHIBufferDesc morphWeightDesc = RHIBufferDesc::Structured(
            safeMorphCap, sizeof(RHIMorphActiveWeight), false, RHIMemoryLocation::HostUpload,
            m_Desc.DebugName + "_MorphWeights_Slot" + std::to_string(slotIndex));

        RHIBuffer newPalette;
        RHIBuffer newDrawCB;
        RHIBuffer newMorphWeights;
        if (!newPalette.Init(paletteDesc) || !newDrawCB.Init(drawDesc) || !newMorphWeights.Init(morphWeightDesc)) {
            return false;
        }
        const RHIMorphActiveWeight zeroMorphWeight{};
        if (!newMorphWeights.UpdateData(&zeroMorphWeight, sizeof(zeroMorphWeight), 0)) {
            return false;
        }

        slot.PaletteBuffer = std::move(newPalette);
        slot.DrawConstantsBuffer = std::move(newDrawCB);
        slot.MorphWeightsBuffer = std::move(newMorphWeights);
        slot.JointCapacity = safeJointCap;
        slot.DrawCapacity = safeDrawCap;
        slot.MorphWeightCapacity = safeMorphCap;
        slot.Generation += 1;
        slot.LastUsedToken = {};
        slot.NeedsCompletionStamp = false;
        return true;
    }

    bool RHISkinningPalettePool::IsSlotBusy(RHIDevice& device, const Slot& slot) {
        if (!slot.PaletteBuffer.IsValid() || !slot.DrawConstantsBuffer.IsValid()) {
            return false;
        }
        if (slot.LastUsedToken && !device.IsCompleted(slot.LastUsedToken)) {
            return true;
        }
        const auto& resources = device.GetResources();
        return resources.IsInUse(slot.PaletteBuffer.AcquireLease()) ||
               resources.IsInUse(slot.DrawConstantsBuffer.AcquireLease()) ||
               (slot.MorphWeightsBuffer.IsValid() && resources.IsInUse(slot.MorphWeightsBuffer.AcquireLease()));
    }

    void RHISkinningPalettePool::ResetStaging() {
        m_StagingFloat4s.clear();
        m_StagingDrawBytes.clear();
        m_StagingMorphWeights.clear();
        m_StagedDrawCount = 0;

        // Reserve joint 0 as identity 3x4 affine matrix.
        m_StagingFloat4s.push_back(glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
        m_StagingFloat4s.push_back(glm::vec4(0.0f, 1.0f, 0.0f, 0.0f));
        m_StagingFloat4s.push_back(glm::vec4(0.0f, 0.0f, 1.0f, 0.0f));

        // Reserve active morph weight 0 as zero sentinel.
        m_StagingMorphWeights.push_back(RHIMorphActiveWeight{});

        // Reserve draw slice 0 as identity/disabled SkinnedDrawConstants.
        m_StagingDrawBytes.resize(kDrawConstantSliceBytes, 0u);
        const RHISkinnedDrawConstants defaultConsts{};
        std::memcpy(m_StagingDrawBytes.data(), &defaultConsts, sizeof(defaultConsts));
        m_StagedDrawCount = 1;
    }

    bool RHISkinningPalettePool::BeginFrame() {
        auto& device = RHIDevice::Get();
        if (!m_Initialized || m_Slots.empty() || !device.CanCreateResources() || device.GetEpoch() != m_DeviceEpoch) {
            return false;
        }

        device.PollCompletedSubmissions();

        size_t chosen = std::numeric_limits<size_t>::max();
        for (size_t step = 0; step < m_Slots.size(); ++step) {
            const size_t idx = (m_ActiveSlot + step) % m_Slots.size();
            if (!IsSlotBusy(device, m_Slots[idx])) {
                chosen = idx;
                break;
            }
        }

        if (chosen == std::numeric_limits<size_t>::max() && m_Slots.size() < m_Desc.MaxSlots) {
            const size_t newIdx = m_Slots.size();
            m_Slots.emplace_back();
            if (!InitSlotBuffers(newIdx, m_Desc.InitialJointCapacity, m_Desc.InitialDrawCapacity)) {
                m_Slots.pop_back();
                return false;
            }
            chosen = newIdx;
        }

        if (chosen == std::numeric_limits<size_t>::max()) {
            size_t oldestIdx = m_ActiveSlot;
            uint64_t oldestValue = std::numeric_limits<uint64_t>::max();
            for (size_t i = 0; i < m_Slots.size(); ++i) {
                const uint64_t v = m_Slots[i].LastUsedToken ? m_Slots[i].LastUsedToken.Value : 0;
                if (v < oldestValue) {
                    oldestValue = v;
                    oldestIdx = i;
                }
            }
            if (m_Slots[oldestIdx].LastUsedToken &&
                !device.WaitForCompletion(m_Slots[oldestIdx].LastUsedToken)) {
                return false;
            }
            device.PollCompletedSubmissions();
            if (IsSlotBusy(device, m_Slots[oldestIdx])) {
                return false;
            }
            chosen = oldestIdx;
        }

        m_ActiveSlot = chosen;
        m_Slots[m_ActiveSlot].NeedsCompletionStamp = true;
        ResetStaging();
        return true;
    }

    void RHISkinningPalettePool::PackDualQuaternionPalette(
        std::span<const glm::vec4> rows3x4,
        uint32_t jointCount,
        float hybridBlendFactor,
        std::vector<glm::vec4>& outDqsFloat4s) {
        const size_t neededFloat4s = static_cast<size_t>(jointCount) * kFloat4sPerJoint;
        outDqsFloat4s.resize(neededFloat4s);
        const float clampedBlend = std::isfinite(hybridBlendFactor)
            ? std::clamp(hybridBlendFactor, 0.0f, 1.0f)
            : 0.5f;

        for (uint32_t j = 0; j < jointCount; ++j) {
            const size_t base = static_cast<size_t>(j) * 3u;
            if (base + 2u >= rows3x4.size()) {
                outDqsFloat4s[base + 0u] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
                outDqsFloat4s[base + 1u] = glm::vec4(0.0f);
                outDqsFloat4s[base + 2u] = glm::vec4(1.0f, 1.0f, 1.0f, clampedBlend);
                continue;
            }
            const glm::vec4& r0 = rows3x4[base + 0u];
            const glm::vec4& r1 = rows3x4[base + 1u];
            const glm::vec4& r2 = rows3x4[base + 2u];

            const glm::vec3 col0(r0.x, r1.x, r2.x);
            const glm::vec3 col1(r0.y, r1.y, r2.y);
            const glm::vec3 col2(r0.z, r1.z, r2.z);
            const glm::vec3 t(r0.w, r1.w, r2.w);

            float sx = glm::length(col0);
            float sy = glm::length(col1);
            float sz = glm::length(col2);
            const float eps = 1e-6f;
            glm::mat3 basis(
                sx > eps ? (col0 / sx) : glm::vec3(1.0f, 0.0f, 0.0f),
                sy > eps ? (col1 / sy) : glm::vec3(0.0f, 1.0f, 0.0f),
                sz > eps ? (col2 / sz) : glm::vec3(0.0f, 0.0f, 1.0f));
            if (glm::determinant(basis) < 0.0f) {
                sx = -sx;
                basis[0] = -basis[0];
            }
            glm::quat q = glm::normalize(glm::quat_cast(basis));
            if (!std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(q.w)) {
                q = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            if (q.w < 0.0f) {
                q = -q;
            }

            const glm::vec3 qVec(q.x, q.y, q.z);
            const glm::vec3 qdVec = 0.5f * (q.w * t + glm::cross(t, qVec));
            const float qdW = -0.5f * glm::dot(t, qVec);

            outDqsFloat4s[base + 0u] = glm::vec4(q.x, q.y, q.z, q.w);
            outDqsFloat4s[base + 1u] = glm::vec4(qdVec.x, qdVec.y, qdVec.z, qdW);
            outDqsFloat4s[base + 2u] = glm::vec4(sx, sy, sz, clampedBlend);
        }
    }

    RHISkinPaletteAllocation RHISkinningPalettePool::AppendActorPalette(
        std::span<const glm::vec4> currRows3x4,
        std::span<const glm::vec4> prevRows3x4,
        uint32_t jointCount,
        bool hasMotionHistory,
        std::string* outDiagnostic,
        const RHISkinMorphParams* morphParams,
        RHISkinningMode skinningMode,
        float hybridDqsBlendFactor) {
        RHISkinPaletteAllocation out{};
        if (!ValidateJointCount(jointCount, outDiagnostic)) {
            return out;
        }
        const size_t neededFloat4s = static_cast<size_t>(jointCount) * kFloat4sPerJoint;
        if (currRows3x4.size() < neededFloat4s) {
            if (outDiagnostic) {
                *outDiagnostic = "SKIN_PALETTE_RANGE: current palette rows smaller than jointCount * 3";
            }
            return out;
        }
        if (hasMotionHistory && !prevRows3x4.empty() && prevRows3x4.size() < neededFloat4s) {
            if (outDiagnostic) {
                *outDiagnostic = "SKIN_PALETTE_RANGE: previous palette rows smaller than jointCount * 3";
            }
            return out;
        }
        if (m_StagingDrawBytes.empty() || m_StagingFloat4s.size() < kFloat4sPerJoint) {
            ResetStaging();
        }

        const bool useDqsPacking = (skinningMode != RHISkinningMode::LBS);
        const uint32_t currJointOffset = static_cast<uint32_t>(m_StagingFloat4s.size() / kFloat4sPerJoint);
        if (useDqsPacking) {
            thread_local std::vector<glm::vec4> dqsScratch;
            PackDualQuaternionPalette(currRows3x4, jointCount, hybridDqsBlendFactor, dqsScratch);
            m_StagingFloat4s.insert(m_StagingFloat4s.end(), dqsScratch.begin(), dqsScratch.end());
        } else {
            m_StagingFloat4s.insert(m_StagingFloat4s.end(), currRows3x4.begin(), currRows3x4.begin() + neededFloat4s);
        }

        bool distinctPrev = false;
        if (hasMotionHistory && prevRows3x4.size() >= neededFloat4s) {
            distinctPrev = (std::memcmp(currRows3x4.data(), prevRows3x4.data(),
                                        neededFloat4s * sizeof(glm::vec4)) != 0);
        }

        uint32_t prevJointOffset = currJointOffset;
        if (distinctPrev) {
            prevJointOffset = static_cast<uint32_t>(m_StagingFloat4s.size() / kFloat4sPerJoint);
            if (useDqsPacking) {
                thread_local std::vector<glm::vec4> prevDqsScratch;
                PackDualQuaternionPalette(prevRows3x4, jointCount, hybridDqsBlendFactor, prevDqsScratch);
                m_StagingFloat4s.insert(m_StagingFloat4s.end(), prevDqsScratch.begin(), prevDqsScratch.end());
            } else {
                m_StagingFloat4s.insert(m_StagingFloat4s.end(), prevRows3x4.begin(), prevRows3x4.begin() + neededFloat4s);
            }
        }

        const uint32_t drawSliceIndex = m_StagedDrawCount++;
        const uint32_t cbOffsetBytes = drawSliceIndex * kDrawConstantSliceBytes;
        m_StagingDrawBytes.resize(static_cast<size_t>(m_StagedDrawCount) * kDrawConstantSliceBytes, 0u);

        uint32_t morphDeltaBaseOffset = 0u;
        uint32_t morphWeightOffset = 0u;
        uint32_t morphActiveCount = 0u;
        uint32_t flags = kSkinFlagEnabled | (hasMotionHistory ? kSkinFlagHasMotionHistory : 0u);
        if (skinningMode == RHISkinningMode::DualQuaternion) {
            flags |= kSkinFlagDualQuaternion;
        } else if (skinningMode == RHISkinningMode::HybridLBSDQS) {
            flags |= kSkinFlagHybridLBSDQS;
        }
        if (morphParams && !morphParams->ActiveWeights.empty()) {
            const uint32_t clampedCount = static_cast<uint32_t>(
                std::min<size_t>(morphParams->ActiveWeights.size(), kMaxActiveMorphTargetsPerDraw));
            morphDeltaBaseOffset = morphParams->MorphDeltaBaseOffset;
            morphWeightOffset = static_cast<uint32_t>(m_StagingMorphWeights.size());
            morphActiveCount = clampedCount;
            m_StagingMorphWeights.insert(
                m_StagingMorphWeights.end(),
                morphParams->ActiveWeights.begin(),
                morphParams->ActiveWeights.begin() + clampedCount);
            flags |= kSkinFlagMorphEnabled;
            if (morphParams->HasPrevMorphWeights) {
                flags |= kSkinFlagPrevMorphValid;
            }
        }

        RHISkinnedDrawConstants drawConsts{};
        drawConsts.CurrPaletteOffset = currJointOffset;
        drawConsts.PrevPaletteOffset = prevJointOffset;
        drawConsts.JointCount = jointCount;
        drawConsts.Flags = flags;
        drawConsts.MorphDeltaBaseOffset = morphDeltaBaseOffset;
        drawConsts.MorphActiveWeightOffset = morphWeightOffset;
        drawConsts.MorphActiveCount = morphActiveCount;
        drawConsts.MorphReserved = 0u;
        std::memcpy(m_StagingDrawBytes.data() + cbOffsetBytes, &drawConsts, sizeof(drawConsts));

        out.CurrJointOffset = currJointOffset;
        out.PrevJointOffset = prevJointOffset;
        out.JointCount = jointCount;
        out.DrawCBOffsetBytes = cbOffsetBytes;
        out.MorphDeltaBaseOffset = morphDeltaBaseOffset;
        out.MorphActiveWeightOffset = morphWeightOffset;
        out.MorphActiveCount = morphActiveCount;
        out.Flags = flags;
        out.Valid = true;
        return out;
    }

    bool RHISkinningPalettePool::FlushToGPU() {
        auto& device = RHIDevice::Get();
        if (!m_Initialized || m_ActiveSlot >= m_Slots.size() || !device.CanCreateResources() ||
            device.GetEpoch() != m_DeviceEpoch) {
            return false;
        }
        if (m_StagingFloat4s.empty() || m_StagingDrawBytes.empty() || m_StagingMorphWeights.empty()) {
            ResetStaging();
        }

        auto& slot = m_Slots[m_ActiveSlot];
        const uint32_t neededJoints = GetStagedJointCount();
        const uint32_t neededDraws = m_StagedDrawCount;
        const uint32_t neededMorphWeights = static_cast<uint32_t>(m_StagingMorphWeights.size());

        if (!slot.PaletteBuffer.IsValid() || !slot.DrawConstantsBuffer.IsValid() ||
            !slot.MorphWeightsBuffer.IsValid() ||
            neededJoints > slot.JointCapacity || neededDraws > slot.DrawCapacity ||
            neededMorphWeights > slot.MorphWeightCapacity) {
            if (IsSlotBusy(device, slot) && slot.LastUsedToken) {
                device.WaitForCompletion(slot.LastUsedToken);
            }
            const uint32_t nextJointCap = std::max(slot.JointCapacity ? slot.JointCapacity : m_Desc.InitialJointCapacity,
                                                   std::max(neededJoints, neededJoints + neededJoints / 2u));
            const uint32_t nextDrawCap = std::max(slot.DrawCapacity ? slot.DrawCapacity : m_Desc.InitialDrawCapacity,
                                                  std::max(neededDraws, neededDraws * 2u));
            const uint32_t nextMorphCap = std::max(slot.MorphWeightCapacity ? slot.MorphWeightCapacity : 256u,
                                                   std::max(neededMorphWeights, neededMorphWeights * 2u));
            if (!InitSlotBuffers(m_ActiveSlot, nextJointCap, nextDrawCap, nextMorphCap)) {
                return false;
            }
            slot.NeedsCompletionStamp = true;
        }

        const uint64_t paletteBytes = static_cast<uint64_t>(m_StagingFloat4s.size()) * sizeof(glm::vec4);
        const uint64_t drawBytes = static_cast<uint64_t>(m_StagingDrawBytes.size());
        const uint64_t morphWeightBytes = static_cast<uint64_t>(m_StagingMorphWeights.size()) * sizeof(RHIMorphActiveWeight);
        return slot.PaletteBuffer.UpdateData(m_StagingFloat4s.data(), paletteBytes, 0) &&
               slot.DrawConstantsBuffer.UpdateData(m_StagingDrawBytes.data(), drawBytes, 0) &&
               slot.MorphWeightsBuffer.UpdateData(m_StagingMorphWeights.data(), morphWeightBytes, 0);
    }

    void RHISkinningPalettePool::EndFrame(RHICompletionToken token) {
        if (!m_Initialized || m_ActiveSlot >= m_Slots.size() || !token) {
            return;
        }
        auto& device = RHIDevice::Get();
        auto& slot = m_Slots[m_ActiveSlot];
        const bool alreadyPending = slot.LastUsedToken &&
            slot.LastUsedToken.Epoch == token.Epoch &&
            !device.IsCompleted(slot.LastUsedToken);
        if (slot.NeedsCompletionStamp || !alreadyPending) {
            slot.LastUsedToken = token;
            slot.NeedsCompletionStamp = false;
        }
    }

    const RHIBuffer* RHISkinningPalettePool::GetActivePaletteBuffer() const {
        if (!IsValid()) return nullptr;
        return &m_Slots[m_ActiveSlot].PaletteBuffer;
    }

    nri::Descriptor* RHISkinningPalettePool::GetActivePaletteSRV() const {
        if (!IsValid()) return nullptr;
        return m_Slots[m_ActiveSlot].PaletteBuffer.GetSRV();
    }

    const RHIBuffer* RHISkinningPalettePool::GetActiveDrawConstantsBuffer() const {
        if (!IsValid()) return nullptr;
        return &m_Slots[m_ActiveSlot].DrawConstantsBuffer;
    }

    nri::Descriptor* RHISkinningPalettePool::GetActiveDrawConstantsCBV() const {
        if (!IsValid()) return nullptr;
        return m_Slots[m_ActiveSlot].DrawConstantsBuffer.GetCBV();
    }

    const RHIBuffer* RHISkinningPalettePool::GetActiveMorphWeightsBuffer() const {
        if (!IsValid()) return nullptr;
        return &m_Slots[m_ActiveSlot].MorphWeightsBuffer;
    }

    nri::Descriptor* RHISkinningPalettePool::GetActiveMorphWeightsSRV() const {
        if (!IsValid()) return nullptr;
        return m_Slots[m_ActiveSlot].MorphWeightsBuffer.GetSRV();
    }

    uint64_t RHISkinningPalettePool::GetActiveSlotGeneration() const {
        if (!m_Initialized || m_ActiveSlot >= m_Slots.size()) return 0;
        return m_Slots[m_ActiveSlot].Generation;
    }

}
