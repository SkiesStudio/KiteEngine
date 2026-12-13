#include <Kite/BuiltinMesh.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <map>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <Kite/Types.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using namespace Kite;
    using namespace Kite::RHI;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    bool TestSphereWatertightSeamAndPoles() {
        bool ok = true;
        constexpr uint32_t kStacks = 64u;
        constexpr uint32_t kSectors = 128u;
        std::vector<RHIVertex3D> verts;
        std::vector<uint32_t> indices;
        RHIMesh::GenerateSphere(1.0f, kStacks, kSectors, verts, indices);

        ok &= Check(verts.size() == static_cast<size_t>((kStacks + 1u) * (kSectors + 1u)),
                    "GenerateSphere vertex count mismatch");
        ok &= Check(!indices.empty(), "GenerateSphere produced no indices");

        for (uint32_t j = 0u; j <= kSectors; ++j) {
            const auto& north = verts[j];
            const auto& south = verts[static_cast<size_t>(kStacks) * (kSectors + 1u) + j];
            ok &= Check(north.Position == glm::vec3(0.0f, 1.0f, 0.0f) &&
                        north.Normal == glm::vec3(0.0f, 1.0f, 0.0f),
                        "North pole must snap exactly to (0, 1, 0)");
            ok &= Check(south.Position == glm::vec3(0.0f, -1.0f, 0.0f) &&
                        south.Normal == glm::vec3(0.0f, -1.0f, 0.0f),
                        "South pole must snap exactly to (0, -1, 0)");
            if (!ok) return false;
        }

        for (uint32_t i = 0u; i <= kStacks; ++i) {
            const size_t rowBase = static_cast<size_t>(i) * (kSectors + 1u);
            const auto& v0 = verts[rowBase];
            const auto& v1 = verts[rowBase + kSectors];
            ok &= Check(v0.Position == v1.Position &&
                        v0.Normal == v1.Normal &&
                        v0.Tangent == v1.Tangent,
                        "Sphere longitude seam u=0 and u=1 must have bit-identical position, normal, and tangent");
            ok &= Check(std::abs(v0.TexCoord.x - 0.0f) < 1e-6f &&
                        std::abs(v1.TexCoord.x - 1.0f) < 1e-6f,
                        "Sphere longitude seam UVs must remain 0.0 and 1.0");
            if (!ok) return false;
        }
        std::cout << "[PASS] TestSphereWatertightSeamAndPoles\n";
        return ok;
    }

    bool TestBuiltinNanitePayloads() {
        bool ok = true;
        ok &= Check(RHIMeshRegistry::Get().FindBuiltinURI(nullptr) == nullptr,
                    "FindBuiltinURI(nullptr) must return nullptr");
        for (const char* uri : { "builtin://sphere", "builtin://subdivided_plane", "builtin://cube", "builtin://cylinder" }) {
            std::shared_ptr<const StaticMeshletData> meshlets;
            std::shared_ptr<const std::vector<uint8_t>> cbvh;
            uint64_t assetKey = 0ull;
            ok &= Check(RHIMeshRegistry::Get().ResolveNanitePayload(uri, nullptr, meshlets, cbvh, assetKey),
                        std::string("ResolveNanitePayload failed for ") + uri);
            ok &= Check(cbvh && cbvh->size() >= sizeof(ClusterBVHHeader),
                        std::string("CBVH blob empty/undersized for ") + uri);
            if (cbvh && cbvh->size() >= sizeof(ClusterBVHHeader)) {
                ClusterBVHHeader hdr{};
                std::memcpy(&hdr, cbvh->data(), sizeof(hdr));
                ok &= Check(hdr.Magic == kStaticClusterDAGBVHMagic && hdr.TotalDAGNodeCount > 0u,
                            std::string("CBVH header magic/nodeCount invalid for ") + uri);
            }
            ok &= Check(meshlets && !meshlets->Empty(),
                        std::string("StaticMeshletData empty for ") + uri);
            ok &= Check(assetKey != 0ull, std::string("AssetKey must be non-zero for ") + uri);
        }
        std::cout << "[PASS] TestBuiltinNanitePayloads\n";
        return ok;
    }

    bool TestShadersDualCompile() {
        bool ok = true;
        const bool compilerInitHere = !RHIShaderCompiler::Get().IsInitialized();
        if (compilerInitHere) {
            ok &= Check(RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed");
        }
        if (!ok) return false;

        auto& lib = RHIShaderLibrary::Get();
        auto& comp = RHIShaderCompiler::Get();

        auto compileBoth = [&](const char* shaderFile,
                               const char* entry,
                               RHIShaderStage stage,
                               const char* sm,
                               std::vector<RHIShaderMacro> macros) -> bool {
            LoadedShaderSource loaded;
            std::string err;
            if (!Check(lib.LoadShader(shaderFile, loaded, &err),
                       std::string("LoadShader failed for ") + shaderFile + ": " + err)) {
                return false;
            }
            for (const auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                RHIShaderCompileDesc cd{};
                cd.Source = loaded.Source;
                cd.SourcePath = loaded.VirtualPath;
                cd.IncludeDirs = loaded.IncludeDirs;
                cd.EntryPoint = entry;
                cd.Stage = stage;
                cd.Format = fmt;
                cd.ShaderModel = sm;
                cd.HLSLVersion = "2021";
                cd.Macros = macros;
                const auto res = comp.Compile(cd);
                if (!Check(res.Success && res.Bytecode.IsValid(),
                           std::string("Shader compile failed for ") + shaderFile + "::" + entry + ": " + res.ErrorMessage)) {
                    return false;
                }
            }
            return true;
        };

        ok &= compileBoth("VisBufferTessellateDice.hlsl", "CSVisBufferTessellateDice", RHIShaderStage::Compute, "6_6", {});
        ok &= compileBoth("VisMaterialEvaluate.hlsl", "CSMain", RHIShaderStage::Compute, "6_0", {});
        ok &= compileBoth("VSMClusterRasterHW.hlsl", "VSFallbackMain", RHIShaderStage::Vertex, "6_0",
                          { { "KITE_VSM_HW_VERTEX_FALLBACK", "1" }, { "KITE_VSM_HW_USE_SPACE9", "1" } });
        ok &= compileBoth("VSMClusterRasterHW.hlsl", "PSMain", RHIShaderStage::Fragment, "6_0",
                          { { "KITE_VSM_HW_USE_SPACE9", "1" } });
        ok &= compileBoth("VSMClusterRasterHW.hlsl", "MSMain", RHIShaderStage::Mesh, "6_5",
                          { { "KITE_VSM_HW_MESH_SHADER", "1" }, { "KITE_VSM_HW_USE_SPACE9", "1" } });

        if (compilerInitHere && RHIShaderCompiler::Get().IsInitialized()) {
            RHIShaderCompiler::Get().Shutdown();
        }
        if (ok) std::cout << "[PASS] TestShadersDualCompile\n";
        return ok;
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

    std::shared_ptr<RHITexture> UploadMipMappedRGBA8(RHIDevice& device,
                                                     uint32_t w,
                                                     uint32_t h,
                                                     const char* name,
                                                     std::vector<uint8_t> basePixels) {
        std::vector<std::vector<uint8_t>> mips;
        std::vector<uint32_t> mipW, mipH;
        mips.push_back(std::move(basePixels));
        mipW.push_back(w);
        mipH.push_back(h);
        while (mipW.back() > 1u || mipH.back() > 1u) {
            const uint32_t pw = mipW.back(), ph = mipH.back();
            const uint32_t nw = (std::max)(1u, pw >> 1u), nh = (std::max)(1u, ph >> 1u);
            const auto& prev = mips.back();
            std::vector<uint8_t> next(static_cast<size_t>(nw) * nh * 4u, 0u);
            for (uint32_t y = 0u; y < nh; ++y) {
                for (uint32_t x = 0u; x < nw; ++x) {
                    const uint32_t sx0 = (std::min)(pw - 1u, x * 2u), sx1 = (std::min)(pw - 1u, x * 2u + 1u);
                    const uint32_t sy0 = (std::min)(ph - 1u, y * 2u), sy1 = (std::min)(ph - 1u, y * 2u + 1u);
                    for (uint32_t ch = 0u; ch < 4u; ++ch) {
                        const uint32_t s = prev[(static_cast<size_t>(sy0) * pw + sx0) * 4u + ch] +
                                           prev[(static_cast<size_t>(sy0) * pw + sx1) * 4u + ch] +
                                           prev[(static_cast<size_t>(sy1) * pw + sx0) * 4u + ch] +
                                           prev[(static_cast<size_t>(sy1) * pw + sx1) * 4u + ch];
                        next[(static_cast<size_t>(y) * nw + x) * 4u + ch] = static_cast<uint8_t>((s + 2u) / 4u);
                    }
                }
            }
            mips.push_back(std::move(next));
            mipW.push_back(nw);
            mipH.push_back(nh);
        }

        RHITextureDesc desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = static_cast<uint32_t>(mips.size());
        desc.ArrayLayers = 1u;
        desc.SampleCount = 1u;
        desc.Format = RHITextureFormat::RGBA8_UNORM;
        desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = name;
        auto tex = std::make_shared<RHITexture>();
        if (!tex->Init(desc) || !tex->IsValid() || !tex->GetSRV()) return nullptr;
        std::vector<nri::TextureSubresourceUploadDesc> subs(mips.size());
        for (size_t m = 0u; m < mips.size(); ++m) {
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
        if (device.UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) return nullptr;
        device.GetResources().DefineViewAccess(tex->GetSRV(), nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE);
        return tex;
    }

    bool ReadbackRGBA8(RHIDevice& device, RHITexture& tex, std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const uint32_t rowAlign = (std::max)(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M51DispSilhouetteReadback";
        if (!rb.Init(rbDesc)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR) : std::nullopt;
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
        dstLayout.slicePitch = static_cast<uint32_t>(bufSize);
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, curLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w, mapped + static_cast<size_t>(y) * rowPitch, w * 4u);
        }
        rb.Unmap();
        return true;
    }

    double ComputePSNR(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mseSum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int ch = 0; ch < 3; ++ch) {
                const double d = static_cast<double>((a[i] >> (ch * 8)) & 0xFFu) -
                                 static_cast<double>((b[i] >> (ch * 8)) & 0xFFu);
                mseSum += d * d;
            }
        }
        const double mse = mseSum / (static_cast<double>(a.size()) * 3.0);
        return (mse <= 1e-12) ? 120.0 : (10.0 * std::log10((255.0 * 255.0) / mse));
    }

    uint32_t CountForegroundPixels(const std::vector<uint32_t>& px) {
        uint32_t fg = 0u;
        for (uint32_t c : px) {
            const uint32_t r = (c >> 0u) & 0xFFu;
            const uint32_t g = (c >> 8u) & 0xFFu;
            const uint32_t b = (c >> 16u) & 0xFFu;
            if (r > 4u || g > 4u || b > 4u) ++fg;
        }
        return fg;
    }

    uint32_t CountBlackCorePixels(const std::vector<uint32_t>& px, uint32_t w, uint32_t h, float radiusPx) {
        const float cx = static_cast<float>(w) * 0.5f;
        const float cy = static_cast<float>(h) * 0.5f;
        const float r2 = radiusPx * radiusPx;
        uint32_t holes = 0u;
        for (uint32_t y = 0u; y < h; ++y) {
            for (uint32_t x = 0u; x < w; ++x) {
                const float dx = (static_cast<float>(x) + 0.5f) - cx;
                const float dy = (static_cast<float>(y) + 0.5f) - cy;
                if (dx * dx + dy * dy <= r2) {
                    const uint32_t c = px[static_cast<size_t>(y) * w + x];
                    const uint32_t r = (c >> 0u) & 0xFFu;
                    const uint32_t g = (c >> 8u) & 0xFFu;
                    const uint32_t b = (c >> 16u) & 0xFFu;
                    if (r <= 2u && g <= 2u && b <= 2u) ++holes;
                }
            }
        }
        return holes;
    }

    uint32_t CountDarkReceiverPixels(const std::vector<uint32_t>& px, uint32_t w, uint32_t yStart, uint32_t yEnd) {
        uint32_t dark = 0u;
        for (uint32_t y = yStart; y < yEnd; ++y) {
            for (uint32_t x = 0u; x < w; ++x) {
                const uint32_t c = px[static_cast<size_t>(y) * w + x];
                const double r = static_cast<double>((c >> 0u) & 0xFFu);
                const double g = static_cast<double>((c >> 8u) & 0xFFu);
                const double b = static_cast<double>((c >> 16u) & 0xFFu);
                const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                if (luma < 95.0) ++dark;
            }
        }
        return dark;
    }

    bool RunBackendGPU(RHIType backend, const char* tag) {
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
            return true;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                RHIMeshRegistry::Get().Shutdown();
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) RHIShaderCompiler::Get().Shutdown();
            }
        } devGuard;

        const uint64_t valStart = GetRHIValidationErrorCount();
        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) return false;
        struct RendererGuard {
            RHIDevice* D = nullptr; RHISceneRenderer* R = nullptr;
            ~RendererGuard() { if (D) D->WaitIdle(); if (R) R->Shutdown(); }
        } renGuard{ &device, &renderer };

        if (!Check(RHIMeshRegistry::Get().Init(), std::string(tag) + ": RHIMeshRegistry::Init failed")) return false;
        auto sphereMesh = RHIMeshRegistry::Get().GetSphere();
        auto planeMesh = RHIMesh::CreatePlane(24.0f, 24.0f, 4u, 4u);
        if (!Check(sphereMesh && planeMesh, std::string(tag) + ": builtin sphere/plane creation failed")) return false;

        constexpr uint32_t kW = 192u, kH = 192u;
        RHITexture col, dep;
        auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M51DispSilhouetteCol");
        colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M51DispSilhouetteDep")),
                   std::string(tag) + ": RT creation failed")) {
            return false;
        }

        auto toByte = [](float v) { return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0l, 255l)); };
        auto whiteTex = UploadMipMappedRGBA8(device, 4u, 4u, "M51DispWhite", std::vector<uint8_t>(64u, 255u));

        // High-contrast silhouette spike/ridge height map (bold equatorial ridges at h=1.0)
        std::vector<uint8_t> heightBytes(64u * 64u * 4u, 255u);
        std::vector<uint8_t> normBytes(64u * 64u * 4u, 255u);
        for (uint32_t y = 0u; y < 64u; ++y) {
            for (uint32_t x = 0u; x < 64u; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / 64.0f;
                const float v = (static_cast<float>(y) + 0.5f) / 64.0f;
                const float ridge = 0.5f + 0.5f * std::cos(u * 6.28318530718f * 4.0f) * std::sin(v * 6.28318530718f * 3.0f);
                const float hVal = (ridge > 0.35f) ? 1.0f : 0.0f;
                const uint8_t hb = toByte(hVal);
                const size_t i = (static_cast<size_t>(y) * 64u + x) * 4u;
                heightBytes[i + 0u] = hb;
                heightBytes[i + 1u] = hb;
                heightBytes[i + 2u] = hb;

                const glm::vec3 n = glm::normalize(glm::vec3(
                    std::cos(u * 6.28318530718f * 6.0f) * 0.75f,
                    std::sin(v * 6.28318530718f * 6.0f) * 0.75f,
                    0.65f));
                normBytes[i + 0u] = toByte(n.x * 0.5f + 0.5f);
                normBytes[i + 1u] = toByte(n.y * 0.5f + 0.5f);
                normBytes[i + 2u] = toByte(n.z * 0.5f + 0.5f);
            }
        }
        std::vector<uint8_t> alphaRamp(64u * 64u * 4u, 0u);
        auto redRamp = alphaRamp;
        for (unsigned i = 0; i < 64u * 64u; ++i) {
            alphaRamp[i*4+3] = uint8_t((i % 64u) * 250u / 63u);
            redRamp[i*4] = uint8_t((i % 64u) * 255u / 63u);
            redRamp[i*4+3] = 255;
        }
        auto alphaHeight = UploadMipMappedRGBA8(device, 64u, 64u, "AlphaOnly", std::move(alphaRamp));
        auto redHeight = UploadMipMappedRGBA8(device, 64u, 64u, "RedOnly", std::move(redRamp));
        auto ridgeHeightTex = UploadMipMappedRGBA8(device, 64u, 64u, "M51DispHeight", std::move(heightBytes));
        auto microNormTex = UploadMipMappedRGBA8(device, 64u, 64u, "M51DispNorm", std::move(normBytes));
        if (!Check(whiteTex && ridgeHeightTex && microNormTex && redHeight && alphaHeight, std::string(tag) + ": synthetic texture upload failed")) {
            return false;
        }

        bool ok = true;
        uint64_t nextRev = 100ull;

        // 1. Displaced builtin://sphere Silhouette Expansion + RNM Blending
        {
            auto renderSphere = [&](bool useTess, float dispMag, bool useNormalMap, std::vector<uint32_t>& outPx, bool& outTessActive) {
                RHIMaterialDesc md{};
                md.Name = "M51SphereDispMat";
                md.TextureMode = TextureMode::SeparateMaps;
                md.ShadingModel = RHIShadingModel::TexturedPBR;
                md.BaseColor = { 0.85f, 0.78f, 0.68f, 1.0f };
                md.Roughness = 0.55f;
                md.NormalStrength = useNormalMap ? 1.0f : 0.0f;
                md.UVScale = { 2.0f, 2.0f };
                md.ReliefMode = useTess ? MaterialReliefMode::NaniteTessellation : MaterialReliefMode::None;
                md.UseHeightMap = true;
                md.DisplacementMagnitude = useTess ? dispMag : 0.0f;
                md.DisplacementCenter = 0.0f;
                auto mat = std::make_shared<RHIMaterial>(md);
                mat->SetAlbedoTexture(whiteTex);
                mat->SetHeightTexture(ridgeHeightTex);
                if (useNormalMap) mat->SetNormalTexture(microNormTex);

                RenderWorld w{};
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(-0.45f, 0.70f, 0.55f));
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 3.2f;
                sun.AmbientIntensity = 0.14f;
                sun.CastsShadows = false;
                w.DirectionalLight = sun;

                RenderMeshRecord sphereRec{};
                sphereRec.MeshURI = "builtin://sphere";
                sphereRec.NativeMesh = sphereMesh;
                sphereRec.NativeView = sphereMesh->CaptureView();
                RenderMeshInstance inst{};
                inst.EntityID = 7101u;
                inst.StableUUID = 7101ull;
                inst.MaxDisplacementExtent = useTess ? dispMag : 0.0f;
                RenderMaterialRecord rmat{};
                rmat.RHIMaterialAsset = mat;
                rmat.ContentRevision = ++nextRev;
                rmat.AlbedoColor = md.BaseColor;
                rmat.UVScale = md.UVScale;
                rmat.PatternMode = 5;
                rmat.UsesDisplacement = useTess;
                rmat.MaxDisplacementExtent = useTess ? dispMag : 0.0f;
                rmat.DisplacementCenter = 0.0f;
                w.EmplaceMeshInstance(inst, std::move(sphereRec), std::move(rmat));

                if (!Check(ResolveRenderWorldResources(w), std::string(tag) + ": ResolveRenderWorldResources failed")) return false;

                PerspectiveCamera cam(45.0f, 1.0f, 0.1f, 100.0f);
                const glm::vec3 eye{ 0.0f, 0.0f, 3.6f };
                cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);
                SceneRenderSettings s = TestSupport::MakeMinimalRenderSettings();
                s.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                s.EnableBindlessMaterials = true;
                s.EnableSkybox = false;
                s.EnableNaniteTessellation = useTess;
                s.NaniteTessellationTargetEdgePx = 2.0f;
                s.NaniteTessellationMaxSubdiv = 6u;
                s.NaniteTessellationFadeStart = 12.0f;
                s.NaniteTessellationFadeEnd = 24.0f;

                for (int f = 0; f < 2; ++f) {
                    renderer.RenderWorldView(w, cam, &col, &dep, s, nullptr, {}, f == 0);
                }
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
                const auto nt = renderer.GetDiagnostics().GetFrame().NaniteTelemetry;
                outTessActive = nt.TessellationActive && (nt.TessellatedInstanceCount >= 1u);
                return ReadbackRGBA8(device, col, outPx);
            };

            std::vector<uint32_t> pxBase, pxDispH, pxDispRNM;
            bool tessA = false, tessB = false, tessC = false;
            ok &= Check(renderSphere(false, 0.0f, false, pxBase, tessA) &&
                        renderSphere(true, 0.16f, false, pxDispH, tessB) &&
                        renderSphere(true, 0.16f, true, pxDispRNM, tessC),
                        std::string(tag) + ": builtin sphere displaced silhouette renders failed");
            ok &= Check(tessB && tessC, std::string(tag) + ": Expected active Nanite tessellation on builtin://sphere");

            const uint32_t fgBase = CountForegroundPixels(pxBase);
            const uint32_t fgDispH = CountForegroundPixels(pxDispH);
            const uint32_t fgDispRNM = CountForegroundPixels(pxDispRNM);
            const uint32_t coreHolesB = CountBlackCorePixels(pxDispH, kW, kH, 36.0f);
            const uint32_t coreHolesC = CountBlackCorePixels(pxDispRNM, kW, kH, 36.0f);
            const double rnmPSNR = ComputePSNR(pxDispH, pxDispRNM);
            std::cout << "[INFO] " << tag << " SphereSilhouette: Fg(" << fgBase << " -> H=" << fgDispH
                      << ", RNM=" << fgDispRNM << "), CoreHoles=(" << coreHolesB << "," << coreHolesC
                      << "), RNM_DiffPSNR=" << rnmPSNR << " dB\n";

            ok &= Check(fgDispH > fgBase + 40u && fgDispRNM > fgBase + 40u,
                        std::string(tag) + ": Displaced sphere silhouette pixel area must expand beyond base sphere");
            ok &= Check(coreHolesB == 0u && coreHolesC == 0u,
                        std::string(tag) + ": Displaced sphere core must have 0 black cracks/holes");
            ok &= Check(rnmPSNR < 45.0,
                        std::string(tag) + ": RNM NormalMap blending must visibly modulate displaced shading");
        }

        // 2. VSM Close-Range Clipmap-0 Displaced Shadow Silhouette
        {
            using ShadowDepth = std::map<size_t, std::vector<uint32_t>>;
            ShadowDepth redZ, alphaZ, flatZ, packedZ, legacyZ;
            const char* uri = "materials/m52_shadow_graph.kiteasset";
            auto& cache = renderer.GetCustomProgramCache();
            const auto* master = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kStandardPBR);
            if (!master) return false;
            cache.SetPublishedMaterialGraph(uri, MaterialGraph::ApplyStaticSwitchOverrides(*master, {{"EnableDisplacement", true}}));
            enum class Route { Flat, Graph, Atlas };
            Route route = Route::Flat;
            auto renderVSMShadow = [&](const auto& height, bool useTess, float dispMag, std::vector<uint32_t>& outPx, bool packed = false) {
                RHIMaterialDesc casterMd{};
                casterMd.Name = "M51VSMDispCaster";
                casterMd.TextureMode = TextureMode::SeparateMaps;
                casterMd.ShadingModel = RHIShadingModel::TexturedPBR;
                casterMd.BaseColor = { 0.4f, 0.4f, 0.4f, 1.0f };
                casterMd.Roughness = 0.8f;
                casterMd.ReliefMode = useTess ? MaterialReliefMode::NaniteTessellation : MaterialReliefMode::None;
                casterMd.UseHeightMap = !packed;
                if (packed) {
                    casterMd.TextureMode = TextureMode::PackedORM;
                    casterMd.ShadingModel = RHIShadingModel::PackedORMTexturedPBR;
                    casterMd.PackORMHeightInAlpha = true;
                }
                casterMd.DisplacementMagnitude = useTess ? dispMag : 0.0f;
                casterMd.DisplacementCenter = 0.0f;
                auto casterMat = std::make_shared<RHIMaterial>(casterMd);
                casterMat->SetAlbedoTexture(whiteTex);
                if (packed) casterMat->SetRoughnessTexture(height);
                else casterMat->SetHeightTexture(height);

                RHIMaterialDesc recvMd{};
                recvMd.Name = "M51VSMRecvMat";
                recvMd.ShadingModel = RHIShadingModel::SolidColor;
                recvMd.BaseColor = { 0.90f, 0.90f, 0.90f, 1.0f };
                recvMd.Roughness = 0.85f;
                auto recvMat = std::make_shared<RHIMaterial>(recvMd);

                RenderWorld w{};
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(1.10f, 0.65f, 0.35f));
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 4.2f;
                sun.AmbientIntensity = 0.05f;
                sun.CastsShadows = true;
                w.DirectionalLight = sun;

                RenderMeshRecord casterRec{};
                casterRec.MeshURI = "builtin://sphere";
                casterRec.NativeMesh = sphereMesh;
                casterRec.NativeView = sphereMesh->CaptureView();
                RenderMeshInstance casterInst{};
                casterInst.EntityID = 7201u;
                casterInst.StableUUID = 7201ull;
                casterInst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(2.4f, 1.5f, 0.0f));
                casterInst.PrevWorldTransform = casterInst.WorldTransform;
                casterInst.CastsShadows = true;
                casterInst.MaxDisplacementExtent = useTess ? dispMag : 0.0f;
                RenderMaterialRecord casterRMat{};
                casterRMat.RHIMaterialAsset = casterMat;
                casterRMat.ContentRevision = ++nextRev;
                casterRMat.AlbedoColor = casterMd.BaseColor;
                casterRMat.PatternMode = packed ? 6 : 5;
                casterRMat.UsesDisplacement = useTess;
                casterRMat.MaxDisplacementExtent = useTess ? dispMag : 0.0f;
                casterRMat.DisplacementCenter = 0.0f;
                if (route != Route::Flat) {
                    casterRMat.RHIMaterialAsset.reset();
                    casterRMat.MaterialPath = uri;
                    casterRMat.UseMaterialGraph = true;
                    casterRMat.GraphOverrides = {{"DisplacementMagnitude", RenderGraphOverrideType::Float, {dispMag}},
                                                {"DisplacementCenter", RenderGraphOverrideType::Float, {0.f}}};
                    if (route == Route::Graph) {
                        casterRMat.ProceduralTextureOverrides = {{"HeightMap", height, nextRev}};
                    } else {
                        casterRMat.HasTerrainTessMetadata = true;
                        casterRMat.ProceduralTextureOverrides = {{"TerrainTessHeightAtlas", height, nextRev},
                                                               {"TerrainTessSplatAtlas", whiteTex, nextRev}};
                    }
                }
                w.EmplaceMeshInstance(casterInst, std::move(casterRec), std::move(casterRMat));

                RenderMeshRecord recvRec{};
                recvRec.NativeMesh = planeMesh;
                recvRec.NativeView = planeMesh->CaptureView();
                RenderMeshInstance recvInst{};
                recvInst.EntityID = 7202u;
                recvInst.StableUUID = 7202ull;
                recvInst.CastsShadows = false;
                RenderMaterialRecord recvRMat{};
                recvRMat.RHIMaterialAsset = recvMat;
                recvRMat.ContentRevision = ++nextRev;
                recvRMat.AlbedoColor = recvMd.BaseColor;
                recvRMat.PatternMode = 3;
                w.EmplaceMeshInstance(recvInst, std::move(recvRec), std::move(recvRMat));

                if (!Check(ResolveRenderWorldResources(w), std::string(tag) + ": VSM ResolveRenderWorldResources failed")) return false;

                PerspectiveCamera cam(42.0f, 1.0f, 0.1f, 120.0f);
                const glm::vec3 eye{ -0.2f, 3.6f, 1.5f };
                const glm::vec3 tgt{ -0.14f, 0.0f, -0.81f };
                cam.SetViewMatrix(glm::lookAt(eye, tgt, glm::vec3(0.0f, 1.0f, 0.0f)), eye);

                SceneRenderSettings s = TestSupport::MakeMinimalRenderSettings();
                s.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                s.EnableBindlessMaterials = true;
                s.EnableSkybox = false;
                s.EnableShadows = true;
                s.EnableVirtualShadowMaps = true;
                s.EnableRTShadows = false;
                s.EnableNaniteTessellation = useTess;
                s.NaniteTessellationTargetEdgePx = 2.0f;
                s.NaniteTessellationMaxSubdiv = 6u;

                for (int f = 0; f < 3; ++f) {
                    renderer.RenderWorldView(w, cam, &col, &dep, s, nullptr, {}, f == 0);
                }
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
                // Compare by virtual address. Physical tile allocation may differ across frames.
                ShadowDepth* capture = !useTess ? &flatZ :
                                       packed ? (height == redHeight ? &legacyZ : &packedZ) :
                                       height == redHeight ? &redZ :
                                       height == alphaHeight ? &alphaZ : nullptr;
                if (capture) {
                    auto* manager = renderer.GetVSMManagerForTest();
                    if (!manager) return false;
                    const auto& pages = manager->GetCPUPageTable();
                    for (size_t i = 0; i < pages.size(); ++i) {
                        if (VSMIsPageValid(pages[i]) &&
                            !manager->ReadbackPhysicalTileForTest(VSMGetPhysicalPageIndex(pages[i]), (*capture)[i]))
                            return false;
                    }
                }
                return ReadbackRGBA8(device, col, outPx);
            };

            std::vector<uint32_t> shadowBase, shadowDisp, shadowRed, shadowAlpha, shadowPacked, shadowLegacy;
            ok &= Check(renderVSMShadow(ridgeHeightTex, false, 0.0f, shadowBase) &&
                        renderVSMShadow(ridgeHeightTex, true, 0.28f, shadowDisp) &&
                        renderVSMShadow(redHeight, true, 0.28f, shadowRed) &&
                        renderVSMShadow(alphaHeight, true, 0.28f, shadowPacked, true) &&
                        renderVSMShadow(alphaHeight, true, 0.28f, shadowAlpha) &&
                        renderVSMShadow(redHeight, true, 0.28f, shadowLegacy, true),
                        std::string(tag) + ": VSM displaced shadow renders failed");
            if (shadowPacked.size() != kW*kH || shadowLegacy.size() != kW*kH || shadowRed.size() != kW*kH || shadowAlpha.size() != kW*kH) return false;
            size_t shared = 0, redDelta = 0, alphaDelta = 0, packedDelta = 0, legacyDelta = 0;
            for (const auto& [address, baseline] : flatZ) {
                if (!packedZ.contains(address) || !legacyZ.contains(address) || !redZ.contains(address) || !alphaZ.contains(address)) continue;
                const auto& red = redZ.at(address);
                const auto& alpha = alphaZ.at(address);
                const auto& orm = packedZ.at(address);
                const auto& legacy = legacyZ.at(address);
                if (orm.size() != baseline.size() || legacy.size() != baseline.size()) return false;
                if (red.size() != baseline.size() || alpha.size() != baseline.size()) return false;
                for (size_t i = 0; i < baseline.size(); ++i) {
                    if (!baseline[i] || baseline[i] >= kVSMStandardZClearUInt) continue;
                    ++shared;
                    redDelta += red[i] != baseline[i];
                    packedDelta += orm[i] != baseline[i];
                    legacyDelta += legacy[i] != baseline[i];
                    alphaDelta += alpha[i] != baseline[i];
                }
            }
            std::cout << "[depth] " << tag << " VSM shared=" << shared << " red=" << redDelta
                      << " alpha=" << alphaDelta << " packed=" << packedDelta << " legacy=" << legacyDelta << "\n";
            ok &= Check(shared && redDelta && !alphaDelta, "VSM light-space depth must follow red alone");
            ok &= Check(packedDelta && !legacyDelta &&
                        CountDarkReceiverPixels(shadowPacked, kW, 16u, kH) > CountDarkReceiverPixels(shadowLegacy, kW, 16u, kH),
                        "Only packed ORM alpha should displace VSM depth and silhouette");
            const auto redCount = CountDarkReceiverPixels(shadowRed, kW, 16u, kH);
            const auto alphaCount = CountDarkReceiverPixels(shadowAlpha, kW, 16u, kH);
            std::cout << "[INFO] " << tag << " VSM ramp R=" << redCount << " A=" << alphaCount << "\n";
            ok &= Check(redCount > alphaCount, "Only a red height ramp should extend the shadow");
            const uint32_t darkBase = CountDarkReceiverPixels(shadowBase, kW, 16u, kH);
            const uint32_t darkDisp = CountDarkReceiverPixels(shadowDisp, kW, 16u, kH);
            std::cout << "[INFO] " << tag << " VSMShadowSilhouette: ShadowPx(" << darkBase
                      << " -> " << darkDisp << ")\n";
            ok &= Check(darkBase > 50u && darkDisp > darkBase + 20u,
                        std::string(tag) + ": Close-range VSM shadow silhouette must grow under displacement");
            for (auto probe : {Route::Graph, Route::Atlas}) {
                route = probe;
                redZ.clear();
                alphaZ.clear();
                if (!renderVSMShadow(redHeight, true, 0.28f, shadowRed) ||
                    !renderVSMShadow(alphaHeight, true, 0.28f, shadowAlpha)) return false;
                size_t active = 0, inactive = 0;
                for (const auto& [address, base] : flatZ) {
                    if (!redZ.contains(address) || !alphaZ.contains(address)) continue;
                    const auto& r = redZ.at(address);
                    const auto& a = alphaZ.at(address);
                    if (r.size() != base.size() || a.size() != base.size()) return false;
                    for (size_t i = 0; i < base.size(); ++i) {
                        if (!base[i] || base[i] >= kVSMStandardZClearUInt) continue;
                        active += r[i] != base[i];
                        inactive += a[i] != base[i];
                    }
                }
                std::cout << "[depth] " << tag << (route == Route::Graph ? " graph" : " atlas")
                          << " red=" << active << " alpha=" << inactive << "\n";
                ok &= Check(active && !inactive, "Graph/atlas shadow depth must follow red alone");
            }
            cache.ClearPublishedMaterialGraph(uri);
        }

        const uint64_t valEnd = GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": Expected 0 RHI/NRI validation errors (got " + std::to_string(valEnd - valStart) + ")");
        return ok;
    }

    bool RunAllGPU() {
        const bool d3dOk = RunBackendGPU(RHIType::Direct3D12, "Direct3D12");
        const bool vkOk = RunBackendGPU(RHIType::Vulkan, "Vulkan");
        return d3dOk && vkOk;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCpu = true;
    bool runGpu = true;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--cpu-only") { runCpu = true; runGpu = false; }
        else if (std::string_view(argv[i]) == "--gpu") { runCpu = false; runGpu = true; }
    }
    bool ok = true;
    if (runCpu) {
        ok &= Check(TestSphereWatertightSeamAndPoles(), "TestSphereWatertightSeamAndPoles");
        ok &= Check(TestBuiltinNanitePayloads(), "TestBuiltinNanitePayloads");
        ok &= Check(TestShadersDualCompile(), "TestShadersDualCompile");
    }
    if (runGpu) {
        ok &= Check(RunAllGPU(), "RunAllGPU");
    }
    if (!ok) {
        std::cerr << "[FAIL] KiteM51NaniteDisplacementSilhouetteTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] KiteM51NaniteDisplacementSilhouetteTests passed.\n";
    return 0;
}
