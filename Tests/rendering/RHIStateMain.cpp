#include "RenderTestCommon.hpp"
#include <Kite/Log.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIParallelRecording.hpp>
#include <cmath>
#include <cstring>

using namespace Kite;
using namespace Kite::RHI;

static bool Policy() {
    RHIResourceService resources;
    RENDER_CHECK(resources.Open({}), "open state policy owner");
    int textureAlias, commandAlias, otherAlias;
    auto owner = resources.Publish(RHIResourceKind::Surface, "external owner", {}, {});
    auto* native = reinterpret_cast<nri::Texture*>(&textureAlias);
    RENDER_CHECK(!resources.ImportTexture(native, {}, 3, 2, nri::PlaneBits::DEPTH, {}), "imports require explicit ownership");
    auto image = resources.ImportTexture(native, owner, 3, 2, nri::PlaneBits::DEPTH | nri::PlaneBits::STENCIL, {});
    auto command = resources.Publish(RHIResourceKind::Commands, "recording", {&commandAlias}, {});
    RENDER_CHECK(image && command && resources.BeginRecording(&commandAlias) && resources.RecordUse(&commandAlias, image), "independent generation state");
    nri::TextureBarrierDesc request{}; request.texture = native; request.mipOffset = 1; request.mipNum = 1;
    request.layerOffset = 1; request.layerNum = 1; request.planes = nri::PlaneBits::DEPTH;
    request.after = {nri::AccessBits::COPY_SOURCE, nri::Layout::COPY_SOURCE, nri::StageBits::COPY};
    std::vector<nri::TextureBarrierDesc> barriers;
    RENDER_CHECK(resources.BuildTextureBarriers(&commandAlias, request, barriers) && barriers.size() == 1 &&
        barriers[0].before.layout == nri::Layout::UNDEFINED, "first use and exact range");
    RENDER_CHECK(resources.GetTextureState(image.GetHandle(), 1, 1, nri::PlaneBits::DEPTH)->layout == nri::Layout::UNDEFINED,
        "recording cannot publish committed state");
    resources.AbandonRecording(&commandAlias);
    RENDER_CHECK(resources.GetTextureState(image.GetHandle(), 1, 1, nri::PlaneBits::DEPTH)->layout == nri::Layout::UNDEFINED,
        "abandon preserves first use");
    RENDER_CHECK(resources.BeginRecording(&commandAlias) && resources.RecordUse(&commandAlias, image), "record replacement");
    barriers.clear();
    RENDER_CHECK(resources.BuildTextureBarriers(&commandAlias, request, barriers) && resources.EndRecording(&commandAlias, true), "executable range");
    const void* commands[] = {&commandAlias};
    auto publication = resources.PrepareSubmissionStates(commands, 1);
    RENDER_CHECK(publication != nullptr, "prepare state publication before native submit");
    resources.CommitSubmissionStates(publication); resources.MarkSubmitted(commands, 1);
    RENDER_CHECK(resources.GetTextureState(image.GetHandle(), 1, 1, nri::PlaneBits::DEPTH)->layout == nri::Layout::COPY_SOURCE &&
        resources.GetTextureState(image.GetHandle(), 1, 1, nri::PlaneBits::STENCIL)->layout == nri::Layout::UNDEFINED &&
        resources.GetTextureState(image.GetHandle(), 0, 1, nri::PlaneBits::DEPTH)->layout == nri::Layout::UNDEFINED &&
        resources.GetTextureState(image.GetHandle(), 1, 0, nri::PlaneBits::DEPTH)->layout == nri::Layout::UNDEFINED,
        "mip, layer and plane states are independent");
    resources.AbandonRecording(&commandAlias);
    RENDER_CHECK(resources.BeginRecording(&commandAlias), "invalid usage fixture");
    request.mipNum = 3;
    RENDER_CHECK(!resources.BuildTextureBarriers(&commandAlias, request, barriers), "reject out of range");
    request.mipNum = 1; request.srcQueue = request.dstQueue = reinterpret_cast<nri::Queue*>(&otherAlias);
    RENDER_CHECK(!resources.BuildTextureBarriers(&commandAlias, request, barriers), "reject unsupported ownership transfer");
    const auto old = image.GetHandle();
    publication.reset(); image.Reset(); resources.AbandonRecording(&commandAlias); resources.CollectAfterDrain();
    auto replacement = resources.ImportTexture(native, owner, 1, 1, nri::PlaneBits::COLOR, {});
    RENDER_CHECK(replacement && !resources.Acquire(old) && replacement.GetHandle() != old &&
        resources.GetTextureState(replacement.GetHandle())->layout == nri::Layout::UNDEFINED, "reused address has fresh generation state");
    int bufferAlias;
    auto buffer = resources.ImportBuffer(reinterpret_cast<nri::Buffer*>(&bufferAlias), owner,
        {nri::AccessBits::NONE, nri::StageBits::NONE});
    RENDER_CHECK(buffer && resources.BeginRecording(&commandAlias) && resources.RecordUse(&commandAlias, buffer), "empty device-buffer access scope");
    nri::BufferBarrierDesc bufferRequest{}; bufferRequest.buffer = reinterpret_cast<nri::Buffer*>(&bufferAlias);
    bufferRequest.after = {nri::AccessBits::SHADER_RESOURCE, nri::StageBits::VERTEX_SHADER};
    std::vector<nri::BufferBarrierDesc> bufferBarriers;
    RENDER_CHECK(resources.BuildBufferBarrier(&commandAlias, bufferRequest, bufferBarriers) && bufferBarriers.empty(), "first read needs no empty-source barrier");
    bufferRequest.after = {nri::AccessBits::SHADER_RESOURCE_STORAGE, nri::StageBits::COMPUTE_SHADER};
    RENDER_CHECK(resources.BuildBufferBarrier(&commandAlias, bufferRequest, bufferBarriers) && bufferBarriers.size() == 1 &&
        bufferBarriers[0].before.stages == nri::StageBits::VERTEX_SHADER, "empty NONE scope cannot contaminate the actual prior reader stage");
    resources.AbandonRecording(&commandAlias);
    RENDER_CHECK(resources.SetBufferState(buffer, {nri::AccessBits::SHADER_RESOURCE, nri::StageBits::ALL}) &&
        resources.BeginRecording(&commandAlias) && resources.RecordUse(&commandAlias, buffer), "broad prior read scope");
    bufferBarriers.clear();
    bufferRequest.after = {nri::AccessBits::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER};
    RENDER_CHECK(resources.BuildBufferBarrier(&commandAlias, bufferRequest, bufferBarriers), "merge a narrower read scope");
    bufferRequest.after = {nri::AccessBits::SHADER_RESOURCE_STORAGE, nri::StageBits::COMPUTE_SHADER};
    RENDER_CHECK(resources.BuildBufferBarrier(&commandAlias, bufferRequest, bufferBarriers) && bufferBarriers.size() == 1 &&
        bufferBarriers[0].before.stages == nri::StageBits::ALL, "ALL must dominate rather than disappear during stage union");
    resources.CloseAfterDrain();
    return true;
}

static bool Native(RHIType backend) {
    auto& device = RHIDevice::Get();
    RHIDeviceDesc init; init.PreferredBackend = backend; init.AllowFallback = false; init.Headless = true;
    init.EnableNRIValidation = true; init.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);
    RENDER_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(), "physical state fixture");
    const auto recordingProbe = ProbeParallelRecording(device.GetCapabilities());
    RENDER_CHECK(recordingProbe.Mode == RHIParallelRecordingMode::PrimaryBatch &&
        recordingProbe.PrimaryBatchSubmission && !recordingProbe.WorkerRecording && !recordingProbe.SecondaryMerge,
        "native probe selects independent primary batch submission");
    RHIPrimaryCommandBatch primaryBatch;
    RENDER_CHECK(primaryBatch.Init(2), "independent primary command batch allocators");
    for (uint32_t i = 0; i < primaryBatch.Size(); ++i) {
        auto* command = primaryBatch.Get(i);
        RENDER_CHECK(command && command->Begin() && command->End(), "record independent primary command buffer");
    }
    RENDER_CHECK(primaryBatch.Submit() && device.WaitIdle(), "submit independent primary command buffers as one batch");
    RENDER_CHECK(primaryBatch.Reset(), "reset independent primary batch after completion");
    for (uint32_t i = 0; i < primaryBatch.Size(); ++i) {
        auto* command = primaryBatch.Get(i);
        RENDER_CHECK(command && command->Begin() && command->End(), "re-record reset primary command buffer");
    }
    RENDER_CHECK(primaryBatch.Submit() && device.WaitIdle(), "resubmit reset primary command batch");
    primaryBatch.Shutdown();

    RHITexture msaa, resolved, depth, depthCopy;
    auto desc = RHITextureDesc::RenderTarget2D(8, 8); desc.SampleCount = 4;
    RENDER_CHECK(msaa.Init(desc) && resolved.Init(RHITextureDesc::RenderTarget2D(8, 8)) &&
        depth.Init(RHITextureDesc::DepthStencil2D(8, 8)) && depthCopy.Init(RHITextureDesc::DepthStencil2D(8, 8)), "color, depth and MSAA generations");
    const auto alignment = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
    auto align = [](uint32_t size, uint32_t step) { return (size + step - 1) / step * step; };
    nri::TextureDataLayoutDesc data{}; data.rowPitch = align(32, alignment.uploadBufferTextureRow);
    data.slicePitch = align(data.rowPitch * 8, alignment.uploadBufferTextureSlice);
    RHIBuffer readback; RHIBufferDesc buffer; buffer.Size = data.slicePitch * 2; buffer.MemoryLocation = RHIMemoryLocation::HostReadback;
    RENDER_CHECK(readback.Init(buffer), "physical readback storage");
    for (int frame = 0; frame < 3; ++frame) {
        RHICommandBuffer commands;
        RENDER_CHECK(commands.Init() && commands.Begin(), "new recording over reused targets");
        nri::AttachmentDesc color{}; color.descriptor = msaa.GetRTV(); color.loadOp = nri::LoadOp::CLEAR; color.storeOp = nri::StoreOp::STORE;
        color.clearValue.color.f = {1, 0, 0, 1};
        nri::RenderingDesc rendering{}; rendering.colors = &color; rendering.colorNum = 1;
        commands.BeginRendering(rendering); commands.EndRendering();
        commands.ResolveTexture(resolved.GetNative(), msaa.GetNative());
        rendering = {}; rendering.depth.descriptor = depth.GetDSV(); rendering.depth.loadOp = nri::LoadOp::CLEAR;
        rendering.depth.storeOp = nri::StoreOp::STORE; rendering.depth.clearValue.depthStencil.depth = 0.25f;
        commands.BeginRendering(rendering); commands.EndRendering();
        commands.CopyTexture(*depthCopy.GetNative(), nullptr, *depth.GetNative(), nullptr);
        nri::TextureRegionDesc region{}; region.width = region.height = 8; region.depth = 1;
        commands.ReadbackTextureToBuffer(*readback.GetNative(), data, *resolved.GetNative(), region);
        auto depthData = data; depthData.offset = data.slicePitch;
        commands.ReadbackTextureToBuffer(*readback.GetNative(), depthData, *depthCopy.GetNative(), region);
        RENDER_CHECK(commands.End() && commands.Submit() && device.WaitIdle(), "submit repeated color, depth copy and MSAA resolve");
        auto* bytes = static_cast<const unsigned char*>(readback.Map());
        RENDER_CHECK(bytes && bytes[0] == 255 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 255, "actual resolved GPU pixels");
        float value = 0; std::memcpy(&value, bytes + data.slicePitch, sizeof(value));
        RENDER_CHECK(std::abs(value - 0.25f) < 0.00001f, "actual copied GPU depth"); readback.Unmap();
    }
    {
        auto texADesc = RHITextureDesc::RenderTarget2D(4, 4);
        texADesc.DebugName = "U11C1_TexA";
        auto texBDesc = RHITextureDesc::RenderTarget2D(4, 4);
        texBDesc.DebugName = "U11C1_TexB";
        RHITexture texA, texB;
        RENDER_CHECK(texA.Init(texADesc) &&
            texB.Init(texBDesc) &&
            texA.GetSRV() && texB.GetSRV(),
            "U11-C1: sample SRV textures ready for descriptor ring native test");
        {
            RHICommandBuffer initCmd;
            RENDER_CHECK(initCmd.Init() && initCmd.Begin(), "U11-C1: init clear cmd");
            nri::AttachmentDesc clearColor{};
            clearColor.loadOp = nri::LoadOp::CLEAR;
            clearColor.storeOp = nri::StoreOp::STORE;
            clearColor.clearValue.color.f = {0.25f, 0.5f, 0.75f, 1.0f};
            nri::RenderingDesc initRender{};
            initRender.colors = &clearColor;
            initRender.colorNum = 1;
            clearColor.descriptor = texA.GetRTV();
            initCmd.BeginRendering(initRender);
            initCmd.EndRendering();
            clearColor.descriptor = texB.GetRTV();
            clearColor.clearValue.color.f = {0.75f, 0.5f, 0.25f, 1.0f};
            initCmd.BeginRendering(initRender);
            initCmd.EndRendering();
            initCmd.TransitionTexture(texA.GetNative(), RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
            initCmd.TransitionTexture(texB.GetNative(), RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
            RENDER_CHECK(initCmd.End() && initCmd.Submit() && device.WaitIdle(),
                "U11-C1: clear and transition sample SRV textures");
        }

        nri::DescriptorRangeDesc ringRange{};
        ringRange.baseRegisterIndex = 0;
        ringRange.descriptorNum = 1;
        ringRange.descriptorType = nri::DescriptorType::TEXTURE;
        ringRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        nri::DescriptorSetDesc ringSetDesc{};
        ringSetDesc.registerSpace = 1;
        ringSetDesc.ranges = &ringRange;
        ringSetDesc.rangeNum = 1;
        nri::PipelineLayoutDesc ringLayoutDesc{};
        ringLayoutDesc.descriptorSets = &ringSetDesc;
        ringLayoutDesc.descriptorSetNum = 1;
        ringLayoutDesc.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        RHIPipelineLayout ringLayout;
        RENDER_CHECK(ringLayout.Init(ringLayoutDesc), "U11-C1: descriptor ring test layout");

        RHIDescriptorRing ring;
        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 4;
        ringDesc.PoolDesc.MaxTextures = 4;
        ringDesc.PoolDesc.MaxSamplers = 0;
        ringDesc.MinSlots = 2;
        ringDesc.MaxSlots = 4;
        ringDesc.DebugName = "U11C1StateTestRing";
        RENDER_CHECK(ring.Init(ringDesc, [&](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
            auto* set = pool.AllocateDescriptorSet(ringLayout, 0);
            if (!set) return false;
            sets.push_back(set);
            return pool.UpdateTexture(set, 0, 0, texA.GetSRV());
        }) && ring.GetSlotCount() >= 2, "U11-C1: initialize N >= 2 descriptor ring slots");

        RHICommandBuffer cmdA, cmdB;
        RENDER_CHECK(cmdA.Init() && cmdA.Begin() && cmdB.Init() && cmdB.Begin(),
            "U11-C1: overlapping unsubmitted command buffers");

        auto* poolA = ring.GetActivePool();
        auto* setA = ring.GetActiveSet(0);
        RENDER_CHECK(poolA && setA && poolA->UpdateTexture(setA, 0, 0, texA.GetSRV()),
            "U11-C1: populate slot A while idle");
        cmdA.SetPipelineLayout(nri::BindPoint::GRAPHICS, ringLayout);
        poolA->Bind(cmdA.GetNative());
        RHIDescriptorPool::BindDescriptorSet(cmdA.GetNative(), 0, setA);
        RENDER_CHECK(poolA->IsInUse() && !poolA->UpdateTexture(setA, 0, 0, texB.GetSRV()),
            "U11-C1: in-recording descriptor set rejects in-place mutation");

        RENDER_CHECK(ring.EnsureIdleSlot(true) && ring.GetActivePool() && ring.GetActivePool() != poolA,
            "U11-C1: ring advances to distinct idle slot while slot A is bound");
        auto* poolB = ring.GetActivePool();
        auto* setB = ring.GetActiveSet(0);
        RENDER_CHECK(poolB && setB && poolB->GetNative() != poolA->GetNative() && !poolB->IsInUse() &&
            poolB->UpdateTexture(setB, 0, 0, texB.GetSRV()),
            "U11-C1: distinct slot B updates cleanly without touching slot A");
        cmdB.SetPipelineLayout(nri::BindPoint::GRAPHICS, ringLayout);
        poolB->Bind(cmdB.GetNative());
        RHIDescriptorPool::BindDescriptorSet(cmdB.GetNative(), 0, setB);

        RHICompletionToken tokenA{}, tokenB{};
        const nri::CommandBuffer* nativeCmdA = cmdA.GetNative();
        const nri::CommandBuffer* nativeCmdB = cmdB.GetNative();
        nri::QueueSubmitDesc submitA{};
        submitA.commandBuffers = &nativeCmdA;
        submitA.commandBufferNum = 1;
        nri::QueueSubmitDesc submitB{};
        submitB.commandBuffers = &nativeCmdB;
        submitB.commandBufferNum = 1;
        RENDER_CHECK(cmdA.End() && device.Submit(submitA, nullptr, &tokenA),
            "U11-C1: submit slot A with token");
        ring.StampAllActiveInUse(tokenA);
        RENDER_CHECK(cmdB.End() && device.Submit(submitB, nullptr, &tokenB),
            "U11-C1: submit overlapping slot B with token");
        ring.StampAllActiveInUse(tokenB);
        RENDER_CHECK(device.WaitForCompletion(tokenA) && device.WaitForCompletion(tokenB),
            "U11-C1: drain both ring submissions");
        device.PollCompletedSubmissions();
        RENDER_CHECK(device.IsCompleted(tokenA) && device.IsCompleted(tokenB) && !poolA->IsInUse() && !poolB->IsInUse(),
            "U11-C1: completed submissions release descriptor pool use pins");

        RHICommandBuffer cmdSubpass;
        RENDER_CHECK(cmdSubpass.Init() && cmdSubpass.Begin() && ring.EnsureIdleSlot(false),
            "U11-C1: acquire fixed-set ring slot for multi-subpass recording");
        auto* subpassPool = ring.GetActivePool();
        auto* subpassSet = ring.GetActiveSet(0);
        RENDER_CHECK(subpassPool && subpassSet && subpassPool->UpdateTexture(subpassSet, 0, 0, texA.GetSRV()),
            "U11-C1: update subpass slot before first bind");
        cmdSubpass.SetPipelineLayout(nri::BindPoint::GRAPHICS, ringLayout);
        subpassPool->Bind(cmdSubpass.GetNative());
        RHIDescriptorPool::BindDescriptorSet(cmdSubpass.GetNative(), 0, subpassSet);
        RENDER_CHECK(subpassPool->IsInUse() && ring.EnsureIdleSlot(false) &&
            ring.GetActivePool() && ring.GetActivePool() != subpassPool,
            "U11-C1: EnsureIdleSlot(false) skips unsubmitted in-use pool (abandoned command buffer safety)");
        RENDER_CHECK(cmdSubpass.End(), "U11-C1: close subpass test command buffer");
        {
            RHICompletionToken subToken{};
            const nri::CommandBuffer* subCmd = cmdSubpass.GetNative();
            nri::QueueSubmitDesc submitSub{}; submitSub.commandBuffers = &subCmd; submitSub.commandBufferNum = 1;
            RENDER_CHECK(device.Submit(submitSub, nullptr, &subToken) && device.WaitForCompletion(subToken),
                "U11-C1: submit and drain subpass regression command buffer");
            ring.StampAllActiveInUse(subToken);
        }

        RHIDescriptorPool reusablePool;
        RHIDescriptorPoolDesc resetDesc{};
        resetDesc.MaxDescriptorSets = 4;
        resetDesc.MaxTextures = 4;
        resetDesc.MaxSamplers = 0;
        resetDesc.DebugName = "U11C1InPlaceResetPool";
        RENDER_CHECK(reusablePool.Init(resetDesc), "U11-C1: init in-place reset pool");
        auto* nativeBefore = reusablePool.GetNative();
        auto* set0 = reusablePool.AllocateDescriptorSet(ringLayout, 0);
        RENDER_CHECK(set0 && !reusablePool.IsInUse(), "U11-C1: allocated set idle before bind");
        reusablePool.Reset();
        RENDER_CHECK(reusablePool.IsValid() && reusablePool.GetNative() == nativeBefore &&
            reusablePool.GetAllocatedSetCount() == 0 &&
            reusablePool.AllocateDescriptorSet(ringLayout, 0) != nullptr,
            "U11-C1: idle Reset() reuses native descriptor pool via ResetDescriptorPool without reallocation");
        reusablePool.Shutdown();
        ring.Shutdown();
        ringLayout.Shutdown();
        texA.Shutdown();
        texB.Shutdown();
    }
    RHITexture pending; RENDER_CHECK(pending.Init(RHITextureDesc::RenderTarget2D(8, 8)), "failed submit target");
    RHICommandBuffer first, stale;
    for (auto* command : {&first, &stale}) {
        RENDER_CHECK(command->Init() && command->Begin(), "independent recording snapshots");
        command->TransitionTexture(pending.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
        RENDER_CHECK(command->End(), "end state snapshot");
    }
    RENDER_CHECK(first.Submit() && device.WaitIdle() && !stale.Submit(), "reject stale encoded barriers after another recording changed state");
    RENDER_CHECK(first.Reset() && first.Begin(), "failed submit recording");
    first.TransitionTexture(pending.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
    RENDER_CHECK(first.End(), "end failed submit recording");
    {
        ScopedRHIFault fail([](std::string_view operation) -> std::optional<nri::Result> {
            if (operation == "QueueSubmit") return nri::Result::FAILURE; return {};
        });
        RENDER_CHECK(!first.Submit() && device.GetResources().GetTextureState(pending.GetHandle())->layout == nri::Layout::SHADER_RESOURCE,
            "failed native submit cannot publish pending state");
    }
    RENDER_CHECK(device.WaitIdle(), "state fixture drain");
    return device.Shutdown();
}

int main(int argc, char** argv) {
    Kite::RenderTests::ConfigureFailureReporting(); Log::Init(); bool ok = false;
    try { const std::string mode = argc > 1 ? argv[1] : "policy"; ok = Policy();
        if (ok && mode != "policy") ok = Native(mode == "vulkan" ? RHIType::Vulkan : RHIType::Direct3D12);
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; }
    RHIDevice::Get().Shutdown();
    ok = Kite::RenderTests::Check(GetRHIValidationErrorCount() == 0, "native validation including teardown", __FILE__, __LINE__) && ok;
    std::cout << "Resource states: " << (ok ? "PASS" : "FAIL") << '\n'; return ok ? 0 : 1;
}
