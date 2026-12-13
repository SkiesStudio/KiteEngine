#include "Test_MinimalRenderSettings.hpp"

#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

void RunM51TerrainSyncHotReloadPartBGPU(
    Kite::RHI::RHIDevice& device,
    Kite::RHI::RHITexture& col,
    Kite::RHI::RHITexture& dep,
    uint32_t width,
    const char* tag,
    const std::function<bool(Kite::RHI::RHITexture&, std::vector<uint32_t>&)>& readbackFn,
    bool& ioPassed,
    std::vector<uint32_t>& outBeforePx,
    std::vector<uint32_t>& outAfterPx);

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    RHITextureDesc MakeRGBA8Desc(uint32_t w, uint32_t h, uint32_t mips, const char* name) {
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

    bool ReadbackRGBA8Texture(RHIDevice& device, RHITexture& tex, std::vector<uint32_t>& outPixels) {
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
        rbDesc.DebugName = "M51Wave2Readback";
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
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* src = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        src + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    double ComputePSNRRGBA8(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mseSum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int ch = 0; ch < 3; ++ch) {
                const double va = static_cast<double>((a[i] >> (ch * 8)) & 0xFFu);
                const double vb = static_cast<double>((b[i] >> (ch * 8)) & 0xFFu);
                const double d = va - vb;
                mseSum += d * d;
            }
        }
        const double mse = mseSum / (static_cast<double>(a.size()) * 3.0);
        if (mse <= 1e-12) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    double ComputeRectPSNRRGBA8(const std::vector<uint32_t>& a,
                                const std::vector<uint32_t>& b,
                                uint32_t w,
                                uint32_t x0,
                                uint32_t y0,
                                uint32_t x1,
                                uint32_t y1) {
        if (a.size() != b.size() || x1 <= x0 || y1 <= y0) return 0.0;
        double mseSum = 0.0;
        size_t count = 0u;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const size_t i = static_cast<size_t>(y) * w + x;
                for (int ch = 0; ch < 3; ++ch) {
                    const double va = static_cast<double>((a[i] >> (ch * 8)) & 0xFFu);
                    const double vb = static_cast<double>((b[i] >> (ch * 8)) & 0xFFu);
                    const double d = va - vb;
                    mseSum += d * d;
                }
                ++count;
            }
        }
        if (count == 0u) return 0.0;
        const double mse = mseSum / (static_cast<double>(count) * 3.0);
        if (mse <= 1e-12) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    struct RGBStats {
        double MeanR = 0.0;
        double MeanG = 0.0;
        double MeanB = 0.0;
        uint32_t NonBlackCount = 0u;
    };

    RGBStats InspectRegionRGB(const std::vector<uint32_t>& pixels,
                              uint32_t w,
                              uint32_t x0,
                              uint32_t y0,
                              uint32_t x1,
                              uint32_t y1) {
        RGBStats st{};
        size_t n = 0u;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const uint32_t c = pixels[static_cast<size_t>(y) * w + x];
                const uint32_t r = (c >> 0u) & 0xFFu;
                const uint32_t g = (c >> 8u) & 0xFFu;
                const uint32_t b = (c >> 16u) & 0xFFu;
                st.MeanR += static_cast<double>(r);
                st.MeanG += static_cast<double>(g);
                st.MeanB += static_cast<double>(b);
                if (r > 3u || g > 3u || b > 3u) ++st.NonBlackCount;
                ++n;
            }
        }
        if (n > 0u) {
            st.MeanR /= static_cast<double>(n);
            st.MeanG /= static_cast<double>(n);
            st.MeanB /= static_cast<double>(n);
        }
        return st;
    }

    std::shared_ptr<RHITexture> UploadRGBA8Tex(RHIDevice& device, uint32_t w, uint32_t h, const std::vector<uint8_t>& px, const char* name) {
        std::vector<std::vector<uint8_t>> mips;
        std::vector<uint32_t> mipW, mipH;
        mips.push_back(px);
        mipW.push_back(w);
        mipH.push_back(h);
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
        if (!tex->Init(MakeRGBA8Desc(w, h, mipCount, name)) || !tex->IsValid() || !tex->GetSRV()) {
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

    MaterialGraphDocument BuildTerrainVirtualSplatDispDocGPU(float dispMag = 0.22f,
                                                             float indirectionSize = 1.0f,
                                                             float atlasRes = 32.0f) {
        MaterialGraphDocument vDoc = MaterialGraph::Create("M51_VirtualTerrainDisp");
        const auto* surfaceDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
        if (surfaceDef && !surfaceDef->Signatures.empty()) {
            vDoc.Nodes.front().Inputs.clear();
            const auto* bestSig = &surfaceDef->Signatures.front();
            for (const auto& sig : surfaceDef->Signatures) {
                bool hasDisp = false;
                for (const auto& inp : sig.Inputs) {
                    if (inp.Name == "Displacement") { hasDisp = true; break; }
                }
                if (hasDisp) { bestSig = &sig; break; }
            }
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
        magN.Properties.push_back({ "value", MaterialNodePropertyValue{ MaterialValue{ MaterialValueType::Float, { dispMag } } } });
        magN.Outputs.push_back({ "value", MaterialValueType::Float });

        const auto* tvDef = MaterialNodeRegistry::Builtins().Find("TerrainVirtualSplatBlend");
        if (tvDef && !tvDef->Signatures.empty()) {
            MaterialGraphNode tvNode{};
            tvNode.ID = 5u; tvNode.Type = "TerrainVirtualSplatBlend";
            for (const auto& inp : tvDef->Signatures[0].Inputs) {
                MaterialGraphPin pin{ inp.Name, *inp.Type, inp.Default, {} };
                if (inp.Name == "indirectionSize" && pin.Default) {
                    pin.Default->Components = { indirectionSize, indirectionSize };
                } else if (inp.Name == "atlasParams" && pin.Default) {
                    pin.Default->Components = { 1.0f, 1.0f, atlasRes, 1.0f };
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
            vDoc.Connections.push_back({ { 5u, "metallic" }, { outId, "Metallic" }, {} });
            vDoc.Connections.push_back({ { 5u, "ao" }, { outId, "AO" }, {} });
            vDoc.Connections.push_back({ { 5u, "height" }, { outId, "Displacement" }, {} });
            vDoc.Connections.push_back({ { 4u, "value" }, { outId, "DisplacementMagnitude" }, {} });
        }
        return vDoc;
    }

    struct SyntheticMaps {
        std::shared_ptr<RHITexture> Albedo;
        std::shared_ptr<RHITexture> FlatNormal;
        std::shared_ptr<RHITexture> ExplicitHeight;
        std::shared_ptr<RHITexture> PackedORMAlpha;
    };

    SyntheticMaps BuildTessTestMaps(RHIDevice& dev) {
        constexpr uint32_t S = 64u;
        constexpr float kTwoPi = 6.28318530718f;
        std::vector<uint8_t> alb(S * S * 4u, 255u), nrm(S * S * 4u, 255u), hgt(S * S * 4u, 255u), orm(S * S * 4u, 255u);
        for (uint32_t y = 0u; y < S; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(S);
            for (uint32_t x = 0u; x < S; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(S);
                const float cx = 0.5f - 0.5f * std::cos(kTwoPi * u * 2.0f);
                const float cy = 0.5f - 0.5f * std::cos(kTwoPi * v * 2.0f);
                const float dome = cx * cy;
                const float h = 0.96f * (dome * dome * (3.0f - 2.0f * dome));
                const uint8_t encOrmA = static_cast<uint8_t>(std::clamp(std::lround(h * 250.0f), 0l, 250l));
                const uint8_t encH = static_cast<uint8_t>(std::clamp(std::lround((static_cast<float>(encOrmA) / 250.0f) * 255.0f), 0l, 255l));
                const size_t i = (static_cast<size_t>(y) * S + x) * 4u;
                alb[i + 0u] = 205u; alb[i + 1u] = 195u; alb[i + 2u] = 175u; alb[i + 3u] = 255u;
                nrm[i + 0u] = 128u; nrm[i + 1u] = 128u; nrm[i + 2u] = 255u; nrm[i + 3u] = 255u;
                hgt[i + 0u] = encH; hgt[i + 1u] = encH; hgt[i + 2u] = encH; hgt[i + 3u] = 255u;
                orm[i + 0u] = 235u; orm[i + 1u] = 180u; orm[i + 2u] = 0u; orm[i + 3u] = encOrmA;
            }
        }
        return {
            UploadRGBA8Tex(dev, S, S, alb, "M51TessAlb"),
            UploadRGBA8Tex(dev, S, S, nrm, "M51TessNrm"),
            UploadRGBA8Tex(dev, S, S, hgt, "M51TessHgt"),
            UploadRGBA8Tex(dev, S, S, orm, "M51TessORM")
        };
    }

    struct BackendGPUCapture {
        bool Executed = false;
        bool Passed = true;
        std::vector<uint32_t> BaseTessPx;
        std::vector<uint32_t> TerrainBeforePx;
        std::vector<uint32_t> TerrainAfterPx;
        std::vector<uint32_t> TerrainGraphTessPx;
    };

    BackendGPUCapture RunBackendGPU(RHIType backend, const char* tag) {
        BackendGPUCapture cap{};
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
            return cap;
        }
        struct DevGuard {
            ~DevGuard() {
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) RHIShaderCompiler::Get().Shutdown();
            }
        } devGuard;

        cap.Executed = true;
        const uint64_t valStart = GetRHIValidationErrorCount();

        constexpr uint32_t kW = 256u, kH = 256u;
        RHITexture col, dep;
        auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M51Wave2Col");
        colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) && dep.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M51Wave2Dep")),
                   std::string(tag) + ": targets failed")) {
            cap.Passed = false;
            return cap;
        }

        // Part A: BaseMaterial3D HeightMap + ORM.a Nanite Tessellation Silhouette + Fade
        {
            RHISceneRenderer renderer;
            if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
                cap.Passed = false;
                return cap;
            }
            struct RenGuard {
                RHIDevice* Dev;
                RHISceneRenderer* Ren;
                ~RenGuard() { Dev->WaitIdle(); Ren->Shutdown(); }
            } renGuard{ &device, &renderer };

            const SyntheticMaps maps = BuildTessTestMaps(device);
            auto plane = RHIMesh::CreatePlane(6.0f, 6.0f, 8u, 8u);
            cap.Passed &= Check(maps.Albedo && maps.ExplicitHeight && maps.PackedORMAlpha && plane != nullptr,
                                std::string(tag) + ": failed building synthetic tessellation assets");

            auto makeWorld = [&](bool useTess, bool useExplicitH, float dispMag) {
                RHIMaterialDesc md{};
                md.Name = "M51TessBaseMat";
                md.TextureMode = TextureMode::PackedORM;
                md.ShadingModel = RHIShadingModel::PackedORMTexturedPBR;
                md.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
                md.Roughness = 0.65f;
                md.UVScale = { 2.0f, 2.0f };
                md.ReliefMode = useTess ? MaterialReliefMode::NaniteTessellation : MaterialReliefMode::None;
                md.DisplacementMagnitude = useTess ? dispMag : 0.0f;
                md.DisplacementCenter = 0.0f;
                md.UseHeightMap = useExplicitH;
                md.PackORMHeightInAlpha = !useExplicitH;
                auto mat = std::make_shared<RHIMaterial>(md);
                mat->SetAlbedoTexture(maps.Albedo);
                mat->SetRoughnessTexture(maps.PackedORMAlpha);
                if (useExplicitH) mat->SetHeightTexture(maps.ExplicitHeight);

                RenderWorld w{};
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.88f, 0.35f, 0.32f));
                sun.Color = { 1.0f, 0.98f, 0.94f };
                sun.Intensity = 3.2f;
                sun.AmbientIntensity = 0.18f;
                sun.CastsShadows = false;
                w.DirectionalLight = sun;

                RenderMeshRecord pr{};
                pr.NativeMesh = plane;
                pr.NativeView = plane->CaptureView();
                RenderMeshInstance inst{};
                inst.EntityID = 5120u; inst.StableUUID = 5120ull;
                inst.MaxDisplacementExtent = useTess ? dispMag : 0.0f;
                RenderMaterialRecord mr{};
                mr.RHIMaterialAsset = mat;
                mr.ContentRevision = useTess ? (useExplicitH ? 11ull : 12ull) : 10ull;
                mr.AlbedoColor = { 1.0f, 1.0f, 1.0f, 1.0f };
                mr.UVScale = { 2.0f, 2.0f };
                mr.PatternMode = 6;
                mr.UsesDisplacement = useTess;
                mr.MaxDisplacementExtent = useTess ? dispMag : 0.0f;
                mr.DisplacementCenter = 0.0f;
                w.EmplaceMeshInstance(inst, pr, mr);
                return w;
            };

            auto render = [&](const RenderWorld& w, const glm::vec3& eye, const glm::vec3& tgt, std::vector<uint32_t>& outPx, bool enableTess = true) {
                PerspectiveCamera cam(48.0f, 1.0f, 0.1f, 200.0f);
                cam.SetViewMatrix(glm::lookAt(eye, tgt, { 0.0f, 1.0f, 0.0f }), eye);
                SceneRenderSettings s = TestSupport::MakeMinimalRenderSettings();
                s.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                s.EnableBindlessMaterials = true;
                s.EnableNaniteTessellation = enableTess;
                s.NaniteTessellationTargetEdgePx = 2.0f;
                s.NaniteTessellationMaxSubdiv = 6u;
                s.NaniteTessellationFadeStart = 12.0f;
                s.NaniteTessellationFadeEnd = 24.0f;
                for (int f = 0; f < 2; ++f) {
                    renderer.RenderWorldView(w, cam, &col, &dep, s, nullptr, {}, f == 0);
                }
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
                return ReadbackRGBA8Texture(device, col, outPx);
            };

            const glm::vec3 nearEye{ 0.0f, 1.25f, 3.8f };
            const glm::vec3 nearTgt{ 0.0f, 0.10f, -1.0f };
            const RenderWorld wFlat = makeWorld(false, false, 0.0f);
            const RenderWorld wTessH = makeWorld(true, true, 0.42f);
            const RenderWorld wTessOrm = makeWorld(true, false, 0.42f);

            std::vector<uint32_t> flatNear, ormNear;
            cap.Passed &= Check(render(wFlat, nearEye, nearTgt, flatNear), std::string(tag) + ": flat near failed");
            cap.Passed &= Check(render(wTessH, nearEye, nearTgt, cap.BaseTessPx), std::string(tag) + ": tess HeightMap near failed");
            const auto nt = renderer.GetDiagnostics().GetFrame().NaniteTelemetry;
            cap.Passed &= Check(nt.TessellationActive && nt.TessellatedInstanceCount >= 1u,
                                std::string(tag) + ": expected TessellationActive=true and TessellatedInstanceCount >= 1");
            cap.Passed &= Check(render(wTessOrm, nearEye, nearTgt, ormNear), std::string(tag) + ": tess ORM.a near failed");

            const double flatVsTessPsnr = ComputePSNRRGBA8(flatNear, cap.BaseTessPx);
            const double hVsOrmPsnr = ComputePSNRRGBA8(cap.BaseTessPx, ormNear);
            const double hVsOrmInteriorPsnr = ComputeRectPSNRRGBA8(cap.BaseTessPx, ormNear, kW, 80u, 180u, 176u, 220u);
            std::cout << "[INFO] " << tag << " Tessellation Near: FlatVsTessPSNR=" << flatVsTessPsnr
                      << " dB, ExplicitHeightVsORMAlphaPSNR=" << hVsOrmPsnr
                      << " dB (Interior=" << hVsOrmInteriorPsnr << " dB)\n";
            cap.Passed &= Check(flatVsTessPsnr < 40.0,
                                std::string(tag) + ": Displaced micro-geometry silhouette must differ noticeably from flat plane");
            cap.Passed &= Check(hVsOrmPsnr >= 35.0 && hVsOrmInteriorPsnr >= 42.0,
                                std::string(tag) + ": Tessellation HeightMap vs ORM.a fallback PSNR regression");

            const glm::vec3 farEye{ 0.0f, 10.5f, 30.0f };
            const glm::vec3 farTgt{ 0.0f, 0.0f, 0.0f };
            std::vector<uint32_t> flatFar, tessFar;
            cap.Passed &= Check(render(wTessH, farEye, farTgt, flatFar, false) && render(wTessH, farEye, farTgt, tessFar, true),
                                std::string(tag) + ": far distance fade render failed");
            const double farPsnr = ComputePSNRRGBA8(flatFar, tessFar);
            std::cout << "[INFO] " << tag << " Tessellation Far (>24m) TessOff vs TessFaded PSNR=" << farPsnr << " dB\n";
            cap.Passed &= Check(farPsnr >= 52.0,
                                std::string(tag) + ": Tessellation must smoothly fade out past FadeEnd=24m");
        }

        // Part C: TerrainVirtualSplatBlend (2D Atlas MaterialGraph) + TerrainTessHeightAtlas GPU Nanite Tessellation
        {
            RHISceneRenderer renderer;
            if (Check(renderer.Init(device, false), std::string(tag) + ": PartC RHISceneRenderer::Init failed")) {
                struct RenGuard {
                    RHIDevice* Dev;
                    RHISceneRenderer* Ren;
                    ~RenGuard() { Dev->WaitIdle(); Ren->Shutdown(); }
                } renGuard{ &device, &renderer };

                static constexpr const char* kTerrTessGraphUri = "materials/m51_terrain_virtual_splat_tess.kiteasset";
                const MaterialGraphDocument vDoc = BuildTerrainVirtualSplatDispDocGPU(0.42f, 1.0f, 32.0f);
                renderer.GetCustomProgramCache().SetPublishedMaterialGraph(kTerrTessGraphUri, vDoc);
                struct GraphGuard {
                    CustomProgramCache& Cache;
                    ~GraphGuard() { Cache.ClearPublishedMaterialGraph(kTerrTessGraphUri); }
                } graphGuard{ renderer.GetCustomProgramCache() };

                constexpr uint32_t S = 64u;
                constexpr float kTwoPi = 6.28318530718f;
                const uint32_t aw = S * 4u, ah = S * 2u;
                std::vector<uint8_t> albAtlas(static_cast<size_t>(aw) * ah * 4u, 255u);
                std::vector<uint8_t> nrmAtlas(static_cast<size_t>(aw) * ah * 4u, 255u);
                std::vector<uint8_t> ormAtlas(static_cast<size_t>(aw) * ah * 4u, 255u);
                std::vector<uint8_t> hgtAtlas(static_cast<size_t>(aw) * ah * 4u, 0u);
                for (size_t i = 0u; i < static_cast<size_t>(aw) * ah; ++i) {
                    nrmAtlas[i * 4u + 0u] = 128u; nrmAtlas[i * 4u + 1u] = 128u; nrmAtlas[i * 4u + 2u] = 255u; nrmAtlas[i * 4u + 3u] = 255u;
                    hgtAtlas[i * 4u + 3u] = 255u;
                }
                for (uint32_t y = 0u; y < S; ++y) {
                    const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(S);
                    for (uint32_t x = 0u; x < S; ++x) {
                        const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(S);
                        const float cx = 0.5f - 0.5f * std::cos(kTwoPi * u * 2.0f);
                        const float cy = 0.5f - 0.5f * std::cos(kTwoPi * v * 2.0f);
                        const float dome = cx * cy;
                        const float h = 0.96f * (dome * dome * (3.0f - 2.0f * dome));
                        const uint8_t encOrmA = static_cast<uint8_t>(std::clamp(std::lround(h * 250.0f), 0l, 250l));
                        const uint8_t encH = static_cast<uint8_t>(std::clamp(std::lround(h * 255.0f), 0l, 255l));
                        const size_t o = (static_cast<size_t>(y) * aw + x) * 4u;
                        albAtlas[o + 0u] = 95u; albAtlas[o + 1u] = 190u; albAtlas[o + 2u] = 85u; albAtlas[o + 3u] = 255u;
                        ormAtlas[o + 0u] = 235u; ormAtlas[o + 1u] = 185u; ormAtlas[o + 2u] = 0u; ormAtlas[o + 3u] = encOrmA;
                        hgtAtlas[o + 0u] = encH; hgtAtlas[o + 1u] = encH; hgtAtlas[o + 2u] = encH; hgtAtlas[o + 3u] = 255u;
                    }
                }
                std::vector<uint8_t> sp0(32u * 32u * 4u, 0u), sp1(32u * 32u * 4u, 0u), ind(4u, 0u);
                for (size_t i = 0u; i < 32u * 32u; ++i) sp0[i * 4u + 0u] = 255u;
                ind[2] = 255u; ind[3] = 255u;

                auto texSp0 = UploadRGBA8Tex(device, 32u, 32u, sp0, "M51PartC_Splat0");
                auto texSp1 = UploadRGBA8Tex(device, 32u, 32u, sp1, "M51PartC_Splat1");
                auto texInd = UploadRGBA8Tex(device, 1u, 1u, ind, "M51PartC_Indir");
                auto texAlb = UploadRGBA8Tex(device, aw, ah, albAtlas, "M51PartC_AlbAtlas");
                auto texNrm = UploadRGBA8Tex(device, aw, ah, nrmAtlas, "M51PartC_NrmAtlas");
                auto texOrm = UploadRGBA8Tex(device, aw, ah, ormAtlas, "M51PartC_OrmAtlas");
                auto texHgt = UploadRGBA8Tex(device, aw, ah, hgtAtlas, "M51PartC_TessHAtlas");
                auto plane = RHIMesh::CreatePlane(6.0f, 6.0f, 8u, 8u);

                auto buildPartCWorld = [&](bool useTess) {
                    RenderWorld w{};
                    RenderDirectionalLight sun{};
                    sun.Direction = glm::normalize(glm::vec3(0.85f, 0.38f, 0.35f));
                    sun.Color = { 1.0f, 0.98f, 0.94f };
                    sun.Intensity = 3.0f;
                    sun.AmbientIntensity = 0.22f;
                    sun.CastsShadows = false;
                    w.DirectionalLight = sun;

                    RenderMeshRecord pr{};
                    pr.NativeMesh = plane;
                    pr.NativeView = plane->CaptureView();
                    RenderMeshInstance inst{};
                    inst.EntityID = 5150u; inst.StableUUID = 5150ull;
                    inst.MaxDisplacementExtent = useTess ? 0.42f : 0.0f;
                    RenderMaterialRecord mr{};
                    mr.MaterialPath = kTerrTessGraphUri;
                    mr.UseMaterialGraph = true;
                    mr.ContentRevision = useTess ? 52ull : 51ull;
                    mr.UsesDisplacement = useTess;
                    mr.MaxDisplacementExtent = useTess ? 0.42f : 0.0f;
                    mr.DisplacementCenter = 0.0f;
                    mr.HasTerrainTessMetadata = true;
                    mr.TerrainLayerTiling0 = { 0.5f, 0.5f, 0.5f, 0.5f };
                    mr.TerrainLayerTiling1 = { 0.5f, 0.5f, 0.5f, 0.5f };
                    mr.TerrainChunkSplatRect = { 0.0f, 0.0f, 1.0f, 1.0f };
                    mr.ProceduralTextureOverrides = {
                        { "SplatAtlas0", texSp0, 1ull },
                        { "SplatAtlas1", texSp1, 1ull },
                        { "SplatIndirection", texInd, 1ull },
                        { "LayerAlbedoAtlas", texAlb, 1ull },
                        { "LayerNormalAtlas", texNrm, 1ull },
                        { "LayerORMAtlas", texOrm, 1ull },
                        { "TerrainTessHeightAtlas", texHgt, 1ull },
                        { "TerrainTessSplatAtlas", texSp0, 1ull },
                        { "TerrainTessSplat1Atlas", texSp1, 1ull }
                    };
                    w.EmplaceMeshInstance(inst, pr, mr);
                    return w;
                };

                PerspectiveCamera cam(48.0f, 1.0f, 0.1f, 200.0f);
                const glm::vec3 eye{ 0.0f, 1.25f, 3.8f };
                cam.SetViewMatrix(glm::lookAt(eye, { 0.0f, 0.10f, -1.0f }, { 0.0f, 1.0f, 0.0f }), eye);
                SceneRenderSettings s = TestSupport::MakeMinimalRenderSettings();
                s.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                s.EnableBindlessMaterials = true;
                s.EnableNaniteTessellation = true;
                s.NaniteTessellationTargetEdgePx = 2.0f;
                s.NaniteTessellationMaxSubdiv = 6u;

                std::vector<uint32_t> flatTerrPx;
                const RenderWorld wFlatG = buildPartCWorld(false);
                const RenderWorld wTessG = buildPartCWorld(true);
                for (int f = 0; f < 2; ++f) renderer.RenderWorldView(wFlatG, cam, &col, &dep, s, nullptr, {}, f == 0);
                cap.Passed &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                                    ReadbackRGBA8Texture(device, col, flatTerrPx),
                                    std::string(tag) + ": PartC flat TerrainVirtualSplat render failed");

                s.EnableNaniteTessellation = true;
                for (int f = 0; f < 2; ++f) renderer.RenderWorldView(wTessG, cam, &col, &dep, s, nullptr, {}, f == 0);
                cap.Passed &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                                    ReadbackRGBA8Texture(device, col, cap.TerrainGraphTessPx),
                                    std::string(tag) + ": PartC tess TerrainVirtualSplat render failed");

                const auto ntG = renderer.GetDiagnostics().GetFrame().NaniteTelemetry;
                const auto stG = renderer.GetLastReceiverSurfaceStats();
                cap.Passed &= Check(ntG.TessellationActive && ntG.TessellatedInstanceCount >= 1u,
                                    std::string(tag) + ": TerrainVirtualSplatBlend + Displacement must activate Nanite Tessellation");
                const double terrGraphDiffPsnr = ComputePSNRRGBA8(flatTerrPx, cap.TerrainGraphTessPx);
                std::cout << "[INFO] " << tag << " TerrainVirtualSplat Tessellation: FlatVsTessPSNR=" << terrGraphDiffPsnr
                          << " dB (VisElig=" << ntG.EligibleVisDrawCount
                          << ", FwdFb=" << stG.FallbackForwardDrawCount
                          << ", MGBindless=" << stG.MaterialGraphBindlessDrawCount
                          << ", MGFFb=" << stG.MaterialGraphFixedFallbackCount
                          << ", DAG=" << ntG.DAGCandidateInstances
                          << ", TwoStage=" << (ntG.TwoStageResolveActive ? 1 : 0)
                          << ", TessInst=" << ntG.TessellatedInstanceCount << ")\n";
                cap.Passed &= Check(terrGraphDiffPsnr < 40.0,
                                    std::string(tag) + ": TerrainVirtualSplatBlend displaced geometry must differ from flat plane");
            }
        }

        // Part B: Terrain MeshLODOrNanite Live .kiteasset Hot-Reload Sync + M_TerrainSplat Displacement
        RunM51TerrainSyncHotReloadPartBGPU(
            device, col, dep, kW, tag,
            [&](RHITexture& t, std::vector<uint32_t>& out) { return ReadbackRGBA8Texture(device, t, out); },
            cap.Passed, cap.TerrainBeforePx, cap.TerrainAfterPx);

        const uint64_t valEnd = GetRHIValidationErrorCount();
        cap.Passed &= Check(valEnd == valStart,
                            std::string(tag) + ": Expected 0 RHI/NRI validation errors (got " +
                                std::to_string(valEnd - valStart) + ")");
        return cap;
    }

} // namespace

bool RunM51TessellationAndTerrainSyncGPUChecks() {
    bool ok = true;
    const BackendGPUCapture d3d = RunBackendGPU(RHIType::Direct3D12, "Direct3D12");
    const BackendGPUCapture vk = RunBackendGPU(RHIType::Vulkan, "Vulkan");

    if (d3d.Executed) ok &= d3d.Passed;
    if (vk.Executed) ok &= vk.Passed;
    ok &= Check(d3d.Executed || vk.Executed, "At least one GPU backend must execute for Wave 2 checks");

    if (d3d.Executed && vk.Executed) {
        const double tessPsnr = ComputePSNRRGBA8(d3d.BaseTessPx, vk.BaseTessPx);
        const double terrAPsnr = ComputePSNRRGBA8(d3d.TerrainBeforePx, vk.TerrainBeforePx);
        const double terrBPsnr = ComputePSNRRGBA8(d3d.TerrainAfterPx, vk.TerrainAfterPx);
        const double terrGraphPsnr = ComputePSNRRGBA8(d3d.TerrainGraphTessPx, vk.TerrainGraphTessPx);
        std::cout << "[PARITY] D3D12 <-> Vulkan Wave 2 PSNR: BaseTess=" << tessPsnr
                  << " dB, TerrainV1=" << terrAPsnr
                  << " dB, TerrainV2=" << terrBPsnr
                  << " dB, TerrainGraphTess=" << terrGraphPsnr << " dB\n";
        ok &= Check(tessPsnr >= 45.0 && terrAPsnr >= 45.0 && terrBPsnr >= 45.0 && terrGraphPsnr >= 45.0,
                    "D3D12 <-> Vulkan Wave 2 Tessellation & Terrain Sync PSNR must be >= 45 dB");
    }
    return ok;
}

namespace {
    bool RunM52BudgetBackendGPU(RHIType backend,
                                const char* tag,
                                std::vector<uint32_t>& outNegScalePx,
                                std::vector<uint32_t>& outHandoffNearPx) {
        bool ok = true;
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping M52 budget test.\n";
            return true;
        }
        struct DevGuard {
            ~DevGuard() {
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) RHIShaderCompiler::Get().Shutdown();
            }
        } devGuard;

        const uint64_t valStart = GetRHIValidationErrorCount();
        constexpr uint32_t kW = 256u, kH = 256u;
        RHITexture col, dep;
        auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M52BudgetCol");
        colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) && dep.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M52BudgetDep")),
                   std::string(tag) + ": M52 budget targets failed")) {
            return false;
        }

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": M52 budget RHISceneRenderer::Init failed")) {
            return false;
        }
        struct RenGuard {
            RHIDevice* Dev;
            RHISceneRenderer* Ren;
            ~RenGuard() { Dev->WaitIdle(); Ren->Shutdown(); }
        } renGuard{ &device, &renderer };

        const SyntheticMaps maps = BuildTessTestMaps(device);
        auto plane = RHIMesh::CreatePlane(6.0f, 6.0f, 8u, 8u);
        ok &= Check(maps.Albedo && maps.ExplicitHeight && maps.PackedORMAlpha && plane != nullptr,
                    std::string(tag) + ": failed building M52 budget assets");

        auto makeWorld = [&](MaterialReliefMode mode, float heightScale, float dispMag, const glm::mat4& xform, bool castShadows) {
            RHIMaterialDesc md{};
            md.Name = "M52BudgetMat";
            md.TextureMode = TextureMode::PackedORM;
            md.ShadingModel = RHIShadingModel::PackedORMTexturedPBR;
            md.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
            md.Roughness = 0.65f;
            md.UVScale = { 2.0f, 2.0f };
            md.ReliefMode = mode;
            md.HeightScale = heightScale;
            md.DisplacementMagnitude = dispMag;
            md.DisplacementCenter = 0.0f;
            md.UseHeightMap = true;
            auto mat = std::make_shared<RHIMaterial>(md);
            mat->SetAlbedoTexture(maps.Albedo);
            mat->SetRoughnessTexture(maps.PackedORMAlpha);
            mat->SetHeightTexture(maps.ExplicitHeight);

            RenderWorld w{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.85f, 0.42f, 0.30f));
            sun.Color = { 1.0f, 0.98f, 0.94f };
            sun.Intensity = 3.0f;
            sun.AmbientIntensity = 0.18f;
            sun.CastsShadows = castShadows;
            w.DirectionalLight = sun;

            RenderMeshRecord pr{};
            pr.NativeMesh = plane;
            pr.NativeView = plane->CaptureView();
            RenderMeshInstance inst{};
            inst.EntityID = 5215u;
            inst.StableUUID = 5215ull;
            inst.WorldTransform = xform;
            inst.MaxDisplacementExtent = dispMag;
            inst.CastsShadows = castShadows;
            RenderMaterialRecord mr{};
            mr.RHIMaterialAsset = mat;
            mr.ContentRevision = 100ull + static_cast<uint64_t>(mode);
            mr.AlbedoColor = { 1.0f, 1.0f, 1.0f, 1.0f };
            mr.UVScale = { 2.0f, 2.0f };
            mr.PatternMode = 6;
            mr.UsesDisplacement = (dispMag > 0.0f);
            mr.MaxDisplacementExtent = dispMag;
            mr.DisplacementCenter = 0.0f;
            w.EmplaceMeshInstance(inst, pr, mr);
            return w;
        };

        auto renderFrame = [&](const RenderWorld& w, const glm::vec3& eye, const glm::vec3& tgt, bool vsmOn, bool camCut,
                               std::vector<uint32_t>* outPx = nullptr) {
            PerspectiveCamera cam(48.0f, 1.0f, 0.1f, 200.0f);
            cam.SetViewMatrix(glm::lookAt(eye, tgt, { 0.0f, 1.0f, 0.0f }), eye);
            SceneRenderSettings s = TestSupport::MakeMinimalRenderSettings();
            s.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            s.EnableBindlessMaterials = true;
            s.EnableVirtualShadowMaps = vsmOn;
            s.EnableNaniteTessellation = true;
            s.NaniteTessellationTargetEdgePx = 2.0f;
            s.NaniteTessellationMaxSubdiv = 4u;
            s.NaniteTessellationFadeStart = 12.0f;
            s.NaniteTessellationFadeEnd = 24.0f;
            renderer.RenderWorldView(w, cam, &col, &dep, s, nullptr, {}, camCut);
            if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
            if (outPx) return ReadbackRGBA8Texture(device, col, *outPx);
            return true;
        };

        // 1. Outbound/inbound distance hysteresis + POM handoff + CameraCut reset
        const RenderWorld wAuto = makeWorld(MaterialReliefMode::Auto, 0.06f, 0.42f, glm::mat4(1.0f), false);
        const RenderWorld wTessOnly = makeWorld(MaterialReliefMode::NaniteTessellation, 0.0f, 0.42f, glm::mat4(1.0f), false);
        const glm::vec3 tgt{ 0.0f, 0.0f, 0.0f };

        std::vector<uint32_t> tessOnlyNearPx, autoMidPx, autoFarPx;
        ok &= Check(renderFrame(wAuto, { 0.0f, 2.5f, 8.0f }, tgt, false, true, &outHandoffNearPx),
                    std::string(tag) + ": M52 hysteresis step 1 (near z=8) render failed");
        ok &= Check(renderer.GetDiagnostics().GetFrame().NaniteTelemetry.TessellationActive,
                    std::string(tag) + ": M52 hysteresis expected TessellationActive=true at z=8");

        ok &= Check(renderFrame(wTessOnly, { 0.0f, 2.5f, 8.0f }, tgt, false, false, &tessOnlyNearPx),
                    std::string(tag) + ": M52 near TessOnly reference render failed");
        const double autoVsTessOnlyNear = ComputePSNRRGBA8(outHandoffNearPx, tessOnlyNearPx);
        std::cout << "[INFO] " << tag << " M52 Near POM handoff (Auto vs TessOnly PSNR)=" << autoVsTessOnlyNear << " dB\n";
        ok &= Check(autoVsTessOnlyNear >= 50.0,
                    std::string(tag) + ": Near POM must suppress double-displacement when tessFadeWeight == 1");

        // World bounds radius of 6x6 plane + 0.42 disp = ~4.66m.
        // At eye=(0, 3, 29.5), cam dist = ~29.65m, closestDist = ~24.99m in (FadeEnd=24, exitDist=26.4).
        ok &= Check(renderFrame(wAuto, { 0.0f, 3.0f, 29.5f }, tgt, false, false, &autoMidPx),
                    std::string(tag) + ": M52 hysteresis outbound mid (z=29.5) failed");
        ok &= Check(renderer.GetDiagnostics().GetFrame().NaniteTelemetry.TessellationActive,
                    std::string(tag) + ": M52 hysteresis must hold TessellationActive=true in [24.0, 26.4)");

        // Move past exitDist: eye=(0, 3, 33.0) -> closestDist ~28.5 > 26.4
        ok &= Check(renderFrame(wAuto, { 0.0f, 3.0f, 33.0f }, tgt, false, false, &autoFarPx),
                    std::string(tag) + ": M52 hysteresis outbound far (z=33) failed");
        ok &= Check(!renderer.GetDiagnostics().GetFrame().NaniteTelemetry.TessellationActive,
                    std::string(tag) + ": M52 hysteresis must deactivate past exitDist=26.4");

        // Move inbound back into [24.0, 26.4): must stay inactive until <= 24.0
        ok &= Check(renderFrame(wAuto, { 0.0f, 3.0f, 29.5f }, tgt, false, false),
                    std::string(tag) + ": M52 hysteresis inbound hold (z=29.5) failed");
        ok &= Check(!renderer.GetDiagnostics().GetFrame().NaniteTelemetry.TessellationActive,
                    std::string(tag) + ": M52 hysteresis must stay inactive on inbound until <= FadeEnd=24.0");

        // Move inbound inside FadeEnd: eye=(0, 3, 26.5) -> closestDist ~22.0 <= 24.0
        ok &= Check(renderFrame(wAuto, { 0.0f, 3.0f, 26.5f }, tgt, false, false),
                    std::string(tag) + ": M52 hysteresis re-entry (z=26.5) failed");
        ok &= Check(renderer.GetDiagnostics().GetFrame().NaniteTelemetry.TessellationActive,
                    std::string(tag) + ": M52 hysteresis must re-enable inside <= FadeEnd=24.0");

        // Hysteresis zone active, then CameraCut=true at z=29.5 must clear history -> evaluates enterDist=24.0 -> inactive
        ok &= Check(renderFrame(wAuto, { 0.0f, 3.0f, 29.5f }, tgt, false, false),
                    std::string(tag) + ": M52 hysteresis hold before CameraCut failed");
        ok &= Check(renderer.GetDiagnostics().GetFrame().NaniteTelemetry.TessellationActive,
                    std::string(tag) + ": M52 hysteresis hold before CameraCut expected active");
        ok &= Check(renderFrame(wAuto, { 0.0f, 3.0f, 29.5f }, tgt, false, true),
                    std::string(tag) + ": M52 CameraCut reset check failed");
        ok &= Check(!renderer.GetDiagnostics().GetFrame().NaniteTelemetry.TessellationActive,
                    std::string(tag) + ": CameraCut must reset per-view tessellation hysteresis state");

        // 2. Negative-scale displaced instance must not be falsely frustum/range culled
        const glm::mat4 negScaleM = glm::scale(glm::mat4(1.0f), glm::vec3(-1.0f, 1.0f, 1.0f));
        const RenderWorld wNegScale = makeWorld(MaterialReliefMode::NaniteTessellation, 0.0f, 0.42f, negScaleM, false);
        ok &= Check(renderFrame(wNegScale, { 0.0f, 1.5f, 4.0f }, tgt, false, true, &outNegScalePx),
                    std::string(tag) + ": negative-scale displaced render failed");
        ok &= Check(renderer.GetDiagnostics().GetFrame().NaniteTelemetry.TessellationActive,
                    std::string(tag) + ": negative-scale instance must keep TessellationActive=true");
        const RGBStats negStats = InspectRegionRGB(outNegScalePx, kW, 64u, 64u, 192u, 192u);
        ok &= Check(negStats.NonBlackCount > 1000u,
                    std::string(tag) + ": negative-scale displaced mesh center pixels must be visible");

        // 3. Orbit camera + VSM shadows enabled with displaced mesh -> 0 validation errors
        const RenderWorld wOrbitVSM = makeWorld(MaterialReliefMode::Auto, 0.06f, 0.42f, glm::mat4(1.0f), true);
        for (int step = 0; step < 6; ++step) {
            const float angle = static_cast<float>(step) * 0.55f;
            const glm::vec3 eye(std::sin(angle) * 5.0f, 1.8f, std::cos(angle) * 5.0f);
            ok &= Check(renderFrame(wOrbitVSM, eye, tgt, true, step == 0),
                        std::string(tag) + ": VSM orbit displaced render failed at step " + std::to_string(step));
        }

        const uint64_t valEnd = GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": M52 budget expected 0 RHI/NRI validation errors (got " +
                        std::to_string(valEnd - valStart) + ")");
        return ok;
    }
}

bool RunM52TessellationBudgetGPUChecks() {
    std::vector<uint32_t> d3dNeg, d3dNear, vkNeg, vkNear;
    const bool d3dOk = RunM52BudgetBackendGPU(RHIType::Direct3D12, "Direct3D12", d3dNeg, d3dNear);
    const bool vkOk = RunM52BudgetBackendGPU(RHIType::Vulkan, "Vulkan", vkNeg, vkNear);
    bool ok = d3dOk && vkOk;
    if (!d3dNear.empty() && !vkNear.empty()) {
        const double nearPsnr = ComputePSNRRGBA8(d3dNear, vkNear);
        const double negPsnr = ComputePSNRRGBA8(d3dNeg, vkNeg);
        std::cout << "[PARITY] D3D12 <-> Vulkan M52 TessBudget PSNR: HandoffNear=" << nearPsnr
                  << " dB, NegScale=" << negPsnr << " dB\n";
        ok &= Check(nearPsnr >= 45.0 && negPsnr >= 45.0,
                    "D3D12 <-> Vulkan M52 Tessellation Budget parity PSNR must be >= 45 dB");
    }
    return ok;
}
