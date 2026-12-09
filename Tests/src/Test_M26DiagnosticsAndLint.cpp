#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/NaniteVisualizePass.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    glm::vec4 UnpackRGBA8(uint32_t packed) {
        return {
            static_cast<float>(packed & 0xFFu) / 255.0f,
            static_cast<float>((packed >> 8u) & 0xFFu) / 255.0f,
            static_cast<float>((packed >> 16u) & 0xFFu) / 255.0f,
            static_cast<float>((packed >> 24u) & 0xFFu) / 255.0f
        };
    }

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using Kite::RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:        return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT:return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:  return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:         return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE: return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:             return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:        return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                 return RHIResourceLayout::Present;
            case nri::Layout::UNDEFINED:
            default:                                   return RHIResourceLayout::Undefined;
        }
    }

    bool UploadR32UIntTexture(Kite::RHI::RHIDevice& device,
                              const Kite::RHI::RHITexture& tex,
                              const std::vector<uint32_t>& linearPixels,
                              Kite::RHI::RHIResourceLayout afterLayout) {
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        if (linearPixels.size() != static_cast<size_t>(w) * h) return false;

        const uint32_t align = std::max<uint32_t>(
            256u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rawRowBytes = w * static_cast<uint32_t>(sizeof(uint32_t));
        const uint32_t rowPitch = (rawRowBytes + align - 1u) & ~(align - 1u);
        std::vector<uint8_t> aligned(static_cast<size_t>(rowPitch) * h, 0u);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(aligned.data() + static_cast<size_t>(y) * rowPitch,
                        linearPixels.data() + static_cast<size_t>(y) * w,
                        rawRowBytes);
        }

        nri::TextureSubresourceUploadDesc sub{};
        sub.slices = aligned.data();
        sub.sliceNum = 1u;
        sub.rowPitch = rowPitch;
        sub.slicePitch = static_cast<uint32_t>(aligned.size());

        nri::TextureUploadDesc up{};
        up.texture = tex.GetNative();
        up.subresources = &sub;
        up.planes = nri::PlaneBits::COLOR;
        up.after.access = (afterLayout == Kite::RHI::RHIResourceLayout::ShaderResourceStorage)
            ? nri::AccessBits::SHADER_RESOURCE_STORAGE
            : nri::AccessBits::SHADER_RESOURCE;
        up.after.layout = (afterLayout == Kite::RHI::RHIResourceLayout::ShaderResourceStorage)
            ? nri::Layout::SHADER_RESOURCE_STORAGE
            : nri::Layout::SHADER_RESOURCE;
        up.after.stages = nri::StageBits::FRAGMENT_SHADER | nri::StageBits::COMPUTE_SHADER;
        return device.UploadData(&up, 1u, nullptr, 0u) == nri::Result::SUCCESS;
    }

    bool ReadbackRGBA8Texture(Kite::RHI::RHIDevice& device,
                              const Kite::RHI::RHITexture& tex,
                              Kite::RHI::RHIResourceLayout curLayout,
                              std::vector<uint32_t>& outPixels) {
        using namespace Kite::RHI;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t align = std::max<uint32_t>(
            256u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rawRowBytes = w * static_cast<uint32_t>(sizeof(uint32_t));
        const uint32_t rowPitch = (rawRowBytes + align - 1u) & ~(align - 1u);
        const uint64_t byteSize = static_cast<uint64_t>(rowPitch) * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = byteSize;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M26F11Readback";
        RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) {
            return false;
        }
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = rowPitch;
        dl.slicePitch = static_cast<uint32_t>(byteSize);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (curLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, curLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return false;
        }

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        mapped + static_cast<size_t>(y) * rowPitch,
                        rawRowBytes);
        }
        rb.Unmap();
        return true;
    }

    bool ClearColorTexture(Kite::RHI::RHIDevice& device,
                           const Kite::RHI::RHITexture& tex,
                           float r, float g, float b, float a) {
        using namespace Kite::RHI;
        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
        nri::AttachmentDesc att{};
        att.descriptor = tex.GetRTV();
        att.loadOp = nri::LoadOp::CLEAR;
        att.storeOp = nri::StoreOp::STORE;
        att.clearValue.color.f = { r, g, b, a };
        nri::RenderingDesc rd{};
        rd.colors = &att;
        rd.colorNum = 1u;
        cmd.BeginRendering(rd);
        cmd.EndRendering();
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
        return cmd.End() && cmd.Submit() && device.WaitIdle();
    }

    float ColorDist(uint32_t aPacked, uint32_t bPacked) {
        const glm::vec4 a = UnpackRGBA8(aPacked);
        const glm::vec4 b = UnpackRGBA8(bPacked);
        return glm::length(glm::vec3(a) - glm::vec3(b));
    }

    bool TestStandaloneNaniteVisualize(Kite::RHI::RHIDevice& device, Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        bool ok = true;

        NaniteVisualizePass pass;
        if (!pass.Init({ 3u, "TestNaniteVis" })) {
            return Check(false, std::string(tag) + ": NaniteVisualizePass::Init failed: " + pass.GetDiagnostic());
        }
        const auto& val = pass.GetLayoutValidation();
        ok &= Check(val.Valid && val.RootDwords <= MaxD3D12RootSignatureDwords,
                    std::string(tag) + ": NaniteVisualizePass root signature validation must pass <= 64 DWORDs (got " +
                    std::to_string(val.RootDwords) + ")");

        constexpr uint32_t kW = 128u;
        constexpr uint32_t kH = 128u;

        RHI::RHITexture visTex, odTex, outTex8, outTex16;
        RHI::RHITextureDesc visDesc{};
        visDesc.Width = kW;
        visDesc.Height = kH;
        visDesc.Format = RHI::RHITextureFormat::R32_UINT;
        visDesc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
        visDesc.DebugName = "TestVisBuf32";

        RHI::RHITextureDesc odDesc{};
        odDesc.Width = kW;
        odDesc.Height = kH;
        odDesc.Format = RHI::RHITextureFormat::R32_UINT;
        odDesc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
        odDesc.DebugName = "TestOverdraw32";
        auto col8Desc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "TestOut8");
        col8Desc.Usage = col8Desc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        auto col16Desc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA16_FLOAT, "TestOut16");
        col16Desc.Usage = col16Desc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;

        if (!visTex.Init(visDesc) || !odTex.Init(odDesc) || !outTex8.Init(col8Desc) || !outTex16.Init(col16Desc)) {
            return Check(false, std::string(tag) + ": Failed initializing NaniteVisualize textures.");
        }

        // Seed VisBuffer & atomic Overdraw across 5 semantic regions + empty margin
        std::vector<uint32_t> visPixels(static_cast<size_t>(kW) * kH, 0u);
        std::vector<uint32_t> odPixels(static_cast<size_t>(kW) * kH, 0u);
        for (uint32_t y = 0u; y < kH; ++y) {
            for (uint32_t x = 0u; x < kW; ++x) {
                const size_t idx = static_cast<size_t>(y) * kW + x;
                if (x >= 8u && x < 56u && y >= 8u && y < 56u) {
                    // Region 0: Cluster 0 (DAG L0, HW, Page 0=Root, 4 triangles, low overdraw=1)
                    const uint32_t tri = ((x >= 32u) ? 1u : 0u) + ((y >= 32u) ? 2u : 0u);
                    visPixels[idx] = EncodeVisBufferID32(0u, tri);
                    odPixels[idx] = 1u;
                } else if (x >= 72u && x < 120u && y >= 8u && y < 56u) {
                    // Region 1: Cluster 1 (DAG L2, SW, Page 1=Streamed, high overdraw=14)
                    const uint32_t tri = (x >= 96u) ? 1u : 0u;
                    visPixels[idx] = EncodeVisBufferID32(1u, tri);
                    odPixels[idx] = 14u;
                } else if (x >= 8u && x < 56u && y >= 72u && y < 120u) {
                    // Region 2: Cluster 2 (DAG L4, Programmable Cutout+WPO, Page 2=CoarserCut, overdraw=4)
                    visPixels[idx] = EncodeVisBufferID32(2u, 0u);
                    odPixels[idx] = 4u;
                } else if (x >= 72u && x < 96u && y >= 72u && y < 120u) {
                    // Region 3: Cluster 3 (DAG L1, HW, Page 3=Unloaded Red, overdraw=2)
                    visPixels[idx] = EncodeVisBufferID32(3u, 0u);
                    odPixels[idx] = 2u;
                } else if (x >= 96u && x < 120u && y >= 72u && y < 120u) {
                    // Region 4: Draw 4 (Discrete LOD fallback, HW, overdraw=2)
                    visPixels[idx] = EncodeVisBufferID32(4u, 0u);
                    odPixels[idx] = 2u;
                }
            }
        }
        ok &= Check(UploadR32UIntTexture(device, visTex, visPixels, RHI::RHIResourceLayout::ShaderResource),
                    std::string(tag) + ": Upload VisBuffer seed must succeed");
        ok &= Check(UploadR32UIntTexture(device, odTex, odPixels, RHI::RHIResourceLayout::ShaderResource),
                    std::string(tag) + ": Upload Overdraw seed must succeed");

        // Build compact CDAG blob in Arena containing 4 DAG nodes at Levels 0, 2, 4, 1
        constexpr uint32_t kArenaBytes = sizeof(GPUClusterDAGHeader) + sizeof(GPUClusterDAGLevelTable) + 4u * sizeof(GPUClusterDAGNode);
        std::vector<uint8_t> arenaBytes(kArenaBytes, 0u);
        GPUClusterDAGHeader dagHdr{};
        dagHdr.Magic = kClusterDAGGPUMagic;
        dagHdr.Version = kClusterDAGGPUVersion;
        dagHdr.NodeCount = 4u;
        dagHdr.NodesByteOffset = sizeof(GPUClusterDAGHeader) + sizeof(GPUClusterDAGLevelTable);
        dagHdr.TotalBlobBytes = kArenaBytes;
        std::memcpy(arenaBytes.data(), &dagHdr, sizeof(dagHdr));

        const std::array<uint32_t, 4> nodeLevels = { 0u, 2u, 4u, 1u };
        for (uint32_t n = 0u; n < 4u; ++n) {
            GPUClusterDAGNode node{};
            node.IndexRangeAndMeta = { 0u, 12u, nodeLevels[n], 0u };
            node.LinksAndFlags = { n, 10u + n, kClusterDAGInvalidIndex, 0u };
            std::memcpy(arenaBytes.data() + dagHdr.NodesByteOffset + n * sizeof(GPUClusterDAGNode),
                        &node, sizeof(node));
        }

        std::array<GPUInstanceData, 2> instances{};
        instances[0].IdentityAndGeneration = { 1u, 1u, 0u, 1u };
        instances[0].MaterialAndFlags = { 0u, 0u, kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident | kGPUInstanceFlagHasClusterDAG, 0u };
        instances[0].ClusterAndReserved = { 4u, 0u, kArenaBytes, 0xFFFFFFFFu };
        instances[1] = instances[0];
        instances[1].IdentityAndGeneration = { 2u, 2u, 0u, 1u };
        instances[1].MaterialAndFlags.z |= kGPUInstanceFlagHasWPO;

        std::array<VisDrawRecord, 5> recs{};
        recs[0] = { 0u, 0u, 0u, 0, 0u, kVisMaterialFlagBuiltInOpaque, 1u, 1u };
        recs[1] = { 0u, 1u, 0u, 0, 0u, kVisMaterialFlagBuiltInOpaque, 2u, 1u };
        recs[2] = { 1u, 2u, 0u, 0, 0u, kVisMaterialFlagCutout,        3u, 1u };
        recs[3] = { 0u, 3u, 0u, 0, 0u, kVisMaterialFlagBuiltInOpaque, 4u, 1u };
        recs[4] = { 0u, kClusterDAGInvalidIndex, 0u, 0, 0u, kVisMaterialFlagBuiltInOpaque, 5u, 1u };

        std::array<GPUSelectedCluster, 5> scs{};
        scs[0] = { 0u, 0u, 0u, 12u, 0, 0u, 0u, 1u };
        scs[1] = { 0u, 1u, 0u, 12u, 0, 0u, kSelectedClusterFlagSWRaster, 1u };
        scs[2] = { 1u, 2u, 0u, 12u, 0, 0u, 0u, 1u };
        scs[3] = { 0u, 3u, 0u, 12u, 0, 0u, 0u, 1u };
        scs[4] = { 0u, kClusterDAGInvalidIndex, 0u, 12u, 0, 0u, kSelectedClusterFlagDiscreteFallback, 1u };

        const std::array<uint32_t, 4> pageStates = { 2u, 3u, 1u, 0u }; // Root, Streamed, Coarser, Unloaded

        RHI::RHIBuffer arenaBuf, instBuf, recBuf, scBuf, pageBuf;
        RHI::RHIBufferDesc arenaDesc{};
        arenaDesc.Size = kArenaBytes;
        arenaDesc.Usage = RHI::RHIBufferUsage::ShaderResource;
        arenaDesc.MemoryLocation = RHI::RHIMemoryLocation::HostUpload;
        arenaDesc.ByteAddress = true;
        arenaDesc.DebugName = "VisArena";
        if (!arenaBuf.Init(arenaDesc, arenaBytes.data()) ||
            !instBuf.Init(RHI::RHIBufferDesc::Structured(2u, sizeof(GPUInstanceData), false, RHI::RHIMemoryLocation::HostUpload, "VisInst"), instances.data()) ||
            !recBuf.Init(RHI::RHIBufferDesc::Structured(5u, sizeof(VisDrawRecord), false, RHI::RHIMemoryLocation::HostUpload, "VisRec"), recs.data()) ||
            !scBuf.Init(RHI::RHIBufferDesc::Structured(5u, sizeof(GPUSelectedCluster), false, RHI::RHIMemoryLocation::HostUpload, "VisSC"), scs.data()) ||
            !pageBuf.Init(RHI::RHIBufferDesc::Structured(4u, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload, "VisPageStates"), pageStates.data())) {
            return Check(false, std::string(tag) + ": Failed initializing NaniteVisualize buffers.");
        }

        std::vector<std::vector<uint32_t>> modeOutputs(kNaniteVisualizeModeCount);
        for (uint32_t m = 1u; m < kNaniteVisualizeModeCount; ++m) {
            const auto mode = static_cast<NaniteVisualizeMode>(m);
            ok &= Check(ClearColorTexture(device, outTex8, 0.0f, 0.0f, 0.0f, 1.0f),
                        std::string(tag) + ": ClearColorTexture failed");

            NaniteVisualizeDispatchInputs in{};
            in.Mode = mode;
            in.Width = kW;
            in.Height = kH;
            in.DrawRecordCount = static_cast<uint32_t>(recs.size());
            in.SelectedClusterCount = static_cast<uint32_t>(scs.size());
            in.InstanceCount = static_cast<uint32_t>(instances.size());
            in.ArenaTotalBytes = kArenaBytes;
            in.PageStateCount = static_cast<uint32_t>(pageStates.size());
            in.ClustersPerPage = 1u;
            in.OverdrawScale = 12.0f;
            in.ShowBorders = true;
            in.LinearOutput = false;
            in.VisBuffer = &visTex;
            in.OverdrawTexture = (mode == NaniteVisualizeMode::OverdrawHeatmap) ? &odTex : nullptr;
            in.VisDrawRecords = &recBuf;
            in.SelectedClusters = &scBuf;
            in.GeometryArena = &arenaBuf;
            in.Instances = &instBuf;
            in.PageStates = &pageBuf;
            in.TargetColor = &outTex8;
            in.TargetColorFormat = nri::Format::RGBA8_UNORM;

            RHI::RHICommandBuffer cmd;
            RenderGraph rg;
            const auto rVis = rg.Import("TestVisBuf32", visTex.GetNative(), true);
            const auto rCol = rg.Import("TestOut8", outTex8.GetNative(), true);
            const auto rOd = (mode == NaniteVisualizeMode::OverdrawHeatmap)
                ? rg.Import("TestOverdraw32", odTex.GetNative(), true)
                : UINT32_MAX;
            const bool prepOk = pass.BeginFrame() && pass.Prepare(in) &&
                                pass.DeclarePass(rg, "NaniteVisualize", rVis, rCol, in, rOd) &&
                                rg.Compile(true, true);
            if (!prepOk || !cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin() ||
                !rg.BeginPass("NaniteVisualize", cmd) ||
                !pass.Record(cmd, in, true)) {
                return Check(false, std::string(tag) + ": Record failed for mode " + NaniteVisualizeModeName(mode) + ": " +
                             pass.GetDiagnostic() + " | " + rg.GetError());
            }
            rg.EndRecording();
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
                return Check(false, std::string(tag) + ": Submit/WaitIdle failed for mode " + NaniteVisualizeModeName(mode));
            }
            pass.StampCompletion(device.GetLastSubmittedToken());

            const auto colLease = device.GetResources().AcquireNative(outTex8.GetNative());
            const auto colState = colLease
                ? device.GetResources().GetTextureState(colLease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                : std::nullopt;
            const auto curLayout = colState.has_value()
                ? FromNRILayout(colState->layout)
                : RHI::RHIResourceLayout::ColorAttachment;
            ok &= Check(ReadbackRGBA8Texture(device, outTex8, curLayout, modeOutputs[m]),
                        std::string(tag) + ": Readback failed for mode " + NaniteVisualizeModeName(mode));
        }

        // Verify HDR RGBA16_FLOAT target path also records and submits without validation errors
        {
            ok &= Check(ClearColorTexture(device, outTex16, 0.0f, 0.0f, 0.0f, 1.0f),
                        std::string(tag) + ": Clear outTex16 failed");
            NaniteVisualizeDispatchInputs hdrIn{};
            hdrIn.Mode = NaniteVisualizeMode::Clusters;
            hdrIn.Width = kW;
            hdrIn.Height = kH;
            hdrIn.DrawRecordCount = static_cast<uint32_t>(recs.size());
            hdrIn.SelectedClusterCount = static_cast<uint32_t>(scs.size());
            hdrIn.InstanceCount = static_cast<uint32_t>(instances.size());
            hdrIn.ArenaTotalBytes = kArenaBytes;
            hdrIn.LinearOutput = true;
            hdrIn.VisBuffer = &visTex;
            hdrIn.VisDrawRecords = &recBuf;
            hdrIn.SelectedClusters = &scBuf;
            hdrIn.GeometryArena = &arenaBuf;
            hdrIn.Instances = &instBuf;
            hdrIn.TargetColor = &outTex16;
            hdrIn.TargetColorFormat = nri::Format::RGBA16_SFLOAT;

            RHI::RHICommandBuffer cmd;
            RenderGraph rg;
            const auto rVis = rg.Import("TestVisBuf32", visTex.GetNative(), true);
            const auto rCol16 = rg.Import("TestOut16", outTex16.GetNative(), true);
            const bool hdrOk = pass.BeginFrame() && pass.Prepare(hdrIn) &&
                               pass.DeclarePass(rg, "NaniteVisualizeHDR", rVis, rCol16, hdrIn) &&
                               rg.Compile(true, true) &&
                               cmd.Init(device.GetGraphicsQueue()) && cmd.Begin() &&
                               rg.BeginPass("NaniteVisualizeHDR", cmd) &&
                               pass.Record(cmd, hdrIn, true);
            if (hdrOk) {
                rg.EndRecording();
            }
            ok &= Check(hdrOk && cmd.End() && cmd.Submit() && device.WaitIdle(),
                        std::string(tag) + ": RGBA16_FLOAT NaniteVisualizePass execution failed: " +
                        pass.GetDiagnostic() + " | " + rg.GetError());
            pass.StampCompletion(device.GetLastSubmittedToken());
        }

        const auto pxAt = [&](size_t modeIdx, uint32_t x, uint32_t y) -> uint32_t {
            return modeOutputs[modeIdx][static_cast<size_t>(y) * kW + x];
        };

        // Semantic checks per mode at interior centers (away from borders)
        // 1. Triangles: triangles (20,20)=tri0 and (44,20)=tri1 inside Cluster 0 differ significantly
        ok &= Check(ColorDist(pxAt(1, 20, 20), pxAt(1, 44, 20)) > 0.15f,
                    std::string(tag) + ": Triangles mode must distinguish triangles within same cluster");
        // 2. Clusters: Cluster 0 interior uniformity (20,20) vs (44,20), while Cluster 0 vs Cluster 1 differ
        ok &= Check(ColorDist(pxAt(2, 20, 20), pxAt(2, 44, 20)) < 0.02f &&
                    ColorDist(pxAt(2, 20, 20), pxAt(2, 88, 20)) > 0.15f,
                    std::string(tag) + ": Clusters mode must be uniform inside cluster and distinct across clusters");
        // 3. DAGLevels: R0(L0)=Green, R1(L2)=Yellow, R2(L4)=Red, R3(L1)=Cyan, R4(Discrete)=Slate
        {
            const glm::vec4 cL0 = UnpackRGBA8(pxAt(3, 20, 20));
            const glm::vec4 cL2 = UnpackRGBA8(pxAt(3, 88, 20));
            const glm::vec4 cL4 = UnpackRGBA8(pxAt(3, 24, 90));
            const glm::vec4 cL1 = UnpackRGBA8(pxAt(3, 84, 90));
            const glm::vec4 cDisc = UnpackRGBA8(pxAt(3, 108, 90));
            ok &= Check(cL0.g > cL0.r + 0.4f && cL0.g > cL0.b + 0.4f, std::string(tag) + ": DAG L0 must be green");
            ok &= Check(cL2.r > 0.8f && cL2.g > 0.7f && cL2.b < 0.3f, std::string(tag) + ": DAG L2 must be yellow");
            ok &= Check(cL4.r > cL4.g + 0.5f && cL4.r > cL4.b + 0.5f, std::string(tag) + ": DAG L4 must be red");
            ok &= Check(cL1.g > 0.6f && cL1.b > 0.7f && cL1.r < 0.25f, std::string(tag) + ": DAG L1 must be cyan");
            ok &= Check(ColorDist(pxAt(3, 24, 90), pxAt(3, 108, 90)) > 0.2f, std::string(tag) + ": DAG Discrete differs from L4");
            (void)cDisc;
        }
        // 4. HWRasterVsSWRaster: R0(HW)=Magenta-Rose, R1(SW)=Cyan, R2(Prog)=Amber
        {
            const glm::vec4 cHW = UnpackRGBA8(pxAt(4, 20, 20));
            const glm::vec4 cSW = UnpackRGBA8(pxAt(4, 88, 20));
            const glm::vec4 cPR = UnpackRGBA8(pxAt(4, 24, 90));
            ok &= Check(cHW.r > 0.75f && cHW.b > 0.35f && cHW.g < 0.3f, std::string(tag) + ": HW raster must be magenta-rose");
            ok &= Check(cSW.g > 0.75f && cSW.b > 0.75f && cSW.r < 0.25f, std::string(tag) + ": SW raster must be cyan");
            ok &= Check(cPR.r > 0.8f && cPR.g > 0.5f && cPR.b < 0.25f, std::string(tag) + ": Programmable raster must be amber");
        }
        // 5. OverdrawHeatmap: R1 (od=14) hotter than R0 (od=1)
        {
            const glm::vec4 cLow = UnpackRGBA8(pxAt(5, 20, 20));
            const glm::vec4 cHigh = UnpackRGBA8(pxAt(5, 88, 20));
            ok &= Check(cHigh.r > cLow.r + 0.5f && cLow.b > cLow.r + 0.25f,
                        std::string(tag) + ": Overdraw heatmap high overdraw must glow warmer than low 1x region");
        }
        // 6. PageStreaming: P0(Root)=Teal, P1(Streamed)=Green, P2(Coarser)=Orange, P3(Unloaded)=Red
        {
            const glm::vec4 cRoot = UnpackRGBA8(pxAt(6, 20, 20));
            const glm::vec4 cStream = UnpackRGBA8(pxAt(6, 88, 20));
            const glm::vec4 cCoarse = UnpackRGBA8(pxAt(6, 24, 90));
            const glm::vec4 cUnloaded = UnpackRGBA8(pxAt(6, 84, 90));
            ok &= Check(cRoot.g > 0.6f && cRoot.b > 0.4f && cRoot.r < 0.2f, std::string(tag) + ": Page Root must be teal");
            ok &= Check(cStream.g > cStream.b + 0.3f && cStream.g > cStream.r + 0.3f, std::string(tag) + ": Page Streamed must be green");
            ok &= Check(cCoarse.r > 0.8f && cCoarse.g > 0.35f && cCoarse.g < 0.75f && cCoarse.b < 0.2f,
                        std::string(tag) + ": Page CoarserCut must be orange");
            ok &= Check(cUnloaded.r > 0.8f && cUnloaded.g < 0.25f && cUnloaded.b < 0.25f,
                        std::string(tag) + ": Page Unloaded must be red");
        }

        // Pairwise distinctness across all 6 modes on covered pixels
        for (uint32_t a = 1u; a < kNaniteVisualizeModeCount; ++a) {
            for (uint32_t b = a + 1u; b < kNaniteVisualizeModeCount; ++b) {
                uint32_t diffCount = 0u;
                uint32_t coveredCount = 0u;
                for (size_t idx = 0u; idx < visPixels.size(); ++idx) {
                    if (visPixels[idx] == 0u) continue;
                    ++coveredCount;
                    if (ColorDist(modeOutputs[a][idx], modeOutputs[b][idx]) > 0.08f) {
                        ++diffCount;
                    }
                }
                const double frac = (coveredCount > 0u)
                    ? (static_cast<double>(diffCount) / static_cast<double>(coveredCount)) : 0.0;
                ok &= Check(frac > 0.15,
                            std::string(tag) + ": Modes " +
                            NaniteVisualizeModeName(static_cast<NaniteVisualizeMode>(a)) + " vs " +
                            NaniteVisualizeModeName(static_cast<NaniteVisualizeMode>(b)) +
                            " must be distinct (diffFrac=" + std::to_string(frac) + ")");
            }
        }

        pass.Shutdown();
        return ok;
    }

    bool TestRendererDiagnosticsAndModes(Kite::RHI::RHIDevice& device, Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        bool ok = true;

        RHISceneRenderer renderer;
        if (!renderer.Init(device, false)) {
            return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed.");
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev = nullptr;
            RHISceneRenderer* R = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (R) R->Shutdown();
            }
        } rGuard{ &device, &renderer };

        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 256u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "F11SceneCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) ||
            !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "F11SceneDep"))) {
            return Check(false, std::string(tag) + ": Scene target allocation failed.");
        }

        auto sphere = RHI::RHIMesh::CreateSphere(1.0f, 24u, 16u);
        auto cube = RHI::RHIMesh::CreateCube(1.2f);
        if (!sphere || !cube) return false;

        RHI::RHIMaterialDesc md{};
        md.Name = "F11Mat";
        md.ShadingModel = RHI::RHIShadingModel::SolidColor;
        md.BaseColor = { 0.72f, 0.38f, 0.22f, 1.0f };
        md.Roughness = 0.4f;
        md.Metallic = 0.25f;
        auto mat = std::make_shared<RHI::RHIMaterial>(md);

        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.4f, 0.8f, 0.5f));
            sun.Color = { 1.0f, 0.95f, 0.9f };
            sun.Intensity = 2.5f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            RenderMeshInstance instA{};
            instA.EntityID = 101u;
            instA.StableUUID = 101ull;
            instA.WorldTransform = glm::translate(glm::mat4(1.0f), { -0.9f, 0.0f, -2.5f });
            instA.PrevWorldTransform = instA.WorldTransform;
            RenderMeshRecord sphereRec{};
            sphereRec.NativeMesh = sphere;
            sphereRec.NativeView = sphere->CaptureView();
            RenderMaterialRecord matRec{};
            matRec.RHIMaterialAsset = mat;
            matRec.AlbedoColor = md.BaseColor;
            matRec.Roughness = md.Roughness;
            matRec.Metallic = md.Metallic;
            world.EmplaceMeshInstance(instA, sphereRec, matRec);

            RenderMeshInstance instB = instA;
            instB.EntityID = 102u;
            instB.StableUUID = 102ull;
            instB.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.95f, 0.0f, -2.6f });
            instB.PrevWorldTransform = instB.WorldTransform;
            RenderMeshRecord cubeRec{};
            cubeRec.NativeMesh = cube;
            cubeRec.NativeView = cube->CaptureView();
            world.EmplaceMeshInstance(instB, cubeRec, matRec);
        }

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.0f, 2.2f });
        cam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);

        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableGTAO = false;
        settings.EnableSSR = false;
        settings.EnableBloom = false;
        settings.EnableTAA = false;
        settings.EnableFXAA = false;
        settings.EnableToneMapping = false;

        std::vector<std::vector<uint32_t>> rendered(kNaniteVisualizeModeCount);
        for (uint32_t m = 0u; m < kNaniteVisualizeModeCount; ++m) {
            const auto mode = static_cast<NaniteVisualizeMode>(m);
            settings.NaniteVisualize = mode;
            for (int f = 0; f < 2; ++f) {
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, m == 0u && f == 0);
            }
            if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) {
                return Check(false, std::string(tag) + ": RenderWorldView failed for NaniteVisualizeMode=" + NaniteVisualizeModeName(mode));
            }
            const auto& frameDiag = renderer.GetDiagnostics().GetFrame();
            const auto& nt = frameDiag.NaniteTelemetry;
            ok &= Check(nt.Active && nt.EligibleVisDrawCount >= 2u && nt.VisBufferBytes > 0ull &&
                        nt.VisualizeMode == NaniteVisualizeModeName(mode),
                        std::string(tag) + ": NaniteTelemetry must reflect Active VisBuffer + mode=" + NaniteVisualizeModeName(mode));
            if (mode != NaniteVisualizeMode::None) {
                bool sawNanitePass = false;
                for (const auto& p : frameDiag.Passes) {
                    if (p.Name == "NaniteVisualize") {
                        sawNanitePass = true;
                        ok &= Check(p.Group == "Debug" && p.Status == DiagnosticStatus::Success,
                                    std::string(tag) + ": NaniteVisualize pass must report Group=Debug & Success");
                    }
                }
                ok &= Check(sawNanitePass, std::string(tag) + ": NaniteVisualize pass must appear in RenderDiagnostics");
            }

            const auto lease = device.GetResources().AcquireNative(col.GetNative());
            const auto state = lease ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR) : std::nullopt;
            const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;
            ok &= Check(ReadbackRGBA8Texture(device, col, curLayout, rendered[m]),
                        std::string(tag) + ": Scene color readback failed");
        }

        uint32_t foregroundCount = 0u;
        for (uint32_t px : rendered[0]) {
            if ((px & 0x00FFFFFFu) != 0u) ++foregroundCount;
        }
        ok &= Check(foregroundCount >= 8000u,
                    std::string(tag) + ": Scene baseline must cover >= 8000 pixels (got " + std::to_string(foregroundCount) + ")");

        // Every visualize mode must noticeably alter the foreground rendered pixels vs None
        for (uint32_t m = 1u; m < kNaniteVisualizeModeCount; ++m) {
            uint32_t changedVsNone = 0u;
            for (size_t i = 0u; i < rendered[0].size(); ++i) {
                if (ColorDist(rendered[0][i], rendered[m][i]) > 0.08f) ++changedVsNone;
            }
            const uint32_t minExpected = std::max(4000u, (foregroundCount * 75u) / 100u);
            ok &= Check(changedVsNone >= minExpected,
                        std::string(tag) + ": Mode " + NaniteVisualizeModeName(static_cast<NaniteVisualizeMode>(m)) +
                        " must visibly overlay the scene (changed=" + std::to_string(changedVsNone) +
                        ", foreground=" + std::to_string(foregroundCount) + ")");
        }

        // Verify live rendered modes produce distinct outputs (Triangles vs DAGLevels vs HWRasterVsSWRaster vs OverdrawHeatmap)
        for (uint32_t mA : { 1u, 3u, 4u }) {
            for (uint32_t mB : { 3u, 4u, 5u }) {
                if (mA >= mB) continue;
                uint32_t modeDiff = 0u;
                for (size_t i = 0u; i < rendered[0].size(); ++i) {
                    if (ColorDist(rendered[mA][i], rendered[mB][i]) > 0.08f) ++modeDiff;
                }
                ok &= Check(modeDiff >= 4000u,
                            std::string(tag) + ": Live rendered modes " +
                            NaniteVisualizeModeName(static_cast<NaniteVisualizeMode>(mA)) + " vs " +
                            NaniteVisualizeModeName(static_cast<NaniteVisualizeMode>(mB)) +
                            " must be distinct (diff=" + std::to_string(modeDiff) + ")");
            }
        }

        // CPUForward fallback + NaniteVisualize must remain safe and emit nanite_visualize_unavailable fallback
        settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        settings.NaniteVisualize = NaniteVisualizeMode::Clusters;
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
        device.WaitIdle();
        ok &= Check(renderer.WasLastRenderSuccessful(),
                    std::string(tag) + ": CPUForward fallback render with NaniteVisualize set must succeed safely");
        const auto& fbDiag = renderer.GetDiagnostics().GetFrame();
        ok &= Check(!fbDiag.NaniteTelemetry.Active && fbDiag.NaniteTelemetry.FallbackForwardDrawCount >= 2u,
                    std::string(tag) + ": CPUForward render must report NaniteTelemetry.Active == false");
        bool sawUnavailableFallback = false;
        for (const auto& fb : fbDiag.Fallbacks) {
            if (fb.find("nanite_visualize_unavailable") != std::string::npos) {
                sawUnavailableFallback = true;
            }
        }
        ok &= Check(sawUnavailableFallback,
                    std::string(tag) + ": CPUForward + NaniteVisualize must emit nanite_visualize_unavailable diagnostic");

        return ok;
    }

    bool RunBackendTests(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " init unavailable; skipping.\n";
            return true;
        }
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init();
        }

        struct CleanupGuard {
            ~CleanupGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
                MemoryTelemetryRegistry::Get().Shutdown();
                Log::Shutdown();
            }
        } guard;

        bool ok = true;
        ok &= TestStandaloneNaniteVisualize(device, backend);
        ok &= TestRendererDiagnosticsAndModes(device, backend);
        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": RHIDevice reported GPU error during M26-F1.1 tests");
        std::cout << "[INFO] M26-F1.1 Diagnostics tests (" << tag << "): " << (ok ? "PASS" : "FAIL") << "\n";
        return ok;
    }

    bool TestNaniteAssetLintRulesG001ToG004() {
        using namespace Kite;
        std::error_code ec;
        const std::filesystem::path root =
            std::filesystem::temp_directory_path(ec) / "KiteM26DiagAndLint_Smoke";
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root / "assets", ec);
        struct DirGuard {
            std::filesystem::path Dir;
            ~DirGuard() {
                std::error_code e;
                std::filesystem::remove_all(Dir, e);
            }
        } guard{ root };

        auto writeProj = [&](u32 budgetMB) {
            auto proj = std::make_shared<Project>();
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            cfg.Name = "M26LintSmoke";
            cfg.StartScene = "Start.kitescene";
            cfg.AssetDirectory = "assets";
            cfg.DefaultCookProfile = "Development";
            cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
            for (auto& p : cfg.CookProfiles) {
                p.GenerateVirtualGeometryPages = false;
                p.NanitePagePoolBudgetMB = budgetMB;
            }
            ProjectSerializer ser(proj);
            return ser.Serialize(root / "Project.kiteproj");
        };

        auto writeScene = [&](const std::string& meshRel, const std::string& matRel) {
            std::string scene =
                "Scene: SmokeScene\nEntities:\n"
                "  - Entity: 1\n    MeshInstance3D:\n      AssetPath: \"" + meshRel + "\"\n"
                "    MaterialComponent:\n      AssetPath: \"" + matRel + "\"\n";
            std::string err;
            return FileSystem::WriteTextFileAtomically(root / "assets/Start.kitescene", scene, &err);
        };

        // Non-manifold mesh (G001), 64-tri grid with VPAG disabled + low threshold (G002),
        // Subsurface MaterialGraph (G004), and 16 MB invalid pool budget (G003).
        KiteMeshSource nmMesh;
        nmMesh.Name = "NM";
        nmMesh.Vertices = {
            { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }
        };
        nmMesh.Indices = { 0, 1, 2,  0, 1, 3,  0, 1, 4 }; // edge (0,1) incident to 3 triangles
        bool ok = Check(AssetSerializer::SaveToKiteText(root / "assets/nm.kiteasset", nmMesh), "Save nm.kiteasset");

        KiteMeshSource bigGrid;
        bigGrid.Name = "Grid";
        for (uint32_t z = 0; z <= 8; ++z)
            for (uint32_t x = 0; x <= 8; ++x)
                bigGrid.Vertices.push_back({ float(x), 0.0f, float(z) });
        for (uint32_t z = 0; z < 8; ++z)
            for (uint32_t x = 0; x < 8; ++x) {
                uint32_t i00 = z * 9 + x;
                bigGrid.Indices.insert(bigGrid.Indices.end(), { i00, i00 + 9, i00 + 1, i00 + 1, i00 + 9, i00 + 10 });
            }
        ok &= Check(AssetSerializer::SaveToKiteText(root / "assets/grid.kiteasset", bigGrid), "Save grid.kiteasset");

        MaterialGraphDocument mat = MaterialGraph::Create("SubsurfaceSmoke");
        mat.Identity = 92001ull;
        if (const auto* surfDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
            surfDef && surfDef->Signatures.size() > 3u) {
            mat.Nodes.front().Inputs.clear();
            for (const auto& pin : surfDef->Signatures[3].Inputs) {
                mat.Nodes.front().Inputs.push_back(MaterialGraphPin{ pin.Name, *pin.Type, pin.Default, {} });
            }
        }
        for (auto& p : mat.Nodes.front().Inputs) {
            if (p.Name == "SubsurfaceColor") p.Default = MaterialValue{ MaterialValueType::Float3, { 0.7f, 0.2f, 0.1f } };
            if (p.Name == "SubsurfaceRadius") p.Default = MaterialValue{ MaterialValueType::Float, { 1.0f } };
        }
        MaterialGraphDiagnostic mgErr;
        ok &= Check(MaterialGraph::Save(root / "assets/subsurf.kiteasset", mat, &mgErr),
                    "Save subsurface MaterialGraph");
        std::string ioErr;

        ok &= Check(writeProj(16u), "Write smoke project");
        {
            std::string s =
                "Scene: SmokeScene\nEntities:\n"
                "  - Entity: 1\n    MeshInstance3D:\n      AssetPath: \"nm.kiteasset\"\n"
                "    MaterialComponent:\n      AssetPath: \"subsurf.kiteasset\"\n"
                "  - Entity: 2\n    MeshInstance3D:\n      AssetPath: \"grid.kiteasset\"\n";
            ok &= Check(FileSystem::WriteTextFileAtomically(root / "assets/Start.kitescene", s, &ioErr),
                        "Write smoke scene");
        }

        AssetLintOptions opts{};
        opts.NaniteStreamingWarningTriangleThreshold = 64u;
        const AssetLintReport report = AssetLinter::LintProject(root / "Project.kiteproj", opts);
        auto hasCode = [&](CookGraphDiagnosticSeverity sev, const char* code) {
            for (const auto& d : report.Diagnostics) {
                if (d.Severity == sev && d.Code == code) return true;
            }
            return false;
        };
        ok &= Check(hasCode(CookGraphDiagnosticSeverity::Error, "G001"), "Smoke lint must detect G001");
        ok &= Check(hasCode(CookGraphDiagnosticSeverity::Warning, "G002"), "Smoke lint must detect G002");
        ok &= Check(hasCode(CookGraphDiagnosticSeverity::Error, "G003"), "Smoke lint must detect G003");
        ok &= Check(hasCode(CookGraphDiagnosticSeverity::Warning, "G004"), "Smoke lint must detect G004");
        (void)writeScene;
        std::cout << "[INFO] M26-F1.2 AssetLinter G001-G004 smoke check: " << (ok ? "PASS" : "FAIL") << "\n";
        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= TestNaniteAssetLintRulesG001ToG004();
    ok &= RunBackendTests(Kite::RHI::RHIType::Direct3D12);
    ok &= RunBackendTests(Kite::RHI::RHIType::Vulkan);

    if (!ok) {
        std::cerr << "[FAIL] KiteM26DiagnosticsAndLintTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM26DiagnosticsAndLintTests checks passed.\n";
    return 0;
}
