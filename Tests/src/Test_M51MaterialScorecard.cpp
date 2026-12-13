#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialFrameTrace.hpp>
#include <Kite/MaterialGeometryCapture.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/ShaderPrewarmer.hpp>

#include "Test_ImageParityHelper.hpp"
#include "Test_MinimalRenderSettings.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#ifndef KITE_SOURCE_DIR
#define KITE_SOURCE_DIR "."
#endif

namespace {

    using namespace Kite;
    using namespace Kite::RHI;

    // Byte-locked M51 layout invariants
    static_assert(sizeof(GPUBindlessMaterialRecord) == 128, "M51 scorecard: GPUBindlessMaterialRecord must remain 128 B");
    static_assert(sizeof(GPUMaterialReliefRecord) == 32, "M51 scorecard: GPUMaterialReliefRecord must remain 32 B");
    static_assert(sizeof(RHIMaterialConstants) == 256, "M51 scorecard: RHIMaterialConstants must remain 256 B");
    static_assert(sizeof(Kite::GPUInstanceData) == 256, "M51 scorecard: GPUInstanceData must remain 256 B");

    struct ScorecardOptions {
        bool CpuOnly = false;
        bool RunGPU = false;
        bool EnableValidation = true;
        bool SoakMode = false;
        std::filesystem::path TraceDir;
        std::filesystem::path GeometryDir;
        std::string Backend = "both";
        std::string Preset;
        bool Serial = false;
        bool DisableTessellation = false;
        uint32_t Width = 1280u;
        uint32_t Height = 720u;
        uint32_t TimedFrames = 24u;
    };

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    double Percentile(std::vector<double> vals, double pct) {
        if (vals.empty()) return 0.0;
        std::sort(vals.begin(), vals.end());
        const double pos = std::clamp(pct, 0.0, 1.0) * static_cast<double>(vals.size() - 1u);
        const size_t lo = static_cast<size_t>(pos);
        const size_t hi = (std::min)(lo + 1u, vals.size() - 1u);
        const double frac = pos - static_cast<double>(lo);
        return vals[lo] * (1.0 - frac) + vals[hi] * frac;
    }

    RHITextureDesc MakeRGBA8SRVDesc(uint32_t w, uint32_t h, uint32_t mips, const char* name) {
        RHITextureDesc desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = mips;
        desc.ArrayLayers = 1u;
        desc.SampleCount = 1u;
        desc.Format = RHITextureFormat::RGBA8_UNORM;
        desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = name;
        return desc;
    }

    std::shared_ptr<RHITexture> UploadRGBA8TextureWithMips(RHIDevice& device,
                                                           uint32_t w,
                                                           uint32_t h,
                                                           const std::vector<uint8_t>& rgba,
                                                           const char* name) {
        std::vector<std::vector<uint8_t>> mips{ rgba };
        std::vector<uint32_t> mipW{ w };
        std::vector<uint32_t> mipH{ h };
        while (mipW.back() > 1u || mipH.back() > 1u) {
            const uint32_t pw = mipW.back();
            const uint32_t ph = mipH.back();
            const uint32_t nw = (std::max)(1u, pw >> 1u);
            const uint32_t nh = (std::max)(1u, ph >> 1u);
            const auto& prev = mips.back();
            std::vector<uint8_t> next(static_cast<size_t>(nw) * nh * 4u, 0u);
            for (uint32_t y = 0u; y < nh; ++y) {
                for (uint32_t x = 0u; x < nw; ++x) {
                    const uint32_t sx0 = (std::min)(pw - 1u, x * 2u);
                    const uint32_t sx1 = (std::min)(pw - 1u, x * 2u + 1u);
                    const uint32_t sy0 = (std::min)(ph - 1u, y * 2u);
                    const uint32_t sy1 = (std::min)(ph - 1u, y * 2u + 1u);
                    for (uint32_t ch = 0u; ch < 4u; ++ch) {
                        const uint32_t sum =
                            prev[(static_cast<size_t>(sy0) * pw + sx0) * 4u + ch] +
                            prev[(static_cast<size_t>(sy0) * pw + sx1) * 4u + ch] +
                            prev[(static_cast<size_t>(sy1) * pw + sx0) * 4u + ch] +
                            prev[(static_cast<size_t>(sy1) * pw + sx1) * 4u + ch];
                        next[(static_cast<size_t>(y) * nw + x) * 4u + ch] = static_cast<uint8_t>((sum + 2u) / 4u);
                    }
                }
            }
            mips.push_back(std::move(next));
            mipW.push_back(nw);
            mipH.push_back(nh);
        }

        const uint32_t mipCount = static_cast<uint32_t>(mips.size());
        auto tex = std::make_shared<RHITexture>();
        if (!tex->Init(MakeRGBA8SRVDesc(w, h, mipCount, name)) || !tex->IsValid() || !tex->GetSRV()) {
            return nullptr;
        }
        std::vector<nri::TextureSubresourceUploadDesc> subs(mipCount);
        for (uint32_t m = 0u; m < mipCount; ++m) {
            subs[m].slices = mips[m].data();
            subs[m].sliceNum = 1u;
            subs[m].rowPitch = mipW[m] * 4u;
            subs[m].slicePitch = mipW[m] * mipH[m] * 4u;
        }
        nri::TextureUploadDesc up{};
        up.texture = tex->GetNative();
        up.subresources = subs.data();
        up.planes = nri::PlaneBits::COLOR;
        up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
        if (device.UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
            return nullptr;
        }
        device.GetResources().DefineViewAccess(tex->GetSRV(), nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE);
        return tex;
    }

    RHIResourceLayout FromNRILayout(nri::Layout layout) {
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
            case nri::Layout::UNDEFINED:
            default:                                    return RHIResourceLayout::Undefined;
        }
    }

    bool ReadbackRGBA8Bytes(RHIDevice& device, RHITexture& tex, std::vector<uint8_t>& outRGBA) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = (std::max)(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M51ScorecardReadback";
        if (!rb.Init(rbDesc)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHIResourceLayout::ShaderResource;

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = bufSize;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, curLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outRGBA.resize(static_cast<size_t>(w) * h * 4u);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outRGBA.data() + static_cast<size_t>(y) * w * 4u,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    MaterialGraphDocument BuildTerrainSyncGraphDoc() {
        MaterialGraphDocument vDoc = MaterialGraph::Create("M51_ScorecardTerrainSync");
        const auto* surfaceDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
        if (surfaceDef && !surfaceDef->Signatures.empty()) {
            vDoc.Nodes.front().Inputs.clear();
            decltype(&surfaceDef->Signatures.front()) bestSig = nullptr;
            for (const auto& sig : surfaceDef->Signatures) {
                for (const auto& inp : sig.Inputs) {
                    if (inp.Name == "Displacement") {
                        bestSig = &sig;
                        break;
                    }
                }
                if (bestSig) break;
            }
            if (!bestSig) return {};
            for (const auto& pin : bestSig->Inputs) {
                vDoc.Nodes.front().Inputs.push_back(MaterialGraphPin{ pin.Name, *pin.Type, pin.Default, {} });
            }
        }
        const uint64_t outId = vDoc.Nodes.front().ID;

        MaterialGraphNode uvN{};
        uvN.ID = 2u; uvN.Type = "InputUV";
        uvN.Outputs.push_back({ "uv", MaterialValueType::Float2 });
        MaterialGraphNode tcN{};
        tcN.ID = 3u; tcN.Type = "Constant";
        tcN.Properties.push_back({ "value", MaterialNodePropertyValue{ MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } } } });
        tcN.Outputs.push_back({ "value", MaterialValueType::Float2 });
        MaterialGraphNode magN{};
        magN.ID = 4u; magN.Type = "Constant";
        magN.Properties.push_back({ "value", MaterialNodePropertyValue{ MaterialValue{ MaterialValueType::Float, { 0.18f } } } });
        magN.Outputs.push_back({ "value", MaterialValueType::Float });

        const auto* tvDef = MaterialNodeRegistry::Builtins().Find("TerrainVirtualSplatBlend");
        if (tvDef && !tvDef->Signatures.empty()) {
            MaterialGraphNode tvNode{};
            tvNode.ID = 5u; tvNode.Type = "TerrainVirtualSplatBlend";
            for (const auto& inp : tvDef->Signatures[0].Inputs) {
                MaterialGraphPin pin{ inp.Name, *inp.Type, inp.Default, {} };
                if (inp.Name == "indirectionSize" && pin.Default) {
                    pin.Default->Components = { 1.0f, 1.0f };
                } else if (inp.Name == "atlasParams" && pin.Default) {
                    pin.Default->Components = { 1.0f, 1.0f, 32.0f, 1.0f };
                } else if (inp.Name == "layerCount" && pin.Default) {
                    pin.Default->Components = { 1.0f };
                } else if (inp.Name == "layerTiling0" && pin.Default) {
                    pin.Default->Components = { 0.5f, 0.5f, 0.5f, 0.5f };
                }
                tvNode.Inputs.push_back(std::move(pin));
            }
            for (const auto& o : tvDef->Signatures[0].Outputs) {
                tvNode.Outputs.push_back(MaterialGraphPin{ o.Name, *o.Type, o.Default, {} });
            }
            vDoc.Nodes.push_back(uvN);
            vDoc.Nodes.push_back(tcN);
            vDoc.Nodes.push_back(magN);
            vDoc.Nodes.push_back(tvNode);
            vDoc.Connections.push_back({ { 2u, "uv" }, { 5u, "uv" }, {} });
            vDoc.Connections.push_back({ { 3u, "value" }, { 5u, "tileCoord" }, {} });
            vDoc.Connections.push_back({ { 5u, "baseColor" }, { outId, "BaseColor" }, {} });
            vDoc.Connections.push_back({ { 5u, "normal" }, { outId, "Normal" }, {} });
            vDoc.Connections.push_back({ { 5u, "roughness" }, { outId, "Roughness" }, {} });
            vDoc.Connections.push_back({ { 5u, "ao" }, { outId, "AO" }, {} });
            vDoc.Connections.push_back({ { 5u, "height" }, { outId, "Displacement" }, {} });
            vDoc.Connections.push_back({ { 4u, "value" }, { outId, "DisplacementMagnitude" }, {} });
        }
        return vDoc;
    }

    struct ReliefTextureSet {
        std::shared_ptr<RHITexture> PomAlbedo;
        std::shared_ptr<RHITexture> Normal;
        std::shared_ptr<RHITexture> PackedORM;
        std::shared_ptr<RHITexture> ExplicitHeight;
        std::shared_ptr<RHITexture> Splat0;
        std::shared_ptr<RHITexture> Splat1;
        std::shared_ptr<RHITexture> Indir;
        std::shared_ptr<RHITexture> TerrAlbedoA;
        std::shared_ptr<RHITexture> TerrAlbedoB;
        std::shared_ptr<RHITexture> TerrNormal;
        std::shared_ptr<RHITexture> TerrORM;
        std::shared_ptr<RHITexture> TerrHeight;
    };

    ReliefTextureSet BuildScorecardTextures(RHIDevice& device) {
        ReliefTextureSet out{};
        constexpr uint32_t S = 64u;
        constexpr float kTwoPi = 6.28318530718f;
        std::vector<uint8_t> pomAlb(S * S * 4u), nrm(S * S * 4u), orm(S * S * 4u), hgt(S * S * 4u);
        for (uint32_t y = 0u; y < S; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(S);
            for (uint32_t x = 0u; x < S; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(S);
                const float cx = 0.5f - 0.5f * std::cos(kTwoPi * u * 3.0f);
                const float cy = 0.5f - 0.5f * std::cos(kTwoPi * v * 3.0f);
                const float dome = cx * cy;
                const float h = 0.94f * (dome * dome * (3.0f - 2.0f * dome));
                const uint8_t hb = static_cast<uint8_t>(std::clamp(std::lround(h * 255.0f), 0l, 255l));
                const size_t o = (static_cast<size_t>(y) * S + x) * 4u;
                pomAlb[o + 0u] = static_cast<uint8_t>(165 + hb / 4);
                pomAlb[o + 1u] = static_cast<uint8_t>(150 + hb / 4);
                pomAlb[o + 2u] = static_cast<uint8_t>(135 + hb / 5);
                pomAlb[o + 3u] = 255u;
                nrm[o + 0u] = 128u; nrm[o + 1u] = 128u; nrm[o + 2u] = 255u; nrm[o + 3u] = 255u;
                orm[o + 0u] = 235u; orm[o + 1u] = 175u; orm[o + 2u] = 0u; orm[o + 3u] = hb;
                hgt[o + 0u] = hb; hgt[o + 1u] = hb; hgt[o + 2u] = hb; hgt[o + 3u] = 255u;
            }
        }
        out.PomAlbedo = UploadRGBA8TextureWithMips(device, S, S, pomAlb, "M51Score_PomAlb");
        out.Normal = UploadRGBA8TextureWithMips(device, S, S, nrm, "M51Score_FlatNrm");
        out.PackedORM = UploadRGBA8TextureWithMips(device, S, S, orm, "M51Score_PackedORM");
        out.ExplicitHeight = UploadRGBA8TextureWithMips(device, S, S, hgt, "M51Score_ExplicitH");

        const uint32_t aw = S * 4u, ah = S * 2u;
        std::vector<uint8_t> tAlbA(static_cast<size_t>(aw) * ah * 4u, 255u);
        std::vector<uint8_t> tAlbB(static_cast<size_t>(aw) * ah * 4u, 255u);
        std::vector<uint8_t> tNrm(static_cast<size_t>(aw) * ah * 4u, 255u);
        std::vector<uint8_t> tOrm(static_cast<size_t>(aw) * ah * 4u, 255u);
        std::vector<uint8_t> tHgt(static_cast<size_t>(aw) * ah * 4u, 0u);
        for (size_t i = 0u; i < static_cast<size_t>(aw) * ah; ++i) {
            tNrm[i * 4u + 0u] = 128u; tNrm[i * 4u + 1u] = 128u; tNrm[i * 4u + 2u] = 255u;
            tHgt[i * 4u + 3u] = 255u;
        }
        for (uint32_t y = 0u; y < S; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(S);
            for (uint32_t x = 0u; x < S; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(S);
                const float dome = (0.5f - 0.5f * std::cos(kTwoPi * u * 2.0f)) *
                                   (0.5f - 0.5f * std::cos(kTwoPi * v * 2.0f));
                const uint8_t hb = static_cast<uint8_t>(std::clamp(std::lround(dome * 220.0f), 0l, 220l));
                const size_t o = (static_cast<size_t>(y) * aw + x) * 4u;
                tAlbA[o + 0u] = 88u;  tAlbA[o + 1u] = 175u; tAlbA[o + 2u] = 76u;  tAlbA[o + 3u] = 255u;
                tAlbB[o + 0u] = 188u; tAlbB[o + 1u] = 110u; tAlbB[o + 2u] = 58u;  tAlbB[o + 3u] = 255u;
                tOrm[o + 0u] = 230u;  tOrm[o + 1u] = 190u;  tOrm[o + 2u] = 0u;   tOrm[o + 3u] = hb;
                tHgt[o + 0u] = hb;    tHgt[o + 1u] = hb;    tHgt[o + 2u] = hb;   tHgt[o + 3u] = 255u;
            }
        }
        std::vector<uint8_t> sp0(32u * 32u * 4u, 0u), sp1(32u * 32u * 4u, 0u), ind(4u, 0u);
        for (size_t i = 0u; i < 32u * 32u; ++i) sp0[i * 4u + 0u] = 255u;
        ind[2] = 255u; ind[3] = 255u;

        out.Splat0 = UploadRGBA8TextureWithMips(device, 32u, 32u, sp0, "M51Score_Sp0");
        out.Splat1 = UploadRGBA8TextureWithMips(device, 32u, 32u, sp1, "M51Score_Sp1");
        out.Indir = UploadRGBA8TextureWithMips(device, 1u, 1u, ind, "M51Score_Ind");
        out.TerrAlbedoA = UploadRGBA8TextureWithMips(device, aw, ah, tAlbA, "M51Score_TAlbA");
        out.TerrAlbedoB = UploadRGBA8TextureWithMips(device, aw, ah, tAlbB, "M51Score_TAlbB");
        out.TerrNormal = UploadRGBA8TextureWithMips(device, aw, ah, tNrm, "M51Score_TNrm");
        out.TerrORM = UploadRGBA8TextureWithMips(device, aw, ah, tOrm, "M51Score_TOrm");
        out.TerrHeight = UploadRGBA8TextureWithMips(device, aw, ah, tHgt, "M51Score_THgt");
        return out;
    }

    struct BackendScorecardResult {
        bool Executed = false;
        bool Passed = true;
        bool RayQueryActive = false;
        bool TessellationActive = false;
        uint32_t TessellatedInstances = 0u;
        double CpuP50Ms = 0.0;
        double CpuP95Ms = 0.0;
        double GpuP50Ms = 0.0;
        double GpuP95Ms = 0.0;
        int64_t DeltaTexBytes = 0ll;
        int64_t DeltaBufBytes = 0ll;
        int64_t DeltaPSOCount = 0ll;
        uint32_t DeltaActiveMaterials = 0u;
        uint32_t DeltaActiveParamBlocks = 0u;
        uint64_t ValidationErrors = 0ull;
        std::vector<uint8_t> FinalRGBA8;
    };

    bool RunCPUChecks() {
        bool ok = true;

        // 1. Enum & Parameter Bounds Contracts
        ok &= Check(StringToMaterialReliefMode("ParallaxOcclusion") == MaterialReliefMode::ParallaxOcclusion &&
                    StringToMaterialReliefMode("NaniteTessellation") == MaterialReliefMode::NaniteTessellation &&
                    StringToMaterialReliefMode("Auto") == MaterialReliefMode::Auto &&
                    std::string_view(MaterialReliefModeToString(MaterialReliefMode::Auto)) == "Auto",
                    "M51 CPU: MaterialReliefMode string round-trip mismatch");

        RHIMaterial boundsMat("ScorecardBounds");
        boundsMat.SetHeightScale(-3.0f);
        ok &= Check(std::abs(boundsMat.GetHeightScale() - MaterialParameterBounds::MinHeightScale) < 1e-5f,
                    "M51 CPU: HeightScale lower clamp mismatch");
        boundsMat.SetHeightScale(9.0f);
        ok &= Check(std::abs(boundsMat.GetHeightScale() - MaterialParameterBounds::MaxHeightScale) < 1e-5f,
                    "M51 CPU: HeightScale upper clamp mismatch");
        boundsMat.SetDisplacementMagnitude(std::numeric_limits<float>::infinity());
        ok &= Check(std::abs(boundsMat.GetDisplacementMagnitude() - MaterialParameterBounds::DefaultDisplacementMagnitude) < 1e-5f,
                    "M51 CPU: DisplacementMagnitude non-finite fallback mismatch");

        const auto terrainDoc = BuildTerrainSyncGraphDoc();
        MaterialHLSLSource terrainSource{};
        MaterialGraphDiagnostic terrainError{};
        if (!MaterialGraphHLSL::LowerBindlessCompute(terrainDoc, terrainSource, nullptr, &terrainError) ||
            !terrainSource.UsesDisplacement) {
            std::cerr << "[FAIL] Terrain displacement graph: " << terrainError.Message << "\n";
            return false;
        }

        // 2. Shader Prewarm Audit (DXIL + SPIR-V + RayQuery <= 64 DWORDs)
        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        std::vector<M37ShaderAuditIssue> auditIssues;
        const bool auditOk = ShaderPrewarmer::AuditM51MaterialShaders(shaderDir, auditIssues, nullptr);
        if (!auditOk) {
            for (const auto& iss : auditIssues) {
                std::cerr << "[FAIL] M51 shader audit: " << iss.Filename << ":" << iss.EntryPoint
                          << " (" << iss.ReasonCode << "): " << iss.Message << "\n";
            }
        }
        ok &= Check(auditOk && auditIssues.empty(), "M51 CPU: ShaderPrewarmer::AuditM51MaterialShaders failed");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " M51 Scorecard CPU contracts & shader audit\n";
        return ok;
    }

    BackendScorecardResult RunBackendScorecard(RHIType backend, const char* tag, const ScorecardOptions& opts) {
        BackendScorecardResult res{};
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = opts.EnableValidation;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping GPU scorecard.\n";
            return res;
        }

        struct DeviceGuard {
            ~DeviceGuard() {
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) {
                    RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        res.Executed = true;
        const uint64_t valStart = GetRHIValidationErrorCount();

        RHIPipelineCache::Get().Clear();
        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            res.Passed = false;
            return res;
        }
        struct RenGuard {
            RHIDevice* Dev;
            RHISceneRenderer* Ren;
            ~RenGuard() { Dev->WaitIdle(); Ren->Shutdown(); }
        } renGuard{ &device, &renderer };

        RHITexture col, dep;
        auto colDesc = RHITextureDesc::RenderTarget2D(opts.Width, opts.Height, RHITextureFormat::RGBA8_UNORM, "M51ScoreCol");
        colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHITextureDesc::DepthStencil2D(opts.Width, opts.Height, RHITextureFormat::D32_FLOAT, "M51ScoreDep")),
                   std::string(tag) + ": failed creating scorecard render targets")) {
            res.Passed = false;
            return res;
        }

        const ReliefTextureSet tex = BuildScorecardTextures(device);
        const bool texReady = tex.PomAlbedo && tex.Normal && tex.PackedORM && tex.ExplicitHeight &&
                              tex.Splat0 && tex.Splat1 && tex.Indir &&
                              tex.TerrAlbedoA && tex.TerrAlbedoB && tex.TerrNormal && tex.TerrORM && tex.TerrHeight;
        if (!Check(texReady, std::string(tag) + ": failed uploading M51 scorecard textures")) {
            res.Passed = false;
            return res;
        }

        static constexpr const char* kTerrSyncUri = "materials/m51_scorecard_terrain_sync.kiteasset";
        renderer.GetCustomProgramCache().SetPublishedMaterialGraph(kTerrSyncUri, BuildTerrainSyncGraphDoc());
        struct CacheGuard {
            CustomProgramCache& Cache;
            ~CacheGuard() { Cache.ClearPublishedMaterialGraph(kTerrSyncUri); }
        } cacheGuard{ renderer.GetCustomProgramCache() };

        // POM material
        RHIMaterialDesc pomDesc{};
        pomDesc.Name = "M51Score_POM";
        pomDesc.TextureMode = TextureMode::PackedORM;
        pomDesc.ShadingModel = RHIShadingModel::PackedORMTexturedPBR;
        pomDesc.Roughness = 0.72f;
        pomDesc.UVScale = { 2.0f, 2.0f };
        pomDesc.ReliefMode = MaterialReliefMode::ParallaxOcclusion;
        pomDesc.HeightScale = 0.05f;
        pomDesc.ParallaxMinSteps = 8;
        pomDesc.ParallaxMaxSteps = 32;
        pomDesc.ParallaxReferencePlane = 0.5f;
        pomDesc.POMSelfShadowStrength = 0.85f;
        pomDesc.UseHeightMap = true;
        auto pomMat = std::make_shared<RHIMaterial>(pomDesc);
        pomMat->SetAlbedoTexture(tex.PomAlbedo);
        pomMat->SetNormalTexture(tex.Normal);
        pomMat->SetRoughnessTexture(tex.PackedORM);
        pomMat->SetHeightTexture(tex.ExplicitHeight);

        // Nanite Tessellation + Displacement material
        RHIMaterialDesc tessDesc{};
        tessDesc.Name = "M51Score_NaniteTess";
        tessDesc.TextureMode = TextureMode::PackedORM;
        tessDesc.ShadingModel = RHIShadingModel::PackedORMTexturedPBR;
        tessDesc.BaseColor = { 0.82f, 0.76f, 0.68f, 1.0f };
        tessDesc.Roughness = 0.65f;
        tessDesc.UVScale = { 2.0f, 2.0f };
        tessDesc.ReliefMode = MaterialReliefMode::NaniteTessellation;
        tessDesc.DisplacementMagnitude = 0.28f;
        tessDesc.DisplacementCenter = 0.0f;
        tessDesc.UseHeightMap = true;
        auto tessMat = std::make_shared<RHIMaterial>(tessDesc);
        tessMat->SetAlbedoTexture(tex.PomAlbedo);
        tessMat->SetNormalTexture(tex.Normal);
        tessMat->SetRoughnessTexture(tex.PackedORM);
        tessMat->SetHeightTexture(tex.ExplicitHeight);

        auto pomPlane = RHIMesh::CreatePlane(4.0f, 4.0f, 8u, 8u);
        auto tessPlane = RHIMesh::CreatePlane(4.5f, 4.5f, 16u, 16u);
        auto terrPlane = RHIMesh::CreatePlane(14.0f, 14.0f, 8u, 8u);
        auto shadowCaster = RHIMesh::CreateCube(1.2f);
        if (!Check(pomPlane && tessPlane && terrPlane && shadowCaster,
                   std::string(tag) + ": failed building scorecard meshes")) {
            res.Passed = false;
            return res;
        }

        static constexpr const char* graphUri = "materials/m52_height_probe.kiteasset";
        std::shared_ptr<RHITexture> graphHeight, terrainHeight = tex.TerrHeight;
        uint64_t tessRevision = 2;
        auto buildWorld = [&](bool syncedVariantB, uint64_t syncRevision) {
            RenderWorld world{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.75f, 0.45f, 0.48f));
            sun.Color = { 1.0f, 0.97f, 0.92f };
            sun.Intensity = 3.0f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = true;
            world.DirectionalLight = sun;

            // 1. POM entity
            RenderMeshRecord recPom{};
            recPom.NativeMesh = pomPlane;
            recPom.NativeView = pomPlane->CaptureView();
            RenderMeshInstance instPom{};
            instPom.EntityID = 51001u; instPom.StableUUID = 51001ull;
            instPom.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(-2.6f, 0.0f, 0.0f));
            instPom.PrevWorldTransform = instPom.WorldTransform;
            RenderMaterialRecord matPom{};
            matPom.RHIMaterialAsset = pomMat;
            matPom.ContentRevision = 1ull;
            matPom.UVScale = { 2.0f, 2.0f };
            matPom.PatternMode = 6;
            world.EmplaceMeshInstance(instPom, recPom, matPom);

            // 2. Nanite Tessellation entity
            RenderMeshRecord recTess{};
            recTess.NativeMesh = tessPlane;
            recTess.NativeView = tessPlane->CaptureView();
            RenderMeshInstance instTess{};
            instTess.EntityID = 51002u; instTess.StableUUID = 51002ull;
            instTess.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(2.6f, 0.0f, 0.0f));
            instTess.PrevWorldTransform = instTess.WorldTransform;
            instTess.MaxDisplacementExtent = 0.28f;
            RenderMaterialRecord matTess{};
            matTess.RHIMaterialAsset = tessMat;
            matTess.ContentRevision = tessRevision;
            matTess.UVScale = { 2.0f, 2.0f };
            matTess.PatternMode = 6;
            matTess.UsesDisplacement = true;
            matTess.MaxDisplacementExtent = 0.28f;
            matTess.DisplacementCenter = 0.0f;
            if (graphHeight) {
                matTess.RHIMaterialAsset.reset();
                matTess.MaterialPath = graphUri;
                matTess.UseMaterialGraph = true;
                matTess.ProceduralTextureOverrides = {{"HeightMap", graphHeight, tessRevision}};
                matTess.UVScale = {1.f,1.f};
                matTess.GraphOverrides = {{"UVTiling", RenderGraphOverrideType::Float2, {2.f,2.f}},
                                          {"DisplacementMagnitude", RenderGraphOverrideType::Float, {0.28f}},
                                          {"DisplacementCenter", RenderGraphOverrideType::Float, {0.0f}}};
            }
            world.EmplaceMeshInstance(instTess, recTess, matTess);

            // 3. Terrain Sync VirtualSplat surface
            RenderMeshRecord recTerr{};
            recTerr.NativeMesh = terrPlane;
            recTerr.NativeView = terrPlane->CaptureView();
            RenderMeshInstance instTerr{};
            instTerr.EntityID = 51003u; instTerr.StableUUID = 51003ull;
            instTerr.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.35f, -0.5f));
            instTerr.PrevWorldTransform = instTerr.WorldTransform;
            instTerr.MaxDisplacementExtent = 0.18f;
            RenderMaterialRecord matTerr{};
            matTerr.MaterialPath = kTerrSyncUri;
            matTerr.UseMaterialGraph = true;
            matTerr.ContentRevision = syncRevision;
            matTerr.UsesDisplacement = true;
            matTerr.MaxDisplacementExtent = 0.18f;
            matTerr.DisplacementCenter = 0.0f;
            matTerr.HasTerrainTessMetadata = true;
            matTerr.TerrainLayerTiling0 = { 0.5f, 0.5f, 0.5f, 0.5f };
            matTerr.TerrainLayerTiling1 = { 0.5f, 0.5f, 0.5f, 0.5f };
            matTerr.TerrainChunkSplatRect = { 0.0f, 0.0f, 1.0f, 1.0f };
            matTerr.ProceduralTextureOverrides = {
                { "SplatAtlas0", tex.Splat0, 1ull },
                { "SplatAtlas1", tex.Splat1, 1ull },
                { "SplatIndirection", tex.Indir, 1ull },
                { "LayerAlbedoAtlas", syncedVariantB ? tex.TerrAlbedoB : tex.TerrAlbedoA, syncedVariantB ? 2ull : 1ull },
                { "LayerNormalAtlas", tex.TerrNormal, 1ull },
                { "LayerORMAtlas", tex.TerrORM, 1ull },
                { "TerrainTessHeightAtlas", terrainHeight, syncRevision },
                { "TerrainTessSplatAtlas", tex.Splat0, 1ull },
                { "TerrainTessSplat1Atlas", tex.Splat1, 1ull }
            };
            world.EmplaceMeshInstance(instTerr, recTerr, matTerr);

            // 4. Shadow caster cube above surfaces for RayQuery shadow interaction
            RenderMeshRecord recCaster{};
            recCaster.NativeMesh = shadowCaster;
            recCaster.NativeView = shadowCaster->CaptureView();
            RenderMeshInstance instCaster{};
            instCaster.EntityID = 51004u; instCaster.StableUUID = 51004ull;
            instCaster.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(-1.1f, 2.1f, -0.8f));
            instCaster.PrevWorldTransform = instCaster.WorldTransform;
            RenderMaterialRecord matCaster{};
            matCaster.RHIMaterialAsset = pomMat;
            matCaster.ContentRevision = 1ull;
            matCaster.PatternMode = 6;
            world.EmplaceMeshInstance(instCaster, recCaster, matCaster);

            return world;
        };

        PerspectiveCamera cam(48.0f, static_cast<float>(opts.Width) / static_cast<float>(opts.Height), 0.1f, 200.0f);
        const glm::vec3 eye{ 0.0f, 4.2f, 8.2f };
        cam.SetViewMatrix(glm::lookAt(eye, { 0.0f, -0.1f, 0.0f }, { 0.0f, 1.0f, 0.0f }), eye);

        const auto& caps = device.GetCapabilities();
        const bool rayQueryReady = caps.IsRayTracingSupported && caps.SupportsRayQuery && caps.SupportsShaderModel66;

        SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
        if (!opts.Preset.empty()) {
            RenderQualityPreset preset = RenderQualityPreset::High;
            if (opts.Preset == "low") preset = RenderQualityPreset::Low;
            else if (opts.Preset == "medium") preset = RenderQualityPreset::Medium;
            else if (opts.Preset == "high") preset = RenderQualityPreset::High;
            else if (opts.Preset == "ultra") preset = RenderQualityPreset::Ultra;
            ApplyRenderQualityPreset(settings, preset, false);
        } else {
            settings.EnableNaniteTessellation = !opts.DisableTessellation;
            settings.NaniteTessellationTargetEdgePx = 2.5f;
            settings.NaniteTessellationMaxSubdiv = 5u;
            settings.NaniteTessellationFadeStart = 18.0f;
            settings.NaniteTessellationFadeEnd = 36.0f;
            if (rayQueryReady) {
                settings.EnableRayTracing = true;
                settings.EnableRTShadows = true;
                settings.RTShadowSamplesPerPixel = 1u;
            }
        }
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableBindlessMaterials = true;
        if (opts.Serial) settings.EnableAsyncCompute = false;
        if (opts.DisableTessellation) settings.EnableNaniteTessellation = false;

        const RenderWorld worldA = buildWorld(false, 100ull);
        const RenderWorld worldB = buildWorld(true, 101ull);

        // Warmup & pipeline/resource settle
        const uint32_t warm = opts.TraceDir.empty() ? 6u : 120u;
        for (uint32_t w = 0u; w < warm; ++w) {
            renderer.RenderWorldView(w == 2u ? worldB : worldA, cam, &col, &dep, settings, nullptr, {}, w == 0u);
        }
        if (!Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                   std::string(tag) + ": Warmup render failed")) {
            res.Passed = false;
            return res;
        }

        const uint64_t settledTexBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHI_Textures).CurrentBytes;
        const uint64_t settledBufBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHI_Buffers).CurrentBytes;
        const size_t settledPSOs = RHIPipelineCache::Get().GetCacheSize();
        const BindlessRegistryDiagnostics bindlessStart = RHIBindlessRegistry::Get().GetDiagnostics();

        std::vector<double> cpuSamplesMs;
        std::vector<double> gpuSamplesMs;
        cpuSamplesMs.reserve(opts.TimedFrames);
        gpuSamplesMs.reserve(opts.TimedFrames);

#if KITE_ENABLE_PROFILER
        std::unique_ptr<MaterialFrameTrace> trace;
        if (!opts.TraceDir.empty()) {
            renderer.ConsumeReadyGPUTimestamps();
            // Flush setup and warm-up events before measuring the first timed frame.
            ProfilerSession::Get().BeginFrame(warm);
            ProfilerSession::Get().EndFrame();
            trace = std::make_unique<MaterialFrameTrace>(opts.TimedFrames, opts.Width, opts.Height);
        }
#endif
        for (uint32_t f = 0u; f < opts.TimedFrames; ++f) {
            // Exercise periodic terrain material sync toggle inside soak, settling on worldA for final frames
            const bool useVariantB = (f + 4u < opts.TimedFrames) && ((f % 16u) >= 8u);
            const RenderWorld& activeWorld = useVariantB ? worldB : worldA;

            RenderViewOverrides overrides;
#if KITE_ENABLE_PROFILER
            if (trace) {
                overrides.ProfilerFrameIndex = warm + 1ull + f + (backend == RHIType::Vulkan ? opts.TimedFrames : 0u);
                ProfilerSession::Get().BeginFrame(overrides.ProfilerFrameIndex);
            }
#endif
            const auto t0 = std::chrono::steady_clock::now();
            renderer.RenderWorldView(activeWorld, cam, &col, &dep, settings, nullptr, {}, false,
                                     RenderViewKind::Main, 1.0f / 60.0f, overrides.ProfilerFrameIndex ? &overrides : nullptr);
            const auto t1 = std::chrono::steady_clock::now();
#if KITE_ENABLE_PROFILER
            if (trace) ProfilerSession::Get().EndFrame();
#endif
            if (!renderer.WasLastRenderSuccessful()) {
                res.Passed = false;
                break;
            }
            const double wallMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            cpuSamplesMs.push_back(wallMs);

            const auto& fd = renderer.GetDiagnostics().GetFrame();
#if KITE_ENABLE_PROFILER
            if (trace) trace->Record(overrides.ProfilerFrameIndex, fd, wallMs);
#endif
            if (fd.GPUValidity == DiagnosticValidity::Valid && fd.GPUTimeMilliseconds > 0.0) {
                gpuSamplesMs.push_back(fd.GPUTimeMilliseconds);
            }
        }
        if (!Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                   std::string(tag) + ": Timed soak render failed")) {
            res.Passed = false;
            return res;
        }

#if KITE_ENABLE_PROFILER
        if (trace) {
            renderer.ConsumeReadyGPUTimestamps();
            res.Passed &= Check(trace->Save(opts.TraceDir / tag) && device.GetBackend() == backend &&
                                device.IsValidationEnabled() == opts.EnableValidation,
                                std::string(tag) + ": Incomplete or mislabeled timing trace");
            trace.reset();
        }
#endif
        const auto& lastDiag = renderer.GetDiagnostics().GetFrame();
        res.TessellationActive = lastDiag.NaniteTelemetry.TessellationActive;
        res.TessellatedInstances = lastDiag.NaniteTelemetry.TessellatedInstanceCount;
        res.RayQueryActive = rayQueryReady && lastDiag.RayTracingTelemetry.ShadowPassActive;
        res.CpuP50Ms = Percentile(cpuSamplesMs, 0.50);
        res.CpuP95Ms = Percentile(cpuSamplesMs, 0.95);
        res.GpuP50Ms = Percentile(gpuSamplesMs, 0.50);
        res.GpuP95Ms = Percentile(gpuSamplesMs, 0.95);

        const uint64_t finalTexBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHI_Textures).CurrentBytes;
        const uint64_t finalBufBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHI_Buffers).CurrentBytes;
        const size_t finalPSOs = RHIPipelineCache::Get().GetCacheSize();
        const BindlessRegistryDiagnostics bindlessEnd = RHIBindlessRegistry::Get().GetDiagnostics();

        res.DeltaTexBytes = static_cast<int64_t>(finalTexBytes) - static_cast<int64_t>(settledTexBytes);
        res.DeltaBufBytes = static_cast<int64_t>(finalBufBytes) - static_cast<int64_t>(settledBufBytes);
        res.DeltaPSOCount = static_cast<int64_t>(finalPSOs) - static_cast<int64_t>(settledPSOs);
        res.DeltaActiveMaterials = (bindlessEnd.ActiveMaterials >= bindlessStart.ActiveMaterials)
            ? (bindlessEnd.ActiveMaterials - bindlessStart.ActiveMaterials) : 0u;
        res.DeltaActiveParamBlocks = (bindlessEnd.ActiveParamBlocks >= bindlessStart.ActiveParamBlocks)
            ? (bindlessEnd.ActiveParamBlocks - bindlessStart.ActiveParamBlocks) : 0u;

        res.Passed &= Check(!settings.EnableNaniteTessellation ? !res.TessellationActive
                            : (res.TessellationActive && res.TessellatedInstances >= 1u),
                            std::string(tag) + ": Nanite tessellation did not match the requested control");
        if (rayQueryReady && settings.EnableRayTracing) {
            res.Passed &= Check(lastDiag.RayTracingTelemetry.ShadowPassActive,
                                std::string(tag) + ": RayQuery shadow pass must activate when hardware supports RayQuery");
        }
        res.Passed &= Check(res.DeltaTexBytes == 0ll && res.DeltaBufBytes <= 65536ll && res.DeltaPSOCount == 0ll,
                            std::string(tag) + ": M51 soak leaked GPU resources (deltaTex=" +
                            std::to_string(res.DeltaTexBytes) + ", deltaBuf=" + std::to_string(res.DeltaBufBytes) +
                            ", deltaPSO=" + std::to_string(res.DeltaPSOCount) + ")");
        res.Passed &= Check(bindlessEnd.CapacityExhaustions == 0u && bindlessEnd.StaleHandleLookups == 0u,
                            std::string(tag) + ": Bindless registry reported capacity exhaustion or stale handle");

        res.Passed &= Check(ReadbackRGBA8Bytes(device, col, res.FinalRGBA8),
                            std::string(tag) + ": Final frame RGBA8 readback failed");
        uint64_t nonBlack = 0ull;
        for (size_t i = 0u; i + 3u < res.FinalRGBA8.size(); i += 4u) {
            if (res.FinalRGBA8[i] > 4u || res.FinalRGBA8[i + 1u] > 4u || res.FinalRGBA8[i + 2u] > 4u) {
                ++nonBlack;
            }
        }
        const uint64_t totalPx = static_cast<uint64_t>(opts.Width) * opts.Height;
        res.Passed &= Check(totalPx > 0ull && (nonBlack * 5ull) >= totalPx,
                            std::string(tag) + ": Scorecard rendered image is unexpectedly dark/empty");

        if (!opts.GeometryDir.empty()) {
            // Isolate the receiver. A mixed view cannot attribute dicer counters or depth to one material.
            for (unsigned source : {1u, 2u}) {
                RenderWorld single = buildWorld(false, 100ull);
                auto instance = single.Meshes.at(source);
                instance.WorldTransform = instance.PrevWorldTransform = glm::mat4(1.0f);
                single.Meshes.assign(1, instance);
                auto path = opts.GeometryDir / tag / (source == 1 ? "scene" : "terrain");
                auto capture = [&](bool enabled, MaterialGeometryCapture& result) {
                    auto control = settings;
                    control.EnableNaniteTessellation = enabled;
                    for (int i = 0; i < 4; ++i)
                        renderer.RenderWorldView(single, cam, &col, &dep, control, nullptr, {}, i == 0);
                    const auto& diag = renderer.GetDiagnostics().GetFrame();
                    const auto& route = diag.EffectiveRoute.EffectiveGeometryRoute;
                    const bool maps = source == 1 ? tex.ExplicitHeight && tex.ExplicitHeight->IsValid()
                        : tex.TerrHeight && tex.TerrHeight->IsValid() && tex.Splat0 && tex.Splat1;
                    const auto folder = path / (enabled ? "on" : "off");
                    if (!renderer.WasLastRenderSuccessful() || !result.Read(renderer, dep, enabled)) return false;
                    const bool wrote = result.Write(folder, cam.GetProjectionMatrixZO(), route, instance.MaterialIndex, maps);
                    std::cout << "[geometry] " << tag << "/" << source << " tess=" << enabled << " route=" << route
                              << " generated=" << result.Generated << " rasterized=" << result.Rasterized
                              << " written=" << result.Written << "\n";
                    return wrote && result.MatchesRoute(route, "VisibilityIndexedIndirect", enabled) &&
                           diag.NaniteTelemetry.TessellationActive == enabled;
                };
                MaterialGeometryCapture off, on;
                const bool baseOk = capture(false, off);
                const bool tessOk = capture(true, on);
                res.Passed &= Check(baseOk && tessOk && on.ProvesDisplacement(off),
                                    std::string(tag) + ": missing route, counters or displaced depth on " + path.filename().string());
                if (source == 1) {
                    // A thumbnail is ineligible for visibility rendering even
                    // when the same mesh and backend support the requested route.
                    auto thumb = settings;
                    thumb.EnableNaniteTessellation = false;
                    thumb.EnableRayTracing = thumb.EnableRTShadows = false;
                    renderer.RenderWorldView(single, cam, &col, &dep, thumb, nullptr, {}, true, RenderViewKind::Thumbnail);
                    const auto& actual = renderer.GetLastEffectiveViewRoute();
                    const auto& route = renderer.GetDiagnostics().GetFrame().EffectiveRoute.EffectiveGeometryRoute;
                    MaterialGeometryCapture fallback;
                    const bool captured = renderer.WasLastRenderSuccessful() &&
                        fallback.Read(renderer, dep, false) &&
                        fallback.Write(path / "fallback", cam.GetProjectionMatrixZO(), route, instance.MaterialIndex,
                                       tex.ExplicitHeight && tex.ExplicitHeight->IsValid());
                    std::cout << "[geometry] " << tag << " thumbnail=" << route
                              << " reason=" << actual.GeometryReason << "\n";
                    res.Passed &= Check(captured && !actual.GeometryReason.empty() &&
                        fallback.MatchesRoute(route, "GPUCulledIndexedIndirectLOD", false) &&
                        !fallback.MatchesRoute(route, "VisibilityIndexedIndirect", false),
                        std::string(tag) + ": thumbnail must reject the requested visibility route");

                }
                {
                    // Compare identical tessellated grids. Raster differences against the
                    // non-tessellated route alone cannot establish which channel was read.
                    const auto original = tessMat;
                    bool graph = false;
                    if (source == 1) {
                        const auto* master = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kStandardPBR);
                        if (!master) { res.Passed = false; return res; }
                        renderer.GetCustomProgramCache().SetPublishedMaterialGraph(graphUri,
                            MaterialGraph::ApplyStaticSwitchOverrides(*master, {{"EnableDisplacement", true}}));
                    }
                    auto probe = [&](const char* name, bool packed, bool rampR, bool rampA,
                                     MaterialGeometryCapture& result) {
                        constexpr unsigned side = 64;
                        std::vector<uint8_t> pixels(side * side * 4, 255);
                        for (unsigned i = 0; i < side * side; ++i) {
                            pixels[4*i] = rampR ? uint8_t((i % side) * 255 / (side-1)) : 0;
                            pixels[4*i+3] = rampA ? uint8_t((i % side) * 250 / (side-1)) : 255;
                        }
                        auto map = UploadRGBA8TextureWithMips(device, side, side, pixels, name);
                        if (!map || !map->IsValid()) return false;
                        auto desc = tessDesc;
                        // Graph instances without a flat RHI asset are two-sided in
                        // GPUInstanceStream. Match raster state for the ramp controls.
                        desc.CullMode = CullMode::None;
                        desc.UseHeightMap = !packed;
                        desc.PackORMHeightInAlpha = packed;
                        tessMat = std::make_shared<RHIMaterial>(desc);
                        tessMat->SetAlbedoTexture(tex.PomAlbedo);
                        tessMat->SetNormalTexture(tex.Normal);
                        tessMat->SetRoughnessTexture(packed ? map : tex.PackedORM);
                        if (!packed) tessMat->SetHeightTexture(map);
                        ++tessRevision;
                        if (source == 2) terrainHeight = map;
                        if (graph) graphHeight = map;
                        single = buildWorld(false, 100ull + tessRevision);
                        instance = single.Meshes.at(source);
                        instance.WorldTransform = instance.PrevWorldTransform = glm::mat4(1.0f);
                        single.Meshes.assign(1, instance);
                        path = opts.GeometryDir / tag;
                        if (source == 2 || graph) path /= graph ? "graph" : "atlas";
                        path /= name;
                        return capture(true, result);
                    };
                    MaterialGeometryCapture flat, red, alpha, packed, missing;
                    auto ramps = [&]() {
                        return probe("flat", false, false, false, flat) &&
                               probe("red", false, true, false, red) && probe("alpha", false, false, true, alpha);
                    };
                    auto silhouette = [&](const auto& sample) {
                        size_t count = 0;
                        for (size_t i = 0; i < flat.Depth.size(); ++i)
                            count += (sample.Depth[i] > 0) != (flat.Depth[i] > 0);
                        return count;
                    };
                    auto checkRed = [&]() {
                        return ramps() && red.ProvesDisplacement(flat) && silhouette(red) && flat.Depth == alpha.Depth;
                    };
                    if (source == 1) {
                        res.Passed &= Check(checkRed() && probe("packed", true, false, true, packed) &&
                            probe("legacy", true, true, false, missing) && packed.ProvesDisplacement(flat) &&
                            silhouette(packed) && flat.Depth == missing.Depth, std::string(tag) + ": flat height mismatch");
                        std::unordered_map<std::string, std::string> fingerprints;
                        const auto selected = renderer.GetCustomProgramCache().SelectMaterialGraph(graphUri, device, fingerprints);
                        if (!selected.Generation) {
                            std::cerr << "[FAIL] height graph compilation: " << selected.Diagnostic << "\n";
                            res.Passed = false;
                            return res;
                        }
                        const auto& gen = *selected.Generation;
                        std::cout << "[height graph] textures=" << gen.Textures.size()
                                  << " bindings=" << gen.Program.BindingPlan.Textures.size()
                                  << " warnings=" << gen.Program.Graph.Warnings.size() << "\n";
                        const auto flatRedDepth = red.Depth;
                        graph = true;
                        res.Passed &= Check(checkRed() && flatRedDepth == red.Depth, std::string(tag) + ": graph height mismatch");
                        renderer.GetCustomProgramCache().ClearPublishedMaterialGraph(graphUri);
                        graphHeight.reset();
                    } else {
                        res.Passed &= Check(checkRed(), std::string(tag) + ": atlas height mismatch");
                        terrainHeight = tex.TerrHeight;
                    }
                    tessMat = original;
                }
            }
        }
        const uint64_t valEnd = GetRHIValidationErrorCount();
        res.ValidationErrors = valEnd - valStart;
        res.Passed &= Check(res.ValidationErrors == 0ull,
                            std::string(tag) + ": Expected 0 RHI/NRI validation errors (got " +
                            std::to_string(res.ValidationErrors) + ")");

        std::cout << std::fixed << std::setprecision(3)
                  << "[SCORECARD] " << tag << " " << opts.Width << "x" << opts.Height
                  << " frames=" << opts.TimedFrames
                  << " cpuP50=" << res.CpuP50Ms << "ms cpuP95=" << res.CpuP95Ms << "ms"
                  << " gpuP50=" << res.GpuP50Ms << "ms gpuP95=" << res.GpuP95Ms << "ms"
                  << " tessInst=" << res.TessellatedInstances
                  << " rayQuery=" << (res.RayQueryActive ? 1 : 0)
                  << " deltaTexB=" << res.DeltaTexBytes
                  << " deltaBufB=" << res.DeltaBufBytes
                  << " deltaPSO=" << res.DeltaPSOCount
                  << " valErr=" << res.ValidationErrors << "\n";
        return res;
    }

} // namespace

int main(int argc, char** argv) {
    ScorecardOptions opts{};
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cpu-only") opts.CpuOnly = true;
        else if (arg == "--gpu") opts.RunGPU = true;
        else if (arg == "--no-validation") opts.EnableValidation = false;
        else if (arg == "--serial") opts.Serial = true;
        else if (arg == "--control-no-tess") opts.DisableTessellation = true;
        else if (arg == "--trace-dir" && i + 1 < argc) opts.TraceDir = argv[++i];
        else if (arg == "--geometry-dir" && i + 1 < argc) opts.GeometryDir = argv[++i];
        else if (arg == "--backend" && i + 1 < argc) opts.Backend = argv[++i];
        else if (arg == "--preset" && i + 1 < argc) opts.Preset = argv[++i];
        else if (arg == "--soak") opts.SoakMode = true;
        else if (arg == "--frames" && i + 1 < argc) {
            opts.TimedFrames = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--res" && i + 1 < argc) {
            const std::string r = argv[++i];
            if (r == "1080p") { opts.Width = 1920u; opts.Height = 1080u; }
            else if (r == "1440p") { opts.Width = 2560u; opts.Height = 1440u; }
            else { opts.Width = 1280u; opts.Height = 720u; }
        }
    }
    if (!opts.GeometryDir.empty() && !opts.RunGPU) return 2;
    if (opts.DisableTessellation && (opts.TraceDir.empty() || !opts.GeometryDir.empty())) return 2;
    if (opts.Backend != "both" && opts.Backend != "dx12" && opts.Backend != "vulkan") return 2;
    if (!opts.Preset.empty() && opts.Preset != "low" && opts.Preset != "medium" &&
        opts.Preset != "high" && opts.Preset != "ultra") return 2;
    if (!opts.TraceDir.empty() && (!opts.RunGPU || !KITE_ENABLE_PROFILER)) return 2;
    if (!opts.CpuOnly && !opts.RunGPU) {
        opts.CpuOnly = true;
    }

    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    bool ok = true;
    if (opts.CpuOnly || opts.RunGPU) {
        ok &= RunCPUChecks();
    }
    if (opts.RunGPU) {
        BackendScorecardResult d3d, vk;
        if (opts.Backend != "vulkan") d3d = RunBackendScorecard(RHIType::Direct3D12, "Direct3D12", opts);
        if (opts.Backend != "dx12") vk = RunBackendScorecard(RHIType::Vulkan, "Vulkan", opts);
        if (!opts.TraceDir.empty() || !opts.GeometryDir.empty())
            ok &= (opts.Backend == "vulkan" || d3d.Executed) && (opts.Backend == "dx12" || vk.Executed);
        if (d3d.Executed) ok &= d3d.Passed;
        if (vk.Executed) ok &= vk.Passed;

        if (d3d.Executed && vk.Executed &&
            d3d.FinalRGBA8.size() == vk.FinalRGBA8.size() && !d3d.FinalRGBA8.empty()) {
            const TestParity::ImageParityMetrics m = TestParity::ComputeImageParityRGBA8(
                d3d.FinalRGBA8.data(), vk.FinalRGBA8.data(), opts.Width, opts.Height);
            std::cout << std::fixed << std::setprecision(3)
                      << "[PARITY] M51 Scorecard D3D12 vs Vulkan " << opts.Width << "x" << opts.Height
                      << " PSNR=" << m.PSNR << " dB SSIM=" << m.SSIM
                      << " P999Delta=" << static_cast<uint32_t>(m.P999ChannelDelta)
                      << " MaxDelta=" << static_cast<uint32_t>(m.MaxChannelDelta) << "\n";
            ok &= Check(m.PSNR >= 45.0,
                        "M51 Scorecard D3D12 vs Vulkan PSNR must be >= 45.0 dB (got " +
                        std::to_string(m.PSNR) + " dB)");
        }
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM51MaterialScorecardTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM51MaterialScorecardTests PASSED\n";
    return 0;
}
