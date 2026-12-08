#include "RHIResourceInternal.hpp"

namespace Kite::RHI {
// Included by RHIResource.cpp: state lives in the same generation as its payload.
namespace {
    bool SameState(nri::AccessLayoutStage a, nri::AccessLayoutStage b) {
        return a.access == b.access && a.layout == b.layout && a.stages == b.stages;
    }
    bool SameState(nri::AccessStage a, nri::AccessStage b) { return a.access == b.access && a.stages == b.stages; }
    nri::StageBits MergeReadStages(nri::StageBits a, nri::StageBits b) {
        // ALL is NRI's zero-valued sentinel, not a normal bitmask member.
        return a == nri::StageBits::ALL || b == nri::StageBits::ALL ? nri::StageBits::ALL : static_cast<nri::StageBits>(a | b);
    }
    bool Writes(nri::AccessBits access) {
        constexpr auto writes = nri::AccessBits::COLOR_ATTACHMENT_WRITE | nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE |
            nri::AccessBits::SHADER_RESOURCE_STORAGE | nri::AccessBits::COPY_DESTINATION | nri::AccessBits::RESOLVE_DESTINATION |
            nri::AccessBits::HOST_WRITE | nri::AccessBits::SCRATCH_BUFFER | nri::AccessBits::ACCELERATION_STRUCTURE_WRITE;
        return access & writes;
    }
    bool TextureRange(const RHITrackedState& state, uint16_t mip, uint16_t mipNum, uint16_t layer, uint16_t layerNum,
                      nri::PlaneBits planes, std::vector<size_t>& indices) {
        if (!state.Defined || !state.Texture || mip >= state.Mips || layer >= state.Layers) return false;
        const uint32_t mips = mipNum == nri::REMAINING ? state.Mips - mip : mipNum;
        const uint32_t layers = layerNum == nri::REMAINING ? state.Layers - layer : layerNum;
        if (!mips || !layers || mips > state.Mips - mip || layers > state.Layers - layer) return false;
        uint8_t available = 0; for (auto plane : state.Planes) available |= static_cast<uint8_t>(plane);
        const auto requested = planes == nri::PlaneBits::ALL ? available : static_cast<uint8_t>(planes);
        if (!requested || (requested & ~available)) return false;
        for (size_t p = 0; p < state.Planes.size(); ++p) if (requested & static_cast<uint8_t>(state.Planes[p]))
            for (uint32_t l = layer; l < layer + layers; ++l)
                for (uint32_t m = mip; m < mip + mips; ++m)
                    indices.push_back((p * state.Layers + l) * state.Mips + m);
        return true;
    }
}

bool RHIResourceService::DefineTextureState(const RHIResourceLease& resource, uint16_t mips, uint16_t layers,
    nri::PlaneBits planes, nri::AccessLayoutStage initial) {
    if (!IsOwnerThread() || !resource.IsLive() || resource.GetHandle().Epoch != GetEpoch() || !mips || !layers ||
        resource.m_Generation->State.Defined || resource.m_Generation->Kind != RHIResourceKind::Texture) return false;
    RHITrackedState state; state.Texture = state.Defined = true; state.Mips = mips; state.Layers = layers;
    const auto mask = static_cast<uint8_t>(planes);
    if (!mask || mask & static_cast<uint8_t>(nri::PlaneBits::NONE)) return false;
    for (unsigned bit = 0; bit < 7; ++bit) if (mask & (1u << bit)) state.Planes.push_back(static_cast<nri::PlaneBits>(1u << bit));
    state.Textures.assign(static_cast<size_t>(mips) * layers * state.Planes.size(), initial);
    resource.m_Generation->State = std::move(state);
    resource.m_Generation->AccessCacheValid = false;
    m_Owner->AccessCacheMutationSeq.fetch_add(1, std::memory_order_release);
    return true;
}
bool RHIResourceService::DefineBufferState(const RHIResourceLease& resource, nri::AccessStage initial) {
    if (!IsOwnerThread() || !resource.IsLive() || resource.GetHandle().Epoch != GetEpoch() ||
        resource.m_Generation->State.Defined ||
        (resource.m_Generation->Kind != RHIResourceKind::Buffer &&
         resource.m_Generation->Kind != RHIResourceKind::AccelerationStructure)) return false;
    auto& state = resource.m_Generation->State; state.Defined = true; state.Buffer = initial;
    state.HostAccess = static_cast<nri::AccessBits>(initial.access & (nri::AccessBits::HOST_READ | nri::AccessBits::HOST_WRITE));
    resource.m_Generation->AccessCacheValid = false;
    m_Owner->AccessCacheMutationSeq.fetch_add(1, std::memory_order_release);
    return true;
}
RHIResourceLease RHIResourceService::ImportTexture(nri::Texture* texture, const RHIResourceLease& owner,
    uint16_t mips, uint16_t layers, nri::PlaneBits planes, nri::AccessLayoutStage initial) {
    if (!texture || !owner.IsLive() || owner.GetHandle().Epoch != GetEpoch()) return {};
    auto imported = Publish(RHIResourceKind::Texture, "Imported texture", {texture}, {}, {owner});
    if (!DefineTextureState(imported, mips, layers, planes, initial)) return {};
    return imported;
}
RHIResourceLease RHIResourceService::ImportBuffer(nri::Buffer* buffer, const RHIResourceLease& owner, nri::AccessStage initial) {
    if (!buffer || !owner.IsLive() || owner.GetHandle().Epoch != GetEpoch()) return {};
    auto imported = Publish(RHIResourceKind::Buffer, "Imported buffer", {buffer}, {}, {owner});
    if (!DefineBufferState(imported, initial)) return {};
    return imported;
}
bool RHIResourceService::SetTextureState(const RHIResourceLease& resource, nri::AccessLayoutStage next,
    uint16_t mip, uint16_t mips, uint16_t layer, uint16_t layers, nri::PlaneBits planes) {
    if (!IsOwnerThread() || !resource.IsLive() || IsInUse(resource) || resource.GetHandle().Epoch != GetEpoch()) return false;
    auto& state = resource.m_Generation->State;
    std::vector<size_t> indices;
    if (!TextureRange(state, mip, mips, layer, layers, planes, indices)) return false;
    for (auto index : indices) state.Textures[index] = next;
    ++state.Version; return true;
}
bool RHIResourceService::SetBufferState(const RHIResourceLease& resource, nri::AccessStage next) {
    if (!IsOwnerThread() || !resource.IsLive() || IsInUse(resource) || resource.GetHandle().Epoch != GetEpoch()) return false;
    auto& state = resource.m_Generation->State;
    if (!state.Defined || state.Texture) return false;
    state.Buffer = next; ++state.Version; return true;
}
std::optional<nri::AccessLayoutStage> RHIResourceService::GetTextureState(RHIResourceHandle handle, uint16_t mip,
    uint16_t layer, nri::PlaneBits plane) const {
    auto resource = Acquire(handle); if (!resource.IsLive()) return {};
    const auto& state = resource.m_Generation->State;
    std::vector<size_t> indices;
    if (!TextureRange(state, mip, 1, layer, 1, plane, indices) || indices.empty()) return {};
    auto result = state.Textures[indices.front()];
    for (auto index : indices) if (!SameState(result, state.Textures[index])) return {};
    return result;
}
std::optional<nri::AccessStage> RHIResourceService::GetBufferState(RHIResourceHandle handle) const {
    auto resource = Acquire(handle);
    if (!resource.IsLive() || !resource.m_Generation->State.Defined || resource.m_Generation->State.Texture) return {};
    return resource.m_Generation->State.Buffer;
}
bool RHIResourceService::IsHostBackedBuffer(const RHIResourceLease& resource) const {
    if (!resource.IsLive() || !resource.m_Generation->State.Defined || resource.m_Generation->State.Texture) return false;
    return resource.m_Generation->State.HostAccess != nri::AccessBits::NONE;
}
bool RHIResourceService::IsAccelerationStructure(const RHIResourceLease& resource) const {
    return resource.IsLive() && resource.m_Generation->Kind == RHIResourceKind::AccelerationStructure;
}
bool RHIResourceService::BuildTextureBarriers(const void* commands, const nri::TextureBarrierDesc& request,
    std::vector<nri::TextureBarrierDesc>& barriers) {
    auto command = AcquireNative(commands), resource = AcquireNative(request.texture);
    if (!RHIRecordingState::IsRecordingLease(command) || !resource.IsLive() || !resource.m_Generation->State.Defined || request.srcQueue || request.dstQueue) return false;
    if (!RHIRecordingState::ValidateAccessResolved(command, resource, request.after.access, request.after.layout)) return false;
    auto* target = resource.m_Generation.get();
    if (target->State.Defined && target->State.Texture &&
        target->State.Mips == 1u && target->State.Layers == 1u &&
        target->State.Planes.size() == 1u && target->State.Textures.size() == 1u &&
        request.mipOffset == 0u && (request.mipNum == 1u || request.mipNum == nri::REMAINING) &&
        request.layerOffset == 0u && (request.layerNum == 1u || request.layerNum == nri::REMAINING)) {
        const uint8_t available = static_cast<uint8_t>(target->State.Planes[0]);
        const uint8_t requested = (request.planes == nri::PlaneBits::ALL)
            ? available
            : static_cast<uint8_t>(request.planes);
        if (!requested || (requested & ~available) != 0u) return false;
        auto& pending = command.m_Generation->PendingStates;
        auto found = pending.find(target);
        if (found == pending.end()) {
            found = pending.emplace(target, RHIPendingState{resource, target->State.Version, target->State}).first;
        }
        auto& state = found->second.State;
        auto& device = RHIDevice::Get();
        const bool currentDevice = device.IsNativeReady() && resource.GetHandle().Epoch == device.GetEpoch();
        const bool wholeVolume = currentDevice && device.GetBackend() == RHIType::Vulkan &&
            device.GetNRICore().GetTextureDesc(*request.texture).type == nri::TextureType::TEXTURE_3D;
        nri::AccessLayoutStage d3d12InitState{};
        bool canSplitD3D12Init = false;
        if (currentDevice && device.GetBackend() == RHIType::Direct3D12 &&
            request.after.layout != nri::Layout::UNDEFINED &&
            request.after.layout != nri::Layout::COPY_DESTINATION) {
            const auto& desc = device.GetNRICore().GetTextureDesc(*request.texture);
            if (desc.usage & nri::TextureUsageBits::COLOR_ATTACHMENT)
                d3d12InitState = {nri::AccessBits::COLOR_ATTACHMENT, nri::Layout::COLOR_ATTACHMENT, nri::StageBits::COLOR_ATTACHMENT};
            else if (desc.usage & nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT)
                d3d12InitState = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT, nri::StageBits::DEPTH_STENCIL_ATTACHMENT};
            canSplitD3D12Init = (d3d12InitState.access != nri::AccessBits::NONE && request.after.layout != d3d12InitState.layout);
        }
        const auto before = state.Textures[0];
        auto after = request.after;
        const bool readOnly = before.layout == after.layout && !Writes(before.access) && !Writes(after.access) &&
            (after.access != nri::AccessBits::NONE || before.access == nri::AccessBits::NONE);
        if (readOnly && before.access != nri::AccessBits::NONE && after.access != nri::AccessBits::NONE) {
            after.access |= before.access;
            after.stages = MergeReadStages(after.stages, before.stages);
        }
        const bool barrierNeeded = !readOnly && (!SameState(before, after) || Writes(before.access) || Writes(after.access));
        if (barrierNeeded) {
            if (command.m_Generation->InRendering) return false;
            auto barrier = request;
            barrier.before = before;
            barrier.after = after;
            barrier.mipOffset = 0u;
            barrier.mipNum = 1u;
            barrier.layerOffset = 0u;
            barrier.layerNum = wholeVolume ? nri::REMAINING : 1u;
            barrier.planes = state.Planes[0];
            if (canSplitD3D12Init && before.layout == nri::Layout::UNDEFINED) {
                auto initialize = barrier;
                initialize.after = d3d12InitState;
                barriers.push_back(initialize);
                barrier.before = d3d12InitState;
            }
            barriers.push_back(barrier);
        }
        const bool changed = barrierNeeded || !SameState(before, after);
        state.Textures[0] = after;
        if (changed) ++state.Version;
        return true;
    }
    std::vector<size_t> indices;
    if (!TextureRange(target->State, request.mipOffset, request.mipNum, request.layerOffset, request.layerNum, request.planes, indices)) return false;
    auto& pending = command.m_Generation->PendingStates;
    auto found = pending.find(target);
    if (found == pending.end()) found = pending.emplace(target, RHIPendingState{resource, target->State.Version, target->State}).first;
    auto& state = found->second.State;
    auto& device = RHIDevice::Get();
    const bool currentDevice = device.IsNativeReady() && resource.GetHandle().Epoch == device.GetEpoch();
    // Vulkan expands the remaining layers to include all depth slices of a 3D image.
    const bool wholeVolume = currentDevice && device.GetBackend() == RHIType::Vulkan &&
        device.GetNRICore().GetTextureDesc(*request.texture).type == nri::TextureType::TEXTURE_3D;
    bool changed = false;
    std::vector<nri::TextureBarrierDesc> initBarriers;
    std::vector<nri::TextureBarrierDesc> mainBarriers;
    initBarriers.reserve(indices.size());
    mainBarriers.reserve(indices.size());

    nri::AccessLayoutStage d3d12InitState{};
    bool canSplitD3D12Init = false;
    if (currentDevice && device.GetBackend() == RHIType::Direct3D12 &&
        request.after.layout != nri::Layout::UNDEFINED &&
        request.after.layout != nri::Layout::COPY_DESTINATION) {
        const auto& desc = device.GetNRICore().GetTextureDesc(*request.texture);
        if (desc.usage & nri::TextureUsageBits::COLOR_ATTACHMENT)
            d3d12InitState = {nri::AccessBits::COLOR_ATTACHMENT, nri::Layout::COLOR_ATTACHMENT, nri::StageBits::COLOR_ATTACHMENT};
        else if (desc.usage & nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT)
            d3d12InitState = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT, nri::StageBits::DEPTH_STENCIL_ATTACHMENT};
        canSplitD3D12Init = (d3d12InitState.access != nri::AccessBits::NONE && request.after.layout != d3d12InitState.layout);
    }

    for (auto index : indices) {
        const auto before = state.Textures[index];
        auto after = request.after;
        const bool readOnly = before.layout == after.layout && !Writes(before.access) && !Writes(after.access) &&
            (after.access != nri::AccessBits::NONE || before.access == nri::AccessBits::NONE);
        if (readOnly && before.access != nri::AccessBits::NONE && after.access != nri::AccessBits::NONE) {
            after.access |= before.access; after.stages = MergeReadStages(after.stages, before.stages);
        }
        const bool barrierNeeded = !readOnly && (!SameState(before, after) || Writes(before.access) || Writes(after.access));
        if (barrierNeeded) {
            if (command.m_Generation->InRendering) return false;
            changed = true;
            auto barrier = request;
            barrier.before = before;
            barrier.after = after;
            barrier.mipOffset = static_cast<uint16_t>(index % state.Mips);
            barrier.mipNum = 1;
            barrier.layerOffset = static_cast<uint16_t>((index / state.Mips) % state.Layers);
            barrier.layerNum = wholeVolume ? nri::REMAINING : 1;
            barrier.planes = state.Planes[index / (static_cast<size_t>(state.Mips) * state.Layers)];
            if (canSplitD3D12Init && before.layout == nri::Layout::UNDEFINED) {
                auto initialize = barrier;
                initialize.after = d3d12InitState;
                initBarriers.push_back(initialize);
                barrier.before = d3d12InitState;
            }
            mainBarriers.push_back(barrier);
        }
        changed = changed || !SameState(before, after);
        state.Textures[index] = after;
    }

    auto coalesceAndAppend = [&](std::vector<nri::TextureBarrierDesc>& src) {
        if (src.empty()) return;
        if (src.size() == 1u) {
            barriers.push_back(src[0]);
            return;
        }
        auto sameTransition = [](const nri::TextureBarrierDesc& a, const nri::TextureBarrierDesc& b) {
            return a.planes == b.planes &&
                   SameState(a.before, b.before) &&
                   SameState(a.after, b.after) &&
                   a.srcQueue == b.srcQueue && a.dstQueue == b.dstQueue;
        };
        // First merge contiguous mips per (plane, layer).
        std::vector<nri::TextureBarrierDesc> mipMerged;
        mipMerged.reserve(src.size());
        for (const auto& b : src) {
            if (!mipMerged.empty()) {
                auto& prev = mipMerged.back();
                if (sameTransition(prev, b) &&
                    prev.layerOffset == b.layerOffset && prev.layerNum == b.layerNum &&
                    static_cast<uint32_t>(prev.mipOffset) + prev.mipNum == b.mipOffset) {
                    prev.mipNum = static_cast<uint16_t>(prev.mipNum + b.mipNum);
                    continue;
                }
            }
            mipMerged.push_back(b);
        }
        // Then merge contiguous layers with identical (plane, mip span, before, after).
        std::vector<nri::TextureBarrierDesc> layerMerged;
        layerMerged.reserve(mipMerged.size());
        for (const auto& b : mipMerged) {
            if (!layerMerged.empty() && !wholeVolume) {
                auto& prev = layerMerged.back();
                if (sameTransition(prev, b) &&
                    prev.mipOffset == b.mipOffset && prev.mipNum == b.mipNum &&
                    prev.layerNum != nri::REMAINING && b.layerNum != nri::REMAINING &&
                    static_cast<uint32_t>(prev.layerOffset) + prev.layerNum == b.layerOffset) {
                    prev.layerNum = static_cast<uint16_t>(prev.layerNum + b.layerNum);
                    continue;
                }
            }
            layerMerged.push_back(b);
        }
        // Also merge identical plane transitions when mip/layer spans match and planes differ.
        std::vector<nri::TextureBarrierDesc> planeMerged;
        planeMerged.reserve(layerMerged.size());
        for (const auto& b : layerMerged) {
            auto found = std::find_if(planeMerged.begin(), planeMerged.end(), [&](const nri::TextureBarrierDesc& prev) {
                return SameState(prev.before, b.before) && SameState(prev.after, b.after) &&
                       prev.srcQueue == b.srcQueue && prev.dstQueue == b.dstQueue &&
                       prev.mipOffset == b.mipOffset && prev.mipNum == b.mipNum &&
                       prev.layerOffset == b.layerOffset && prev.layerNum == b.layerNum;
            });
            if (found != planeMerged.end()) {
                found->planes = static_cast<nri::PlaneBits>(static_cast<uint8_t>(found->planes) | static_cast<uint8_t>(b.planes));
            } else {
                planeMerged.push_back(b);
            }
        }
        barriers.insert(barriers.end(), planeMerged.begin(), planeMerged.end());
    };

    coalesceAndAppend(initBarriers);
    coalesceAndAppend(mainBarriers);
    if (changed) ++state.Version;
    return true;
}
bool RHIResourceService::NeedsGraphicsQueueTransition(const void* commands, nri::Texture* texture,
    uint16_t mipOffset, uint16_t mipNum, uint16_t layerOffset, uint16_t layerNum,
    nri::PlaneBits planes, nri::Layout targetLayout) const {
    if (!texture) return false;
    auto command = AcquireNative(commands);
    auto resource = AcquireNative(texture);
    if (!command.IsLive() || !resource.IsLive() || !resource.m_Generation->State.Defined) return false;
    auto* target = resource.m_Generation.get();
    const RHITrackedState* statePtr = &target->State;
    if (const auto found = command.m_Generation->PendingStates.find(target);
        found != command.m_Generation->PendingStates.end()) {
        statePtr = &found->second.State;
    }
    std::vector<size_t> indices;
    if (!TextureRange(*statePtr, mipOffset, mipNum, layerOffset, layerNum, planes, indices)) return false;

    auto& device = RHIDevice::Get();
    const bool currentDevice = device.IsNativeReady() && resource.GetHandle().Epoch == device.GetEpoch();
    bool d3d12NeedsInitOnGraphics = false;
    if (currentDevice && device.GetBackend() == RHIType::Direct3D12 &&
        targetLayout != nri::Layout::UNDEFINED && targetLayout != nri::Layout::COPY_DESTINATION) {
        const auto& desc = device.GetNRICore().GetTextureDesc(*texture);
        if (desc.usage & (nri::TextureUsageBits::COLOR_ATTACHMENT | nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT)) {
            if (desc.usage & nri::TextureUsageBits::COLOR_ATTACHMENT) {
                d3d12NeedsInitOnGraphics = (targetLayout != nri::Layout::COLOR_ATTACHMENT);
            } else {
                d3d12NeedsInitOnGraphics = (targetLayout != nri::Layout::DEPTH_STENCIL_ATTACHMENT);
            }
        }
    }

    auto isGraphicsOnlyLayout = [](nri::Layout l) {
        switch (l) {
            case nri::Layout::COLOR_ATTACHMENT:
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT:
            case nri::Layout::DEPTH_READONLY_STENCIL_ATTACHMENT:
            case nri::Layout::DEPTH_ATTACHMENT_STENCIL_READONLY:
            case nri::Layout::DEPTH_STENCIL_READONLY:
            case nri::Layout::SHADING_RATE_ATTACHMENT:
            case nri::Layout::INPUT_ATTACHMENT:
            case nri::Layout::RESOLVE_SOURCE:
            case nri::Layout::RESOLVE_DESTINATION:
            case nri::Layout::PRESENT:
                return true;
            default:
                return false;
        }
    };

    for (size_t idx : indices) {
        const auto beforeLayout = statePtr->Textures[idx].layout;
        if (beforeLayout == targetLayout) continue;
        if (isGraphicsOnlyLayout(beforeLayout)) return true;
        if (d3d12NeedsInitOnGraphics && beforeLayout == nri::Layout::UNDEFINED) return true;
    }
    return false;
}
bool RHIResourceService::BuildBufferBarrier(const void* commands, const nri::BufferBarrierDesc& request,
    std::vector<nri::BufferBarrierDesc>& barriers) {
    auto command = AcquireNative(commands), resource = AcquireNative(request.buffer);
    if (!RHIRecordingState::IsRecordingLease(command) || !resource.IsLive() || !resource.m_Generation->State.Defined || resource.m_Generation->State.Texture) return false;
    if (!RHIRecordingState::ValidateAccessResolved(command, resource, request.after.access, nri::Layout::UNDEFINED)) return false;
    auto* target = resource.m_Generation.get();
    auto& pending = command.m_Generation->PendingStates;
    auto found = pending.find(target);
    if (found == pending.end()) found = pending.emplace(target, RHIPendingState{resource, target->State.Version, target->State}).first;
    auto& state = found->second.State;
    auto after = request.after;
    const bool hostBefore = state.Buffer.access & (nri::AccessBits::HOST_WRITE | nri::AccessBits::HOST_READ);
    if (after.access & (nri::AccessBits::HOST_WRITE | nri::AccessBits::HOST_READ)) return false;
    const bool reads = !hostBefore && !Writes(state.Buffer.access) && !Writes(after.access) &&
        (after.access != nri::AccessBits::NONE || state.Buffer.access == nri::AccessBits::NONE);
    const nri::StageBits prevStages = state.Buffer.stages;
    const bool stageWidened = reads && state.Buffer.access != nri::AccessBits::NONE &&
        after.access != nri::AccessBits::NONE && prevStages != nri::StageBits::ALL &&
        (request.after.stages == nri::StageBits::ALL ||
         (static_cast<uint32_t>(request.after.stages) & ~static_cast<uint32_t>(prevStages)) != 0u);
    if (reads && state.Buffer.access != nri::AccessBits::NONE && after.access != nri::AccessBits::NONE) {
        after.access |= state.Buffer.access; after.stages = MergeReadStages(after.stages, state.Buffer.stages);
    }
    const auto& device = RHIDevice::Get();
    const bool fixedHost = device.IsNativeReady() && resource.GetHandle().Epoch == device.GetEpoch() &&
        device.GetBackend() == RHIType::Direct3D12 && state.HostAccess != nri::AccessBits::NONE;
    if (fixedHost && ((state.HostAccess == nri::AccessBits::HOST_READ && after.access != nri::AccessBits::COPY_DESTINATION && after.access != nri::AccessBits::NONE) ||
        (state.HostAccess == nri::AccessBits::HOST_WRITE && Writes(after.access)))) return false;
    if (fixedHost && Writes(after.access) && command.m_Generation->InRendering) return false;
    const bool needReadStageSync = stageWidened && !command.m_Generation->InRendering &&
        (request.after.stages == nri::StageBits::ALL);
    const bool barrierNeeded = !fixedHost && !hostBefore &&
        (needReadStageSync || (!reads && (!SameState(state.Buffer, after) || Writes(after.access))));
    if (barrierNeeded) {
        if (command.m_Generation->InRendering) return false;
        auto barrier = request;
        if (needReadStageSync) {
            barrier.before = { nri::AccessBits::NONE, prevStages };
            barrier.after = { request.after.access, request.after.stages };
        } else {
            barrier.before = state.Buffer;
            barrier.after = after;
        }
        barriers.push_back(barrier);
    }
    if (!SameState(state.Buffer, after) || barrierNeeded) {
        ++state.Version;
    }
    // Host access is completed/flushed before submission. Pinned NRI forbids
    // HOST access masks in buffer barriers; the submission provides visibility.
    state.Buffer = after;
    return true;
}
bool RHIResourceService::ValidateBufferReadyForAccess(const void* commands, const void* bufferAlias, nri::AccessBits requiredAccess) {
    auto command = AcquireNative(commands);
    auto resource = AcquireNative(bufferAlias);
    if (!RHIRecordingState::IsRecordingLease(command) || !RHIRecordingState::HasValidatorLease(command) || !resource.IsLive() ||
        !resource.m_Generation->State.Defined || resource.m_Generation->State.Texture) {
        RHIRecordingState::AbandonCommand(command);
        return false;
    }
    if (!RHIRecordingState::ValidateAccessResolved(command, resource, requiredAccess, nri::Layout::UNDEFINED)) {
        return false;
    }
    auto* target = resource.m_Generation.get();
    const auto& pending = command.m_Generation->PendingStates;
    const auto found = pending.find(target);
    const nri::AccessStage current = (found != pending.end()) ? found->second.State.Buffer : target->State.Buffer;
    const bool ok = (static_cast<uint32_t>(current.access) & static_cast<uint32_t>(requiredAccess)) ==
                    static_cast<uint32_t>(requiredAccess) &&
                    (Writes(requiredAccess) || !Writes(current.access));
    if (!ok) {
        EndRecording(commands, false);
        return false;
    }
    return true;
}
std::shared_ptr<RHIStateSubmission> RHIResourceService::PrepareSubmissionStates(const void* const* commands, uint32_t count) const {
    if (!IsOwnerThread()) return {};
    auto result = std::make_shared<RHIStateSubmission>();
    if (count == 1u) {
        auto command = AcquireNative(commands[0]);
        if (!command.IsLive()) return {};
        const auto& pendingStates = command.m_Generation->PendingStates;
        result->Published.reserve(pendingStates.size());
        for (const auto& [target, pending] : pendingStates) {
            if (!pending.Resource.IsLive() || pending.BaseVersion != target->State.Version) return {};
            result->Published.push_back(pending);
        }
        return result;
    }
    std::unordered_map<RHIResourceGeneration*, size_t> predicted;
    for (uint32_t i = 0; i < count; ++i) {
        auto command = AcquireNative(commands[i]); if (!command.IsLive()) return {};
        for (const auto& [target, pending] : command.m_Generation->PendingStates) {
            auto it = predicted.find(target);
            const auto version = it == predicted.end() ? target->State.Version : result->Published[it->second].State.Version;
            if (!pending.Resource.IsLive() || pending.BaseVersion != version) return {};
            if (it == predicted.end()) { predicted[target] = result->Published.size(); result->Published.push_back(pending); }
            else result->Published[it->second] = pending;
        }
    }
    return result;
}
void RHIResourceService::CommitSubmissionStates(const std::shared_ptr<RHIStateSubmission>& submission) {
    if (!submission || !IsOwnerThread()) return;
    for (auto& pending : submission->Published) pending.Resource.m_Generation->State = std::move(pending.State);
}
std::vector<nri::Texture*> RHIResourceService::GetPinnedTextures(const RHIRecordingLease& pins) const {
    std::vector<nri::Texture*> textures;
    if (!IsOwnerThread() || pins.Empty()) return textures;
    // Texture aliases include views. The native texture is the first published
    // alias, retained explicitly in generation metadata below.
    for (const auto& resource : pins.m_State->Resources)
        if (resource.IsLive() && resource.m_Generation->State.Texture && resource.m_Generation->NativeTexture)
            textures.push_back(resource.m_Generation->NativeTexture);
    return textures;
}
std::vector<nri::Buffer*> RHIResourceService::GetPinnedBuffers(const RHIRecordingLease& pins) const {
    std::vector<nri::Buffer*> buffers;
    if (!IsOwnerThread() || pins.Empty()) return buffers;
    for (const auto& resource : pins.m_State->Resources)
        if (resource.IsLive() && resource.m_Generation->State.Defined && !resource.m_Generation->State.Texture && resource.m_Generation->NativeBuffer)
            buffers.push_back(resource.m_Generation->NativeBuffer);
    return buffers;
}
nri::Texture* RHIResourceService::GetTextureForAlias(const void* alias) const {
    auto resource = AcquireNative(alias);
    return resource.IsLive() ? resource.m_Generation->NativeTexture : nullptr;
}
nri::Buffer* RHIResourceService::GetBufferForAlias(const void* alias) const {
    auto resource = AcquireNative(alias);
    return resource.IsLive() ? resource.m_Generation->NativeBuffer : nullptr;
}

    RHIResourceLease AcquireRHIResource(const void* native) { return RHIDevice::Get().GetResources().AcquireNative(native); }
}
