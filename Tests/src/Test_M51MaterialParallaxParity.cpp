#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/SceneRenderSettings.hpp>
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
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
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

    MaterialValue MakeVal(MaterialValueType t, std::initializer_list<float> vals) {
        MaterialValue v{};
        v.Type = t;
        v.Components.assign(vals.begin(), vals.end());
        return v;
    }

    MaterialGraphPin MakePin(const std::string& name,
                             MaterialValueType type,
                             std::initializer_list<float> defVals = {}) {
        MaterialGraphPin p{};
        p.Name = name;
        p.Type = type;
        if (defVals.size() > 0u) {
            p.Default = MakeVal(type, defVals);
        }
        return p;
    }

    uint32_t ComputeRootSigDwords(const RHIShaderReflection& merged,
                                  uint32_t rootConstantCount32Bit = 0u,
                                  uint32_t rootCBVsCount = 1u) {
        const auto layout = merged.BuildPipelineLayoutDesc(0u);
        uint32_t dwords = 0u;
        dwords += rootCBVsCount * 2u;
        dwords += rootConstantCount32Bit;
        for (const auto& set : layout.DescriptorSets) {
            if (set.RegisterSpace == 0u) continue;
            bool hasRes = false;
            bool hasSmp = false;
            for (const auto& r : set.Ranges) {
                if (r.descriptorType == nri::DescriptorType::SAMPLER) hasSmp = true;
                else hasRes = true;
            }
            if (hasRes) ++dwords;
            if (hasSmp) ++dwords;
        }
        return dwords;
    }

    bool CompileLoadedDualAndReflect(const char* virtualPath,
                                     const char* entryPoint,
                                     RHIShaderStage stage,
                                     const char* shaderModel,
                                     const std::vector<RHIShaderMacro>& macros,
                                     RHIShaderReflection& outDxilRefl) {
        LoadedShaderSource loaded{};
        std::string loadErr;
        if (!Check(RHIShaderLibrary::Get().LoadShader(virtualPath, loaded, &loadErr),
                   std::string("LoadShader failed for ") + virtualPath + ": " + loadErr)) {
            return false;
        }
        auto& compiler = RHIShaderCompiler::Get();
        bool ok = true;
        for (const auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
            RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entryPoint;
            cd.Stage = stage;
            cd.HLSLVersion = "2021";
            cd.ShaderModel = shaderModel;
            cd.Format = fmt;
            cd.EnableVulkanDXLayout = true;
            cd.VulkanTargetEnv = "vulkan1.3";
            cd.Optimization = true;
            cd.Macros = macros;
            const auto res = compiler.Compile(cd);
            ok &= Check(res.Success && res.Bytecode.IsValid(),
                        std::string(virtualPath) + ":" + entryPoint + " (" +
                            (fmt == RHIShaderFormat::DXIL ? "DXIL" : "SPIRV") + "): " + res.ErrorMessage);
            if (fmt == RHIShaderFormat::DXIL && res.Success) {
                outDxilRefl = res.Reflection;
            }
        }
        return ok;
    }

    MaterialGraphDocument BuildPOMGraph(bool connectShadowPin) {
        MaterialGraphDocument doc = MaterialGraph::Create("M51POMParityGraph");
        doc.Identity = connectShadowPin ? 510101ull : 510102ull;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;

        MaterialGraphNode uv{};
        uv.ID = 2u;
        uv.Type = "InputUV";
        uv.Outputs = { MakePin("uv", MaterialValueType::Float2) };

        MaterialGraphNode pom{};
        pom.ID = 3u;
        pom.Type = "ParallaxOcclusionMapping";
        pom.Properties = {
            { "parameterName", std::string("HeightMap") },
            { "texturePath", std::string("Samples/VFXDemo/assets/textures/vfx_flare_core.png") },
            { "colorSpace", std::string("Linear") },
            { "sampler", std::string("LinearRepeat") },
            { "fallback", std::string("White") }
        };
        pom.Inputs = {
            MakePin("uv", MaterialValueType::Float2),
            MakePin("heightScale", MaterialValueType::Float, { 0.06f }),
            MakePin("minSteps", MaterialValueType::Float, { 4.0f }),
            MakePin("maxSteps", MaterialValueType::Float, { 16.0f }),
            MakePin("referencePlane", MaterialValueType::Float, { 0.5f }),
            MakePin("selfShadowStrength", MaterialValueType::Float, { 0.85f })
        };
        pom.Outputs = {
            MakePin("uv", MaterialValueType::Float2),
            MakePin("parallaxDepth", MaterialValueType::Float),
            MakePin("shadowFactor", MaterialValueType::Float)
        };

        MaterialGraphNode albedoTex{};
        albedoTex.ID = 4u;
        albedoTex.Type = "SampleTexture2D";
        albedoTex.Properties = {
            { "texturePath", std::string("Samples/VFXDemo/assets/textures/vfx_flare_core.png") },
            { "colorSpace", std::string("sRGB") },
            { "sampler", std::string("LinearRepeat") },
            { "fallback", std::string("White") }
        };
        albedoTex.Inputs = { MakePin("uv", MaterialValueType::Float2) };
        albedoTex.Outputs = {
            MakePin("rgba", MaterialValueType::Float4),
            MakePin("rgb", MaterialValueType::Float3),
            MakePin("a", MaterialValueType::Float)
        };

        MaterialGraphNode baseTint{};
        baseTint.ID = 5u;
        baseTint.Type = "Constant";
        baseTint.Properties = { { "value", MakeVal(MaterialValueType::Float3, { 0.85f, 0.72f, 0.58f }) } };
        baseTint.Outputs = { MakePin("value", MaterialValueType::Float3) };

        MaterialGraphNode mulColor{};
        mulColor.ID = 6u;
        mulColor.Type = "Multiply";
        mulColor.Inputs = { MakePin("a", MaterialValueType::Float3), MakePin("b", MaterialValueType::Float3) };
        mulColor.Outputs = { MakePin("result", MaterialValueType::Float3) };

        doc.Nodes.push_back(uv);
        doc.Nodes.push_back(pom);
        doc.Nodes.push_back(albedoTex);
        doc.Nodes.push_back(baseTint);
        doc.Nodes.push_back(mulColor);

        doc.Connections = {
            { { 2u, "uv" }, { 3u, "uv" } },
            { { 3u, "uv" }, { 4u, "uv" } },
            { { 4u, "rgb" }, { 6u, "a" } },
            { { 5u, "value" }, { 6u, "b" } },
            { { 6u, "result" }, { 1u, "BaseColor" } }
        };
        if (connectShadowPin) {
            doc.Connections.push_back({ { 3u, "shadowFactor" }, { 1u, "AO" } });
        }
        return doc;
    }

    bool TestCPUShaderParityAndMasterGraphs() {
        bool ok = true;
        RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
        const bool compilerInitHere = !RHIShaderCompiler::Get().IsInitialized();
        if (compilerInitHere) {
            ok &= Check(RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed");
        }

        // 1. Unified POM & grazing shaders compile cleanly to DXIL + SPIR-V and stay <= 64 DWORDs.
        {
            RHIShaderReflection fwdVs{}, fwdPs{}, visCs{}, terrainVs{}, terrainPs{}, terrainCs{};
            const std::vector<RHIShaderMacro> space9Macros = { { "KITE_BINDLESS_CUBE_CAPACITY", "32" } };
            ok &= CompileLoadedDualAndReflect("ForwardPBR.hlsl", "VSMain", RHIShaderStage::Vertex, "6_0", {}, fwdVs);
            ok &= CompileLoadedDualAndReflect("ForwardPBR.hlsl", "PSMain", RHIShaderStage::Fragment, "6_0", space9Macros, fwdPs);
            ok &= CompileLoadedDualAndReflect("VisMaterialEvaluate.hlsl", "CSMain", RHIShaderStage::Compute, "6_0", space9Macros, visCs);
            ok &= CompileLoadedDualAndReflect("TerrainHeightfieldVis.hlsl", "VSMain", RHIShaderStage::Vertex, "6_0", {}, terrainVs);
            ok &= CompileLoadedDualAndReflect("TerrainHeightfieldVis.hlsl", "PSMainForward", RHIShaderStage::Fragment, "6_0", {}, terrainPs);
            ok &= CompileLoadedDualAndReflect("TerrainHeightfieldVis.hlsl", "CSTerrainMaterialEval", RHIShaderStage::Compute, "6_0", {}, terrainCs);

            const uint32_t fwdDwords = ComputeRootSigDwords(RHIShaderReflection::Merge({ fwdVs, fwdPs }), 32u, 1u);
            const uint32_t visDwords = ComputeRootSigDwords(visCs, 4u, 2u);
            const uint32_t terFwdDwords = ComputeRootSigDwords(RHIShaderReflection::Merge({ terrainVs, terrainPs }), 8u, 1u);
            const uint32_t terCsDwords = ComputeRootSigDwords(terrainCs, 0u, 1u);
            ok &= Check(fwdDwords <= 64u && visDwords <= 64u && terFwdDwords <= 64u && terCsDwords <= 64u,
                        "M51 unified POM shaders must stay <= 64 RootSignature DWORDs");

            bool hasReliefSRV = false;
            for (const auto& r : visCs.Resources) {
                if (r.Space == 9u && r.BindPoint == 2u && r.Name == "g_MaterialReliefRecords") {
                    hasReliefSRV = true;
                }
            }
            ok &= Check(hasReliefSRV, "VisMaterialEvaluate.hlsl reflection must bind g_MaterialReliefRecords at t2 space9");
            std::cout << "[INFO] M51 RootSig DWORDs: Forward=" << fwdDwords << " VisMat=" << visDwords
                      << " TerrainFwd=" << terFwdDwords << " TerrainCS=" << terCsDwords << "\n";
        }

        // 2. ParallaxOcclusionMapping shadowFactor pin + Forward/Compute MaterialGraph dual compilation
        {
            const auto* pomDef = MaterialNodeRegistry::Builtins().Find("ParallaxOcclusionMapping");
            ok &= Check(pomDef != nullptr && pomDef->Signatures.size() >= 3u,
                        "ParallaxOcclusionMapping must expose shadowFactor signature + backward-compatible fallback");
            bool hasShadowOut = false;
            for (const auto& outPin : pomDef->Signatures.front().Outputs) {
                if (outPin.Name == "shadowFactor" && outPin.Type == MaterialValueType::Float) {
                    hasShadowOut = true;
                }
            }
            ok &= Check(hasShadowOut, "ParallaxOcclusionMapping front signature must expose shadowFactor Float output");

            const MaterialGraphDocument docShadow = BuildPOMGraph(true);
            for (const auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                CompiledMaterialGraphProgram prog{};
                MaterialGraphDiagnostic diag{};
                ok &= Check(MaterialGraphProgram::Compile(docShadow, fmt, prog, &diag),
                            "Compile POM graph Forward+VisCompute failed: " + diag.Message);
                ok &= Check(prog.Fragment.IsValid() && prog.VisMaterialEvalCS.IsValid(),
                            "Compiled POM graph must produce valid Fragment and VisMaterialEvalCS bytecodes");
                ok &= Check(prog.Graph.SurfaceFunction.find("KiteEvaluateParallaxOcclusionTex2D") != std::string::npos ||
                            prog.Graph.SurfaceFunction.find("KiteSetupParallaxRay") != std::string::npos,
                            "Forward POM graph lowering must route through SurfaceParallaxCommon helpers");
                ok &= Check(prog.VisMaterialEvalGraph.SurfaceFunction.find("KiteEvaluateParallaxOcclusionBindless") != std::string::npos,
                            "VisBuffer compute POM graph lowering must call KiteEvaluateParallaxOcclusionBindless");
            }
        }

        // 3. Builtin Master Materials: StaticSwitch("EnableParallaxOcclusion") & POM parameters
        {
            for (const std::string_view path : {
                     BuiltinMasterMaterials::kStandardPBR,
                     BuiltinMasterMaterials::kClearcoat,
                     BuiltinMasterMaterials::kSubsurface }) {
                const auto* master = BuiltinMasterMaterials::FindBuiltin(path);
                ok &= Check(master != nullptr, std::string("Missing builtin master ") + std::string(path));
                if (!master) continue;

                auto hasParam = [&](std::string_view name) {
                    return std::any_of(master->Parameters.begin(), master->Parameters.end(),
                                       [&](const auto& p) { return p.Name == name; });
                };
                ok &= Check(hasParam("HeightScale") && hasParam("ParallaxMinSteps") &&
                            hasParam("ParallaxMaxSteps") && hasParam("ParallaxReferencePlane"),
                            std::string(path) + " must expose HeightScale/Parallax* scalar parameters");

                MaterialHLSLSource defSrc{}, pomSrc{};
                MaterialGraphDiagnostic diag{};
                ok &= Check(MaterialGraphHLSL::Lower(*master, defSrc, &diag),
                            std::string(path) + " default lower failed: " + diag.Message);
                ok &= Check(defSrc.Textures.empty(),
                            std::string(path) + " default (EnableParallaxOcclusion=false) must prune HeightMap texture");

                auto pomEnabled = MaterialGraph::ApplyStaticSwitchOverrides(*master, { { "EnableParallaxOcclusion", true } });
                ok &= Check(MaterialGraphHLSL::Lower(pomEnabled, pomSrc, &diag),
                            std::string(path) + " POM enabled lower failed: " + diag.Message);
                ok &= Check(pomSrc.SemanticKey != defSrc.SemanticKey && pomSrc.Textures.size() == 1u &&
                            pomSrc.Textures.front().ParameterName == "HeightMap",
                            std::string(path) + " EnableParallaxOcclusion=true must introduce HeightMap texture permutation");
            }
        }

        if (compilerInitHere && RHIShaderCompiler::Get().IsInitialized()) {
            RHIShaderCompiler::Get().Shutdown();
        }
        return ok;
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

    std::shared_ptr<RHITexture> UploadRGBA8Tex(RHIDevice& device,
                                               uint32_t w,
                                               uint32_t h,
                                               const std::vector<uint8_t>& rgba,
                                               const char* name) {
        std::vector<std::vector<uint8_t>> mips;
        std::vector<uint32_t> mipW, mipH;
        mips.push_back(rgba);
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
        rbDesc.DebugName = "M51ParityReadback";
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
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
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
        const double mse = mseSum / (static_cast<double>(count) * 3.0);
        if (mse <= 1e-12) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    void LogMaxDiffPixel(const char* label, const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, uint32_t w) {
        if (a.size() != b.size() || a.empty()) return;
        int maxD = -1;
        size_t maxIdx = 0u;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int ch = 0; ch < 3; ++ch) {
                const int va = static_cast<int>((a[i] >> (ch * 8)) & 0xFFu);
                const int vb = static_cast<int>((b[i] >> (ch * 8)) & 0xFFu);
                const int d = std::abs(va - vb);
                if (d > maxD) {
                    maxD = d;
                    maxIdx = i;
                }
            }
        }
        const uint32_t px = static_cast<uint32_t>(maxIdx % w);
        const uint32_t py = static_cast<uint32_t>(maxIdx / w);
        auto unpack = [](uint32_t c) {
            return std::to_string((c >> 0u) & 0xFFu) + "," +
                   std::to_string((c >> 8u) & 0xFFu) + "," +
                   std::to_string((c >> 16u) & 0xFFu);
        };
        std::cout << "  [DIAG " << label << "] maxDiff=" << maxD << " at (" << px << "," << py << ") A=("
                  << unpack(a[maxIdx]) << ") B=(" << unpack(b[maxIdx]) << ")\n";
    }

    struct RegionStats {
        double MeanLuma = 0.0;
        uint32_t PitchBlackCount = 0u;
        uint32_t TotalCount = 0u;
    };

    RegionStats InspectLitRegion(const std::vector<uint32_t>& pixels,
                                 uint32_t w,
                                 uint32_t x0,
                                 uint32_t y0,
                                 uint32_t x1,
                                 uint32_t y1) {
        RegionStats st{};
        double sum = 0.0;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const uint32_t c = pixels[static_cast<size_t>(y) * w + x];
                const uint32_t r = (c >> 0u) & 0xFFu;
                const uint32_t g = (c >> 8u) & 0xFFu;
                const uint32_t b = (c >> 16u) & 0xFFu;
                const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                sum += luma;
                if ((std::max)({ r, g, b }) <= 3u) {
                    ++st.PitchBlackCount;
                }
                ++st.TotalCount;
            }
        }
        if (st.TotalCount > 0u) {
            st.MeanLuma = sum / static_cast<double>(st.TotalCount);
        }
        return st;
    }

    struct SyntheticReliefMaps {
        std::shared_ptr<RHITexture> Albedo;
        std::shared_ptr<RHITexture> Normal;
        std::shared_ptr<RHITexture> PackedORM;
        std::shared_ptr<RHITexture> ExplicitHeight;
        std::shared_ptr<RHITexture> OpaqueLegacyORM;
    };

    SyntheticReliefMaps BuildSyntheticReliefMaps(RHIDevice& device) {
        constexpr uint32_t kSize = 128u;
        std::vector<uint8_t> hField(kSize * kSize, 0u);
        std::vector<uint8_t> albedo(kSize * kSize * 4u, 255u);
        std::vector<uint8_t> normal(kSize * kSize * 4u, 255u);
        std::vector<uint8_t> orm(kSize * kSize * 4u, 255u);
        std::vector<uint8_t> legacyOrm(kSize * kSize * 4u, 255u);
        std::vector<uint8_t> explicitH(kSize * kSize * 4u, 255u);

        auto evalHeight = [](float u, float v) -> float {
            // Realistic C1-continuous beveled cobblestone domes (height ~0.12..0.90)
            constexpr float kTwoPi = 6.28318530718f;
            const float cx = 0.5f - 0.5f * std::cos(kTwoPi * u * 4.0f);
            const float cy = 0.5f - 0.5f * std::cos(kTwoPi * v * 4.0f);
            const float dome = cx * cy;
            return 0.12f + 0.78f * (dome * dome * (3.0f - 2.0f * dome));
        };

        auto toByte = [](float x) -> uint8_t {
            return static_cast<uint8_t>(std::clamp(std::lround(x * 255.0f), 0l, 255l));
        };

        for (uint32_t y = 0u; y < kSize; ++y) {
            for (uint32_t x = 0u; x < kSize; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kSize);
                const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kSize);
                const float hC = evalHeight(u, v);
                const float hR = evalHeight(std::fmod(u + 1.0f / kSize, 1.0f), v);
                const float hL = evalHeight(std::fmod(u + 1.0f - 1.0f / kSize, 1.0f), v);
                const float hU = evalHeight(u, std::fmod(v + 1.0f / kSize, 1.0f));
                const float hD = evalHeight(u, std::fmod(v + 1.0f - 1.0f / kSize, 1.0f));

                // Strong physical slopes to exercise POM self-shadow and grazing normal softening
                const float dx = (hR - hL) * 2.5f;
                const float dy = (hU - hD) * 2.5f;
                const glm::vec3 nTS = glm::normalize(glm::vec3(-dx, -dy, 1.0f));

                const size_t idx = (static_cast<size_t>(y) * kSize + x) * 4u;
                albedo[idx + 0u] = toByte(0.32f + 0.52f * hC);
                albedo[idx + 1u] = toByte(0.28f + 0.48f * hC);
                albedo[idx + 2u] = toByte(0.24f + 0.40f * hC);
                albedo[idx + 3u] = 255u;

                normal[idx + 0u] = toByte(nTS.x * 0.5f + 0.5f);
                normal[idx + 1u] = toByte(nTS.y * 0.5f + 0.5f);
                normal[idx + 2u] = toByte(nTS.z * 0.5f + 0.5f);
                normal[idx + 3u] = 255u;

                // ORM: R=AO, G=Roughness, B=Metallic, A=packed Height in [0..250]/255
                const uint8_t packedHByte = static_cast<uint8_t>(std::clamp(std::lround(hC * 250.0f), 0l, 250l));
                orm[idx + 0u] = toByte(0.65f + 0.35f * hC);
                orm[idx + 1u] = toByte(0.80f - 0.35f * hC);
                orm[idx + 2u] = 0u;
                orm[idx + 3u] = packedHByte;

                legacyOrm[idx + 0u] = orm[idx + 0u];
                legacyOrm[idx + 1u] = orm[idx + 1u];
                legacyOrm[idx + 2u] = 0u;
                legacyOrm[idx + 3u] = 255u; // KITE_ORM_ALPHA_HEIGHT_SENTINEL -> absent height

                // Explicit HeightMap (.r == hC, matching ORM.a inverse decode [0..250]/255)
                const uint8_t hByte = toByte(static_cast<float>(packedHByte) / 250.0f);
                explicitH[idx + 0u] = hByte;
                explicitH[idx + 1u] = hByte;
                explicitH[idx + 2u] = hByte;
                explicitH[idx + 3u] = 255u;
            }
        }

        SyntheticReliefMaps maps{};
        maps.Albedo = UploadRGBA8Tex(device, kSize, kSize, albedo, "M51SynAlbedo");
        maps.Normal = UploadRGBA8Tex(device, kSize, kSize, normal, "M51SynNormal");
        maps.PackedORM = UploadRGBA8Tex(device, kSize, kSize, orm, "M51SynORM");
        maps.ExplicitHeight = UploadRGBA8Tex(device, kSize, kSize, explicitH, "M51SynHeight");
        maps.OpaqueLegacyORM = UploadRGBA8Tex(device, kSize, kSize, legacyOrm, "M52SynLegacyORM");
        return maps;
    }

    struct BackendParityCapture {
        bool Executed = false;
        bool Passed = true;
        std::vector<uint32_t> ObliqueFwdShadowOff;
        std::vector<uint32_t> ObliqueFwdShadowOn;
        std::vector<uint32_t> ObliqueVisShadowOn;
        std::vector<uint32_t> ObliqueVisORMAlpha;
        std::vector<uint32_t> Grazing8Fwd;
        std::vector<uint32_t> Grazing8Vis;
        std::vector<uint32_t> GraphFwd;
        std::vector<uint32_t> GraphVis;
    };

    BackendParityCapture RunBackendGPUChecks(RHIType backend, const char* tag) {
        BackendParityCapture out{};
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
            return out;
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

        out.Executed = true;
        const uint64_t valStart = GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            out.Passed = false;
            return out;
        }
        struct RendererGuard {
            RHIDevice* Dev = nullptr;
            RHISceneRenderer* Ren = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Ren) Ren->Shutdown();
            }
        } renGuard{ &device, &renderer };

        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 256u;
        RHITexture col, dep;
        auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M51ParallaxCol");
        colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M51ParallaxDep")),
                   std::string(tag) + ": RenderTargets failed")) {
            out.Passed = false;
            return out;
        }

        const SyntheticReliefMaps maps = BuildSyntheticReliefMaps(device);
        auto plane = RHIMesh::CreatePlane(32.0f, 32.0f, 4u, 4u);
        if (!Check(maps.Albedo && maps.Normal && maps.PackedORM && maps.ExplicitHeight && plane != nullptr,
                   std::string(tag) + ": Failed to build synthetic relief textures/plane")) {
            out.Passed = false;
            return out;
        }

        auto makeReliefWorld = [&](bool useExplicitHeight, float selfShadowStr, uint64_t rev) {
            RHIMaterialDesc md{};
            md.Name = "M51ReliefMat";
            md.TextureMode = TextureMode::PackedORM;
            md.ShadingModel = RHIShadingModel::PackedORMTexturedPBR;
            md.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
            md.Roughness = 0.75f;
            md.Metallic = 0.0f;
            md.UVScale = { 4.0f, 4.0f };
            md.NormalStrength = 1.0f;
            md.ReliefMode = MaterialReliefMode::ParallaxOcclusion;
            md.HeightScale = 0.05f;
            md.ParallaxMinSteps = 8;
            md.ParallaxMaxSteps = 32;
            md.ParallaxReferencePlane = 0.5f;
            md.POMSelfShadowStrength = selfShadowStr;
            md.PackORMHeightInAlpha = !useExplicitHeight;
            md.UseHeightMap = useExplicitHeight;
            auto mat = std::make_shared<RHIMaterial>(md);
            mat->SetAlbedoTexture(maps.Albedo);
            mat->SetNormalTexture(maps.Normal);
            mat->SetRoughnessTexture(maps.PackedORM);
            if (useExplicitHeight) {
                mat->SetHeightTexture(maps.ExplicitHeight);
            }

            RenderWorld world{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.95f, 0.22f, 0.22f)); // ~12.7 deg low sun casts crisp POM micro-shadows
            sun.Color = { 1.0f, 0.98f, 0.94f };
            sun.Intensity = 3.2f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            RenderMeshRecord planeRec{};
            planeRec.NativeMesh = plane;
            planeRec.NativeView = plane->CaptureView();

            RenderMeshInstance inst{};
            inst.EntityID = 510u;
            inst.StableUUID = 510ull;
            inst.WorldTransform = glm::mat4(1.0f);
            inst.PrevWorldTransform = glm::mat4(1.0f);

            RenderMaterialRecord matRec{};
            matRec.RHIMaterialAsset = mat;
            matRec.ContentRevision = rev;
            matRec.AlbedoColor = { 1.0f, 1.0f, 1.0f, 1.0f };
            matRec.UVScale = { 4.0f, 4.0f };
            matRec.PatternMode = 6;
            world.EmplaceMeshInstance(inst, planeRec, matRec);
            return world;
        };

        auto renderView = [&](const RenderWorld& world,
                              const glm::vec3& eye,
                              const glm::vec3& target,
                              GeometryVisibilityMode mode,
                              std::vector<uint32_t>& pixels) {
            PerspectiveCamera cam(50.0f, 1.0f, 0.1f, 500.0f);
            cam.SetViewMatrix(glm::lookAt(eye, target, { 0.0f, 1.0f, 0.0f }), eye);
            SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
            settings.GeometryRouteMode = mode;
            settings.EnableBindlessMaterials = true;
            settings.EnableClusteredLighting = true;
            for (int f = 0; f < 2; ++f) {
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0);
            }
            if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) {
                return false;
            }
            return ReadbackRGBA8Texture(device, col, pixels);
        };

        // 1. Oblique 35 deg: Self-Shadow contrast + Explicit Height vs ORM.a + Forward vs VisBuffer parity
        {
            const glm::vec3 obliqueEye{ 0.0f, 2.8f, 4.0f };
            const glm::vec3 target{ 0.0f, 0.0f, 0.0f };
            const RenderWorld wOff = makeReliefWorld(true, 0.0f, 101ull);
            const RenderWorld wOn = makeReliefWorld(true, 1.0f, 102ull);
            const RenderWorld wOrm = makeReliefWorld(false, 1.0f, 103ull);

            out.Passed &= Check(renderView(wOff, obliqueEye, target, GeometryVisibilityMode::CPUForward, out.ObliqueFwdShadowOff),
                                std::string(tag) + ": Oblique Forward shadow=0 render failed");
            out.Passed &= Check(renderView(wOn, obliqueEye, target, GeometryVisibilityMode::CPUForward, out.ObliqueFwdShadowOn),
                                std::string(tag) + ": Oblique Forward shadow=1 render failed");
            out.Passed &= Check(renderView(wOn, obliqueEye, target, GeometryVisibilityMode::VisibilityIndexed, out.ObliqueVisShadowOn),
                                std::string(tag) + ": Oblique VisBuffer shadow=1 render failed");
            out.Passed &= Check(renderView(wOrm, obliqueEye, target, GeometryVisibilityMode::VisibilityIndexed, out.ObliqueVisORMAlpha),
                                std::string(tag) + ": Oblique VisBuffer ORM.a render failed");

            const RegionStats offSt = InspectLitRegion(out.ObliqueFwdShadowOff, kW, 48u, 64u, 208u, 192u);
            const RegionStats onSt = InspectLitRegion(out.ObliqueFwdShadowOn, kW, 48u, 64u, 208u, 192u);
            const double shadowDiffPsnr = ComputePSNRRGBA8(out.ObliqueFwdShadowOff, out.ObliqueFwdShadowOn);
            const double fwdVisPsnr = ComputePSNRRGBA8(out.ObliqueFwdShadowOn, out.ObliqueVisShadowOn);
            const double heightVsOrmPsnr = ComputePSNRRGBA8(out.ObliqueVisShadowOn, out.ObliqueVisORMAlpha);

            std::cout << "[INFO] " << tag << " Oblique: shadowOffLuma=" << offSt.MeanLuma
                      << " shadowOnLuma=" << onSt.MeanLuma
                      << " shadowContrastPSNR=" << shadowDiffPsnr << " dB"
                      << " FwdvsVisPSNR=" << fwdVisPsnr << " dB"
                      << " HeightVsORMAlphaPSNR=" << heightVsOrmPsnr << " dB\n";
            LogMaxDiffPixel((std::string(tag) + "_HeightVsORM").c_str(), out.ObliqueVisShadowOn, out.ObliqueVisORMAlpha, kW);

            out.Passed &= Check(onSt.MeanLuma < offSt.MeanLuma - 0.5 && shadowDiffPsnr < 45.0,
                                std::string(tag) + ": POMSelfShadowStrength=1 must measurably darken leeward cavities vs 0");
            out.Passed &= Check(fwdVisPsnr >= 45.0,
                                std::string(tag) + ": Oblique POM ForwardPBR vs VisBuffer PSNR < 45 dB");
            out.Passed &= Check(heightVsOrmPsnr >= 45.0,
                                std::string(tag) + ": Explicit HeightMap vs ORM.a fallback PSNR < 45 dB");
        }

        // 2. Grazing angles (15 deg, 8 deg, 3 deg): zero pitch-black normal flips & Forward/Vis parity
        {
            const RenderWorld wOn = makeReliefWorld(true, 0.85f, 104ull);
            struct GrazingCase {
                const char* Label;
                float AngleDeg;
                bool CheckParity;
            };
            const std::array<GrazingCase, 3> cases{{
                { "15deg", 15.0f, false },
                { "8deg", 8.0f, true },
                { "3deg", 3.0f, false }
            }};
            for (const auto& c : cases) {
                const float rad = glm::radians(c.AngleDeg);
                const float dist = 3.5f;
                const glm::vec3 eye{ 0.0f, dist * std::sin(rad), dist * std::cos(rad) };
                const glm::vec3 target{ 0.0f, 0.0f, -1.0f };
                std::vector<uint32_t> fwdPx, visPx;
                out.Passed &= Check(renderView(wOn, eye, target, GeometryVisibilityMode::CPUForward, fwdPx),
                                    std::string(tag) + ": Grazing " + c.Label + " Forward failed");
                out.Passed &= Check(renderView(wOn, eye, target, GeometryVisibilityMode::VisibilityIndexed, visPx),
                                    std::string(tag) + ": Grazing " + c.Label + " VisBuffer failed");

                // Bottom half of framebuffer covers foreground/midground horizontal plane at grazing angle
                const RegionStats fSt = InspectLitRegion(fwdPx, kW, 40u, 140u, 216u, 232u);
                const RegionStats vSt = InspectLitRegion(visPx, kW, 40u, 140u, 216u, 232u);
                out.Passed &= Check(fSt.PitchBlackCount == 0u && vSt.PitchBlackCount == 0u,
                                    std::string(tag) + ": Grazing " + c.Label + " exhibited pitch-black normal-flip pixels");
                std::cout << "[INFO] " << tag << " Grazing " << c.Label
                          << ": fwdLuma=" << fSt.MeanLuma << " (black=" << fSt.PitchBlackCount << ")"
                          << " visLuma=" << vSt.MeanLuma << " (black=" << vSt.PitchBlackCount << ")\n";
                if (c.CheckParity) {
                    const double gPsnr = ComputePSNRRGBA8(fwdPx, visPx);
                    const double gInteriorPsnr = ComputeRectPSNRRGBA8(fwdPx, visPx, kW, 40u, 140u, 216u, 232u);
                    std::cout << "[INFO] " << tag << " Grazing 8deg Fwd vs Vis PSNR=" << gPsnr
                              << " dB (interior=" << gInteriorPsnr << " dB)\n";
                    LogMaxDiffPixel((std::string(tag) + "_Grazing8").c_str(), fwdPx, visPx, kW);
                    out.Passed &= Check(gPsnr >= 45.0,
                                        std::string(tag) + ": Grazing 8deg Forward vs VisBuffer PSNR < 45 dB");
                    out.Grazing8Fwd = std::move(fwdPx);
                    out.Grazing8Vis = std::move(visPx);
                }
            }
        }

        // 3. MaterialGraph ParallaxOcclusionMapping (with shadowFactor -> AO) Forward vs VisBuffer parity
        {
            const std::filesystem::path prevAssetDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(std::filesystem::path(KITE_SOURCE_DIR));

            const MaterialGraphDocument pomGraph = BuildPOMGraph(true);
            const std::string assetKey = "materials/M51_POMGraphParity.kiteasset";
            renderer.GetCustomProgramCache().SetPublishedMaterialGraph(assetKey, pomGraph);

            RenderWorld mgWorld{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.75f, 0.35f, 0.55f));
            sun.Color = { 1.0f, 0.98f, 0.94f };
            sun.Intensity = 2.8f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            mgWorld.DirectionalLight = sun;

            RenderMeshRecord planeRec{};
            planeRec.NativeMesh = plane;
            planeRec.NativeView = plane->CaptureView();
            RenderMeshInstance inst{};
            inst.EntityID = 511u;
            inst.StableUUID = 511ull;
            inst.WorldTransform = glm::mat4(1.0f);
            inst.PrevWorldTransform = glm::mat4(1.0f);
            RenderMaterialRecord matRec{};
            matRec.MaterialPath = assetKey;
            matRec.AlbedoColor = { 1.0f, 1.0f, 1.0f, 1.0f };
            mgWorld.EmplaceMeshInstance(inst, planeRec, matRec);

            const glm::vec3 eye{ 0.0f, 3.0f, 4.2f };
            const glm::vec3 target{ 0.0f, 0.0f, 0.0f };
            out.Passed &= Check(renderView(mgWorld, eye, target, GeometryVisibilityMode::CPUForward, out.GraphFwd),
                                std::string(tag) + ": MaterialGraph POM Forward failed");
            out.Passed &= Check(renderView(mgWorld, eye, target, GeometryVisibilityMode::VisibilityIndexed, out.GraphVis),
                                std::string(tag) + ": MaterialGraph POM VisBuffer failed");

            const double mgPsnr = ComputePSNRRGBA8(out.GraphFwd, out.GraphVis);
            std::cout << "[INFO] " << tag << " MaterialGraph POM Fwd vs Vis PSNR=" << mgPsnr << " dB\n";
            out.Passed &= Check(mgPsnr >= 45.0,
                                std::string(tag) + ": MaterialGraph POM Forward vs VisBuffer PSNR < 45 dB");

            FileSystem::SetAssetDirectory(prevAssetDir);
        }

        // 4. R14 POM fast path + projected-size distance ramp + pass p95 comparison
        {
            auto makeMaterialWorld = [&](MaterialReliefMode rmode,
                                         bool useExplicitHeight,
                                         bool useLegacyORM,
                                         float heightScale,
                                         uint64_t rev) {
                RHIMaterialDesc md{};
                md.Name = "M52POMBudgetMat";
                md.TextureMode = TextureMode::PackedORM;
                md.ShadingModel = RHIShadingModel::PackedORMTexturedPBR;
                md.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
                md.Roughness = 0.75f;
                md.Metallic = 0.0f;
                md.UVScale = { 16.0f, 16.0f };
                md.NormalStrength = 1.0f;
                md.ReliefMode = rmode;
                md.HeightScale = heightScale;
                md.ParallaxMinSteps = 8;
                md.ParallaxMaxSteps = 32;
                md.ParallaxReferencePlane = 0.5f;
                md.POMSelfShadowStrength = 0.85f;
                md.PackORMHeightInAlpha = (rmode == MaterialReliefMode::ParallaxOcclusion) && !useExplicitHeight;
                md.UseHeightMap = useExplicitHeight;
                auto mat = std::make_shared<RHIMaterial>(md);
                mat->SetAlbedoTexture(maps.Albedo);
                mat->SetNormalTexture(maps.Normal);
                mat->SetRoughnessTexture(useLegacyORM ? maps.OpaqueLegacyORM : maps.PackedORM);
                if (useExplicitHeight) {
                    mat->SetHeightTexture(maps.ExplicitHeight);
                }

                RenderWorld world{};
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.95f, 0.22f, 0.22f));
                sun.Color = { 1.0f, 0.98f, 0.94f };
                sun.Intensity = 3.2f;
                sun.AmbientIntensity = 0.25f;
                sun.CastsShadows = false;
                world.DirectionalLight = sun;

                RenderMeshRecord planeRec{};
                planeRec.NativeMesh = plane;
                planeRec.NativeView = plane->CaptureView();
                RenderMeshInstance inst{};
                inst.EntityID = 520u;
                inst.StableUUID = 520ull;
                inst.WorldTransform = glm::mat4(1.0f);
                inst.PrevWorldTransform = glm::mat4(1.0f);
                RenderMaterialRecord matRec{};
                matRec.RHIMaterialAsset = mat;
                matRec.ContentRevision = rev;
                matRec.AlbedoColor = { 1.0f, 1.0f, 1.0f, 1.0f };
                matRec.UVScale = { 16.0f, 16.0f };
                matRec.PatternMode = 6;
                world.EmplaceMeshInstance(inst, planeRec, matRec);
                return world;
            };

            const glm::vec3 nearEye{ 0.0f, 2.8f, 4.0f };
            const glm::vec3 farEye{ 0.0f, 140.0f, 200.0f };
            const glm::vec3 target{ 0.0f, 0.0f, 0.0f };
            const RenderWorld wFlat = makeMaterialWorld(MaterialReliefMode::None, false, true, 0.0f, 201ull);
            const RenderWorld wZeroScale = makeMaterialWorld(MaterialReliefMode::ParallaxOcclusion, true, false, 0.0f, 202ull);
            const RenderWorld wSentinel = makeMaterialWorld(MaterialReliefMode::ParallaxOcclusion, false, true, 0.05f, 203ull);
            const RenderWorld wPom = makeMaterialWorld(MaterialReliefMode::ParallaxOcclusion, true, false, 0.05f, 204ull);

            std::vector<uint32_t> pxFlatNear, pxZeroNear, pxSentNear, pxPomNear, pxFlatFar, pxPomFar;
            out.Passed &= Check(renderView(wFlat, nearEye, target, GeometryVisibilityMode::VisibilityIndexed, pxFlatNear),
                                std::string(tag) + ": R14 flat near failed");
            out.Passed &= Check(renderView(wZeroScale, nearEye, target, GeometryVisibilityMode::VisibilityIndexed, pxZeroNear),
                                std::string(tag) + ": R14 zero-heightScale fast path failed");
            out.Passed &= Check(renderView(wSentinel, nearEye, target, GeometryVisibilityMode::VisibilityIndexed, pxSentNear),
                                std::string(tag) + ": R14 missing-height ORM.a=255 fast path failed");
            out.Passed &= Check(renderView(wPom, nearEye, target, GeometryVisibilityMode::VisibilityIndexed, pxPomNear),
                                std::string(tag) + ": R14 POM near failed");
            out.Passed &= Check(renderView(wFlat, farEye, target, GeometryVisibilityMode::VisibilityIndexed, pxFlatFar),
                                std::string(tag) + ": R14 flat far failed");
            out.Passed &= Check(renderView(wPom, farEye, target, GeometryVisibilityMode::VisibilityIndexed, pxPomFar),
                                std::string(tag) + ": R14 POM far failed");

            const double zeroVsFlatPsnr = ComputePSNRRGBA8(pxFlatNear, pxZeroNear);
            const double sentVsFlatPsnr = ComputePSNRRGBA8(pxFlatNear, pxSentNear);
            const double nearPomVsFlatPsnr = ComputePSNRRGBA8(pxFlatNear, pxPomNear);
            const double farPomVsFlatPsnr = ComputePSNRRGBA8(pxFlatFar, pxPomFar);
            std::cout << "[INFO] " << tag << " R14 FastPaths: ZeroScaleVsFlat=" << zeroVsFlatPsnr
                      << " dB, SentinelVsFlat=" << sentVsFlatPsnr
                      << " dB | Ramp NearPomVsFlat=" << nearPomVsFlatPsnr
                      << " dB, FarPomVsFlat=" << farPomVsFlatPsnr << " dB\n";

            out.Passed &= Check(zeroVsFlatPsnr >= 90.0 && sentVsFlatPsnr >= 90.0,
                                std::string(tag) + ": R14 zero-scale / missing-height fast path must match flat baseline");
            out.Passed &= Check(nearPomVsFlatPsnr < 45.0 && farPomVsFlatPsnr >= 90.0,
                                std::string(tag) + ": R14 POM must activate near and cleanly fade to flat at far distance");
        }

        const uint64_t valEnd = GetRHIValidationErrorCount();
        out.Passed &= Check(valEnd == valStart,
                            std::string(tag) + ": Expected 0 RHI/NRI validation errors (got " +
                                std::to_string(valEnd - valStart) + ")");
        return out;
    }

    bool RunGPUParityChecks() {
        bool ok = true;
        const BackendParityCapture d3d = RunBackendGPUChecks(RHIType::Direct3D12, "Direct3D12");
        const BackendParityCapture vk = RunBackendGPUChecks(RHIType::Vulkan, "Vulkan");

        if (d3d.Executed) ok &= d3d.Passed;
        if (vk.Executed) ok &= vk.Passed;

        ok &= Check(d3d.Executed || vk.Executed,
                    "At least one headless GPU backend (Direct3D12 or Vulkan) must execute for M51 parity");

        if (d3d.Executed && vk.Executed) {
            const double obFwd = ComputePSNRRGBA8(d3d.ObliqueFwdShadowOn, vk.ObliqueFwdShadowOn);
            const double obVis = ComputePSNRRGBA8(d3d.ObliqueVisShadowOn, vk.ObliqueVisShadowOn);
            const double grazVis = ComputePSNRRGBA8(d3d.Grazing8Vis, vk.Grazing8Vis);
            const double mgVis = ComputePSNRRGBA8(d3d.GraphVis, vk.GraphVis);
            std::cout << "[PARITY] D3D12 <-> Vulkan M51 POM PSNR: ObliqueFwd=" << obFwd
                      << " dB, ObliqueVis=" << obVis
                      << " dB, Grazing8Vis=" << grazVis
                      << " dB, GraphPOMVis=" << mgVis << " dB\n";
            LogMaxDiffPixel("D3DvsVK_ObliqueVis", d3d.ObliqueVisShadowOn, vk.ObliqueVisShadowOn, 256u);
            ok &= Check(obFwd >= 45.0 && obVis >= 45.0 && grazVis >= 45.0 && mgVis >= 45.0,
                        "D3D12 <-> Vulkan M51 POM parity PSNR must be >= 45 dB across all views");
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCpu = true;
    bool runGpu = true;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--cpu-only") {
            runCpu = true;
            runGpu = false;
        } else if (std::string_view(argv[i]) == "--gpu") {
            runCpu = false;
            runGpu = true;
        }
    }

    bool ok = true;
    if (runCpu) {
        ok &= Check(TestCPUShaderParityAndMasterGraphs(), "TestCPUShaderParityAndMasterGraphs");
    }
    if (runGpu) {
        ok &= Check(RunGPUParityChecks(), "RunGPUParityChecks");
    }
    if (!ok) {
        std::cerr << "[FAIL] KiteM51MaterialParallaxParityTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] KiteM51MaterialParallaxParityTests passed.\n";
    return 0;
}
