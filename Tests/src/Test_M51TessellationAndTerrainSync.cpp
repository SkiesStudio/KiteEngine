#if defined(_WIN32)
#include <Windows.h>
#endif

#include "Test_MinimalRenderSettings.hpp"

#include <Kite/AssetImportCommon.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/Components.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainMaterialAssetSync.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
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
        }
        return cond;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const char* stem) {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::temp_directory_path() / (std::string("KiteM51Wave2_") + stem + "_" + std::to_string(stamp));
            std::error_code ec;
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool WriteTextFile(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
        return f.good();
    }

    std::string HexEncode(std::string_view bytes) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(bytes.size() * 2u);
        for (unsigned char b : bytes) {
            out.push_back(kHex[b >> 4u]);
            out.push_back(kHex[b & 0x0Fu]);
        }
        return out;
    }

    std::string MakePluginSectionName(std::string_view typeId) {
        return std::string("KitePlugin_") + HexEncode(typeId);
    }

    std::vector<std::string> MakePluginSectionLines(std::uint32_t schema,
                                                    bool required,
                                                    bool containsEntityRefs,
                                                    const std::string& payload) {
        return {
            "      Schema: " + std::to_string(schema),
            std::string("      Required: ") + (required ? "true" : "false"),
            std::string("      EntityReferences: ") + (containsEntityRefs ? "true" : "false"),
            "      Payload: " + HexEncode(payload)
        };
    }

    struct LoadedTerrainDll {
#if defined(_WIN32)
        HMODULE Handle = nullptr;
        PluginRuntime::NativePlugin Plugin;
        std::uint64_t Owner = 0ull;

        using FnDescriptor = const PluginRuntime::PluginDescriptor* (*)() noexcept;
        using FnStart = bool (*)(const PluginRuntime::PluginHostApi*) noexcept;
        using FnStop = void (*)() noexcept;

        static inline FnDescriptor s_Desc = nullptr;
        static inline FnStart s_Start = nullptr;
        static inline FnStop s_Stop = nullptr;

        static const char* CurrentBuildConfig() noexcept {
#if defined(_DEBUG)
            return "Debug";
#else
            return "Release";
#endif
        }

        bool Load(const char* utf8Path,
                  const char* sdkFp,
                  PluginServiceSession& session,
                  PluginRuntime::RegistrationRegistry& reg) {
            const int wLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
            if (wLen <= 0) return false;
            std::wstring wPath(static_cast<std::size_t>(wLen), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, wPath.data(), wLen);
            Handle = LoadLibraryExW(wPath.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!Handle) return false;
            s_Desc = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
            s_Start = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
            s_Stop = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
            if (!s_Desc || !s_Start || !s_Stop) return false;

            PluginRuntime::StaticModule mod{};
            mod.Descriptor = []() noexcept -> const PluginRuntime::PluginDescriptor* { return s_Desc(); };
            mod.Start = [](const PluginRuntime::PluginHostApi* h) noexcept -> bool { return s_Start(h); };
            mod.Stop = []() noexcept { s_Stop(); };

            PluginRuntime::LoadRequest req{};
            req.Expected.PluginId = "kite.terrain";
            req.Expected.ModuleName = "TerrainRuntime";
            req.Expected.Kind = Plugin::ModuleKind::Runtime;
            req.Expected.Product = Plugin::ProductKind::Runtime;
            req.Expected.Configuration = CurrentBuildConfig();
            req.Expected.SdkFingerprint = sdkFp;
            req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
            session.Attach(req);

            std::string diag;
            if (!Plugin.LoadStatic(req, mod, reg, diag)) {
                std::cerr << "[FAIL] Load TerrainRuntime static plugin failed: " << diag << "\n";
                return false;
            }
            Owner = Plugin.GetHostApi()->owner_id;
            return true;
        }

        template <typename Fn>
        Fn Resolve(const char* name) const {
            return Handle ? reinterpret_cast<Fn>(GetProcAddress(Handle, name)) : nullptr;
        }

        void Unload() {
            if (Owner != 0ull) {
                Plugin.Stop();
                Owner = 0ull;
            }
            if (Handle) {
                FreeLibrary(Handle);
                Handle = nullptr;
            }
        }

        ~LoadedTerrainDll() { Unload(); }
#endif
    };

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

    MaterialGraphDocument BuildTerrainVirtualSplatDispDoc(float dispMag = 0.22f,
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

    // -------------------------------------------------------------------------
    // CPU Checks (C51-06, C51-07, C51-08)
    // -------------------------------------------------------------------------
    bool TestTerrainSplatDisplacementGraphLowering() {
        bool ok = true;
        auto& shaderLib = RHIShaderLibrary::Get();
        shaderLib.SetShaderRootDirectory(std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
        auto& compiler = RHIShaderCompiler::Get();
        ok &= Check(compiler.IsInitialized() || compiler.Init(), "Init RHIShaderCompiler");

        // 1. Built-in M_TerrainSplat includes TerrainSplatBlend::height -> PBRMasterOutput::Displacement
        const MaterialGraphDocument* terrainDoc = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kTerrainSplat);
        ok &= Check(terrainDoc != nullptr, "Find builtin M_TerrainSplat");
        if (terrainDoc) {
            MaterialHLSLSource hlsl{};
            MaterialGraphDiagnostic diag{};
            const bool lowerOk = MaterialGraphHLSL::Lower(*terrainDoc, hlsl, &diag);
            ok &= Check(lowerOk,
                        "MaterialGraphHLSL::Lower(M_TerrainSplat) must succeed: " + diag.Message);
            ok &= Check(hlsl.UsesDisplacement && !hlsl.DisplacementFunction.empty() &&
                        hlsl.DisplacementFunction.find("KiteEvaluateDisplacement") != std::string::npos,
                        "M_TerrainSplat must lower KiteEvaluateDisplacement via TerrainSplatBlend::height");
            ok &= Check(hlsl.DisplacementFunction.find("SampleLevel") != std::string::npos &&
                        hlsl.DisplacementFunction.find("ddx(") == std::string::npos,
                        "M_TerrainSplat Displacement must be gradient-free (.SampleLevel)");

            MaterialHLSLSource unusedCompute{};
            MaterialGraphBindlessEligibility elig{};
            MaterialGraphDiagnostic cDiag{};
            ok &= Check(!MaterialGraphHLSL::LowerBindlessCompute(*terrainDoc, unusedCompute, &elig, &cDiag) && !elig.Eligible,
                        "M_TerrainSplat (Texture2DArray) must cleanly report ForwardOpaquePass path for VisCompute");

            if (lowerOk) {
                for (auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                    CompiledMaterialGraphProgram prog{};
                    MaterialGraphDiagnostic pDiag{};
                    const bool compOk = MaterialGraphProgram::Compile(*terrainDoc, fmt, prog, &pDiag);
                    ok &= Check(compOk && prog.Fragment.IsValid() && prog.Graph.UsesDisplacement,
                                std::string("Compile M_TerrainSplat+Displacement (") +
                                (fmt == RHIShaderFormat::DXIL ? "DXIL" : "SPIRV") + "): " + pDiag.Message);
                }
            }
        }

        // 2. TerrainVirtualSplatBlend with height output wired -> PBRMasterOutput::Displacement
        {
            const MaterialGraphDocument vDoc = BuildTerrainVirtualSplatDispDoc(0.22f);
            const auto* tvDef = MaterialNodeRegistry::Builtins().Find("TerrainVirtualSplatBlend");
            ok &= Check(tvDef != nullptr && tvDef->Signatures.size() >= 2u, "TerrainVirtualSplatBlend has Signatures[0..1]");
            if (tvDef) {
                MaterialHLSLSource vHlsl{}, vCompute{};
                MaterialGraphDiagnostic vDiag{}, vCompDiag{};
                const bool vLowerOk = MaterialGraphHLSL::Lower(vDoc, vHlsl, &vDiag);
                ok &= Check(vLowerOk &&
                            vHlsl.UsesDisplacement &&
                            std::abs(vHlsl.DisplacementMagnitudeHint - 0.22f) < 1e-4f,
                            "TerrainVirtualSplatBlend height -> Displacement must lower: " + vDiag.Message);
                const bool vCompOk = MaterialGraphHLSL::LowerBindlessCompute(vDoc, vCompute, nullptr, &vCompDiag);
                ok &= Check(vCompOk && vCompute.UsesDisplacement &&
                            vCompute.DisplacementFunction.find("SampleLevel") != std::string::npos,
                            "TerrainVirtualSplatBlend compute Displacement must lower: " + vCompDiag.Message);
                for (auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                    CompiledMaterialGraphProgram vProg{};
                    MaterialGraphDiagnostic vProgDiag{};
                    const bool vProgOk = MaterialGraphProgram::Compile(vDoc, fmt, vProg, &vProgDiag);
                    ok &= Check(vProgOk && vProg.VisMaterialEvalEligibility.Eligible &&
                                vProg.VisMaterialEvalCS.IsValid() && vProg.VisMaterialEvalLayoutHash32 != 0u,
                                std::string("TerrainVirtualSplatBlend VisMaterialEval (") +
                                (fmt == RHIShaderFormat::DXIL ? "DXIL" : "SPIRV") +
                                ") must be eligible: diag=" + vProgDiag.Message +
                                " reason=" + vProg.VisMaterialEvalEligibility.Reason);
                }
            }
        }

        // 3. VisBufferTessellateDice.hlsl DXIL + SPIR-V compute compile (Image & BufferFallback)
        {
            LoadedShaderSource tessTpl;
            std::string loadErr;
            ok &= Check(shaderLib.LoadShader("VisBufferTessellateDice.hlsl", tessTpl, &loadErr),
                        "Load VisBufferTessellateDice.hlsl: " + loadErr);
            if (ok) {
                for (bool bufFallback : { false, true }) {
                    for (auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                        RHIShaderCompileDesc cd{};
                        cd.Source = tessTpl.Source;
                        cd.SourcePath = "VisBufferTessellateDice.hlsl";
                        cd.IncludeDirs = tessTpl.IncludeDirs;
                        cd.EntryPoint = "CSVisBufferTessellateDice";
                        cd.Stage = RHIShaderStage::Compute;
                        cd.Format = fmt;
                        cd.ShaderModel = "6_6";
                        cd.HLSLVersion = "2021";
                        cd.EnableVulkanDXLayout = true;
                        cd.VulkanTargetEnv = "vulkan1.3";
                        if (bufFallback) cd.Macros.push_back({ "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" });
                        const auto res = compiler.Compile(cd);
                        ok &= Check(res.Success && res.Bytecode.IsValid(),
                                    std::string("Compile VisBufferTessellateDice (") +
                                    (bufFallback ? "Buf," : "Img,") +
                                    (fmt == RHIShaderFormat::DXIL ? "DXIL" : "SPIRV") + "): " + res.ErrorMessage);
                    }
                }
            }
        }

        compiler.Shutdown();
        return ok;
    }

    bool TestTerrainSerializationAndLiveMaterialSync() {
        bool ok = true;

        // 1. NativeTerrain text round-trip + legacy fallback + KTDC binary round-trip
        {
            KiteTerrain::NativeTerrain t{};
            t.Width = 65u;
            t.Depth = 65u;
            t.ChunkSize = 33u;
            t.Spacing = 2.0f;
            t.EnsureRuntimeStorage(true);
            t.Layers.resize(2u);
            t.Layers[0].Name = "CobbleLinked";
            t.Layers[0].MaterialPath = "materials/Cobble.kiteasset";
            t.Layers[0].SyncFromMaterialAsset = true;
            t.Layers[0].NormalStrength = 1.35f;
            t.Layers[0].HeightScale = 0.07f;
            t.Layers[0].DisplacementMagnitude = 0.16f;
            t.Layers[0].DisplacementCenter = 0.42f;
            t.Layers[0].ReliefMode = 2u;
            t.Layers[0].HeightPath = "textures/cobble_H.png";
            t.Layers[0].DetailNormalPath = "textures/cobble_DN.png";
            t.Layers[1].Name = "OverrideLocal";
            t.Layers[1].SyncFromMaterialAsset = false;

            const std::string serialized = t.Write();
            ok &= Check(serialized.find("m51layer=") != std::string::npos,
                        "NativeTerrain::Write must serialize m51layer= metadata");

            KiteTerrain::NativeTerrain parsed{};
            ok &= Check(parsed.Read(serialized) &&
                        parsed.Layers.size() == 2u &&
                        parsed.Layers[0].MaterialPath == "materials/Cobble.kiteasset" &&
                        parsed.Layers[0].SyncFromMaterialAsset &&
                        std::abs(parsed.Layers[0].DisplacementMagnitude - 0.16f) < 1e-4f &&
                        std::abs(parsed.Layers[0].HeightScale - 0.07f) < 1e-4f &&
                        parsed.Layers[0].ReliefMode == 2u &&
                        parsed.Layers[0].HeightPath == "textures/cobble_H.png" &&
                        parsed.Layers[0].DetailNormalPath == "textures/cobble_DN.png" &&
                        !parsed.Layers[1].SyncFromMaterialAsset,
                        "NativeTerrain::Read must round-trip M51 layer sync & relief metadata");

            std::vector<uint8_t> ktdcBytes;
            ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytes(t, nullptr, 0ull, ktdcBytes) && !ktdcBytes.empty(),
                        "Serialize KTDC v3 with M51L section");
            KiteTerrain::NativeTerrain ktdcParsed{};
            ok &= Check(KiteTerrain::TerrainContainer::DeserializeFromBytes(ktdcBytes.data(), ktdcBytes.size(), nullptr, 0ull, ktdcParsed) &&
                        ktdcParsed.Layers.size() == 2u &&
                        ktdcParsed.Layers[0].MaterialPath == "materials/Cobble.kiteasset" &&
                        std::abs(ktdcParsed.Layers[0].DisplacementMagnitude - 0.16f) < 1e-4f &&
                        ktdcParsed.Layers[0].HeightPath == "textures/cobble_H.png",
                        "KTDC DeserializeFromBytes must preserve M51L linked material & relief fields");
        }

        // 2. SceneExtraction M_TerrainSplat ParameterRef 0 vs ScalarOverride
        {
            Scene testScene;
            Entity e = testScene.CreateEntity("TerrainTestMat");
            e.AddComponent<TransformComponent>();
            e.AddComponent<MeshInstance3D>("builtin://plane", 0, 1.0f, glm::vec4(1.0f), glm::vec4(1.0f));
            auto& mc = e.AddComponent<MaterialComponent>();
            mc.UseMaterialGraph = true;
            mc.AssetPath = BuiltinMasterMaterials::kTerrainSplat;
            const RenderWorld rwDefault = ExtractRenderWorld(testScene);
            ok &= Check(!rwDefault.Meshes.empty() && !rwDefault.GetMaterialRecord(rwDefault.Meshes[0]).UsesDisplacement,
                        "M_TerrainSplat default DisplacementMagnitude=0 must leave UsesDisplacement=false");

            mc.GraphInstance.Overrides["DisplacementMagnitude"] = MaterialValue{ MaterialValueType::Float, { 0.18f } };
            const RenderWorld rwOver = ExtractRenderWorld(testScene);
            ok &= Check(!rwOver.Meshes.empty() &&
                        rwOver.GetMaterialRecord(rwOver.Meshes[0]).UsesDisplacement &&
                        std::abs(rwOver.GetMaterialRecord(rwOver.Meshes[0]).MaxDisplacementExtent - 0.18f) < 1e-4f,
                        "M_TerrainSplat DisplacementMagnitude override > 0 must enable UsesDisplacement");
        }

        // 3. TerrainRuntime Plugin + Live .kiteasset Hot-Reload & SeparateMaps ORM.a Packing
        {
            ScopedTempDir tmp("Sync");
            const std::filesystem::path assetsDir = tmp.Root / "assets";
            std::string imgErr;
            std::vector<uint8_t> green(16u * 16u * 4u), red(16u * 16u * 4u), ao(16u * 16u * 4u), hgt(16u * 16u * 4u);
            for (size_t p = 0u; p < 16u * 16u; ++p) {
                green[p * 4u + 0u] = 40u; green[p * 4u + 1u] = 200u; green[p * 4u + 2u] = 50u; green[p * 4u + 3u] = 255u;
                red[p * 4u + 0u] = 220u; red[p * 4u + 1u] = 75u; red[p * 4u + 2u] = 40u; red[p * 4u + 3u] = 255u;
                ao[p * 4u + 0u] = 210u; ao[p * 4u + 1u] = 210u; ao[p * 4u + 2u] = 210u; ao[p * 4u + 3u] = 255u;
                hgt[p * 4u + 0u] = 160u; hgt[p * 4u + 1u] = 160u; hgt[p * 4u + 2u] = 160u; hgt[p * 4u + 3u] = 255u;
            }
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/alb_green.png", 16u, 16u, green, imgErr) &&
                        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/alb_red.png", 16u, 16u, red, imgErr) &&
                        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/sep_ao.png", 16u, 16u, ao, imgErr) &&
                        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/sep_h.png", 16u, 16u, hgt, imgErr),
                        "Write synthetic PNG textures: " + imgErr);

            const std::string matV1 =
                "Material {\n"
                "  Name: \"M51_Moss\"\n"
                "  TextureMode: \"SeparateMaps\"\n"
                "  AlbedoMap: \"textures/alb_green.png\"\n"
                "  AOMap: \"textures/sep_ao.png\"\n"
                "  HeightMap: \"textures/sep_h.png\"\n"
                "  UseAlbedoMap: true\n"
                "  UseAOMap: true\n"
                "  UseHeightMap: true\n"
                "  Roughness: 0.72\n"
                "  UVTiling: [2.0, 2.0]\n"
                "  HeightScale: 0.06\n"
                "  DisplacementMagnitude: 0.14\n"
                "  DisplacementCenter: 0.35\n"
                "  ReliefMode: \"NaniteTessellation\"\n"
                "}\n";
            ok &= Check(WriteTextFile(assetsDir / "materials/M51_Moss.kiteasset", matV1), "Write M51_Moss.kiteasset");

            const std::filesystem::path prevAssetDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(assetsDir);

            RegisterCoreEngineSubsystems();
            std::string initErr;
            ok &= Check(EngineSubsystemRegistry::Get().InitAll(&initErr), "EngineSubsystemRegistry::InitAll: " + initErr);
            if (ok) {
                PluginRuntime::RegistrationRegistry reg;
                PluginServiceSession session(reg);
                std::string bindErr;
                ok &= Check(session.Bind(bindErr), "PluginServiceSession::Bind: " + bindErr);

                LoadedTerrainDll terrainDll;
                ok &= Check(terrainDll.Load(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, KiteRuntimeHost_SdkFingerprint(), session, reg),
                            "Load KiteTestTerrainRuntimeDll");

                auto fnSetMatAsset = terrainDll.Resolve<bool (*)(void*, uint32_t, const char*, bool) noexcept>("kite_terrain_set_layer_material_asset");
                auto fnGetMatAsset = terrainDll.Resolve<bool (*)(const void*, uint32_t, char*, uint32_t, bool*) noexcept>("kite_terrain_get_layer_material_asset");
                auto fnSyncLinked = terrainDll.Resolve<bool (*)(void*, bool) noexcept>("kite_terrain_sync_linked_materials");
                auto fnGetLayerMat = terrainDll.Resolve<bool (*)(const void*, uint32_t, char*, uint32_t, char*, uint32_t,
                                                                 char*, uint32_t, char*, uint32_t, char*, uint32_t,
                                                                 float*, float*, float*, float*) noexcept>("kite_terrain_get_layer_material");
                ok &= Check(fnSetMatAsset && fnGetMatAsset && fnSyncLinked && fnGetLayerMat,
                            "Resolve M51 TerrainRuntime CAPI material asset sync symbols");

                const auto* hostApi = terrainDll.Plugin.GetHostApi();
                const auto* assetIO = (hostApi && hostApi->get_service)
                    ? static_cast<const SDK::AssetIOService*>(
                          hostApi->get_service(hostApi->user_data, SDK::AssetIOServiceId, sizeof(SDK::AssetIOService)))
                    : nullptr;
                ok &= Check(assetIO != nullptr, "Resolve AssetIOService from PluginServiceSession");
                if (assetIO) {
                    KiteTerrain::ResolvedTerrainMaterialAsset packedRes{};
                    std::string rErr;
                    ok &= Check(KiteTerrain::ResolveMaterialAssetForTerrainLayer(
                                    assetIO, terrainDll.Owner, "materials/M51_Moss.kiteasset", true, packedRes, rErr),
                                "ResolveMaterialAssetForTerrainLayer(writePackedOrmPng=true) failed: " + rErr);
                    ok &= Check(packedRes.PackedGeneratedOrm && !packedRes.OrmPath.empty() &&
                                std::filesystem::exists(assetsDir / packedRes.OrmPath) &&
                                packedRes.PackOrmHeightInAlpha &&
                                std::abs(packedRes.TilingScale - 0.5f) < 1e-4f &&
                                std::abs(packedRes.DisplacementMagnitude - 0.14f) < 1e-4f,
                                "SeparateMaps material must pack ORM+Height into PNG and populate relief scalars");
                }

                {
                    PhysicsScene phys{};
                    Scene scene;
                    Entity terrEnt = scene.CreateEntity("SyncedTerrain");
                    terrEnt.AddComponent<TransformComponent>();
                    KiteTerrain::NativeTerrain init{};
                    init.Width = 33u; init.Depth = 33u; init.ChunkSize = 33u; init.Spacing = 2.0f;
                    init.EnsureRuntimeStorage(true);
                    ok &= Check(scene.DeserializeExtension(terrEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                                           MakePluginSectionLines(2u, true, false, init.Write())),
                                "Attach terrain entity for hot-reload check");
                    scene.OnRuntimeStart(&phys);
                    void* tComp = KiteRuntimeHost_GetV1()->GetComponent(
                        KiteRuntimeHost_GetV1()->User, terrainDll.Owner,
                        { scene.GetInstanceId(), static_cast<uint64_t>(terrEnt.GetUUID()) }, "kite.terrain/Terrain");
                    ok &= Check(tComp != nullptr, "Resolve terrain component pointer");
                    if (tComp && fnSetMatAsset && fnGetLayerMat && fnGetMatAsset && fnSyncLinked) {
                        ok &= Check(fnSetMatAsset(tComp, 0u, "materials/M51_Moss.kiteasset", true),
                                    "Link Layer 0 -> materials/M51_Moss.kiteasset");
                        char alb[256]{}, matPath[256]{};
                        float tile = 0.0f, rgh = 0.0f;
                        bool syncFlag = false;
                        ok &= Check(fnGetLayerMat(tComp, 0u, nullptr, 0u, nullptr, 0u, alb, sizeof(alb), nullptr, 0u, nullptr, 0u, nullptr, &tile, &rgh, nullptr) &&
                                    fnGetMatAsset(tComp, 0u, matPath, sizeof(matPath), &syncFlag),
                                    "Read back synced layer material");
                        ok &= Check(std::string(alb) == "textures/alb_green.png" &&
                                    std::string(matPath) == "materials/M51_Moss.kiteasset" &&
                                    syncFlag && std::abs(tile - 0.5f) < 1e-4f && std::abs(rgh - 0.72f) < 1e-4f,
                                    "Layer 0 initial sync values match M51_Moss.kiteasset");

                        // Mutate .kiteasset and verify hot-reload sync detects & updates immediately
                        const std::string matV2 =
                            "Material {\n"
                            "  Name: \"M51_Moss\"\n"
                            "  TextureMode: \"SeparateMaps\"\n"
                            "  AlbedoMap: \"textures/alb_red.png\"\n"
                            "  AOMap: \"textures/sep_ao.png\"\n"
                            "  HeightMap: \"textures/sep_h.png\"\n"
                            "  UseAlbedoMap: true\n"
                            "  UseAOMap: true\n"
                            "  UseHeightMap: true\n"
                            "  Roughness: 0.35\n"
                            "  UVTiling: [4.0, 4.0]\n"
                            "}\n";
                        ok &= Check(WriteTextFile(assetsDir / "materials/M51_Moss.kiteasset", matV2), "Hot-reload overwrite M51_Moss.kiteasset");
                        ok &= Check(fnSyncLinked(tComp, false), "kite_terrain_sync_linked_materials must detect .kiteasset hash change");
                        ok &= Check(fnGetLayerMat(tComp, 0u, nullptr, 0u, nullptr, 0u, alb, sizeof(alb), nullptr, 0u, nullptr, 0u, nullptr, &tile, &rgh, nullptr) &&
                                    std::string(alb) == "textures/alb_red.png" &&
                                    std::abs(tile - 1.0f) < 1e-4f && std::abs(rgh - 0.35f) < 1e-4f,
                                    "Layer 0 updated automatically to alb_red.png, tiling=1.0, roughness=0.35 after hot-reload");
                    }
                    scene.OnRuntimeStop();
                }

                terrainDll.Unload();
                session.Stop();
            }
            EngineSubsystemRegistry::Get().ShutdownAll();
            FileSystem::SetAssetDirectory(prevAssetDir);
        }

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: M51 Tessellation Graph Lowering & Terrain Material Hot-Reload Sync\n";
        return ok;
    }

    // -------------------------------------------------------------------------
    // GPU Checks (D3D12 + Vulkan)
    // -------------------------------------------------------------------------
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
                // Keep plane border at exact h=0.0 so ORM.a [0..250]/255 and Height [0..255]/255 agree identically on silhouette edges.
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

            // Smooth distance fade check (> 24m -> converges to identical un-tessellated surface shading)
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

        // Part C (runs while RHIDevice is live before Part B subsystem teardown):
        // TerrainVirtualSplatBlend (2D Atlas MaterialGraph) + TerrainTessHeightAtlas GPU Nanite Tessellation
        {
            RHISceneRenderer renderer;
            if (Check(renderer.Init(device, false), std::string(tag) + ": PartC RHISceneRenderer::Init failed")) {
                struct RenGuard {
                    RHIDevice* Dev;
                    RHISceneRenderer* Ren;
                    ~RenGuard() { Dev->WaitIdle(); Ren->Shutdown(); }
                } renGuard{ &device, &renderer };

                static constexpr const char* kTerrTessGraphUri = "materials/m51_terrain_virtual_splat_tess.kiteasset";
                const MaterialGraphDocument vDoc = BuildTerrainVirtualSplatDispDoc(0.42f, 1.0f, 32.0f);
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
        {
            ScopedTempDir tmp("GpuTerrainSync");
            const std::filesystem::path assetsDir = tmp.Root / "assets";
            std::string imgErr;
            std::vector<uint8_t> green(16u * 16u * 4u), orange(16u * 16u * 4u), flatN(16u * 16u * 4u), domeH(16u * 16u * 4u), ormA(16u * 16u * 4u);
            for (uint32_t y = 0u; y < 16u; ++y) {
                for (uint32_t x = 0u; x < 16u; ++x) {
                    const size_t i = (static_cast<size_t>(y) * 16u + x) * 4u;
                    const float sx = std::sin(3.14159265f * static_cast<float>(x) / 15.0f);
                    const float sy = std::sin(3.14159265f * static_cast<float>(y) / 15.0f);
                    const uint8_t hb = static_cast<uint8_t>(std::clamp(std::lround(sx * sy * 220.0f), 10l, 240l));
                    green[i + 0u] = 45u;  green[i + 1u] = 210u; green[i + 2u] = 60u;  green[i + 3u] = 255u;
                    orange[i + 0u] = 235u; orange[i + 1u] = 90u;  orange[i + 2u] = 35u;  orange[i + 3u] = 255u;
                    flatN[i + 0u] = 128u; flatN[i + 1u] = 128u; flatN[i + 2u] = 255u; flatN[i + 3u] = 255u;
                    domeH[i + 0u] = hb;   domeH[i + 1u] = hb;   domeH[i + 2u] = hb;   domeH[i + 3u] = 255u;
                    ormA[i + 0u] = 230u;  ormA[i + 1u] = 190u;  ormA[i + 2u] = 0u;   ormA[i + 3u] = hb;
                }
            }
            cap.Passed &= Check(
                AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/live_green.png", 16u, 16u, green, imgErr) &&
                AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/live_orange.png", 16u, 16u, orange, imgErr) &&
                AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/live_nrm.png", 16u, 16u, flatN, imgErr) &&
                AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/live_h.png", 16u, 16u, domeH, imgErr) &&
                AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/live_orm.png", 16u, 16u, ormA, imgErr),
                std::string(tag) + ": write terrain sync textures: " + imgErr);

            const std::filesystem::path matAssetPath = assetsDir / "materials/M51_LiveTerrain.kiteasset";
            const std::string liveMatV1 =
                "Material {\n"
                "  Name: \"M51_LiveTerrain\"\n"
                "  TextureMode: \"PackedORM\"\n"
                "  AlbedoMap: \"textures/live_green.png\"\n"
                "  NormalMap: \"textures/live_nrm.png\"\n"
                "  ORMMap: \"textures/live_orm.png\"\n"
                "  HeightMap: \"textures/live_h.png\"\n"
                "  UseAlbedoMap: true\n"
                "  UseNormalMap: true\n"
                "  UseORMMap: true\n"
                "  UseHeightMap: true\n"
                "  HeightScale: 0.06\n"
                "  DisplacementMagnitude: 0.25\n"
                "  DisplacementCenter: 0.0\n"
                "  ReliefMode: \"NaniteTessellation\"\n"
                "}\n";
            cap.Passed &= Check(WriteTextFile(matAssetPath, liveMatV1), std::string(tag) + ": write M51_LiveTerrain v1");

            const std::filesystem::path prevAssetDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(assetsDir);

            RegisterCoreEngineSubsystems();
            std::string initErr;
            const bool initOk = EngineSubsystemRegistry::Get().InitAll(&initErr);
            cap.Passed &= Check(initOk, std::string(tag) + ": InitAll: " + initErr);

            if (initOk) {
                PluginRuntime::RegistrationRegistry reg;
                PluginServiceSession session(reg);
                std::string bindErr;
                cap.Passed &= Check(session.Bind(bindErr), std::string(tag) + ": session.Bind: " + bindErr);

                LoadedTerrainDll terrainDll;
                cap.Passed &= Check(terrainDll.Load(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, KiteRuntimeHost_SdkFingerprint(), session, reg),
                                    std::string(tag) + ": load TerrainRuntime");
                auto fnSetMatAsset = terrainDll.Resolve<bool (*)(void*, uint32_t, const char*, bool) noexcept>("kite_terrain_set_layer_material_asset");
                cap.Passed &= Check(fnSetMatAsset != nullptr, std::string(tag) + ": resolve kite_terrain_set_layer_material_asset");

                {
                    RHISceneRenderer renderer;
                    cap.Passed &= Check(renderer.Init(device, false), std::string(tag) + ": terrain RHISceneRenderer::Init failed");
                    struct RenGuard {
                        RHIDevice* Dev;
                        RHISceneRenderer* Ren;
                        ~RenGuard() { Dev->WaitIdle(); Ren->Shutdown(); }
                    } renGuard{ &device, &renderer };

                    PhysicsScene phys{};
                    Scene scene;
                    RHIShaderLibrary::Get().SetShaderRootDirectory(std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
                    Entity sunEnt = scene.CreateEntity("Sun");
                    auto& sc = sunEnt.AddComponent<DirectionalLightComponent>();
                    sc.DirectionMode = SunDirectionMode::AzimuthElevation;
                    sc.Azimuth = 45.0f;
                    sc.Elevation = 60.0f;
                    sc.Intensity = 3.2f;
                    sc.AmbientIntensity = 0.28f;
                    sc.CastShadows = false;

                    Entity terrEnt = scene.CreateEntity("M51SyncTerrain");
                    terrEnt.AddComponent<TransformComponent>();
                    KiteTerrain::NativeTerrain init{};
                    init.Width = 33u; init.Depth = 33u; init.ChunkSize = 33u; init.Spacing = 1.0f;
                    init.MaterialPath = BuiltinMasterMaterials::kTerrainSplat;
                    init.RenderMode = KiteTerrain::TerrainRenderMode::MeshLODOrNanite;
                    init.EnsureRuntimeStorage(true);
                    cap.Passed &= Check(scene.DeserializeExtension(terrEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                                                   MakePluginSectionLines(2u, true, false, init.Write())),
                                        std::string(tag) + ": attach M51 terrain");

                    scene.OnRuntimeStart(&phys);
                    void* tComp = KiteRuntimeHost_GetV1()->GetComponent(
                        KiteRuntimeHost_GetV1()->User, terrainDll.Owner,
                        { scene.GetInstanceId(), static_cast<uint64_t>(terrEnt.GetUUID()) }, "kite.terrain/Terrain");
                    cap.Passed &= Check(tComp != nullptr, std::string(tag) + ": resolve Terrain component");
                    if (tComp && fnSetMatAsset) {
                        cap.Passed &= Check(fnSetMatAsset(tComp, 0u, "materials/M51_LiveTerrain.kiteasset", true),
                                            std::string(tag) + ": link Layer 0 MaterialPath");
                    }

                    PerspectiveCamera cam(52.0f, 1.0f, 0.1f, 200.0f);
                    cam.SetViewMatrix(glm::lookAt(glm::vec3(16.0f, 6.0f, 24.0f), glm::vec3(16.0f, 0.0f, 14.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                      glm::vec3(16.0f, 6.0f, 24.0f));
                    SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
                    settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                    settings.EnableBindlessMaterials = true;
                    settings.EnableNaniteTessellation = true;
                    settings.NaniteTessellationTargetEdgePx = 4.0f;
                    settings.NaniteTessellationMaxSubdiv = 4u;

                    auto stepAndRender = [&](std::vector<uint32_t>& outPx, const char* stepLabel) {
                        session.Drain();
                        scene.OnUpdateRuntime(0.016f, &phys);
                        session.Drain();
                        const RenderWorld rw = ExtractRenderWorld(scene);
                        RenderWorld rwMut = rw;
                        const bool resOk = ResolveRenderWorldResources(rwMut);
                        cap.Passed &= Check(resOk && rwMut.Meshes.size() >= 1u,
                                            std::string(tag) + ": Terrain RenderWorld resolve failed (" + stepLabel + ")");
                        if (!rwMut.Meshes.empty()) {
                            const auto& mr = rwMut.GetMaterialRecord(rwMut.Meshes[0]);
                            cap.Passed &= Check(mr.MaterialPath == BuiltinMasterMaterials::kTerrainSplat &&
                                                mr.UseMaterialGraph && mr.UsesDisplacement &&
                                                std::abs(mr.MaxDisplacementExtent - 0.25f) < 1e-4f,
                                                std::string(tag) + ": M_TerrainSplat displacement binding missing");
                        }
                        for (int f = 0; f < 2; ++f) {
                            renderer.RenderWorldView(rwMut, cam, &col, &dep, settings, nullptr, {}, f == 0);
                        }
                        if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
                        return ReadbackRGBA8Texture(device, col, outPx);
                    };

                    cap.Passed &= Check(stepAndRender(cap.TerrainBeforePx, "V1"), std::string(tag) + ": Terrain live Frame A failed");

                    const RGBStats stA = InspectRegionRGB(cap.TerrainBeforePx, kW, 48u, 110u, 208u, 232u);
                    cap.Passed &= Check(stA.MeanG > stA.MeanR + 15.0,
                                        std::string(tag) + ": Terrain before hot-reload must appear vividly green");

                    // Hot-reload overwrite .kiteasset -> orange albedo
                    const std::string liveMatV2 =
                        "Material {\n"
                        "  Name: \"M51_LiveTerrain\"\n"
                        "  TextureMode: \"PackedORM\"\n"
                        "  AlbedoMap: \"textures/live_orange.png\"\n"
                        "  NormalMap: \"textures/live_nrm.png\"\n"
                        "  ORMMap: \"textures/live_orm.png\"\n"
                        "  HeightMap: \"textures/live_h.png\"\n"
                        "  UseAlbedoMap: true\n"
                        "  UseNormalMap: true\n"
                        "  UseORMMap: true\n"
                        "  UseHeightMap: true\n"
                        "  HeightScale: 0.06\n"
                        "  DisplacementMagnitude: 0.25\n"
                        "  DisplacementCenter: 0.0\n"
                        "  ReliefMode: \"NaniteTessellation\"\n"
                        "}\n";
                    cap.Passed &= Check(WriteTextFile(matAssetPath, liveMatV2), std::string(tag) + ": hot-reload overwrite M51_LiveTerrain v2");
                    cap.Passed &= Check(stepAndRender(cap.TerrainAfterPx, "V2"), std::string(tag) + ": Terrain live Frame B failed");

                    const RGBStats stB = InspectRegionRGB(cap.TerrainAfterPx, kW, 48u, 110u, 208u, 232u);
                    const double reloadPsnr = ComputePSNRRGBA8(cap.TerrainBeforePx, cap.TerrainAfterPx);
                    std::cout << "[INFO] " << tag << " Terrain Live Hot-Reload: before(R=" << stA.MeanR << ",G=" << stA.MeanG
                              << ") after(R=" << stB.MeanR << ",G=" << stB.MeanG << ") diffPSNR=" << reloadPsnr << " dB\n";
                    cap.Passed &= Check(stB.MeanR > stB.MeanG + 15.0 && reloadPsnr < 35.0,
                                        std::string(tag) + ": Terrain must hot-reload orange albedo immediately");

                    scene.OnRuntimeStop();
                }

                terrainDll.Unload();
                session.Stop();
            }
            EngineSubsystemRegistry::Get().ShutdownAll();
            FileSystem::SetAssetDirectory(prevAssetDir);
        }

        const uint64_t valEnd = GetRHIValidationErrorCount();
        cap.Passed &= Check(valEnd == valStart,
                            std::string(tag) + ": Expected 0 RHI/NRI validation errors (got " +
                                std::to_string(valEnd - valStart) + ")");
        return cap;
    }

    bool RunGPUChecks() {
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

} // namespace

int main(int argc, char** argv) {
    bool runCpu = true;
    bool runGpu = true;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--cpu-only") runGpu = false;
        else if (std::string_view(argv[i]) == "--gpu") runCpu = false;
    }

    bool ok = true;
    if (runCpu) {
        ok &= TestTerrainSplatDisplacementGraphLowering();
        ok &= TestTerrainSerializationAndLiveMaterialSync();
    }
    if (runGpu) {
        ok &= RunGPUChecks();
    }
    std::cout << (ok ? "[PASS]" : "[FAIL]") << " KiteM51TessellationAndTerrainSyncTests\n";
    return ok ? 0 : 1;
}
