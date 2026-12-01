#include "RenderTestCommon.hpp"
#include <Kite/Log.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderTransientFrame.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <array>
#include <cstring>
#include <thread>

using namespace Kite;
using namespace Kite::RHI;
using Graph = RenderTransientGraph;

struct Fixture {
    RHIBuffer Upload, BufferReadback, ImageReadback;
    RHITexture Output;
    nri::TextureDataLayoutDesc ImageLayout{};
    std::array<uint32_t, 64> Pattern{};
    Graph::Plan Plan;
    std::vector<RenderTransientFrame::Import> Imports;
    uint32_t TempBuffer = 0, TempImage = 1, Input = 2, Destination = 3, BufferResult = 4, ImageResult = 5;
    bool Init() {
        for (uint32_t i = 0; i < Pattern.size(); ++i) Pattern[i] = 0x12340000 + i;
        RENDER_CHECK(Upload.Init(RHIBufferDesc::Vertex(sizeof(Pattern), RHIMemoryLocation::HostUpload), Pattern.data()), "real imported upload");
        RHIBufferDesc readback; readback.Size = sizeof(Pattern); readback.MemoryLocation = RHIMemoryLocation::HostReadback;
        auto outputDesc = RHITextureDesc::RenderTarget2D(8, 8);
        outputDesc.Usage = outputDesc.Usage | RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
        RENDER_CHECK(BufferReadback.Init(readback) && Output.Init(outputDesc), "external output generations");
        const auto& alignment = RHIDevice::Get().GetNRICore().GetDeviceDesc(*RHIDevice::Get().GetNRIDevice()).memoryAlignment;
        auto align = [](uint32_t n, uint32_t a) { return (n + a - 1) / a * a; };
        ImageLayout.rowPitch = align(8 * 4, alignment.uploadBufferTextureRow);
        ImageLayout.slicePitch = align(ImageLayout.rowPitch * 8, alignment.uploadBufferTextureSlice);
        readback.Size = ImageLayout.slicePitch;
        RENDER_CHECK(ImageReadback.Init(readback), "image readback with native pitch alignment");
        auto image = RHITextureDesc::RenderTarget2D(8, 8);
        image.Usage = image.Usage | RHITextureUsage::CopySource;
        Graph graph;
        Graph::ResourceDesc b; b.Name = "temporary buffer"; b.Type = Graph::Kind::TransientBuffer;
        b.Description = RHIBufferDesc::Vertex(sizeof(Pattern)); b.Memory = {sizeof(Pattern), 1}; graph.AddResource(b);
        Graph::ResourceDesc t; t.Name = "temporary image"; t.Type = Graph::Kind::TransientTexture;
        t.Description = image; t.Memory = {256, 1}; graph.AddResource(t);
        auto import = [&](std::string name, const RHITransientView& view, bool defined) {
            Graph::ResourceDesc desc; desc.Name = std::move(name); desc.Type = Graph::Kind::Imported;
            desc.Description = view.Description; desc.ContentsDefined = defined;
            Imports.push_back({graph.AddResource(std::move(desc)), view});
        };
        import("upload", MakeTransientView(Upload), true);
        import("output", MakeTransientView(Output), false);
        import("buffer readback", MakeTransientView(BufferReadback), false);
        import("image readback", MakeTransientView(ImageReadback), false);
        using U = Graph::Usage; using A = Graph::Access;
        graph.AddPass({"buffer upload", {{Input, U::CopySource}, {TempBuffer, U::CopyDest, A::Write}}});
        graph.AddPass({"color clear", {{TempImage, U::ColorAttachment, A::Write, Graph::Load::Clear}}});
        graph.AddPass({"export", {{TempImage, U::CopySource}, {Destination, U::CopyDest, A::Write},
            {TempBuffer, U::CopySource}, {BufferResult, U::CopyDest, A::Write}}});
        graph.AddPass({"readback", {{Destination, U::CopySource}, {ImageResult, U::CopyDest, A::Write}}});
        std::string error;
        RENDER_CHECK(graph.Compile(Plan, &error), "CPU plan for real native resources");
        return true;
    }
    bool Record(RenderTransientFrame& frame) {
        RENDER_CHECK(frame.Record(0, [&](RHICommandBuffer& cmd) {
            cmd.CopyBuffer(*frame.Get(TempBuffer)->Buffer, 0, *frame.Get(Input)->Buffer, 0, sizeof(Pattern));
            return true;
        }), "record transient buffer upload");
        RENDER_CHECK(frame.Record(1, [&](RHICommandBuffer& cmd) {
            nri::AttachmentDesc color{}; color.descriptor = frame.Get(TempImage)->RTV;
            color.loadOp = nri::LoadOp::CLEAR; color.storeOp = nri::StoreOp::STORE;
            color.clearValue.color.f = {0, 1, 0, 1};
            nri::RenderingDesc rendering{}; rendering.colors = &color; rendering.colorNum = 1;
            cmd.BeginRendering(rendering); cmd.EndRendering(); return true;
        }), "record graph-owned transient color target");
        RENDER_CHECK(frame.Record(2, [&](RHICommandBuffer& cmd) {
            cmd.CopyTexture(*frame.Get(Destination)->Texture, nullptr, *frame.Get(TempImage)->Texture, nullptr);
            cmd.CopyBuffer(*frame.Get(BufferResult)->Buffer, 0, *frame.Get(TempBuffer)->Buffer, 0, sizeof(Pattern)); return true;
        }), "record graph export to imported generations");
        RENDER_CHECK(frame.Record(3, [&](RHICommandBuffer& cmd) {
            nri::TextureRegionDesc region{}; region.width = region.height = 8; region.depth = 1;
            cmd.ReadbackTextureToBuffer(*frame.Get(ImageResult)->Buffer, ImageLayout, *frame.Get(Destination)->Texture, region);
            return true;
        }), "record graph readback");
        return true;
    }
    bool CheckPixels() {
        auto* bytes = static_cast<const unsigned char*>(ImageReadback.Map());
        RENDER_CHECK(bytes, "map actual image result");
        for (uint32_t y = 0; y < 8; ++y) for (uint32_t x = 0; x < 8; ++x) {
            const auto* pixel = bytes + y * ImageLayout.rowPitch + x * 4;
            RENDER_CHECK(pixel[0] == 0 && pixel[1] == 255 && pixel[2] == 0 && pixel[3] == 255, "all exported GPU pixels match green reference");
        }
        ImageReadback.Unmap();
        const auto* data = BufferReadback.Map();
        RENDER_CHECK(data && std::memcmp(data, Pattern.data(), sizeof(Pattern)) == 0, "all transient buffer bytes survive GPU copy/export");
        BufferReadback.Unmap(); return true;
    }
};

static bool PlacementOwnership() {
    auto& device = RHIDevice::Get(); const auto core = device.GetNRICore();
    const auto desc = RHITextureDesc::RenderTarget2D(8, 8);
    RHITransientRequirements queried;
    {
        unsigned allocations = 0;
        ScopedRHIFault fault([&](std::string_view operation) -> std::optional<nri::Result> {
            if (operation == "AllocateTextureMemory" || operation == "AllocateBufferMemory" || operation == "AllocateTransientMemory") {
                ++allocations; return nri::Result::FAILURE;
            } return {};
        });
        RENDER_CHECK(RHITransientResources::QueryRequirements(desc, queried) && allocations == 0,
            "query-only native probes allocate no backing memory");
    }
    nri::AllocateMemoryDesc allocation{}; allocation.size = queried.SizeBytes; allocation.type = queried.MemoryType;
    nri::Memory* backing = nullptr;
    RENDER_CHECK(core.AllocateMemory(*device.GetNRIDevice(), allocation, backing) == nri::Result::SUCCESS, "external placement backing");
    auto frees = std::make_shared<uint32_t>(0);
    auto memory = device.GetResources().Publish(RHIResourceKind::Memory, "placement ownership proof", {backing},
        [core, backing, frees] { ++*frees; core.FreeMemory(backing); });
    RENDER_CHECK(memory.IsLive(), "registered memory generation");
    RHITexture texture;
    RENDER_CHECK(!texture.InitPlaced(desc, backing, 1) && texture.InitPlaced(desc, backing), "placement rejects misalignment and binds valid offset");
    auto snapshot = texture.RetainGeneration();
    memory.Reset(); texture.Shutdown();
    RENDER_CHECK(snapshot.IsValid() && device.WaitIdle() && *frees == 0, "texture generation retains borrowed memory after owner release");
    snapshot.Shutdown();
    RENDER_CHECK(device.WaitIdle() && *frees == 1, "borrowed memory retires exactly once after final bound generation");
    RHITransientResources resources;
    RENDER_CHECK(resources.InitPlaced({desc}), "placed resource set");
    const auto previous = resources.Get(0)->Lease.GetHandle();
    {
        unsigned reached = 0;
        ScopedRHIFault fault([&](std::string_view operation) -> std::optional<nri::Result> {
            if (operation == "AllocateTransientMemory" && ++reached == 2) return nri::Result::FAILURE;
            return {};
        });
        RENDER_CHECK(!resources.InitPlaced({desc, desc}) && reached == 2 && resources.Get(0)->Lease.GetHandle() == previous,
            "partially allocated placement transaction preserves old set");
    }
    RENDER_CHECK(!resources.InitPlaced({desc, RHIBufferDesc::Vertex(256)}, {0, 0}) && resources.Get(0)->Lease.GetHandle() == previous,
        "incompatible texture/buffer pair cannot share a block");
    RENDER_CHECK(resources.InitPlaced({RHITextureDesc::DepthStencil2D(8, 8)}) && resources.Get(0)->DSV,
        "placed texture supports depth views");
    {
        bool reached = false;
        ScopedRHIFault fault([&](std::string_view operation) -> std::optional<nri::Result> {
            if (operation == "CreateTextureDSV") { reached = true; return nri::Result::FAILURE; } return {};
        });
        const auto old = resources.Get(0)->Lease.GetHandle();
        RENDER_CHECK(!resources.InitPlaced({RHITextureDesc::DepthStencil2D(8, 8)}) && reached &&
            resources.Get(0)->Lease.GetHandle() == old, "placed DSV failure rolls back without replacing prior depth");
    }
    return true;
}

static bool GraphAliasParity(bool failSubmit) {
    auto& device = RHIDevice::Get();
    auto texture = RHITextureDesc::RenderTarget2D(8, 8); texture.Usage = texture.Usage | RHITextureUsage::CopySource;
    const auto buffer = RHIBufferDesc::Vertex(256);
    std::array<uint32_t, 128> pattern{};
    for (uint32_t i = 0; i < pattern.size(); ++i) pattern[i] = 0xABCD0000 + i;
    RHIBuffer upload, imageReadback, bufferReadback;
    RENDER_CHECK(upload.Init(RHIBufferDesc::Vertex(sizeof(pattern), RHIMemoryLocation::HostUpload), pattern.data()), "alias graph upload");
    const auto alignment = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
    auto align = [](uint32_t n, uint32_t a) { return (n + a - 1) / a * a; };
    nri::TextureDataLayoutDesc layout{}; layout.rowPitch = align(32, alignment.uploadBufferTextureRow);
    layout.slicePitch = align(layout.rowPitch * 8, alignment.uploadBufferTextureSlice);
    RHIBufferDesc readback; readback.MemoryLocation = RHIMemoryLocation::HostReadback; readback.Size = layout.slicePitch * 2;
    RENDER_CHECK(imageReadback.Init(readback), "alias graph image readback");
    readback.Size = sizeof(pattern); RENDER_CHECK(bufferReadback.Init(readback), "alias graph buffer readback");
    Graph graph;
    for (uint32_t i = 0; i < 4; ++i) {
        Graph::ResourceDesc resource; resource.Name = "alias resource " + std::to_string(i); resource.AllowAlias = true;
        resource.Type = i < 2 ? Graph::Kind::TransientTexture : Graph::Kind::TransientBuffer;
        resource.Description = i < 2 ? RHITransientDesc{texture} : RHITransientDesc{buffer}; resource.Memory = {256, 1}; graph.AddResource(resource);
    }
    std::vector<RenderTransientFrame::Import> imports;
    for (const auto& view : {MakeTransientView(upload), MakeTransientView(imageReadback), MakeTransientView(bufferReadback)}) {
        Graph::ResourceDesc resource; resource.Name = "import " + std::to_string(imports.size()); resource.Description = view.Description;
        resource.ContentsDefined = imports.empty(); imports.push_back({graph.AddResource(resource), view});
    }
    using U = Graph::Usage; using A = Graph::Access;
    for (uint32_t i = 0; i < 2; ++i) {
        graph.AddPass({"clear/copy " + std::to_string(i), {{i, U::ColorAttachment, A::Write, Graph::Load::Clear},
            {i + 2, U::CopyDest, A::Write}, {4, U::CopySource}}, i ? std::vector<uint32_t>{1} : std::vector<uint32_t>{}});
        graph.AddPass({"export " + std::to_string(i), {{i, U::CopySource}, {i + 2, U::CopySource},
            {5, U::CopyDest, A::Write}, {6, U::CopyDest, A::Write}}});
    }
    Graph::Plan plan; RENDER_CHECK(graph.Compile(plan), "alias graph plan");
    auto record = [&](RenderTransientFrame& frame) {
        for (uint32_t i = 0; i < 2; ++i) {
            if (!frame.Record(i * 2, [&](RHICommandBuffer& commands) {
                if (frame.GetDiagnostics().Lifecycle != RenderTransientFrame::State::Recording) return false;
                nri::AttachmentDesc color{}; color.descriptor = frame.Get(i)->RTV;
                color.loadOp = nri::LoadOp::CLEAR; color.storeOp = nri::StoreOp::STORE;
                color.clearValue.color.f = i ? nri::Color32f{0, 1, 0, 1} : nri::Color32f{1, 0, 0, 1};
                nri::RenderingDesc rendering{}; rendering.colors = &color; rendering.colorNum = 1;
                commands.BeginRendering(rendering); commands.EndRendering();
                commands.CopyBuffer(*frame.Get(i + 2)->Buffer, 0, *frame.Get(4)->Buffer, i * 256, 256); return true;
            })) return false;
            if (frame.GetDiagnostics().Lifecycle != RenderTransientFrame::State::Recording) return false;
            if (!frame.Record(i * 2 + 1, [&](RHICommandBuffer& commands) {
                nri::TextureRegionDesc region{}; region.width = region.height = 8; region.depth = 1;
                auto destination = layout; destination.offset = i * layout.slicePitch;
                commands.ReadbackTextureToBuffer(*frame.Get(5)->Buffer, destination, *frame.Get(i)->Texture, region);
                commands.CopyBuffer(*frame.Get(6)->Buffer, i * 256, *frame.Get(i + 2)->Buffer, 0, 256); return true;
            })) return false;
        }
        return frame.GetDiagnostics().Lifecycle == RenderTransientFrame::State::Ready;
    };
    auto verify = [&] {
        const auto* pixels = static_cast<const uint8_t*>(imageReadback.Map());
        if (!pixels) return false;
        for (uint32_t i = 0; i < 2; ++i) for (uint32_t y = 0; y < 8; ++y) for (uint32_t x = 0; x < 8; ++x) {
            const auto* p = pixels + i * layout.slicePitch + y * layout.rowPitch + x * 4;
            if (p[0] != (i ? 0 : 255) || p[1] != (i ? 255 : 0) || p[2] || p[3] != 255) return false;
        }
        imageReadback.Unmap();
        const auto* data = bufferReadback.Map(); const bool match = data && std::memcmp(data, pattern.data(), sizeof(pattern)) == 0;
        bufferReadback.Unmap(); return match;
    };
    using Mode = RenderTransientFrame::AllocationMode;
    RenderTransientFrame frame;
    RENDER_CHECK(!device.GetCapabilities().SupportsTransientResourceAliasing && frame.Prepare(plan, imports, Mode::AliasingIfValidated) &&
        frame.GetPlan()->AliasEvents.empty() && frame.GetPlan()->Diagnostic.find("fallback") != std::string::npos,
        "unverified alias request chooses committed fallback before allocation");
    RENDER_CHECK(record(frame) && frame.Submit() && device.WaitForCompletion(frame.GetCompletion()) && verify(), "committed fallback reference pixels/bytes");
    const auto referenceBytes = frame.GetDiagnostics().AllocatedBackingBytes;
    RENDER_CHECK(frame.GetDiagnostics().Lifecycle == RenderTransientFrame::State::Submitted &&
        !frame.GetDiagnostics().UsesAliasing && frame.GetDiagnostics().Completion == frame.GetCompletion(), "committed generation metrics identify completion and actual mode");
    {
        bool reached = false;
        ScopedRHIFault fault([&](std::string_view operation) -> std::optional<nri::Result> {
            if (operation == "AllocateTransientMemory") { reached = true; return nri::Result::FAILURE; } return {};
        });
        RENDER_CHECK(!RHITransientResources::ProbeAliasing().Supported && reached &&
            !device.GetCapabilities().SupportsTransientResourceAliasing && frame.GetPublishedGeneration() == 1,
            "failed native probe cannot advertise alias capability or change published graph");
    }
    const auto probe = RHITransientResources::ProbeAliasing();
    std::cout << "Aliasing probe: " << probe.Diagnostic << " bytes " << probe.UnaliasedBytes << " -> " << probe.AliasedBytes << '\n';
    RENDER_CHECK(probe.Supported && probe.AliasedBytes < probe.UnaliasedBytes && device.GetCapabilities().SupportsTransientResourceAliasing,
        "real backend alias capability proof");
    RENDER_CHECK(frame.Prepare(plan, imports, Mode::AliasingIfValidated) && frame.GetPlan()->AliasEvents.size() == 2 &&
        frame.GetPlan()->BlockCount == 2 && frame.GetDiagnostics().AllocatedBackingBytes < referenceBytes,
        "native graph uses two queried shared blocks instead of four");
    const auto aliasedBytes = frame.GetDiagnostics().AllocatedBackingBytes;
    const auto diagnostics = frame.GetDiagnostics();
    RENDER_CHECK(diagnostics.Valid && diagnostics.UsesAliasing && diagnostics.UsesPlacedMemory &&
        diagnostics.RequestedMode == Mode::AliasingIfValidated && diagnostics.AliasEventCount == 2 &&
        diagnostics.NativeRequestedBytes == referenceBytes && diagnostics.AllocatedBackingBytes * 2 == referenceBytes &&
        diagnostics.EstimatedPlanBytes >= diagnostics.AllocatedBackingBytes &&
        diagnostics.Lifecycle == RenderTransientFrame::State::Prepared && diagnostics.RetainedPublishedBackingBytes == referenceBytes,
        "diagnostics distinguish native backing, aligned plan estimate and retained published generation");
    RENDER_CHECK(!frame.Get(1), "future aliased occupant cannot escape its declared pass");
    RENDER_CHECK(record(frame), "record real alias events before next occupants");
    if (failSubmit) {
        ScopedRHIFault fault([](std::string_view operation) -> std::optional<nri::Result> {
            if (operation == "QueueSubmit") return nri::Result::FAILURE; return {};
        });
        RENDER_CHECK(!frame.Submit() && frame.IsPoisoned() && frame.GetPublishedGeneration() == 1 && !frame.Abandon(),
            "failed aliased submission retains published reference and quarantines candidates");
        const auto firstError = frame.GetDiagnostics().FirstError;
        RENDER_CHECK(!frame.Submit() && frame.GetDiagnostics().Lifecycle == RenderTransientFrame::State::Poisoned &&
            frame.GetDiagnostics().FirstError == firstError && !firstError.empty(), "quarantined diagnostics preserve the first submit failure");
        return true;
    }
    RENDER_CHECK(frame.Submit() && !frame.Get(0) && device.WaitForCompletion(frame.GetCompletion()) && verify(),
        "aliased pixels/bytes equal committed reference; transient aliases cannot export after lifetime");
    const auto published = frame.GetPublishedGeneration();
    RENDER_CHECK(frame.Prepare(plan, imports, Mode::AliasingIfValidated), "alias barrier failure candidate");
    bool reached = false;
    {
        ScopedRHIFault fault([&](std::string_view operation) -> std::optional<nri::Result> {
            if (operation == "TransientAliasBarrier") { reached = true; return nri::Result::FAILURE; } return {};
        });
        RENDER_CHECK(!record(frame) && reached && !frame.Submit() && frame.GetPublishedGeneration() == published && frame.Abandon(),
            "failed alias barrier abandons the candidate without partial submit/publication");
    }
    RENDER_CHECK(frame.Prepare(plan, imports, Mode::AliasingIfValidated) && record(frame) && frame.Submit() &&
        device.WaitForCompletion(frame.GetCompletion()) && verify(), "aliased generation recovers after abandoned recording");
    bool reentrantBlocked = false;
    RENDER_CHECK(frame.Prepare(plan, imports, Mode::AliasingIfValidated) && !frame.Record(0, [&](auto&) {
        reentrantBlocked = !frame.Abandon(); return true;
    }) && reentrantBlocked && frame.Abandon(), "callback cannot destroy its own active recording transaction");
    auto unsupported = plan;
    std::get<RHITextureDesc>(unsupported.Resources[0].Description).Format = RHITextureFormat::RGBA8_SRGB;
    RENDER_CHECK(frame.Prepare(unsupported, imports, Mode::AliasingIfValidated) && frame.GetPlan()->AliasEvents.size() == 1 &&
        frame.GetPlan()->Allocations[0].Block != frame.GetPlan()->Allocations[1].Block && record(frame) && frame.Submit() &&
        device.WaitForCompletion(frame.GetCompletion()) && verify(), "unproven texture class stays unaliased while proven buffers may reuse");
    std::cout << "Graph backing bytes: " << referenceBytes << " -> " << aliasedBytes << '\n';
    return true;
}

static bool ExtendedAliasAndCacheParity() {
    auto& device = RHIDevice::Get();
    const auto align = [](uint32_t n, uint32_t a) { return (n + a - 1) / a * a; };
    const auto alignments = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
    nri::TextureDataLayoutDesc hdrLayout{};
    hdrLayout.rowPitch = align(8 * 8, alignments.uploadBufferTextureRow);
    hdrLayout.slicePitch = align(hdrLayout.rowPitch * 8, alignments.uploadBufferTextureSlice);
    nri::TextureDataLayoutDesc depthLayout{};
    depthLayout.rowPitch = align(8 * 4, alignments.uploadBufferTextureRow);
    depthLayout.slicePitch = align(depthLayout.rowPitch * 8, alignments.uploadBufferTextureSlice);

    RHIBuffer hdrReadback, depthReadback, storageUpload, storageReadback;
    RHIBufferDesc rbDesc; rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
    rbDesc.Size = hdrLayout.slicePitch * 2;
    RENDER_CHECK(hdrReadback.Init(rbDesc), "extended alias HDR readback buffer");
    rbDesc.Size = depthLayout.slicePitch * 2;
    RENDER_CHECK(depthReadback.Init(rbDesc), "extended alias depth readback buffer");
    std::array<uint32_t, 128> pattern{};
    for (uint32_t i = 0; i < pattern.size(); ++i) pattern[i] = 0x55AA0000u + i * 29u;
    RENDER_CHECK(storageUpload.Init(RHIBufferDesc::Vertex(sizeof(pattern), RHIMemoryLocation::HostUpload), pattern.data()),
                 "extended alias storage upload buffer");
    rbDesc.Size = sizeof(pattern);
    RENDER_CHECK(storageReadback.Init(rbDesc), "extended alias storage readback buffer");

    // 1. Verify UAV descriptor exposure on structured RHIBuffer + Storage RHITexture
    {
        auto storageTexDesc = RHITextureDesc::RenderTarget2D(8, 8, RHITextureFormat::RGBA16_FLOAT);
        storageTexDesc.Usage = storageTexDesc.Usage | RHITextureUsage::Storage | RHITextureUsage::CopySource;
        RHITexture storageTex;
        RHIBuffer rwBuf;
        RENDER_CHECK(storageTex.Init(storageTexDesc) && rwBuf.Init(RHIBufferDesc::Structured(64, 4, true)),
                     "storage texture and RW structured buffer creation");
        const auto texView = MakeTransientView(storageTex);
        const auto bufView = MakeTransientView(rwBuf);
        RENDER_CHECK(texView.UAV != nullptr && ValidateTransientView(texView) &&
                     bufView.UAV != nullptr && bufView.SRV != nullptr && ValidateTransientView(bufView),
                     "RHITransientView exposes validated UAV bindings for textures and storage buffers");
    }

    auto hdrDesc = RHITextureDesc::RenderTarget2D(8, 8, RHITextureFormat::RGBA16_FLOAT);
    hdrDesc.Usage = hdrDesc.Usage | RHITextureUsage::Storage | RHITextureUsage::CopySource;
    auto depthDesc = RHITextureDesc::DepthStencil2D(8, 8, RHITextureFormat::D32_FLOAT);
    depthDesc.Usage = depthDesc.Usage | RHITextureUsage::CopySource;
    const auto sbufDesc = RHIBufferDesc::Structured(64, 4, true);

    Graph g;
    auto addTransient = [&](const char* name, const RHITransientDesc& desc, uint64_t minBytes) {
        Graph::ResourceDesc r; r.Name = name; r.AllowAlias = true;
        r.Type = std::holds_alternative<RHITextureDesc>(desc) ? Graph::Kind::TransientTexture : Graph::Kind::TransientBuffer;
        r.Description = desc; r.Memory = {minBytes, 1};
        return g.AddResource(std::move(r));
    };
    const auto h0 = addTransient("hdr0", hdrDesc, 512);
    const auto h1 = addTransient("hdr1", hdrDesc, 512);
    const auto d0 = addTransient("depth0", depthDesc, 256);
    const auto d1 = addTransient("depth1", depthDesc, 256);
    const auto b0 = addTransient("sbuf0", sbufDesc, 256);
    const auto b1 = addTransient("sbuf1", sbufDesc, 256);

    auto addImport = [&](const char* name, const RHITransientView& view, bool defined,
                         std::vector<RenderTransientFrame::Import>& outImports) {
        Graph::ResourceDesc r; r.Name = name; r.Description = view.Description;
        r.ContentsDefined = defined;
        const auto id = g.AddResource(std::move(r));
        outImports.push_back({id, view});
        return id;
    };
    std::vector<RenderTransientFrame::Import> imports;
    const auto impHdrOut = addImport("hdrOut", MakeTransientView(hdrReadback), false, imports);
    const auto impDepthOut = addImport("depthOut", MakeTransientView(depthReadback), false, imports);
    const auto impBufIn = addImport("bufIn", MakeTransientView(storageUpload), true, imports);
    const auto impBufOut = addImport("bufOut", MakeTransientView(storageReadback), false, imports);

    using U = Graph::Usage; using A = Graph::Access;
    // Pass 0 writes first occupants; Pass 1 transitions hdr0/depth0/sbuf0 -> CopySource & reads/exports;
    // Pass 2 initializes second occupants on shared blocks; Pass 3 exports second occupants.
    g.AddPass({"write_first", {{h0, U::ColorAttachment, A::Write, Graph::Load::Clear},
                               {d0, U::DepthAttachment, A::Write, Graph::Load::Clear},
                               {b0, U::CopyDest, A::Write},
                               {impBufIn, U::CopySource}}});
    g.AddPass({"export_first", {{h0, U::CopySource}, {d0, U::CopySource}, {b0, U::CopySource},
                                {impHdrOut, U::CopyDest, A::Write},
                                {impDepthOut, U::CopyDest, A::Write},
                                {impBufOut, U::CopyDest, A::Write}}, {0}});
    g.AddPass({"write_second", {{h1, U::ColorAttachment, A::Write, Graph::Load::Clear},
                                {d1, U::DepthAttachment, A::Write, Graph::Load::Clear},
                                {b1, U::CopyDest, A::Write},
                                {impBufIn, U::CopySource}}, {1}});
    g.AddPass({"export_second", {{h1, U::CopySource}, {d1, U::CopySource}, {b1, U::CopySource},
                                 {impHdrOut, U::CopyDest, A::Write},
                                 {impDepthOut, U::CopyDest, A::Write},
                                 {impBufOut, U::CopyDest, A::Write}}, {2}});

    Graph::Plan plan;
    RENDER_CHECK(g.Compile(plan), "extended HDR/depth/storage graph compiles cleanly");

    auto recordExtended = [&](RenderTransientFrame& frame) -> bool {
        if (!frame.Record(0, [&](RHICommandBuffer& cmd) {
            if (!frame.Get(h0)->UAV || !frame.Get(b0)->UAV) return false;
            nri::AttachmentDesc c{}; c.descriptor = frame.Get(h0)->RTV;
            c.loadOp = nri::LoadOp::CLEAR; c.storeOp = nri::StoreOp::STORE;
            c.clearValue.color.f = {1.5f, 0.25f, 2.75f, 1.0f};
            nri::AttachmentDesc d{}; d.descriptor = frame.Get(d0)->DSV;
            d.loadOp = nri::LoadOp::CLEAR; d.storeOp = nri::StoreOp::STORE;
            d.clearValue.depthStencil.depth = 0.25f;
            nri::RenderingDesc r{}; r.colors = &c; r.colorNum = 1; r.depth = d;
            cmd.BeginRendering(r); cmd.EndRendering();
            cmd.CopyBuffer(*frame.Get(b0)->Buffer, 0, *frame.Get(impBufIn)->Buffer, 0, 256);
            return true;
        })) return false;
        if (!frame.Record(1, [&](RHICommandBuffer& cmd) {
            nri::TextureRegionDesc reg{}; reg.width = reg.height = 8; reg.depth = 1;
            cmd.ReadbackTextureToBuffer(*frame.Get(impHdrOut)->Buffer, hdrLayout, *frame.Get(h0)->Texture, reg);
            reg.planes = nri::PlaneBits::DEPTH;
            cmd.ReadbackTextureToBuffer(*frame.Get(impDepthOut)->Buffer, depthLayout, *frame.Get(d0)->Texture, reg);
            cmd.CopyBuffer(*frame.Get(impBufOut)->Buffer, 0, *frame.Get(b0)->Buffer, 0, 256);
            return true;
        })) return false;
        if (!frame.Record(2, [&](RHICommandBuffer& cmd) {
            if (!frame.Get(h1)->UAV || !frame.Get(b1)->UAV) return false;
            nri::AttachmentDesc c{}; c.descriptor = frame.Get(h1)->RTV;
            c.loadOp = nri::LoadOp::CLEAR; c.storeOp = nri::StoreOp::STORE;
            c.clearValue.color.f = {0.5f, 3.25f, 0.125f, 1.0f};
            nri::AttachmentDesc d{}; d.descriptor = frame.Get(d1)->DSV;
            d.loadOp = nri::LoadOp::CLEAR; d.storeOp = nri::StoreOp::STORE;
            d.clearValue.depthStencil.depth = 0.75f;
            nri::RenderingDesc r{}; r.colors = &c; r.colorNum = 1; r.depth = d;
            cmd.BeginRendering(r); cmd.EndRendering();
            cmd.CopyBuffer(*frame.Get(b1)->Buffer, 0, *frame.Get(impBufIn)->Buffer, 256, 256);
            return true;
        })) return false;
        if (!frame.Record(3, [&](RHICommandBuffer& cmd) {
            nri::TextureRegionDesc reg{}; reg.width = reg.height = 8; reg.depth = 1;
            auto hOut = hdrLayout; hOut.offset = hdrLayout.slicePitch;
            cmd.ReadbackTextureToBuffer(*frame.Get(impHdrOut)->Buffer, hOut, *frame.Get(h1)->Texture, reg);
            reg.planes = nri::PlaneBits::DEPTH;
            auto dOut = depthLayout; dOut.offset = depthLayout.slicePitch;
            cmd.ReadbackTextureToBuffer(*frame.Get(impDepthOut)->Buffer, dOut, *frame.Get(d1)->Texture, reg);
            cmd.CopyBuffer(*frame.Get(impBufOut)->Buffer, 256, *frame.Get(b1)->Buffer, 0, 256);
            return true;
        })) return false;
        return frame.GetDiagnostics().Lifecycle == RenderTransientFrame::State::Ready;
    };

    auto captureReadback = [&](std::vector<uint8_t>& outHdr, std::vector<uint8_t>& outDepth, std::vector<uint32_t>& outWords) -> bool {
        outHdr.clear(); outDepth.clear(); outWords.clear();
        const auto* hPtr = static_cast<const uint8_t*>(hdrReadback.Map());
        if (!hPtr) return false;
        for (uint32_t i = 0; i < 2; ++i)
            for (uint32_t y = 0; y < 8; ++y)
                outHdr.insert(outHdr.end(), hPtr + i * hdrLayout.slicePitch + y * hdrLayout.rowPitch,
                              hPtr + i * hdrLayout.slicePitch + y * hdrLayout.rowPitch + 8 * 8);
        hdrReadback.Unmap();
        const auto* dPtr = static_cast<const uint8_t*>(depthReadback.Map());
        if (!dPtr) return false;
        for (uint32_t i = 0; i < 2; ++i)
            for (uint32_t y = 0; y < 8; ++y)
                outDepth.insert(outDepth.end(), dPtr + i * depthLayout.slicePitch + y * depthLayout.rowPitch,
                                dPtr + i * depthLayout.slicePitch + y * depthLayout.rowPitch + 8 * 4);
        depthReadback.Unmap();
        for (uint32_t i = 0; i < 2; ++i) {
            const float expectedDepth = i ? 0.75f : 0.25f;
            for (uint32_t texel = 0; texel < 64; ++texel) {
                float actualDepth = 0.0f;
                std::memcpy(&actualDepth, outDepth.data() + (i * 64 + texel) * 4, 4);
                if (actualDepth != expectedDepth) return false;
            }
        }
        const auto* wPtr = static_cast<const uint32_t*>(storageReadback.Map());
        if (!wPtr || std::memcmp(wPtr, pattern.data(), sizeof(pattern)) != 0) return false;
        outWords.assign(wPtr, wPtr + pattern.size());
        storageReadback.Unmap();
        return true;
    };

    using Mode = RenderTransientFrame::AllocationMode;
    RenderTransientFrame refFrame;
    RENDER_CHECK(refFrame.Prepare(plan, imports, Mode::Committed) && recordExtended(refFrame) &&
                 refFrame.Submit() && device.WaitForCompletion(refFrame.GetCompletion()),
                 "committed reference HDR/depth/storage transient frame");
    const uint64_t refBytes = refFrame.GetDiagnostics().AllocatedBackingBytes;
    std::vector<uint8_t> refHdr, refDepth;
    std::vector<uint32_t> refWords;
    RENDER_CHECK(captureReadback(refHdr, refDepth, refWords), "committed HDR/depth/storage readback parity");

    // 2. Aliased frame on validated device reduces backing memory by 2x with exact parity
    RenderTransientCache cache;
    RHIViewTargetDesc desc1{}; desc1.Width = 1280; desc1.Height = 720; desc1.HDR = true; desc1.EnableBloom = true;
    RenderTransientFrame cachedFrame;
    RENDER_CHECK(cachedFrame.PrepareCached(cache, desc1, 1, plan, imports, Mode::AliasingIfValidated),
                 "cold cached HDR/depth/storage transient frame prepares");
    const auto d0Info = cachedFrame.GetDiagnostics();
    RENDER_CHECK(d0Info.UsesPlacedMemory && d0Info.UsesAliasing && d0Info.BlockCount == 3 &&
                 d0Info.AliasEventCount == 3 && d0Info.AllocatedBackingBytes * 2 == refBytes &&
                 !d0Info.FromPlanCache && !d0Info.FromAllocationCache,
                 "cold cached frame uses 3 aliased blocks (50% memory reduction) and records cache miss");
    RENDER_CHECK(recordExtended(cachedFrame) && cachedFrame.Submit() && device.WaitForCompletion(cachedFrame.GetCompletion()),
                 "cold cached aliased HDR/depth/storage execution");
    std::vector<uint8_t> aliasedHdr, aliasedDepth;
    std::vector<uint32_t> aliasedWords;
    RENDER_CHECK(captureReadback(aliasedHdr, aliasedDepth, aliasedWords) &&
                 aliasedHdr == refHdr && aliasedDepth == refDepth && aliasedWords == refWords,
                 "aliased HDR/depth/storage readbacks match committed reference bit-for-bit");

    // 3. Steady cached frames reuse compiled plan & placed allocations with 0 native resource creations & 0 QueueDrains
    const uint64_t drainsBefore = device.GetQueueDrainCount();
    bool unexpectedNativeWork = false;
    {
        ScopedRHIFault noNativeAlloc([&](std::string_view op) -> std::optional<nri::Result> {
            if (op == "CreateTexture" || op == "CreateBuffer" || op == "AllocateTransientMemory" ||
                op == "CreateCommandBuffer" || op == "QueueDrain") {
                unexpectedNativeWork = true;
                return nri::Result::FAILURE;
            }
            return {};
        });
        for (int s = 0; s < 4; ++s) {
            RENDER_CHECK(cachedFrame.PrepareCached(cache, desc1, 1, plan, imports, Mode::AliasingIfValidated),
                         "steady cached prepare hits without native allocations");
            const auto info = cachedFrame.GetDiagnostics();
            RENDER_CHECK(info.FromPlanCache && info.FromAllocationCache && info.UsesAliasing &&
                         info.AllocatedBackingBytes == d0Info.AllocatedBackingBytes,
                         "steady frame reports plan cache hit + allocation cache hit");
            RENDER_CHECK(recordExtended(cachedFrame) && cachedFrame.Submit() &&
                         device.WaitForCompletion(cachedFrame.GetCompletion()),
                         "steady cached frame executes and completes cleanly");
        }
    }
    RENDER_CHECK(!unexpectedNativeWork && device.GetQueueDrainCount() == drainsBefore,
                 "steady cached frames perform zero texture/buffer/memory/cmd creations and zero QueueDrains");
    auto stats = cache.GetStats();
    RENDER_CHECK(stats.PlanCompiles == 1 && stats.PlanCacheHits == 4 &&
                 stats.AllocationCreates == 1 && stats.AllocationCacheHits == 4 &&
                 stats.EntryCount == 1 && stats.SlotCount == 1,
                 "cache stats verify single compile + single allocation across 5 steady frames");

    // 4. Overlapping 3-frame-in-flight submissions expand ring safely then hit cache with zero allocations
    std::array<RenderTransientFrame, 3> overlapFrames;
    for (uint32_t f = 0; f < 3; ++f) {
        RENDER_CHECK(overlapFrames[f].PrepareCached(cache, desc1, 1, plan, imports, Mode::AliasingIfValidated) &&
                     recordExtended(overlapFrames[f]) && overlapFrames[f].Submit(),
                     "overlapping cached submissions acquire distinct ring slots cleanly");
    }
    for (uint32_t f = 0; f < 3; ++f) {
        RENDER_CHECK(device.WaitForCompletion(overlapFrames[f].GetCompletion()), "wait overlapping slot completions");
    }
    stats = cache.GetStats();
    RENDER_CHECK(stats.PlanCompiles == 1 && stats.PlanCacheHits == 7 && stats.SlotCount <= 3,
                 "overlapping cached frames reuse plan and cap allocation ring slots");
    unexpectedNativeWork = false;
    {
        ScopedRHIFault steadyRing([&](std::string_view op) -> std::optional<nri::Result> {
            if (op == "CreateTexture" || op == "CreateBuffer" || op == "AllocateTransientMemory" ||
                op == "CreateCommandBuffer" || op == "QueueDrain") {
                unexpectedNativeWork = true;
                return nri::Result::FAILURE;
            }
            return {};
        });
        RENDER_CHECK(cachedFrame.PrepareCached(cache, desc1, 1, plan, imports, Mode::AliasingIfValidated) &&
                     recordExtended(cachedFrame) && cachedFrame.Submit() &&
                     device.WaitForCompletion(cachedFrame.GetCompletion()),
                     "post-overlap steady frame reuses warmed ring slot with zero allocations");
    }
    RENDER_CHECK(!unexpectedNativeWork, "warmed multi-frame ring performs zero steady native allocations");

    // 5. Resize / TargetGeneration bump misses and caches new generation cleanly, then fault-rollback stays safe
    auto desc2 = desc1; desc2.Width = 1281; desc2.Height = 721;
    RENDER_CHECK(cachedFrame.PrepareCached(cache, desc2, 2, plan, imports, Mode::AliasingIfValidated) &&
                 !cachedFrame.GetDiagnostics().FromPlanCache && recordExtended(cachedFrame) &&
                 cachedFrame.Submit() && device.WaitForCompletion(cachedFrame.GetCompletion()),
                 "target resize / generation bump cleanly compiles and caches new entry");
    RENDER_CHECK(cachedFrame.PrepareCached(cache, desc2, 2, plan, imports, Mode::AliasingIfValidated) &&
                 cachedFrame.GetDiagnostics().FromPlanCache && cachedFrame.GetDiagnostics().FromAllocationCache &&
                 recordExtended(cachedFrame) && cachedFrame.Submit() &&
                 device.WaitForCompletion(cachedFrame.GetCompletion()),
                 "second frame at resized generation hits plan + allocation cache");

    {
        auto desc3 = desc2; desc3.EnableSubsurface = true;
        ScopedRHIFault allocFail([](std::string_view op) -> std::optional<nri::Result> {
            if (op == "AllocateTransientMemory") return nri::Result::OUT_OF_MEMORY;
            return {};
        });
        const auto pubBefore = cachedFrame.GetPublishedGeneration();
        const auto countBefore = cache.GetStats().EntryCount;
        RENDER_CHECK(!cachedFrame.PrepareCached(cache, desc3, 3, plan, imports, Mode::AliasingIfValidated) &&
                     cachedFrame.GetPublishedGeneration() == pubBefore && cache.GetStats().EntryCount == countBefore,
                     "faulted cached preparation leaves published generation and cache entries intact");
    }

    // 6. Test HDR + Storage + Depth without CopySource final usage (e.g. Color -> ShaderResource / Depth -> DepthRead)
    {
        Graph noCopy;
        auto addR = [&](const char* name, const RHITransientDesc& desc) {
            Graph::ResourceDesc r; r.Name = name; r.AllowAlias = true;
            r.Type = std::holds_alternative<RHITextureDesc>(desc) ? Graph::Kind::TransientTexture : Graph::Kind::TransientBuffer;
            r.Description = desc; r.Memory = {512, 1};
            return noCopy.AddResource(std::move(r));
        };
        const auto cA = addR("cA", hdrDesc);
        const auto cB = addR("cB", hdrDesc);
        auto extHdrOut = MakeTransientView(hdrReadback);
        Graph::ResourceDesc outR; outR.Name = "hdrOut"; outR.Description = extHdrOut.Description; outR.ContentsDefined = false;
        const auto ncOut = noCopy.AddResource(std::move(outR));
        noCopy.AddPass({"writeA", {{cA, U::ColorAttachment, A::Write, Graph::Load::Clear}}});
        noCopy.AddPass({"readA", {{cA, U::ShaderResource}}, {0}});
        noCopy.AddPass({"writeB", {{cB, U::ColorAttachment, A::Write, Graph::Load::Clear}}, {1}});
        noCopy.AddPass({"readB", {{cB, U::CopySource}, {ncOut, U::CopyDest, A::Write}}, {2}});
        Graph::Plan noCopyPlan;
        RENDER_CHECK(noCopy.Compile(noCopyPlan), "ShaderResource-ended HDR transient graph compiles");
        RenderTransientFrame f;
        RENDER_CHECK(f.Prepare(noCopyPlan, {{ncOut, extHdrOut}}, Mode::AliasingIfValidated) &&
                     f.GetDiagnostics().UsesAliasing && f.GetDiagnostics().AliasEventCount == 1,
                     "ShaderResource-ended HDR texture aliases cleanly onto next ColorAttachment clear");
        RENDER_CHECK(f.Record(0, [&](RHICommandBuffer& cmd) {
            nri::AttachmentDesc c{}; c.descriptor = f.Get(cA)->RTV;
            c.loadOp = nri::LoadOp::CLEAR; c.storeOp = nri::StoreOp::STORE;
            nri::RenderingDesc r{}; r.colors = &c; r.colorNum = 1;
            cmd.BeginRendering(r); cmd.EndRendering(); return true;
        }) && f.Record(1, [&](RHICommandBuffer&) { return true; }) &&
            f.Record(2, [&](RHICommandBuffer& cmd) {
                nri::AttachmentDesc c{}; c.descriptor = f.Get(cB)->RTV;
                c.loadOp = nri::LoadOp::CLEAR; c.storeOp = nri::StoreOp::STORE;
                c.clearValue.color.f = {0.5f, 3.25f, 0.125f, 1.0f};
                nri::RenderingDesc r{}; r.colors = &c; r.colorNum = 1;
                cmd.BeginRendering(r); cmd.EndRendering(); return true;
            }) && f.Record(3, [&](RHICommandBuffer& cmd) {
                nri::TextureRegionDesc reg{}; reg.width = reg.height = 8; reg.depth = 1;
                cmd.ReadbackTextureToBuffer(*f.Get(ncOut)->Buffer, hdrLayout, *f.Get(cB)->Texture, reg);
                return true;
            }) && f.Submit() && device.WaitForCompletion(f.GetCompletion()),
            "ShaderResource-ended aliased HDR execution succeeds without validation errors");
    }

    // 7. RenderTransientBorrowScope + RenderGraph PrePassAliasHook + RetireGeneration parity (U11-D2)
    {
        auto scopedTexDesc = hdrDesc;
        scopedTexDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                              RHITextureUsage::Storage | RHITextureUsage::CopySource;

        auto outDesc = RHITextureDesc::RenderTarget2D(8, 8, RHITextureFormat::RGBA16_FLOAT, "ScopeOut");
        outDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                        RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
        RHITexture scopeOut;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = hdrLayout.slicePitch;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer scopeReadback;
        RENDER_CHECK(scopeOut.Init(outDesc) && scopeReadback.Init(rbDesc),
                     "U11-D2 scope readback outputs initialized");

        Graph scopeGraph;
        Graph::ResourceDesc rA{}, rB{};
        rA.Name = "SSSTemp"; rA.Type = Graph::Kind::TransientTexture; rA.AllowAlias = true;
        rA.Description = scopedTexDesc; rA.Memory = {512, 1};
        rB.Name = "ScreenStorage"; rB.Type = Graph::Kind::TransientTexture; rB.AllowAlias = true;
        rB.Description = scopedTexDesc; rB.Memory = {512, 1};
        const auto resA = scopeGraph.AddResource(rA);
        const auto resB = scopeGraph.AddResource(rB);
        scopeGraph.AddPass({"ClearA", {{resA, U::ColorAttachment, A::Write, Graph::Load::Clear}}});
        scopeGraph.AddPass({"UseA", {{resA, U::ShaderResource}}, {0}});
        scopeGraph.AddPass({"ClearB", {{resB, U::ColorAttachment, A::Write, Graph::Load::Clear}}, {1}});
        scopeGraph.AddPass({"ExportB", {{resB, U::CopySource}}, {2}});
        Graph::Plan scopePlan;
        RENDER_CHECK(scopeGraph.Compile(scopePlan, Graph::Options{true}), "U11-D2 borrow scope plan compiled");

        RenderTransientCache scopeCache;
        RenderTransientBorrowScope scope;
        RENDER_CHECK(scope.Prepare(scopeCache, desc1, 10, scopePlan, Mode::AliasingIfValidated, 0xD201ull),
                     "U11-D2 borrow scope cold prepare succeeds");
        const auto coldDiag = scope.GetDiagnostics();
        RENDER_CHECK(coldDiag.Valid && coldDiag.UsesPlacedMemory && coldDiag.UsesAliasing &&
                     coldDiag.AliasEventCount == 1u && !coldDiag.FromPlanCache && !coldDiag.FromAllocationCache &&
                     coldDiag.AllocatedBackingBytes < coldDiag.NativeRequestedBytes,
                     "U11-D2 borrow scope aliases SSSTemp<->ScreenStorage and halves backing memory");
        auto* texA = scope.GetTexture(resA);
        auto* texB = scope.GetTexture(resB);
        RENDER_CHECK(texA && texA->IsValid() && texB && texB->IsValid(), "U11-D2 borrowed textures valid");

        auto executeBorrowedRG = [&](float clearR, float clearG, float clearB, bool verifyReadback) -> bool {
            RHICommandBuffer cmd;
            if (!cmd.Init() || !cmd.Begin() || !scope.KeepAliveAll(cmd)) return false;
            RenderGraph rg;
            const auto rgA = rg.Import("SSSTemp", scope.GetTexture(resA)->GetNative());
            const auto rgB = rg.Import("ScreenStorage", scope.GetTexture(resB)->GetNative());
            const auto rgOut = rg.Import("ScopeOut", scopeOut.GetNative());
            rg.AddPass("ClearA", {{rgA, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear}});
            rg.AddPass("UseA", {{rgA, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read}});
            rg.AddPass("ClearB", {{rgB, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear}});
            rg.AddPass("ExportB", {{rgB, RHIResourceLayout::CopySource, RenderGraph::Access::Read},
                                   {rgOut, RHIResourceLayout::CopyDest, RenderGraph::Access::Write}});
            rg.SetPrePassAliasHook([&](std::string_view, const std::vector<nri::Texture*>& textures,
                                       const std::vector<RHIResourceLayout>& layouts, RHICommandBuffer& c) {
                return scope.EmitAliasesForTextures(c, textures, layouts);
            });
            if (!rg.Compile(false, false)) return false;

            if (!rg.BeginPass("ClearA", cmd)) return false;
            {
                nri::AttachmentDesc c{}; c.descriptor = scope.GetTexture(resA)->GetRTV();
                c.loadOp = nri::LoadOp::CLEAR; c.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc r{}; r.colors = &c; r.colorNum = 1;
                cmd.BeginRendering(r); cmd.EndRendering();
            }
            if (!rg.BeginPass("UseA", cmd)) return false;
            if (!rg.BeginPass("ClearB", cmd)) return false;
            {
                nri::AttachmentDesc c{}; c.descriptor = scope.GetTexture(resB)->GetRTV();
                c.loadOp = nri::LoadOp::CLEAR; c.storeOp = nri::StoreOp::STORE;
                c.clearValue.color.f = {clearR, clearG, clearB, 1.0f};
                nri::RenderingDesc r{}; r.colors = &c; r.colorNum = 1;
                cmd.BeginRendering(r); cmd.EndRendering();
            }
            if (!rg.BeginPass("ExportB", cmd)) return false;
            cmd.CopyTexture(*scopeOut.GetNative(), nullptr, *scope.GetTexture(resB)->GetNative(), nullptr);
            if (verifyReadback) {
                cmd.TransitionTexture(scopeOut.GetNative(), RHIResourceLayout::CopyDest, RHIResourceLayout::CopySource);
                nri::TextureRegionDesc reg{}; reg.width = reg.height = 8; reg.depth = 1;
                cmd.ReadbackTextureToBuffer(*scopeReadback.GetNative(), hdrLayout, *scopeOut.GetNative(), reg);
                cmd.TransitionTexture(scopeOut.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::CopyDest);
            }
            rg.EndRecording();
            if (!cmd.End() || !cmd.Submit()) return false;
            const auto token = device.GetLastSubmittedToken();
            if (!scope.MarkSubmitted(token) || !device.WaitForCompletion(token)) return false;
            if (verifyReadback) {
                const auto* bytes = static_cast<const uint8_t*>(scopeReadback.Map());
                if (!bytes) return false;
                bool ok = true;
                for (uint32_t y = 0; y < 8u && ok; ++y) {
                    const auto* px = reinterpret_cast<const uint16_t*>(bytes + y * hdrLayout.rowPitch);
                    for (uint32_t x = 0; x < 8u && ok; ++x) {
                        const uint16_t* p = px + x * 4u;
                        // 0.25=0x3400, 1.5=0x3E00, 0.75=0x3A00, 1.0=0x3C00
                        ok = (p[0] == 0x3400u && p[1] == 0x3E00u && p[2] == 0x3A00u && p[3] == 0x3C00u);
                    }
                }
                scopeReadback.Unmap();
                if (!ok) return false;
            }
            return true;
        };

        RENDER_CHECK(executeBorrowedRG(0.25f, 1.5f, 0.75f, true),
                     "U11-D2 borrow scope + PrePassAliasHook executes and reads back exact aliased pixels");

        bool unexpectedAlloc = false;
        {
            ScopedRHIFault steady([&](std::string_view op) -> std::optional<nri::Result> {
                if (op == "CreateTexture" || op == "AllocateTransientMemory" || op == "QueueDrain") {
                    unexpectedAlloc = true;
                    return nri::Result::FAILURE;
                }
                return {};
            });
            RENDER_CHECK(scope.Prepare(scopeCache, desc1, 10, scopePlan, Mode::AliasingIfValidated, 0xD201ull) &&
                         scope.GetDiagnostics().FromPlanCache && scope.GetDiagnostics().FromAllocationCache &&
                         scope.GetDiagnostics().AllocatedBackingBytes == coldDiag.AllocatedBackingBytes &&
                         executeBorrowedRG(0.25f, 1.5f, 0.75f, true),
                         "U11-D2 steady borrow scope hits plan + allocation cache without native alloc or drain");
        }
        RENDER_CHECK(!unexpectedAlloc, "U11-D2 zero steady native allocations or drains under borrow scope");

        // Fault/Abandon rollback leaves warmed slot cleanly reusable
        RENDER_CHECK(scope.Prepare(scopeCache, desc1, 10, scopePlan, Mode::AliasingIfValidated, 0xD201ull),
                     "prepare before abandon");
        scope.Abandon();
        RENDER_CHECK(scope.Prepare(scopeCache, desc1, 10, scopePlan, Mode::AliasingIfValidated, 0xD201ull) &&
                     scope.GetDiagnostics().FromAllocationCache && executeBorrowedRG(0.25f, 1.5f, 0.75f, false),
                     "U11-D2 Abandon releases pending slot cleanly for immediate cache reuse");

        // Generation retirement prunes old generation without retaining stale heaps
        scope.ClearPublished();
        RENDER_CHECK(device.WaitIdle(), "drain before retiring generation 10");
        scopeCache.RetireGeneration(10);
        auto descNew = desc1; descNew.Width = 1281; descNew.Height = 721;
        RENDER_CHECK(scope.Prepare(scopeCache, descNew, 11, scopePlan, Mode::AliasingIfValidated, 0xD201ull) &&
                     scopeCache.GetStats().EntryCount == 1u,
                     "U11-D2 RetireGeneration prunes completed generation cleanly leaving EntryCount=1");
        scope.Abandon();
        scope.ClearPublished();
        scopeCache.Clear();
    }

    cache.Clear();
    return device.WaitIdle();
}

static bool Native(RHIType backend, bool failSubmit, bool placed, bool alias) {
    const auto allocation = placed ? RenderTransientFrame::AllocationMode::PlacedUnaliased : RenderTransientFrame::AllocationMode::Committed;
    auto& device = RHIDevice::Get();
    RHIDeviceDesc init; init.PreferredBackend = backend; init.AllowFallback = false; init.Headless = true;
    init.EnableNRIValidation = true; init.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);
    std::cout << "Validation: NRI=on; native API=" << (init.EnableValidation ? "on" : "NOT AVAILABLE") << '\n';
    RENDER_CHECK(device.Init(init) && !device.IsSoftwareAdapter(), "physical transient fixture and validation");
    if (alias) {
        const bool ok = GraphAliasParity(failSubmit) && (failSubmit || ExtendedAliasAndCacheParity());
        return device.WaitIdle() && device.Shutdown() && ok;
    }
    if (placed) RENDER_CHECK(PlacementOwnership(), "placed resource ownership and rollback proof");
    Fixture fixture; RENDER_CHECK(fixture.Init(), "native graph fixture");
    RenderTransientFrame frame;
    RENDER_CHECK(frame.Prepare(fixture.Plan, fixture.Imports, allocation) && frame.GetPublishedGeneration() == 0,
        "native allocation stays pending before submission");
    const auto actualBytes = frame.GetPlan()->RequestedBytes;
    RENDER_CHECK(actualBytes >= fixture.Plan.RequestedBytes, "native plan uses queried requirements");
    auto submittedLease = frame.Get(fixture.TempImage)->Lease;
    RENDER_CHECK(fixture.Record(frame), "record native graph");
    if (failSubmit) {
        ScopedRHIFault fault([](std::string_view operation) -> std::optional<nri::Result> {
            if (operation == "QueueSubmit") return nri::Result::FAILURE; return {};
        });
        RENDER_CHECK(!frame.Submit() && frame.IsPoisoned() && !frame.Abandon() && !frame.Submit() &&
            frame.GetPublishedGeneration() == 0 && device.GetResources().IsInUse(submittedLease),
            "ambiguous submit quarantines transitive generations and blocks retry");
    } else {
        RENDER_CHECK(frame.Submit() && frame.GetPublishedGeneration() == 1 && frame.GetCompletion(), "publish only after successful submit");
        RENDER_CHECK(device.WaitForCompletion(frame.GetCompletion()) && fixture.CheckPixels(), "real transient readback after checked completion");
        const auto old = frame.Get(fixture.TempImage)->Lease.GetHandle();
        const std::vector<const char*> boundaries = placed ?
            std::vector<const char*>{"CreateBuffer", "AllocateTransientMemory", "BindBufferMemory", "CreateTexture", "BindTextureMemory", "CreateTextureSRV", "CreateTextureRTV", "CreateCommandBuffer"} :
            std::vector<const char*>{"CreateBuffer", "AllocateBufferMemory", "BindBufferMemory", "CreateTexture", "AllocateTextureMemory", "BindTextureMemory", "CreateTextureSRV", "CreateTextureRTV", "CreateCommandBuffer"};
        for (const auto* boundary : boundaries) {
            unsigned reached = 0;
            ScopedRHIFault fault([&](std::string_view operation) -> std::optional<nri::Result> {
                if (operation == boundary) { ++reached; return nri::Result::FAILURE; } return {};
            });
            RENDER_CHECK(!frame.Prepare(fixture.Plan, fixture.Imports, allocation) && reached == 1 &&
                frame.GetPublishedGeneration() == 1 && frame.Get(fixture.TempImage)->Lease.GetHandle() == old,
                "every native candidate failure preserves published generation");
        }
        RENDER_CHECK(frame.Prepare(fixture.Plan, fixture.Imports, allocation) &&
            !frame.Record(1, [](auto&) { return true; }) && !frame.Submit() && frame.Abandon() &&
            frame.Get(fixture.TempImage)->Lease.GetHandle() == old, "wrong pass order abandons only candidate");
        RENDER_CHECK(frame.Prepare(fixture.Plan, fixture.Imports, allocation) &&
            !frame.Record(0, [](auto&) -> bool { throw std::runtime_error("injected callback"); }) &&
            !frame.Submit() && frame.Abandon(), "callback exception cannot publish partial graph");
        auto mismatched = fixture.Imports; mismatched[0].View.Description = RHIBufferDesc::Vertex(4);
        RENDER_CHECK(!frame.Prepare(fixture.Plan, mismatched, allocation) && frame.GetPublishedGeneration() == 1, "mismatched import rejects");
        auto forged = fixture.Plan;
        forged.Resources[fixture.Input].Description = mismatched[0].View.Description;
        RENDER_CHECK(!frame.Prepare(forged, mismatched, allocation), "matching forged metadata cannot override actual imported native description");
        bool wrongOwner = true;
        std::thread thread([&] { wrongOwner = frame.Prepare(fixture.Plan, fixture.Imports, allocation); }); thread.join();
        RENDER_CHECK(!wrongOwner, "wrong-owner native allocation rejects");
        RENDER_CHECK(frame.Prepare(fixture.Plan, fixture.Imports, allocation) && fixture.Record(frame) && frame.Submit() &&
            frame.GetPublishedGeneration() == 2 && device.WaitForCompletion(frame.GetCompletion()) && fixture.CheckPixels(),
            "replacement generation renders after rollback tests");
        RHIResourceLease retained;
        RHICompletionToken token;
        {
            RenderTransientFrame temporary;
            RENDER_CHECK(temporary.Prepare(fixture.Plan, fixture.Imports, allocation) && fixture.Record(temporary), "lifetime fixture recording");
            retained = temporary.Get(fixture.TempImage)->Lease;
            RENDER_CHECK(temporary.Submit(), "lifetime fixture submit"); token = temporary.GetCompletion();
        }
        RENDER_CHECK(retained.IsLive() && device.WaitForCompletion(token), "submission retains generation after graph wrapper destruction");
        std::cout << "Committed transient bytes: " << actualBytes << '\n';
    }
    RENDER_CHECK(device.WaitIdle(), "transient fixture bounded drain");
    RENDER_CHECK(device.Shutdown() && !frame.Get(fixture.TempImage) && !frame.GetDiagnostics().Valid, "closed device epoch invalidates graph views and metrics");
    return true;
}

int main(int argc, char** argv) {
    Kite::RenderTests::ConfigureFailureReporting(); Log::Init();
    const std::string mode = argc > 1 ? argv[1] : "policy";
    bool ok = true;
    try {
        if (mode == "policy") {
            RenderTransientFrame frame; Graph::Plan empty;
            ok = !frame.Prepare(empty) && !frame.Submit() && !frame.Get(0);
        } else ok = Native(mode.find("vulkan") == 0 ? RHIType::Vulkan : RHIType::Direct3D12,
            mode.find("fail_submit") != std::string::npos, mode.find("placed") != std::string::npos,
            mode.find("alias") != std::string::npos);
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; ok = false; }
    RHIDevice::Get().Shutdown();
    ok = Kite::RenderTests::Check(GetRHIValidationErrorCount() == 0, "native validation including transient teardown", __FILE__, __LINE__) && ok;
    std::cout << "Transient graph: " << (ok ? "PASS" : "FAIL") << '\n'; return ok ? 0 : 1;
}
