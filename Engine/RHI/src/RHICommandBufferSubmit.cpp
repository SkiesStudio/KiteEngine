#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIStreamer.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#if defined(_WIN32)
#include <d3d12.h>
#endif

namespace Kite::RHI {
    void RHICommandBuffer::BeginRendering(const nri::RenderingDesc& renderingDesc) {
        if (!CanRecord()) return;
        auto retainAttachment = [&](const nri::AttachmentDesc& attachment) {
            return RetainNative(attachment.descriptor) && RetainNative(attachment.resolveDst);
        };
        if (renderingDesc.colorNum && !renderingDesc.colors) return;
        for (uint32_t i = 0; i < renderingDesc.colorNum; ++i) if (!retainAttachment(renderingDesc.colors[i])) return;
        if (!retainAttachment(renderingDesc.depth) || !retainAttachment(renderingDesc.stencil) || !RetainNative(renderingDesc.shadingRate)) return;
        auto& resources = RHIDevice::Get().GetResources();
        m_ScratchBarrierGroup.Clear();
        for (uint32_t i = 0; i < renderingDesc.colorNum; ++i) {
            if (auto* texture = resources.GetTextureForAlias(renderingDesc.colors[i].descriptor))
                m_ScratchBarrierGroup.AddTexture(texture, RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
            if (auto* texture = resources.GetTextureForAlias(renderingDesc.colors[i].resolveDst))
                m_ScratchBarrierGroup.AddTexture(texture, RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
        }
        if (auto* texture = resources.GetTextureForAlias(renderingDesc.depth.descriptor))
            m_ScratchBarrierGroup.AddTexture(texture, RHIResourceLayout::Undefined, RHIResourceLayout::DepthStencilWrite);
        if (!m_ScratchBarrierGroup.IsEmpty()) {
            PipelineBarrier(m_ScratchBarrierGroup);
        }
        if (!CanRecord()) return;
        if (!RHIDevice::Get().GetResources().SetRendering(m_CommandBuffer, true)) return;
        RHIDevice::Get().GetNRICore().CmdBeginRendering(*m_CommandBuffer, renderingDesc);
    }

    void RHICommandBuffer::EndRendering() {
        if (!CanRecord()) return;
        if (!RHIDevice::Get().GetResources().SetRendering(m_CommandBuffer, false)) return;
        RHIDevice::Get().GetNRICore().CmdEndRendering(*m_CommandBuffer);
    }

    void RHICommandBuffer::ClearAttachments(const nri::ClearAttachmentDesc* clearDescs, uint32_t clearDescNum, const nri::Rect* rects, uint32_t rectNum) {
        if (!CanRecord() || !clearDescs || clearDescNum == 0) return;
        RHIDevice::Get().GetNRICore().CmdClearAttachments(*m_CommandBuffer, clearDescs, clearDescNum, rects, rectNum);
    }

    void RHICommandBuffer::ResolveTexture(nri::Texture* dstTexture, const nri::Texture* srcTexture, nri::ResolveOp resolveOp) {
        if (!CanRecord() || !dstTexture || !srcTexture) return;
        if (!RetainNative(dstTexture) || !RetainNative(srcTexture)) return;
        TransitionTexture(dstTexture, RHIResourceLayout::Undefined, RHIResourceLayout::ResolveDest);
        TransitionTexture(const_cast<nri::Texture*>(srcTexture), RHIResourceLayout::Undefined, RHIResourceLayout::ResolveSource);
        if (!CanRecord()) return;
        RHIDevice::Get().GetNRICore().CmdResolveTexture(*m_CommandBuffer, *dstTexture, nullptr, *srcTexture, nullptr, resolveOp);
    }

    void RHICommandBuffer::Draw(const nri::DrawDesc& drawDesc) {
        if (!CanRecord()) return;
        RHIDevice::Get().GetNRICore().CmdDraw(*m_CommandBuffer, drawDesc);
        ++m_Counters.DrawCalls;
        const uint64_t instances = drawDesc.instanceNum > 0u ? static_cast<uint64_t>(drawDesc.instanceNum) : 1ull;
        const uint64_t primitives = static_cast<uint64_t>(drawDesc.vertexNum / 3u) * instances;
        m_Counters.TrianglesSubmitted += primitives;
        m_Counters.PrimitivesSubmitted += primitives;
    }

    void RHICommandBuffer::Draw(uint32_t vertexNum, uint32_t instanceNum, uint32_t baseVertex, uint32_t baseInstance) {
        nri::DrawDesc desc = {};
        desc.vertexNum = vertexNum;
        desc.instanceNum = instanceNum;
        desc.baseVertex = baseVertex;
        desc.baseInstance = baseInstance;
        Draw(desc);
    }

    void RHICommandBuffer::DrawIndexed(const nri::DrawIndexedDesc& drawIndexedDesc) {
        if (!CanRecord()) return;
        RHIDevice::Get().GetNRICore().CmdDrawIndexed(*m_CommandBuffer, drawIndexedDesc);
        ++m_Counters.DrawCalls;
        const uint64_t instances = drawIndexedDesc.instanceNum > 0u ? static_cast<uint64_t>(drawIndexedDesc.instanceNum) : 1ull;
        const uint64_t primitives = static_cast<uint64_t>(drawIndexedDesc.indexNum / 3u) * instances;
        m_Counters.TrianglesSubmitted += primitives;
        m_Counters.PrimitivesSubmitted += primitives;
    }

    void RHICommandBuffer::DrawIndexed(uint32_t indexNum, uint32_t instanceNum, uint32_t baseIndex, int32_t baseVertex, uint32_t baseInstance) {
        nri::DrawIndexedDesc desc = {};
        desc.indexNum = indexNum;
        desc.instanceNum = instanceNum;
        desc.baseIndex = baseIndex;
        desc.baseVertex = baseVertex;
        desc.baseInstance = baseInstance;
        DrawIndexed(desc);
    }

    void RHICommandBuffer::Dispatch(const nri::DispatchDesc& dispatchDesc) {
        if (!CanRecord()) return;
        RHIDevice::Get().GetNRICore().CmdDispatch(*m_CommandBuffer, dispatchDesc);
        ++m_Counters.Dispatches;
    }

    void RHICommandBuffer::Dispatch(uint32_t x, uint32_t y, uint32_t z) {
        nri::DispatchDesc desc = {};
        desc.workGroupNumX = x;
        desc.workGroupNumY = y;
        desc.workGroupNumZ = z;
        Dispatch(desc);
    }

    void RHICommandBuffer::DrawIndirect(const nri::Buffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride, const nri::Buffer* countBuffer, uint64_t countBufferOffset) {
        if (!CanRecord() || drawNum == 0) return;
        if (!RetainNative(&buffer) || !RetainNative(countBuffer)) return;
        TransitionBuffer(const_cast<nri::Buffer*>(&buffer), RHIAccess::None, RHIAccess::ArgumentBuffer);
        if (countBuffer) TransitionBuffer(const_cast<nri::Buffer*>(countBuffer), RHIAccess::None, RHIAccess::ArgumentBuffer);
        if (!CanRecord()) return;
        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();
        if (core.CmdDrawIndirect) {
            core.CmdDrawIndirect(*m_CommandBuffer, buffer, offset, drawNum, stride, countBuffer, countBufferOffset);
            ++m_Counters.DrawCalls;
            ++m_Counters.IndirectDrawCalls;
        }
    }

    void RHICommandBuffer::DrawIndirect(const RHIBuffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride, const RHIBuffer* countBuffer, uint64_t countBufferOffset) {
        if (!buffer.GetNative()) return;
        DrawIndirect(*buffer.GetNative(), offset, drawNum, stride, countBuffer ? countBuffer->GetNative() : nullptr, countBufferOffset);
    }

    void RHICommandBuffer::DrawIndirect(const RHIStreamedBuffer& streamBuffer, uint32_t drawNum, uint32_t stride) {
        if (!streamBuffer.Buffer) return;
        DrawIndirect(*streamBuffer.Buffer, streamBuffer.Offset, drawNum, stride);
    }

    void RHICommandBuffer::DrawIndexedIndirect(const nri::Buffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride, const nri::Buffer* countBuffer, uint64_t countBufferOffset) {
        if (!CanRecord() || drawNum == 0) return;
        if (!RetainNative(&buffer) || !RetainNative(countBuffer)) return;
        TransitionBuffer(const_cast<nri::Buffer*>(&buffer), RHIAccess::None, RHIAccess::ArgumentBuffer);
        if (countBuffer) TransitionBuffer(const_cast<nri::Buffer*>(countBuffer), RHIAccess::None, RHIAccess::ArgumentBuffer);
        if (!CanRecord()) return;
        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();
        if (core.CmdDrawIndexedIndirect) {
            core.CmdDrawIndexedIndirect(*m_CommandBuffer, buffer, offset, drawNum, stride, countBuffer, countBufferOffset);
            ++m_Counters.DrawCalls;
            ++m_Counters.IndirectDrawCalls;
        }
    }

    void RHICommandBuffer::DrawIndexedIndirect(const RHIBuffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride, const RHIBuffer* countBuffer, uint64_t countBufferOffset) {
        if (!buffer.GetNative()) return;
        DrawIndexedIndirect(*buffer.GetNative(), offset, drawNum, stride, countBuffer ? countBuffer->GetNative() : nullptr, countBufferOffset);
    }

    void RHICommandBuffer::DrawIndexedIndirect(const RHIStreamedBuffer& streamBuffer, uint32_t drawNum, uint32_t stride) {
        if (!streamBuffer.Buffer) return;
        DrawIndexedIndirect(*streamBuffer.Buffer, streamBuffer.Offset, drawNum, stride);
    }

    void RHICommandBuffer::DispatchIndirect(const nri::Buffer& buffer, uint64_t offset) {
        if (!CanRecord()) return;
        if (!RetainNative(&buffer)) return;
        TransitionBuffer(const_cast<nri::Buffer*>(&buffer), RHIAccess::None, RHIAccess::ArgumentBuffer);
        if (!CanRecord()) return;
        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();
        if (core.CmdDispatchIndirect) {
            core.CmdDispatchIndirect(*m_CommandBuffer, buffer, offset);
            ++m_Counters.Dispatches;
        }
    }

    void RHICommandBuffer::DispatchIndirect(const RHIBuffer& buffer, uint64_t offset) {
        if (!buffer.GetNative()) return;
        DispatchIndirect(*buffer.GetNative(), offset);
    }

    void RHICommandBuffer::DispatchIndirect(const RHIStreamedBuffer& streamBuffer) {
        if (!streamBuffer.Buffer) return;
        DispatchIndirect(*streamBuffer.Buffer, streamBuffer.Offset);
    }

    bool RHICommandBuffer::DrawMeshTasks(uint32_t x, uint32_t y, uint32_t z) {
        const auto& device = RHIDevice::Get();
        if (!CanRecord() || !device.GetCapabilities().SupportsMeshShaderInterface || !x || !y || !z) return false;

        // Use the common dispatch domain for pipelines with and without a task stage.
        const auto& stages = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).shaderStage;
        if (x > (std::min)(stages.task.dispatchMaxDim[0], stages.mesh.dispatchMaxDim[0]) ||
            y > (std::min)(stages.task.dispatchMaxDim[1], stages.mesh.dispatchMaxDim[1]) ||
            z > (std::min)(stages.task.dispatchMaxDim[2], stages.mesh.dispatchMaxDim[2])) return false;
        const uint64_t maxGroups = (std::min)(stages.task.dispatchWorkGroupMaxNum, stages.mesh.dispatchWorkGroupMaxNum);
        if (static_cast<uint64_t>(x) * y > maxGroups / z) return false;

        device.GetNRIMeshShader().CmdDrawMeshTasks(*m_CommandBuffer, { x, y, z });
        ++m_Counters.DrawCalls;
        return true;
    }

    namespace {
        bool ValidateAndRetainIndirectDraw(nri::CommandBuffer* commandBuffer,
                                           RHICommandBuffer& owner,
                                           const RHIBuffer& argBuffer,
                                           uint64_t argOffset,
                                           uint32_t maxDrawNum,
                                           uint32_t stride,
                                           uint32_t commandSize,
                                           const RHIBuffer* countBuffer,
                                           uint64_t countOffset) {
            auto& rhiDevice = RHIDevice::Get();
            const auto& caps = rhiDevice.GetCapabilities();
            if (!argBuffer.IsValid() || !argBuffer.GetNative() ||
                (argOffset % 4u) != 0 || (stride % 4u) != 0 || stride < commandSize) {
                return false;
            }
            if (caps.MaxDrawIndirectCount > 0 && maxDrawNum > caps.MaxDrawIndirectCount) {
                return false;
            }
            const uint64_t requiredBytes = maxDrawNum == 0
                ? 0ull
                : static_cast<uint64_t>(commandSize) +
                      static_cast<uint64_t>(maxDrawNum - 1u) * static_cast<uint64_t>(stride);
            if (argOffset > argBuffer.GetSize() || requiredBytes > argBuffer.GetSize() - argOffset) {
                return false;
            }
            if (countBuffer) {
                if (!caps.SupportsDrawIndirectCount || !countBuffer->IsValid() || !countBuffer->GetNative() ||
                    (countOffset % 4u) != 0 || countOffset > countBuffer->GetSize() ||
                    sizeof(uint32_t) > countBuffer->GetSize() - countOffset) {
                    return false;
                }
            }
            if (maxDrawNum == 0) {
                return true;
            }
            auto& resources = rhiDevice.GetResources();
            if (!resources.ValidateBufferReadyForAccess(commandBuffer, argBuffer.GetNative(), nri::AccessBits::ARGUMENT_BUFFER)) {
                return false;
            }
            if (countBuffer &&
                !resources.ValidateBufferReadyForAccess(commandBuffer, countBuffer->GetNative(), nri::AccessBits::ARGUMENT_BUFFER)) {
                return false;
            }
            if (!owner.KeepAlive(argBuffer.AcquireLease())) return false;
            if (countBuffer && !owner.KeepAlive(countBuffer->AcquireLease())) return false;
            return true;
        }
    } // namespace

    bool RHICommandBuffer::RecordDrawIndirect(const RHIBuffer& argBuffer, uint64_t argOffset, uint32_t maxDrawNum,
                                              uint32_t stride, const RHIBuffer* countBuffer, uint64_t countOffset) {
        if (!CanRecord()) return false;
        if (!ValidateAndRetainIndirectDraw(m_CommandBuffer, *this, argBuffer, argOffset, maxDrawNum,
                                           stride, sizeof(nri::DrawDesc), countBuffer, countOffset)) {
            return false;
        }
        if (maxDrawNum == 0) return true;
        const auto& core = RHIDevice::Get().GetNRICore();
        if (!core.CmdDrawIndirect) return false;
        core.CmdDrawIndirect(*m_CommandBuffer, *argBuffer.GetNative(), argOffset, maxDrawNum, stride,
                             countBuffer ? countBuffer->GetNative() : nullptr, countOffset);
        ++m_Counters.DrawCalls;
        ++m_Counters.IndirectDrawCalls;
        return true;
    }

    bool RHICommandBuffer::RecordDrawIndexedIndirect(const RHIBuffer& argBuffer, uint64_t argOffset, uint32_t maxDrawNum,
                                                     uint32_t stride, const RHIBuffer* countBuffer, uint64_t countOffset) {
        if (!CanRecord()) return false;
        if (!ValidateAndRetainIndirectDraw(m_CommandBuffer, *this, argBuffer, argOffset, maxDrawNum,
                                           stride, sizeof(nri::DrawIndexedDesc), countBuffer, countOffset)) {
            return false;
        }
        if (maxDrawNum == 0) return true;
        const auto& core = RHIDevice::Get().GetNRICore();
        if (!core.CmdDrawIndexedIndirect) return false;
        core.CmdDrawIndexedIndirect(*m_CommandBuffer, *argBuffer.GetNative(), argOffset, maxDrawNum, stride,
                                    countBuffer ? countBuffer->GetNative() : nullptr, countOffset);
        ++m_Counters.DrawCalls;
        ++m_Counters.IndirectDrawCalls;
        return true;
    }

    bool RHICommandBuffer::DrawMeshTasksIndirect(const RHIBuffer& argBuffer, uint64_t argOffset, uint32_t maxDrawNum,
                                                 uint32_t stride, const RHIBuffer* countBuffer, uint64_t countOffset) {
        if (!CanRecord()) return false;
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.GetCapabilities().SupportsMeshShaderInterface) return false;
        if (!ValidateAndRetainIndirectDraw(m_CommandBuffer, *this, argBuffer, argOffset, maxDrawNum,
                                           stride, sizeof(nri::DrawMeshTasksDesc), countBuffer, countOffset)) {
            return false;
        }
        if (maxDrawNum == 0) return true;
        const auto& meshShader = rhiDevice.GetNRIMeshShader();
        meshShader.CmdDrawMeshTasksIndirect(*m_CommandBuffer, *argBuffer.GetNative(), argOffset, maxDrawNum, stride,
                                            countBuffer ? countBuffer->GetNative() : nullptr, countOffset);
        ++m_Counters.DrawCalls;
        ++m_Counters.IndirectDrawCalls;
        return true;
    }

    bool RHICommandBuffer::RecordDispatchIndirect(const RHIBuffer& argBuffer, uint64_t argOffset) {
        if (!CanRecord()) return false;
        auto& rhiDevice = RHIDevice::Get();
        if (!argBuffer.IsValid() || !argBuffer.GetNative() || (argOffset % 4u) != 0 ||
            argOffset > argBuffer.GetSize() || sizeof(nri::DispatchDesc) > argBuffer.GetSize() - argOffset) {
            return false;
        }
        if (!rhiDevice.GetResources().ValidateBufferReadyForAccess(m_CommandBuffer, argBuffer.GetNative(), nri::AccessBits::ARGUMENT_BUFFER)) {
            return false;
        }
        if (!KeepAlive(argBuffer.AcquireLease())) return false;
        const auto& core = rhiDevice.GetNRICore();
        if (!core.CmdDispatchIndirect) return false;
        core.CmdDispatchIndirect(*m_CommandBuffer, *argBuffer.GetNative(), argOffset);
        ++m_Counters.Dispatches;
        return true;
    }

    bool RHICommandBuffer::Submit(nri::Queue* queue, nri::Fence* waitFence, uint64_t waitValue, nri::Fence* signalFence, uint64_t signalValue) {
        if (!IsExecutable() || m_IsRecording) return false;
        const nri::CommandBuffer* commands = m_CommandBuffer;
        return SubmitBatch(&commands, 1, queue ? queue : m_Queue, waitFence, waitValue, signalFence, signalValue);
    }

    bool RHICommandBuffer::SubmitAsync(RHICompletionToken& outToken, nri::Queue* queue) {
        outToken = {};
        if (!IsExecutable() || m_IsRecording || !m_CommandBuffer) return false;
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanSubmit()) return false;
        nri::Queue* targetQueue = queue ? queue : (m_Queue ? m_Queue : rhiDevice.GetGraphicsQueue());
        if (!targetQueue) return false;
        const nri::CommandBuffer* commands = m_CommandBuffer;
        nri::QueueSubmitDesc submitDesc = {};
        submitDesc.commandBuffers = &commands;
        submitDesc.commandBufferNum = 1;
        return rhiDevice.Submit(submitDesc, targetQueue, &outToken);
    }

    bool RHICommandBuffer::SubmitBatch(const std::vector<RHICommandBuffer*>& commandBuffers,
                                       nri::Queue* queue,
                                       nri::Fence* waitFence, uint64_t waitValue,
                                       nri::Fence* signalFence, uint64_t signalValue) {
        if (commandBuffers.empty()) return true;

        std::vector<const nri::CommandBuffer*> nativeCmdBuffers;
        nativeCmdBuffers.reserve(commandBuffers.size());
        for (const auto* cb : commandBuffers) {
            if (!cb || !cb->IsValid() || cb->IsRecording() || !cb->IsExecutable()) return false;
            nativeCmdBuffers.push_back(cb->GetNative());
        }
        if (nativeCmdBuffers.empty()) return true;

        return SubmitBatch(nativeCmdBuffers.data(), static_cast<uint32_t>(nativeCmdBuffers.size()),
                           queue, waitFence, waitValue, signalFence, signalValue);
    }

    bool RHICommandBuffer::SubmitBatch(const nri::CommandBuffer* const* commandBuffers, uint32_t count,
                                       nri::Queue* queue,
                                       nri::Fence* waitFence, uint64_t waitValue,
                                       nri::Fence* signalFence, uint64_t signalValue) {
        if (!count) return true;
        if (!commandBuffers) return false;
        for (uint32_t i = 0; i < count; ++i) if (!commandBuffers[i]) return false;
        if (!RHIDevice::Get().CanSubmit()) return false;

        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();
        if (!queue) {
            queue = rhiDevice.GetGraphicsQueue();
        }
        if (!queue || !core.QueueSubmit) return false;

        nri::FenceSubmitDesc waitDesc = {};
        if (waitFence) {
            waitDesc.fence = waitFence;
            waitDesc.value = waitValue;
            waitDesc.stages = nri::StageBits::ALL;
        }

        nri::FenceSubmitDesc signalDesc = {};
        if (signalFence) {
            signalDesc.fence = signalFence;
            signalDesc.value = signalValue;
            signalDesc.stages = nri::StageBits::ALL;
        }

        nri::QueueSubmitDesc submitDesc = {};
        submitDesc.commandBuffers = commandBuffers;
        submitDesc.commandBufferNum = count;
        if (waitFence) {
            submitDesc.waitFences = &waitDesc;
            submitDesc.waitFenceNum = 1;
        }
        if (signalFence) {
            submitDesc.signalFences = &signalDesc;
            submitDesc.signalFenceNum = 1;
        }

        return rhiDevice.Submit(submitDesc, queue);
    }

    bool RHICommandBuffer::Reset(bool waitForIdle) {
        if (!IsValid() || !m_CommandAllocator) return false;
        auto& rhiDevice = RHIDevice::Get();
        if (rhiDevice.GetResources().HasAccessValidator(m_CommandBuffer)) return false;
        if (!rhiDevice.CanSubmit()) return false;

        const auto& core = rhiDevice.GetNRICore();
        if (waitForIdle && !rhiDevice.WaitIdle()) return false;
        if (!waitForIdle && rhiDevice.GetResources().IsInUse(m_Lease)) {
            rhiDevice.PollCompletedSubmissions();
            if (rhiDevice.GetResources().IsInUse(m_Lease)) return false;
        }
        if (m_NeedsRecreation) {
            const bool initialized = m_OwnsAllocator ? Init(m_Queue) : Init(m_CommandAllocator);
            if (!initialized) return false;
        }
        if (m_OwnsAllocator && core.ResetCommandAllocator) {
            core.ResetCommandAllocator(*m_CommandAllocator);
        }
        rhiDevice.GetResources().AbandonRecording(m_CommandBuffer);
        rhiDevice.GetResources().CollectAfterDrain();
        m_IsRecording = false;
        m_IsExecutable = false;
        return true;
    }

}
