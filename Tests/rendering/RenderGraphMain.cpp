#include "RenderTestCommon.hpp"
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIIndirectCommandBatch.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIFrameContext.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <algorithm>
#include <array>
#include <cstring>

using namespace Kite;
using namespace Kite::RHI;

static bool Run() {
    auto& device = RHIDevice::Get();
    {
        RHICommandBuffer commands; RENDER_CHECK(commands.Init()&&commands.Begin(),"scoped recording begins");
        {
            RenderGraph graph; graph.AddPass("producer",{}); graph.AddPass("consumer",{});
            RENDER_CHECK(graph.Compile(true)&&graph.BeginPass("producer",commands),"producer owns recording scope");
            RENDER_CHECK(!commands.Reset()&&commands.IsRecording(),"active graph prevents discarding producer work via Reset");
            RENDER_CHECK(graph.BeginPass("consumer",commands)&&graph.IsComplete(),"refused reset preserves original recording");
        }
        RENDER_CHECK(commands.End()&&commands.Submit()&&device.WaitIdle()&&commands.Reset(),"normal reset succeeds after graph detaches");
    }
    for (bool otherOwned : {false, true}) {
        RHICommandBuffer a, b;
        RENDER_CHECK(a.Init() && b.Init() && a.Begin() && b.Begin(), "two independent command recordings");
        {
            RenderGraph other; other.AddPass("owned", {});
            if (otherOwned) RENDER_CHECK(other.Compile(true) && other.BeginPass("owned",b), "another graph owns B");
            {
                RenderGraph graph; graph.AddPass("first",{}); graph.AddPass("second",{});
                RENDER_CHECK(graph.Compile(true) && graph.BeginPass("first",a), "first exact command generation");
                RENDER_CHECK(!graph.BeginPass("second",b) && !a.IsRecording(), "switching command generations is rejected without detaching A");
            }
            RENDER_CHECK(!device.GetResources().HasAccessValidator(a.GetNative()) &&
                device.GetResources().HasAccessValidator(b.GetNative())==otherOwned,
                "failed switch detaches original scope and preserves another graph owner");
        }
        RENDER_CHECK(!device.GetResources().HasAccessValidator(b.GetNative()) && !a.End() && !a.Submit() && b.End(),
            "both scopes detach and failed original recording cannot submit");
    }
    RHITexture image;
    auto desc = RHITextureDesc::RenderTarget2D(1, 1);
    desc.Usage = desc.Usage | RHITextureUsage::Storage;
    RENDER_CHECK(image.Init(desc), "real sampled/storage texture");
    const uint8_t pixel[]{64, 128, 192, 255};
    nri::TextureSubresourceUploadDesc sub{pixel, 1, 4, 4};
    nri::TextureUploadDesc upload{}; upload.texture=image.GetNative(); upload.subresources=&sub;
    upload.after={nri::AccessBits::SHADER_RESOURCE,nri::Layout::SHADER_RESOURCE,nri::StageBits::ALL};
    RENDER_CHECK(device.UploadData(&upload,1,nullptr,0)==nri::Result::SUCCESS, "defined external input pixels");
    RHIBuffer constants, vertices;
    RENDER_CHECK(constants.Init(RHIBufferDesc::Constant(256, RHIMemoryLocation::HostUpload)) &&
        vertices.Init(RHIBufferDesc::Vertex(256, RHIMemoryLocation::HostUpload)), "real buffer inputs");
    {
        std::array<uint8_t, 256> original{}, replacement{};
        original.fill(0x35); replacement.fill(0xA7);
        RENDER_CHECK(constants.UpdateData(original.data(), original.size()), "constant update succeeds");
        const auto originalHandle = constants.GetHandle();
        bool rejected = false;
        {
            ScopedRHIFault fault([&](std::string_view operation) -> std::optional<nri::Result> {
                if (operation == "MapBuffer" && !rejected) {
                    rejected = true;
                    return nri::Result::OUT_OF_MEMORY;
                }
                return {};
            });
            RENDER_CHECK(!constants.UpdateData(replacement.data(), replacement.size()) && rejected,
                "constant mapping failure is reported before any bytes change");
        }
        auto* unchanged = static_cast<const uint8_t*>(constants.Map(0, original.size()));
        RENDER_CHECK(unchanged && std::memcmp(unchanged, original.data(), original.size()) == 0 &&
            constants.GetHandle() == originalHandle, "failed constant update keeps the original generation and bytes");
        constants.Unmap();
        RENDER_CHECK(constants.UpdateData(replacement.data(), replacement.size()), "constant update retries after map failure");
        auto* updated = static_cast<const uint8_t*>(constants.Map(0, replacement.size()));
        RENDER_CHECK(updated && std::memcmp(updated, replacement.data(), replacement.size()) == 0,
            "retried constant update writes the complete value");
        constants.Unmap();
    }
    {
        RHITexture attachmentOnly; auto attachmentDesc=desc; attachmentDesc.Usage=RHITextureUsage::ColorAttachment;
        RENDER_CHECK(attachmentOnly.Init(attachmentDesc), "attachment-only physical texture");
        RenderGraph graph; const auto texture=graph.Import("no SRV usage",attachmentOnly.GetNative(),true);
        graph.AddPass("unsupported",{{texture,RHIResourceLayout::ShaderResource}});
        RENDER_CHECK(!graph.Compile(true), "strict compile rejects incompatible physical texture usage");
        RenderGraph bufferGraph; bufferGraph.AddPass("unsupported",{});
        RENDER_CHECK(bufferGraph.DeclareBuffer("unsupported",constants.AcquireLease(),RHIAccess::VertexBuffer) &&
            !bufferGraph.Compile(true), "strict compile rejects incompatible physical buffer usage");
        RenderGraph undefined; undefined.AddPass("read",{});
        RENDER_CHECK(undefined.DeclareBuffer("read",vertices.AcquireLease(),RHIAccess::VertexBuffer,RenderGraph::Access::Read,false) &&
            !undefined.Compile(true), "undefined buffer contents cannot be read before a producer");
        RenderGraph produced; produced.AddPass("write",{}); produced.AddPass("read",{});
        RENDER_CHECK(produced.DeclareBuffer("write",vertices.AcquireLease(),RHIAccess::CopyDest,RenderGraph::Access::Write,false) &&
            produced.DeclareBuffer("read",vertices.AcquireLease(),RHIAccess::VertexBuffer,RenderGraph::Access::Read,false) &&
            produced.Compile(true) && produced.GetDependencies(1)==std::vector<uint32_t>{0}, "buffer producer establishes dataflow and contents");
    }
    for (int test=0; test<8; ++test) {
        RHICommandBuffer commands;
        RENDER_CHECK(commands.Init() && commands.Begin(), "negative recording begins");
        RenderGraph graph;
        graph.AddPass("consumer", {});
        if (test==1 || test>=5) RENDER_CHECK(graph.DeclareRead("consumer", image.GetSRV()), "sampled declaration");
        if (test==4) RENDER_CHECK(graph.DeclareBuffer("consumer", vertices.AcquireLease(), RHIAccess::VertexBuffer), "read-only vertex declaration");
        RENDER_CHECK(graph.Compile(true) && graph.BeginPass("consumer", commands), "compile exact negative input set");
        if (test==0) device.GetResources().RecordNativeUse(commands.GetNative(), image.GetSRV());
        if (test==1) {
            device.GetResources().DefineViewAccess(image.GetUAV(),nri::AccessBits::SHADER_RESOURCE,nri::Layout::SHADER_RESOURCE);
            device.GetResources().RecordNativeUse(commands.GetNative(), image.GetUAV());
        }
        if (test==2) commands.SetRootDescriptor(0, constants.GetCBV());
        if (test==3) commands.SetVertexBuffer(0, vertices.GetNative());
        if (test==4) commands.TransitionBuffer(vertices.GetNative(), RHIAccess::None, RHIAccess::CopyDest);
        if (test==5) {
            const auto prior=image.GetHandle();
            RENDER_CHECK(image.Init(desc) && image.GetHandle()!=prior, "replace a declared texture generation");
            device.GetResources().RecordNativeUse(commands.GetNative(),image.GetSRV());
        }
        if (test==6) {
            RHITextureBarrier barrier(image.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
            barrier.AfterAccess=RHIAccess::CopyDest;
            RHIBarrierGroup group; group.AddTexture(barrier); commands.PipelineBarrier(group);
        }
        if (test==7) {
            nri::AttachmentDesc color{}; color.descriptor=image.GetRTV();
            color.loadOp=nri::LoadOp::CLEAR; color.storeOp=nri::StoreOp::STORE;
            nri::RenderingDesc rendering{}; rendering.colors=&color; rendering.colorNum=1;
            commands.BeginRendering(rendering);
        }
        RENDER_CHECK(!commands.IsRecording() && !graph.GetError().empty() && !commands.End() && !commands.Submit(),
            "undeclared texture/root/mesh or wrong storage/copy access cannot submit");
    }
    RHIPipelineLayout layout;
    nri::DescriptorRangeDesc range{}; range.descriptorType=nri::DescriptorType::TEXTURE;
    range.descriptorNum=1; range.shaderStages=nri::StageBits::FRAGMENT_SHADER;
    nri::DescriptorSetDesc setDesc{}; setDesc.ranges=&range; setDesc.rangeNum=1;
    nri::PipelineLayoutDesc layoutDesc{}; layoutDesc.descriptorSets=&setDesc; layoutDesc.descriptorSetNum=1;
    layoutDesc.shaderStages=nri::StageBits::FRAGMENT_SHADER;
    RHIDescriptorPool pool;
    RENDER_CHECK(layout.Init(layoutDesc) && pool.Init(RHIDescriptorPoolDesc::Tier2Bindless(4,4)), "real descriptor arena");
    auto* set=pool.AllocateDescriptorSet(layout,0);
    RENDER_CHECK(set && pool.UpdateTexture(set,0,0,image.GetSRV()), "real descriptor dependency");
    RENDER_CHECK(!pool.UpdateTexture(set,0,0,constants.GetCBV()) &&
        !pool.UpdateStorageTexture(set,0,0,image.GetUAV()) &&
        !pool.UpdateTexture(set,1,0,image.GetSRV()) && !pool.UpdateTexture(set,0,1,image.GetSRV()),
        "wrong descriptor types and range bounds reject before native update");
    {
        RHITexture replacement;
        RENDER_CHECK(replacement.Init(desc), "replacement descriptor source exists");
        const auto beforeUpdate = device.GetResources().GetAccesses(device.GetResources().AcquireNative(set));
        bool descriptorUpdateInjected = false;
        {
            ScopedRHIFault fault([&](std::string_view operation)->std::optional<nri::Result> {
                if (operation == "UpdateDescriptorRanges" && !descriptorUpdateInjected) {
                    descriptorUpdateInjected = true;
                    return nri::Result::OUT_OF_MEMORY;
                }
                return {};
            });
            RENDER_CHECK(!pool.UpdateTexture(set, 0, 0, replacement.GetSRV()) && descriptorUpdateInjected,
                "injected descriptor update rejection is reported");
        }
        const auto afterUpdate = device.GetResources().GetAccesses(device.GetResources().AcquireNative(set));
        auto hasTexture = [](const auto& accesses, nri::Texture* texture) {
            return std::any_of(accesses.begin(), accesses.end(), [texture](const auto& access) {
                return access.Texture == texture;
            });
        };
        RENDER_CHECK(hasTexture(beforeUpdate, image.GetNative()) && hasTexture(afterUpdate, image.GetNative()) &&
            !hasTexture(afterUpdate, replacement.GetNative()),
            "failed descriptor update preserves the published resource access");
        RENDER_CHECK(pool.UpdateTexture(set, 0, 0, replacement.GetSRV()),
            "descriptor helper remains usable after rejected update");
        RENDER_CHECK(pool.UpdateTexture(set, 0, 0, image.GetSRV()),
            "descriptor helper restores the original input");
    }
    {
        RHISampler original, replacement;
        RENDER_CHECK(original.Init(RHISamplerDesc::Point()) && replacement.Init(RHISamplerDesc::Bilinear()),
            "real sampler descriptor sources");
        nri::DescriptorRangeDesc samplerRange{};
        samplerRange.descriptorType = nri::DescriptorType::SAMPLER;
        samplerRange.descriptorNum = 1;
        samplerRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        nri::DescriptorSetDesc samplerSetDesc{};
        samplerSetDesc.ranges = &samplerRange;
        samplerSetDesc.rangeNum = 1;
        nri::PipelineLayoutDesc samplerLayoutDesc{};
        samplerLayoutDesc.descriptorSets = &samplerSetDesc;
        samplerLayoutDesc.descriptorSetNum = 1;
        samplerLayoutDesc.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        RHIPipelineLayout samplerLayout;
        RENDER_CHECK(samplerLayout.Init(samplerLayoutDesc), "sampler descriptor layout");
        auto* samplerSet = pool.AllocateDescriptorSet(samplerLayout, 0);
        RENDER_CHECK(samplerSet && pool.UpdateSampler(samplerSet, 0, 0, original.GetNative()),
            "sampler helper publishes a real descriptor");
        bool samplerUpdateInjected = false;
        {
            ScopedRHIFault fault([&](std::string_view operation)->std::optional<nri::Result> {
                if (operation == "UpdateDescriptorRanges" && !samplerUpdateInjected) {
                    samplerUpdateInjected = true;
                    return nri::Result::OUT_OF_MEMORY;
                }
                return {};
            });
            RENDER_CHECK(!pool.UpdateSamplerRange(samplerSet, 0, 0, {replacement.GetNative()}) && samplerUpdateInjected,
                "sampler range update reports injected rejection");
        }
        RENDER_CHECK(pool.UpdateSamplerRange(samplerSet, 0, 0, {replacement.GetNative()}) &&
            pool.UpdateSampler(samplerSet, 0, 0, original.GetNative()),
            "sampler range retry and single helper restore the descriptor");
    }
    {
        nri::DescriptorRangeDesc storageRange{};
        storageRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        storageRange.descriptorNum = 1;
        storageRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        nri::DescriptorSetDesc storageSetDesc{};
        storageSetDesc.ranges = &storageRange;
        storageSetDesc.rangeNum = 1;
        nri::PipelineLayoutDesc storageLayoutDesc{};
        storageLayoutDesc.descriptorSets = &storageSetDesc;
        storageLayoutDesc.descriptorSetNum = 1;
        storageLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        RHIPipelineLayout storageLayout;
        RENDER_CHECK(storageLayout.Init(storageLayoutDesc), "storage descriptor layout");
        auto* storageSet = pool.AllocateDescriptorSet(storageLayout, 0);
        RENDER_CHECK(storageSet && pool.UpdateStorageTexture(storageSet, 0, 0, image.GetUAV()),
            "storage helper publishes a real UAV descriptor");
        RENDER_CHECK(!pool.UpdateStorageTexture(storageSet, 0, 0, image.GetSRV()) &&
            !pool.UpdateTexture(storageSet, 0, 0, image.GetSRV()) &&
            !pool.UpdateStorageTexture(storageSet, 0, 1, image.GetUAV()),
            "storage helper rejects SRV role and out-of-range slot");

        RHITexture replacement;
        RENDER_CHECK(replacement.Init(desc), "replacement storage source exists");
        const auto beforeUpdate = device.GetResources().GetAccesses(device.GetResources().AcquireNative(storageSet));
        bool storageUpdateInjected = false;
        {
            ScopedRHIFault fault([&](std::string_view operation)->std::optional<nri::Result> {
                if (operation == "UpdateDescriptorRanges" && !storageUpdateInjected) {
                    storageUpdateInjected = true;
                    return nri::Result::OUT_OF_MEMORY;
                }
                return {};
            });
            RENDER_CHECK(!pool.UpdateStorageTexture(storageSet, 0, 0, replacement.GetUAV()) && storageUpdateInjected,
                "injected storage descriptor update rejection is reported");
        }
        const auto afterUpdate = device.GetResources().GetAccesses(device.GetResources().AcquireNative(storageSet));
        auto hasTexture = [](const auto& accesses, nri::Texture* texture) {
            return std::any_of(accesses.begin(), accesses.end(), [texture](const auto& access) {
                return access.Texture == texture &&
                    access.Access == nri::AccessBits::SHADER_RESOURCE_STORAGE &&
                    access.Layout == nri::Layout::SHADER_RESOURCE_STORAGE;
            });
        };
        RENDER_CHECK(hasTexture(beforeUpdate, image.GetNative()) && hasTexture(afterUpdate, image.GetNative()) &&
            !hasTexture(afterUpdate, replacement.GetNative()),
            "failed storage update preserves the published resource access");
        RENDER_CHECK(pool.UpdateStorageTexture(storageSet, 0, 0, replacement.GetUAV()) &&
            pool.UpdateStorageTexture(storageSet, 0, 0, image.GetUAV()),
            "storage helper retries and restores the original UAV");
    }
    {
        RHIFrameContext frame;
        RENDER_CHECK(frame.Init()&&frame.Begin(),"frame-owned uniform arena");
        const std::array<float,4> values{1,2,3,4};
        const auto uniform=frame.WriteUniform(values.data(),sizeof(values));
        RENDER_CHECK(uniform.Descriptor && !pool.UpdateTexture(set,0,0,uniform.Descriptor),
            "typed frame CBV cannot enter a sampled texture range");
        RHIPipelineLayout rootLayout;
        nri::RootDescriptorDesc root{}; root.descriptorType=nri::DescriptorType::CONSTANT_BUFFER;
        root.shaderStages=nri::StageBits::VERTEX_SHADER;
        nri::PipelineLayoutDesc desc{}; desc.rootDescriptors=&root; desc.rootDescriptorNum=1;
        desc.shaderStages=nri::StageBits::VERTEX_SHADER;
        RENDER_CHECK(rootLayout.Init(desc),"uniform root layout");
        auto& c=*frame.GetCommands();
        {
            RenderGraph g; g.AddPass("uniform",{});
            RENDER_CHECK(g.DeclareRead("uniform",uniform.Descriptor)&&g.Compile(true)&&g.BeginPass("uniform",c),
                "frame uniform exposes exact buffer backing to strict graph");
            c.SetPipelineLayout(nri::BindPoint::GRAPHICS,rootLayout);
            c.SetRootDescriptor(0,uniform.Descriptor);
            RENDER_CHECK(c.IsRecording(),"typed frame uniform root binding succeeds");
        }
        RENDER_CHECK(frame.End()&&frame.Submit()&&device.WaitIdle(),"strict frame uniform submission completes");
    }
    {
        auto* incomplete=pool.AllocateDescriptorSet(layout,0);
        RENDER_CHECK(incomplete,"allocate a genuine managed but uninitialized set");
        RHICommandBuffer c; RENDER_CHECK(c.Init()&&c.Begin(),"incomplete set recording");
        RenderGraph g; g.AddPass("incomplete",{});
        RENDER_CHECK(g.Compile(true)&&g.BeginPass("incomplete",c),"compile without physical inputs");
        RHIDescriptorPool::BindDescriptorSet(c.GetNative(),0,incomplete);
        RENDER_CHECK(!c.IsRecording()&&!c.End()&&!c.Submit(),"allocation alone cannot validate uninitialized ranges");
    }
    {
        RHICommandBuffer a,b; RENDER_CHECK(a.Init()&&b.Init()&&a.Begin()&&b.Begin(),"helper command scopes");
        RenderGraph g; g.AddPass("scope",{});
        RENDER_CHECK(g.DeclareRead("scope",set)&&g.Compile(true)&&g.BeginPass("scope",a),"descriptor helper scope");
        RENDER_CHECK(!g.DeclareDescriptorRead(set,b)&&!a.IsRecording()&&b.IsRecording(),
            "wrong-command helper fails original graph and leaves other recording untouched");
    }
    {
        RHITexture backing; RENDER_CHECK(backing.Init(desc),"independent sampled-view backing");
        const auto backingHandle=backing.GetHandle();
        const auto& core=device.GetNRICore();
        nri::TextureViewDesc view{}; view.texture=backing.GetNative(); view.format=nri::Format::RGBA8_UNORM;
        view.type=nri::TextureView::TEXTURE; view.mipNum=view.layerNum=1;
        nri::Descriptor* srv=nullptr;
        RENDER_CHECK(core.CreateTextureView(view,srv)==nri::Result::SUCCESS,"independent native SRV");
        auto owner=device.GetResources().PublishTextureSRV("Independent SRV",srv,backing.AcquireLease(),
            [core,srv]{core.DestroyDescriptor(srv);});
        RENDER_CHECK(owner.IsLive(),"typed SRV retains exact backing access and lifetime");
        const auto viewHandle=owner.GetHandle();
        RHIDescriptorPool viewPool;
        RENDER_CHECK(viewPool.Init(RHIDescriptorPoolDesc::Tier2Bindless(2,2)),"independent view pool");
        auto* viewSet=viewPool.AllocateDescriptorSet(layout,0);
        RENDER_CHECK(viewSet&&viewPool.UpdateTexture(viewSet,0,0,srv),"typed imported view is a sampled descriptor");
        RHICommandBuffer c; RENDER_CHECK(c.Init()&&c.Begin(),"typed view graph recording");
        {
            RenderGraph g; g.AddPass("import",{});
            RENDER_CHECK(g.DeclareRead("import",viewSet)&&g.Compile(true)&&g.BeginPass("import",c),"graph sees imported SRV backing generation");
            c.SetPipelineLayout(nri::BindPoint::GRAPHICS,layout); viewPool.Bind(c.GetNative());
            RHIDescriptorPool::BindDescriptorSet(c.GetNative(),0,viewSet);
            RENDER_CHECK(c.IsRecording(),"typed imported SRV passes strict recording");
        }
        RENDER_CHECK(c.End(),"typed view recording completes");
        owner.Reset(); viewPool.Shutdown(); backing.Shutdown();
        // Wrapper shutdown retires the generation immediately, while the
        // command recording lease keeps native cleanup deferred until submit.
        RENDER_CHECK(c.Submit()&&device.WaitIdle(),"view and backing survive graph and wrapper destruction through completion");
        RENDER_CHECK(!device.GetResources().Acquire(backingHandle)&&!device.GetResources().Acquire(viewHandle),
            "submission retirement releases typed view and backing together");
    }
    {
        RHICommandBuffer commands;
        RENDER_CHECK(commands.Init() && commands.Begin(), "descriptor negative begins");
        RenderGraph graph; graph.AddPass("missing",{});
        RENDER_CHECK(graph.Compile(true) && graph.BeginPass("missing",commands), "compile without transitive texture input");
        RHIDescriptorPool::BindDescriptorSet(commands.GetNative(),0,set);
        RENDER_CHECK(!commands.IsRecording() && !commands.End() && !commands.Submit(), "raw descriptor helper cannot bypass graph declaration");
    }
    {
        RHITexture replacement;
        RENDER_CHECK(replacement.Init(desc), "different descriptor dependency");
        RHICommandBuffer commands;
        RENDER_CHECK(commands.Init() && commands.Begin(), "descriptor replacement recording");
        RenderGraph graph; graph.AddPass("changed",{});
        RENDER_CHECK(graph.DeclareRead("changed",set) && graph.Compile(true), "freeze original descriptor inputs");
        RENDER_CHECK(pool.UpdateTexture(set,0,0,replacement.GetSRV()), "change a not-yet-recorded descriptor set");
        RENDER_CHECK(graph.BeginPass("changed",commands), "begin original compiled input set");
        RHIDescriptorPool::BindDescriptorSet(commands.GetNative(),0,set);
        RENDER_CHECK(!commands.IsRecording() && !commands.End() && !commands.Submit(), "descriptor changes cannot introduce an undeclared generation");
    }
    RENDER_CHECK(pool.UpdateTexture(set,0,0,image.GetSRV()), "restore declared descriptor dependency");
    {
        RHITexture replacement;
        RENDER_CHECK(replacement.Init(desc), "post-bind replacement source");
        RHICommandBuffer commands;
        RENDER_CHECK(commands.Init() && commands.Begin(), "descriptor immutability recording");
        RenderGraph graph; graph.AddPass("bound", {});
        RENDER_CHECK(graph.DeclareRead("bound", set) && graph.Compile(true) && graph.BeginPass("bound", commands),
            "bound descriptor graph declares the original input");
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, layout);
        pool.Bind(commands.GetNative());
        RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, set);
        RENDER_CHECK(commands.IsRecording() && !pool.UpdateTexture(set, 0, 0, replacement.GetSRV()),
            "descriptor set cannot change after binding in the recording");
        const auto stillOriginal = device.GetResources().GetAccesses(device.GetResources().AcquireNative(set));
        RENDER_CHECK(std::any_of(stillOriginal.begin(), stillOriginal.end(), [&](const auto& access) {
            return access.Texture == image.GetNative();
        }) && std::none_of(stillOriginal.begin(), stillOriginal.end(), [&](const auto& access) {
            return access.Texture == replacement.GetNative();
        }), "rejected post-bind update preserves the original descriptor dependency");
        graph.EndRecording();
        RENDER_CHECK(commands.End() && !pool.UpdateTexture(set, 0, 0, replacement.GetSRV()) &&
            commands.Submit() && !pool.UpdateTexture(set, 0, 0, replacement.GetSRV()),
            "descriptor remains immutable through executable and submitted states");
        RENDER_CHECK(device.WaitIdle() && pool.UpdateTexture(set, 0, 0, replacement.GetSRV()) &&
            pool.UpdateTexture(set, 0, 0, image.GetSRV()),
            "completed submission releases descriptor immutability and permits reuse");
    }
    {
        // Imported views must identify their access on the exact backing generation.
        RHITexture backing; RENDER_CHECK(backing.Init(desc), "import backing generation");
        auto data=upload; data.texture=backing.GetNative();
        RENDER_CHECK(device.UploadData(&data,1,nullptr,0)==nri::Result::SUCCESS,"import backing pixels");
        struct Views {
            nri::Descriptor* SRV=nullptr; nri::Descriptor* UAV=nullptr;
            ~Views() { const auto& core=RHIDevice::Get().GetNRICore(); if(SRV)core.DestroyDescriptor(SRV); if(UAV)core.DestroyDescriptor(UAV); }
        } views;
        const auto& core=device.GetNRICore();
        nri::TextureViewDesc view{}; view.texture=backing.GetNative(); view.format=nri::Format::RGBA8_UNORM;
        view.type=nri::TextureView::TEXTURE; view.mipNum=view.layerNum=1;
        RENDER_CHECK(core.CreateTextureView(view,views.SRV)==nri::Result::SUCCESS,"external SRV");
        view.type=nri::TextureView::STORAGE_TEXTURE;
        RENDER_CHECK(core.CreateTextureView(view,views.UAV)==nri::Result::SUCCESS,"external UAV");
        auto& resources=device.GetResources();
        resources.AddAlias(backing.AcquireLease(),views.SRV); resources.AddAlias(backing.AcquireLease(),views.UAV);
        for(auto* alias : {views.SRV,views.UAV}) {
            RENDER_CHECK(!pool.UpdateTexture(set,0,0,alias),"untyped external view cannot enter a descriptor range");
            RHICommandBuffer c; RENDER_CHECK(c.Init()&&c.Begin(),"untyped view recording");
            RenderGraph g; g.AddPass("untyped",{});
            RENDER_CHECK(g.DeclareRead("untyped",backing.GetSRV())&&g.Compile(true)&&g.BeginPass("untyped",c),"declare backing without alias role");
            RENDER_CHECK(!resources.RecordNativeUse(c.GetNative(),alias)&&!c.End()&&!c.Submit(),"direct untyped view binding cannot bypass metadata");
        }
        for(bool hasBacking : {false,true}) for(auto kind : {RHIResourceKind::Surface,RHIResourceKind::DescriptorSet}) {
            nri::Descriptor* standalone=nullptr; view.type=nri::TextureView::TEXTURE;
            RENDER_CHECK(core.CreateTextureView(view,standalone)==nri::Result::SUCCESS,"separate imported view");
            auto owner=resources.Publish(kind,"standalone view",{standalone},[core,standalone]{core.DestroyDescriptor(standalone);},
                hasBacking ? std::vector<RHIResourceLease>{backing.AcquireLease()} : std::vector<RHIResourceLease>{});
            RENDER_CHECK(owner.IsLive(),"standalone view publication");
            resources.DefineViewAccess(standalone,nri::AccessBits::SHADER_RESOURCE,nri::Layout::SHADER_RESOURCE);
            RENDER_CHECK(!pool.UpdateTexture(set,0,0,standalone),"standalone view without exact backing association is rejected");
            RHICommandBuffer c; RENDER_CHECK(c.Init()&&c.Begin(),"standalone view recording");
            RenderGraph g; g.AddPass("standalone",{});
            RENDER_CHECK(g.DeclareRead("standalone",backing.GetSRV())&&g.Compile(true)&&g.BeginPass("standalone",c),"declared physical backing");
            RENDER_CHECK(!resources.RecordNativeUse(c.GetNative(),standalone)&&!c.End()&&!c.Submit(),"standalone metadata cannot hide view access");
        }
        resources.DefineViewAccess(views.SRV,nri::AccessBits::SHADER_RESOURCE,nri::Layout::SHADER_RESOURCE);
        resources.DefineViewAccess(views.UAV,nri::AccessBits::SHADER_RESOURCE_STORAGE,nri::Layout::SHADER_RESOURCE_STORAGE);
        RENDER_CHECK(pool.UpdateTexture(set,0,0,views.SRV),"annotated view publishes exact access metadata");
        {
            RHICommandBuffer c; RENDER_CHECK(c.Init()&&c.Begin(),"annotated import recording");
            RenderGraph g; g.AddPass("import",{});
            RENDER_CHECK(g.DeclareRead("import",set)&&g.Compile(true)&&g.BeginPass("import",c),"compile annotated import");
            c.SetPipelineLayout(nri::BindPoint::GRAPHICS,layout); pool.Bind(c.GetNative());
            RHIDescriptorPool::BindDescriptorSet(c.GetNative(),0,set);
            g.EndRecording();
            RENDER_CHECK(c.End()&&c.Submit()&&device.WaitIdle(),"annotated imported SRV records and submits");
        }
        RENDER_CHECK(pool.UpdateTexture(set,0,0,image.GetSRV()),"release imported descriptor dependency before owner cleanup");
        RENDER_CHECK(device.WaitIdle(),"imported view cleanup drain");
    }
    RHICommandBuffer commands;
    RENDER_CHECK(commands.Init() && commands.Begin(), "positive recording begins");
    const auto handle=image.GetHandle();
    {
        RenderGraph graph; graph.AddPass("declared",{});
        RENDER_CHECK(graph.DeclareRead("declared",set) && graph.DeclareRead("declared",constants.GetCBV()) &&
            graph.DeclareBuffer("declared",vertices.AcquireLease(),RHIAccess::VertexBuffer), "exact pass input declarations");
        RENDER_CHECK(graph.Compile(true) && graph.BeginPass("declared",commands), "declared input transitions before recording");
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS,layout);
        pool.Bind(commands.GetNative()); RHIDescriptorPool::BindDescriptorSet(commands.GetNative(),0,set);
        commands.SetVertexBuffer(0,vertices.GetNative());
        RENDER_CHECK(graph.IsComplete() && commands.IsRecording(), "declared resources record successfully");
    }
    RENDER_CHECK(!device.GetResources().HasAccessValidator(commands.GetNative()) && commands.End(), "scope detaches before graph destruction");
    image.Shutdown(); pool.Shutdown();
    RENDER_CHECK(device.GetResources().Acquire(handle).IsLive() && commands.Submit() && device.WaitIdle(), "recorded exact generations survive owner/graph destruction");
    RENDER_CHECK(!device.GetResources().Acquire(handle).IsLive(), "completion retires descriptor transitive inputs");

    // =========================================================================
    // M23-A1 (C23-11.1 + C23-18.1): Physical D3D12 & Vulkan M23 Graph Contracts
    // =========================================================================
    {
        using Role = M23GraphContract::M23GraphResourceRole;
        const auto& caps = device.GetCapabilities();
        RENDER_CHECK(caps.SupportsVisibilityBufferFormats,
            "M23-A1 physical device supports R32_UINT and RG32_UINT ColorAttachment + ShaderResource visibility formats");

        const auto activePolicy = RenderBackendPolicy::FromDevice(caps);
        const bool expectedMeshShaders = caps.IsMeshShaderSupported && caps.SupportsMeshShaderInterface;
        RENDER_CHECK(activePolicy.Supports(BackendFeature::VisibilityBuffer) &&
                     activePolicy.Supports(BackendFeature::ClusteredForwardPlus) &&
                     activePolicy.Supports(BackendFeature::IndexedIndirect) &&
                     activePolicy.Supports(BackendFeature::MeshShaders) == expectedMeshShaders &&
                     !activePolicy.Supports(BackendFeature::RayTracing),
            "M23 physical device policy exposes Vis/Clustered/Indirect (+ MeshShaders when supported) while gating RT");

        // Verify device-created RHIAutoPipelineLayout passes M23 < 64 DWORD and space0..space9 ABI check
        const auto visResolveRef = BuildReferenceM23PipelineLayout(M23PipelineFamily::VisibilityResolveCompute);
        const auto rootSigCheck = ValidateM23PipelineRootSignature(visResolveRef, M23PipelineFamily::VisibilityResolveCompute);
        RENDER_CHECK(rootSigCheck.Valid && rootSigCheck.RootDwords < MaxD3D12RootSignatureDwords,
            "M23-A1 physical VisibilityResolveCompute layout fits within D3D12 64-DWORD ceiling");

        // Allocate physical resources covering every M23-A1 RenderGraph domain
        RHITexture visR32, visRG32, sceneDepth;
        RENDER_CHECK(visR32.Init(RHITextureDesc::RenderTarget2D(64, 64, RHITextureFormat::R32_UINT, "M23_VisR32")) &&
                     visRG32.Init(RHITextureDesc::RenderTarget2D(64, 64, RHITextureFormat::RG32_UINT, "M23_VisRG32")) &&
                     sceneDepth.Init(RHITextureDesc::DepthStencil2D(64, 64, RHITextureFormat::D32_FLOAT, "M23_Depth")),
            "M23-A1 physical integer visibility and scene depth textures created");

        RHIBuffer clusterOffsets, clusterIndices, bindlessTable, storageOnlyBuf, diagReadback;
        RENDER_CHECK(clusterOffsets.Init(RHIBufferDesc::Structured(64, 16, true, RHIMemoryLocation::Device, "M23_ClusterOffsets")) &&
                     clusterIndices.Init(RHIBufferDesc::Structured(256, 4, true, RHIMemoryLocation::Device, "M23_ClusterIndices")) &&
                     bindlessTable.Init(RHIBufferDesc::Structured(16, 64, false, RHIMemoryLocation::Device, "M23_BindlessMatTable")) &&
                     storageOnlyBuf.Init(RHIBufferDesc::Structured(16, 20, true, RHIMemoryLocation::Device, "M23_StorageOnly")) &&
                     [&]() {
                         RHIBufferDesc rbDesc;
                         rbDesc.Size = 256;
                         rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
                         rbDesc.DebugName = "M23_DiagReadback";
                         return diagReadback.Init(rbDesc);
                     }(),
            "M23-A1 physical cluster, bindless table, storage, and readback buffers created");

        RHIIndirectCommandBatch indirectBatch;
        RHIIndirectCommandBatchDesc batchDesc;
        batchDesc.MaxDrawCount = 16;
        batchDesc.FrameSlotCount = 2;
        batchDesc.RequestedMode = RHIIndirectCountMode::Auto;
        batchDesc.DebugName = "M23_CullIndirectBatch";
        RENDER_CHECK(indirectBatch.Init(batchDesc), "M23-A1 physical indirect command batch initialized");

        // Positive full chain: ClusterLightCulling -> CullIndirect -> VisibilityRaster -> VisibilityResolve -> DiagnosticReadback
        {
            RHICommandBuffer cmd;
            RENDER_CHECK(cmd.Init() && cmd.Begin(), "M23-A1 positive command recording begins");

            RenderGraph graph;
            graph.SetBackendPolicy(&activePolicy);
            std::string err;
            const auto visTex = M23GraphContract::ImportVisibilityAttachment(graph, "M23_Vis", visRG32, false, &err);
            const auto depthTex = graph.Import("M23_Depth", sceneDepth.GetNative(), false);
            RENDER_CHECK(visTex != UINT32_MAX && depthTex != UINT32_MAX, "M23-A1 visibility & depth imported");

            graph.AddPass("ClusterLightCulling", {});
            RENDER_CHECK(graph.RequirePassFeatures("ClusterLightCulling",
                             M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::ClusterLightCulling)) &&
                         M23GraphContract::DeclareBufferRole(graph, "ClusterLightCulling", Role::ClusterGridOffsetsCounts,
                             clusterOffsets.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false, &err) &&
                         M23GraphContract::DeclareBufferRole(graph, "ClusterLightCulling", Role::ClusterLightIndices,
                             clusterIndices.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false, &err),
                "M23-A1 ClusterLightCulling role declarations");

            graph.AddPass("CullIndirect", {});
            RENDER_CHECK(graph.RequirePassFeatures("CullIndirect",
                             M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::ClusterCutAndPhase1Cull)) &&
                         M23GraphContract::DeclareBufferRole(graph, "CullIndirect", Role::IndirectArgumentBuffer,
                             indirectBatch.AcquireArgumentLease(0), RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false, &err) &&
                         M23GraphContract::DeclareBufferRole(graph, "CullIndirect", Role::IndirectCountBuffer,
                             indirectBatch.AcquireCountLease(0), RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false, &err),
                "M23-A1 CullIndirect role declarations");

            graph.AddPass("VisibilityRaster", {
                {visTex, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve},
                {depthTex, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve}
            }, {"CullIndirect"});
            RENDER_CHECK(graph.RequirePassFeatures("VisibilityRaster",
                             M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::Phase1VisibilityRaster)) &&
                         M23GraphContract::DeclareBufferRole(graph, "VisibilityRaster", Role::IndirectArgumentBuffer,
                             indirectBatch.AcquireArgumentLease(0), RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, false, &err) &&
                         M23GraphContract::DeclareBufferRole(graph, "VisibilityRaster", Role::IndirectCountBuffer,
                             indirectBatch.AcquireCountLease(0), RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, false, &err),
                "M23-A1 VisibilityRaster role declarations");

            graph.AddPass("VisibilityResolve", {
                {visTex, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read},
                {depthTex, RHIResourceLayout::DepthStencilRead, RenderGraph::Access::Read}
            }, {"ClusterLightCulling", "VisibilityRaster"});
            RENDER_CHECK(graph.RequirePassFeatures("VisibilityResolve",
                             M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                         M23GraphContract::DeclareBufferRole(graph, "VisibilityResolve", Role::ClusterGridOffsetsCounts,
                             clusterOffsets.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, false, &err) &&
                         M23GraphContract::DeclareBufferRole(graph, "VisibilityResolve", Role::ClusterLightIndices,
                             clusterIndices.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, false, &err) &&
                         M23GraphContract::DeclareBufferRole(graph, "VisibilityResolve", Role::BindlessMaterialTable,
                             bindlessTable.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, &err),
                "M23-A1 VisibilityResolve role declarations");

            graph.AddPass("DiagnosticReadback", {}, {"ClusterLightCulling"});
            RENDER_CHECK(M23GraphContract::DeclareBufferRole(graph, "DiagnosticReadback", Role::ClusterGridOffsetsCounts,
                             clusterOffsets.AcquireLease(), RHIAccess::CopySource, RenderGraph::Access::Read, false, &err) &&
                         M23GraphContract::DeclareBufferRole(graph, "DiagnosticReadback", Role::DiagnosticReadback,
                             diagReadback.AcquireLease(), RHIAccess::CopyDest, RenderGraph::Access::Write, false, &err),
                "M23-A1 DiagnosticReadback role declarations");

            RENDER_CHECK(graph.Compile(true), "M23-A1 positive physical M23 graph compiles strictly");
            RENDER_CHECK(graph.BeginPass("ClusterLightCulling", cmd) &&
                         graph.BeginPass("CullIndirect", cmd) &&
                         graph.BeginPass("VisibilityRaster", cmd) &&
                         graph.BeginPass("VisibilityResolve", cmd) &&
                         graph.BeginPass("DiagnosticReadback", cmd),
                "M23-A1 all 5 graph passes begin with physical barriers");
            cmd.CopyBuffer(*diagReadback.GetNative(), 0, *clusterOffsets.GetNative(), 0, 256);
            graph.EndRecording();
            RENDER_CHECK(graph.IsComplete() && cmd.End() && cmd.Submit() && device.WaitIdle(),
                "M23-A1 physical M23 graph executes and retires cleanly on native GPU queue");
        }

        // Negative 1: Undeclared buffer use during active M23 pass recording is caught
        {
            RHICommandBuffer cmd;
            RENDER_CHECK(cmd.Init() && cmd.Begin(), "M23-A1 neg-undeclared recording begins");
            RenderGraph graph;
            graph.AddPass("DiagnosticReadback", {});
            std::string err;
            RENDER_CHECK(M23GraphContract::DeclareBufferRole(graph, "DiagnosticReadback", Role::DiagnosticReadback,
                             diagReadback.AcquireLease(), RHIAccess::CopyDest, RenderGraph::Access::Write, false, &err) &&
                         graph.Compile(true) && graph.BeginPass("DiagnosticReadback", cmd),
                "M23-A1 neg-undeclared partial setup");
            cmd.CopyBuffer(*diagReadback.GetNative(), 0, *clusterOffsets.GetNative(), 0, 64);
            RENDER_CHECK(!cmd.IsRecording() && !graph.GetError().empty() && !cmd.End() && !cmd.Submit(),
                "M23-A1 undeclared source buffer copy rejected and aborted safely");
        }

        // Negative 2: Wrong physical usage (ArgumentBuffer on storage-only buffer without ARGUMENT, Storage on read-only table)
        {
            RenderGraph gArg;
            gArg.AddPass("VisibilityRaster", {});
            std::string err;
            RENDER_CHECK(M23GraphContract::DeclareBufferRole(gArg, "VisibilityRaster", Role::IndirectArgumentBuffer,
                             storageOnlyBuf.AcquireLease(), RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true, &err) &&
                         !gArg.Compile(true) && !gArg.GetError().empty(),
                "M23-A1 strict Compile rejects ArgumentBuffer declared on buffer missing ARGUMENT usage");

            RenderGraph gRo;
            gRo.AddPass("UpdateTable", {});
            RENDER_CHECK(M23GraphContract::DeclareBufferRole(gRo, "UpdateTable", Role::BindlessMaterialTable,
                             bindlessTable.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false, &err) &&
                         !gRo.Compile(true) && !gRo.GetError().empty(),
                "M23-A1 strict Compile rejects ShaderResourceStorage declared on read-only Structured buffer");

            RHITexture colorOnly;
            RENDER_CHECK(colorOnly.Init(RHITextureDesc::RenderTarget2D(16, 16, RHITextureFormat::RGBA8_UNORM, "NotVis")),
                "M23-A1 non-integer color target");
            RenderGraph gBadVis;
            RENDER_CHECK(M23GraphContract::ImportVisibilityAttachment(gBadVis, "BadVis", colorOnly, true, &err) == UINT32_MAX &&
                         !err.empty(),
                "M23-A1 ImportVisibilityAttachment rejects non-integer RGBA8_UNORM target");
        }

        // Negative 3: Incompatible access mode and read-before-producer
        {
            RenderGraph gMode;
            gMode.AddPass("CullIndirect", {});
            std::string err;
            RENDER_CHECK(!M23GraphContract::DeclareBufferRole(gMode, "CullIndirect", Role::IndirectArgumentBuffer,
                             indirectBatch.AcquireArgumentLease(0), RHIAccess::ArgumentBuffer, RenderGraph::Access::Write, false, &err) &&
                         !err.empty(),
                "M23-A1 rejects Write access paired with ArgumentBuffer");

            RenderGraph gOrder;
            const auto unproducedVis = M23GraphContract::ImportVisibilityAttachment(gOrder, "UnproducedVis", visR32, false, &err);
            RENDER_CHECK(unproducedVis != UINT32_MAX, "M23-A1 R32_UINT visibility attachment accepted");
            gOrder.AddPass("VisibilityResolve", {{unproducedVis, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read}});
            RENDER_CHECK(!gOrder.Compile(true) && !gOrder.GetError().empty(),
                "M23-A1 rejects reading unproduced R32_UINT visibility attachment");

            RenderGraph gBufOrder;
            gBufOrder.AddPass("VisibilityResolve", {});
            RENDER_CHECK(M23GraphContract::DeclareBufferRole(gBufOrder, "VisibilityResolve", Role::ClusterLightIndices,
                             clusterIndices.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, false, &err) &&
                         !gBufOrder.Compile(true) && !gBufOrder.GetError().empty(),
                "M23-A1 rejects reading unproduced cluster index buffer");
        }

        // Negative 4: Stale generation detection on visibility texture and cluster buffer during recording
        {
            RHITexture regenVis;
            RENDER_CHECK(regenVis.Init(RHITextureDesc::RenderTarget2D(32, 32, RHITextureFormat::RG32_UINT, "RegenVis")),
                "M23-A1 regen vis init");
            RHIBuffer regenCluster;
            RENDER_CHECK(regenCluster.Init(RHIBufferDesc::Structured(32, 16, true, RHIMemoryLocation::Device, "RegenCluster")),
                "M23-A1 regen cluster init");
            std::string err;

            {
                RHICommandBuffer staleTexCmd;
                RENDER_CHECK(staleTexCmd.Init() && staleTexCmd.Begin(), "M23-A1 stale tex recording begins");
                RenderGraph gStaleTex;
                const auto priorTex = regenVis.GetHandle();
                const auto texId = M23GraphContract::ImportVisibilityAttachment(gStaleTex, "RegenVis", regenVis, true, &err);
                gStaleTex.AddPass("VisibilityResolve", {{texId, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read}});
                RENDER_CHECK(gStaleTex.Compile(true) && gStaleTex.BeginPass("VisibilityResolve", staleTexCmd),
                    "M23-A1 stale tex graph compiles and begins gen-1 pass");
                RENDER_CHECK(regenVis.Init(RHITextureDesc::RenderTarget2D(32, 32, RHITextureFormat::RG32_UINT, "RegenVis")) &&
                             regenVis.GetHandle() != priorTex,
                    "M23-A1 re-init visibility texture bumps generation");
                device.GetResources().RecordNativeUse(staleTexCmd.GetNative(), regenVis.GetSRV());
                RENDER_CHECK(!staleTexCmd.IsRecording() && !gStaleTex.GetError().empty() &&
                             !staleTexCmd.End() && !staleTexCmd.Submit(),
                    "M23-A1 rejects stale/mismatched visibility texture generation during recording");
            }

            {
                RHICommandBuffer staleBufCmd;
                RENDER_CHECK(staleBufCmd.Init() && staleBufCmd.Begin(), "M23-A1 stale buf recording begins");
                RenderGraph gStaleBuf;
                const auto priorBuf = regenCluster.GetHandle();
                gStaleBuf.AddPass("VisibilityResolve", {});
                RENDER_CHECK(M23GraphContract::DeclareBufferRole(gStaleBuf, "VisibilityResolve", Role::ClusterGridOffsetsCounts,
                                 regenCluster.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, &err) &&
                             gStaleBuf.Compile(true) && gStaleBuf.BeginPass("VisibilityResolve", staleBufCmd),
                    "M23-A1 stale buf graph compiles and begins gen-1 pass");
                RENDER_CHECK(regenCluster.Init(RHIBufferDesc::Structured(32, 16, true, RHIMemoryLocation::Device, "RegenCluster")) &&
                             regenCluster.GetHandle() != priorBuf,
                    "M23-A1 re-init cluster buffer bumps generation");
                device.GetResources().RecordNativeUse(staleBufCmd.GetNative(), regenCluster.GetSRV());
                RENDER_CHECK(!staleBufCmd.IsRecording() && !gStaleBuf.GetError().empty() &&
                             !staleBufCmd.End() && !staleBufCmd.Submit(),
                    "M23-A1 rejects stale/mismatched cluster buffer generation during recording");
            }
        }

        // Negative 5: Incompatible pass feature rejected by active device RenderBackendPolicy
        {
            RenderGraph gGatedRT;
            gGatedRT.SetBackendPolicy(&activePolicy);
            gGatedRT.AddPass("GatedM16RTTrace", {});
            RENDER_CHECK(gGatedRT.RequirePassFeatures("GatedM16RTTrace",
                             M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::GatedM16RTTrace)) &&
                         !gGatedRT.Compile(true) &&
                         gGatedRT.GetError().find("RayTracing") != std::string::npos,
                "M23-A1 active device policy rejects GatedM16RTTrace while M16 RT is deferred");

            RenderGraph gMesh;
            gMesh.SetBackendPolicy(&activePolicy);
            gMesh.AddPass("VisibilityMesh", {});
            const bool hasMeshShaders = caps.IsMeshShaderSupported && caps.SupportsMeshShaderInterface;
            RENDER_CHECK(gMesh.RequirePassFeatures("VisibilityMesh", { BackendFeature::MeshShaders }) &&
                         gMesh.Compile(true) == hasMeshShaders &&
                         (hasMeshShaders || gMesh.GetError().find("MeshShaders") != std::string::npos),
                "M23 active device policy admits MeshShaders pass when supported");

            RHIDeviceCapabilities unprobedMeshCaps = caps;
            unprobedMeshCaps.SupportsMeshShaderInterface = false;
            const auto unprobedMeshPolicy = RenderBackendPolicy::FromDevice(unprobedMeshCaps);
            RenderGraph gGatedMesh;
            gGatedMesh.SetBackendPolicy(&unprobedMeshPolicy);
            gGatedMesh.AddPass("VisibilityMesh", {});
            RENDER_CHECK(gGatedMesh.RequirePassFeatures("VisibilityMesh", { BackendFeature::MeshShaders }) &&
                         !gGatedMesh.Compile(true) &&
                         gGatedMesh.GetError().find("MeshShaders") != std::string::npos,
                "M23 device policy without MeshShaderInterface rejects MeshShaders pass");
        }
    }
    return true;
}

int main(int argc,char** argv) {
    RenderTests::ConfigureFailureReporting(); Log::Init();
    RHIDeviceDesc desc; desc.PreferredBackend=argc>1 && std::string(argv[1])=="vulkan" ? RHIType::Vulkan : RHIType::Direct3D12;
    desc.AllowFallback=false; desc.EnableNRIValidation=true;
    desc.EnableValidation=RHIDevice::IsGraphicsAPIValidationAvailable(desc.PreferredBackend);
    bool ok=RHIDevice::Get().Init(desc) && Run();
    RHIDevice::Get().Shutdown();
    ok=RenderTests::Check(GetRHIValidationErrorCount()==0,"native graph validation including teardown",__FILE__,__LINE__) && ok;
    std::cout << "RenderGraph authority " << (ok?"PASS":"FAIL") << '\n'; return ok?0:1;
}
