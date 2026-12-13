#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Material.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/MaterialComponentCodec.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/Types.hpp>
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

#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <bit>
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

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM51_UEFidelity_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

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
                                  uint32_t rootConstantCount32Bit,
                                  uint32_t rootCBVsCount) {
        const auto layout = merged.BuildPipelineLayoutDesc(0u);
        uint32_t dwords = rootCBVsCount * 2u + rootConstantCount32Bit;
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

    bool TestSerializationAndContracts() {
        bool ok = true;
        ScopedTempDir tmp("contracts");

        Material mat("UE5FidelityProbe");
        mat.SetFlipNormalY(true);
        mat.SetSpecular(0.82f);
        mat.SetMicroShadowStrength(0.35f);
        mat.SetSpecularAAStrength(0.90f);
        mat.SetEnablePOMPixelDepthOffset(true);
        mat.SetPixelDepthOffsetScale(2.75f);
        mat.SetMaterialShadingModel(MaterialShadingModel::TwoSidedFoliage);

        const std::filesystem::path matPath = tmp.Root / "UE5FidelityProbe.kitemat";
        ok &= Check(mat.Save(matPath), "Material::Save must succeed for UE5 fidelity fields");
        const auto loadedMat = Material::LoadFromFile(matPath);
        ok &= Check(loadedMat != nullptr, "Material::LoadFromFile must reload UE5 fidelity material");
        if (loadedMat) {
            ok &= Check(loadedMat->GetFlipNormalY() &&
                        std::abs(loadedMat->GetSpecular() - 0.82f) < 1e-4f &&
                        std::abs(loadedMat->GetMicroShadowStrength() - 0.35f) < 1e-4f &&
                        std::abs(loadedMat->GetSpecularAAStrength() - 0.90f) < 1e-4f &&
                        loadedMat->GetEnablePOMPixelDepthOffset() &&
                        std::abs(loadedMat->GetPixelDepthOffsetScale() - 2.75f) < 1e-4f &&
                        loadedMat->GetMaterialShadingModel() == MaterialShadingModel::TwoSidedFoliage,
                        "Material YAML round-trip must preserve all 7 UE5 fidelity fields");
        }

        RHIMaterial rhi("RHIUE5FidelityProbe");
        rhi.SetFlipNormalY(true);
        rhi.SetSpecular(0.18f);
        rhi.SetMicroShadowStrength(0.60f);
        rhi.SetSpecularAAStrength(0.42f);
        rhi.SetEnablePOMPixelDepthOffset(true);
        rhi.SetPixelDepthOffsetScale(1.85f);
        rhi.SetMaterialShadingModel(MaterialShadingModel::TwoSidedFoliage);

        const std::filesystem::path rhiPath = tmp.Root / "RHIUE5FidelityProbe.kitemat";
        ok &= Check(rhi.Save(rhiPath), "RHIMaterial::Save must succeed for UE5 fidelity fields");
        const auto loadedRhi = RHIMaterial::LoadFromFile(rhiPath);
        ok &= Check(loadedRhi != nullptr &&
                    loadedRhi->GetFlipNormalY() &&
                    std::abs(loadedRhi->GetSpecular() - 0.18f) < 1e-4f &&
                    std::abs(loadedRhi->GetMicroShadowStrength() - 0.60f) < 1e-4f &&
                    std::abs(loadedRhi->GetSpecularAAStrength() - 0.42f) < 1e-4f &&
                    loadedRhi->GetEnablePOMPixelDepthOffset() &&
                    std::abs(loadedRhi->GetPixelDepthOffsetScale() - 1.85f) < 1e-4f &&
                    loadedRhi->GetMaterialShadingModel() == MaterialShadingModel::TwoSidedFoliage,
                    "RHIMaterial persistence round-trip must preserve all 7 UE5 fidelity fields");

        const RHIMaterialConstants mc = rhi.BuildConstants();
        ok &= Check((mc.Flags.z & kMaterialReliefFlagFlipNormalY) != 0u &&
                    (mc.Flags.z & kMaterialReliefFlagEnablePOMPDO) != 0u &&
                    (mc.Flags.z & kMaterialReliefFlagTwoSidedFoliage) != 0u &&
                    (mc.Flags.z & kMaterialReliefFlagHasFidelityParams) != 0u,
                    "RHIMaterialConstants Flags.z must pack FlipNormalY, EnablePOMPDO, TwoSidedFoliage, HasFidelityParams");
        ok &= Check(mc.PackedFidelityParams == PackMaterialFidelityParams(0.18f, 0.60f, 0.42f, 1.85f),
                    "RHIMaterialConstants PackedFidelityParams must match PackMaterialFidelityParams");

        const ResolvedSurface resolved = MaterialResolver::Resolve(rhi);
        const GPUMaterialReliefRecord gpuRec = resolved.ToBindlessReliefRecord(19u, false);
        ok &= Check(resolved.Valid &&
                    gpuRec.HeightMapAndMeta.z == mc.Flags.z &&
                    gpuRec.HeightMapAndMeta.w == mc.PackedFidelityParams,
                    "ResolvedSurface relief record must match RHIMaterialConstants bit-for-bit");

        MaterialComponent srcComp{};
        srcComp.FlipNormalY = true;
        srcComp.Specular = 0.91f;
        srcComp.MicroShadowStrength = 0.12f;
        srcComp.SpecularAAStrength = 0.77f;
        srcComp.EnablePOMPixelDepthOffset = true;
        srcComp.PixelDepthOffsetScale = 3.25f;
        srcComp.ShadingModelUE = MaterialShadingModel::TwoSidedFoliage;
        std::ostringstream oss;
        WriteMaterialComponent(oss, srcComp);
        MaterialComponent dstComp{};
        std::istringstream iss(oss.str());
        std::string line;
        while (std::getline(iss, line)) {
            ReadMaterialComponentLine(dstComp, line);
        }
        ok &= Check(dstComp.FlipNormalY &&
                    std::abs(dstComp.Specular - 0.91f) < 1e-4f &&
                    std::abs(dstComp.MicroShadowStrength - 0.12f) < 1e-4f &&
                    std::abs(dstComp.SpecularAAStrength - 0.77f) < 1e-4f &&
                    dstComp.EnablePOMPixelDepthOffset &&
                    std::abs(dstComp.PixelDepthOffsetScale - 3.25f) < 1e-4f &&
                    dstComp.ShadingModelUE == MaterialShadingModel::TwoSidedFoliage,
                    "MaterialComponentCodec must round-trip all 7 UE5 fidelity fields");
        return ok;
    }

    bool TestShadersAndMaterialGraphPDO() {
        bool ok = true;
        RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
        bool compilerInitHere = false;
        if (!RHIShaderCompiler::Get().IsInitialized()) {
            ok &= Check(RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed");
            compilerInitHere = true;
        }
        if (!ok) return false;

        const std::vector<RHIShaderMacro> space9Macros = { { "KITE_BINDLESS_CUBE_CAPACITY", "32" } };
        const std::vector<RHIShaderMacro> pdoMacros = {
            { "KITE_BINDLESS_CUBE_CAPACITY", "32" },
            { "KITE_ENABLE_POM_PDO", "1" }
        };
        const std::vector<RHIShaderMacro> simplePbrMacros = {
            { "KITE_BINDLESS_CUBE_CAPACITY", "32" },
            { "KITE_VIS_SIMPLE_PBR_FAST_PATH", "1" }
        };

        RHIShaderReflection fwdVs{}, fwdPdoPs{}, fwdPdoReflPs{}, visDiceCs{};
        ok &= CompileLoadedDualAndReflect("ForwardPBR.hlsl", "VSMain", RHIShaderStage::Vertex, "6_0", {}, fwdVs);
        ok &= CompileLoadedDualAndReflect("ForwardPBR.hlsl", "PSMain", RHIShaderStage::Fragment, "6_0", pdoMacros, fwdPdoPs);
        ok &= CompileLoadedDualAndReflect("ForwardPBR.hlsl", "PSReflectionMain", RHIShaderStage::Fragment, "6_0", pdoMacros, fwdPdoReflPs);
        ok &= CompileLoadedDualAndReflect("VisBufferTessellateDice.hlsl", "CSVisBufferTessellateDice", RHIShaderStage::Compute, "6_6", {}, visDiceCs);

        const uint32_t fwdPdoDwords = ComputeRootSigDwords(RHIShaderReflection::Merge({ fwdVs, fwdPdoPs }), 32u, 1u);
        ok &= Check(fwdPdoDwords <= 64u, "ForwardPBR PDO variant must stay <= 64 RootSignature DWORDs");

        for (const char* fam : { "", "2", "3" }) {
            std::vector<RHIShaderMacro> macros = space9Macros;
            if (fam && fam[0] != '\0') macros.push_back({ "KITE_VIS_FIXED_FAMILY", fam });
            RHIShaderReflection visCs{};
            ok &= CompileLoadedDualAndReflect("VisMaterialEvaluate.hlsl", "CSMain", RHIShaderStage::Compute, "6_0", macros, visCs);
        }

        RHIShaderReflection visSimpleCs{}, visExtCs{};
        ok &= CompileLoadedDualAndReflect("VisDeferredLighting.hlsl", "CSMainSimplePBR", RHIShaderStage::Compute, "6_0", simplePbrMacros, visSimpleCs);
        ok &= CompileLoadedDualAndReflect("VisDeferredLighting.hlsl", "CSMainFullExtended", RHIShaderStage::Compute, "6_0", space9Macros, visExtCs);

        // MaterialGraph: ParallaxOcclusionMapping worldDepthOffset -> PBRMasterOutput PixelDepthOffset
        const auto* pomDef = MaterialNodeRegistry::Builtins().Find("ParallaxOcclusionMapping");
        bool hasWorldDepthOut = false;
        if (pomDef && !pomDef->Signatures.empty()) {
            for (const auto& o : pomDef->Signatures.front().Outputs) {
                if (o.Name == "worldDepthOffset" && o.Type == MaterialValueType::Float) {
                    hasWorldDepthOut = true;
                }
            }
        }
        ok &= Check(hasWorldDepthOut, "ParallaxOcclusionMapping front signature must expose worldDepthOffset Float output");

        MaterialGraphDocument doc = MaterialGraph::Create("M51POMPDOGraph");
        doc.Identity = 510201ull;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;

        for (auto& n : doc.Nodes) {
            if (n.ID == 1u) {
                n.Inputs.push_back(MakePin("PixelDepthOffset", MaterialValueType::Float, { 0.0f }));
            }
        }

        MaterialGraphNode uv{}; uv.ID = 2u; uv.Type = "InputUV"; uv.Outputs = { MakePin("uv", MaterialValueType::Float2) };
        MaterialGraphNode pom{};
        pom.ID = 3u; pom.Type = "ParallaxOcclusionMapping";
        pom.Properties = {
            { "parameterName", std::string("HeightMap") },
            { "texturePath", std::string("Samples/VFXDemo/assets/textures/vfx_flare_core.png") },
            { "colorSpace", std::string("Linear") },
            { "sampler", std::string("LinearRepeat") },
            { "fallback", std::string("White") }
        };
        pom.Inputs = {
            MakePin("uv", MaterialValueType::Float2),
            MakePin("heightScale", MaterialValueType::Float, { 0.08f }),
            MakePin("minSteps", MaterialValueType::Float, { 4.0f }),
            MakePin("maxSteps", MaterialValueType::Float, { 16.0f }),
            MakePin("referencePlane", MaterialValueType::Float, { 0.5f }),
            MakePin("selfShadowStrength", MaterialValueType::Float, { 0.65f })
        };
        pom.Outputs = {
            MakePin("uv", MaterialValueType::Float2),
            MakePin("parallaxDepth", MaterialValueType::Float),
            MakePin("shadowFactor", MaterialValueType::Float),
            MakePin("worldDepthOffset", MaterialValueType::Float)
        };
        doc.Nodes.push_back(uv);
        doc.Nodes.push_back(pom);
        doc.Connections = {
            { { 2u, "uv" }, { 3u, "uv" } },
            { { 3u, "worldDepthOffset" }, { 1u, "PixelDepthOffset" } }
        };

        for (const auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
            CompiledMaterialGraphProgram prog{};
            MaterialGraphDiagnostic diag{};
            ok &= Check(MaterialGraphProgram::Compile(doc, fmt, prog, &diag),
                        "Compile MaterialGraph POM PDO failed: " + diag.Message);
            ok &= Check(prog.Fragment.IsValid() && prog.VisMaterialEvalCS.IsValid(),
                        "Compiled POM PDO graph must produce valid Fragment and VisMaterialEvalCS bytecodes");
            ok &= Check(prog.Graph.SurfaceFunction.find("KiteComputePOMWorldDepthOffset") != std::string::npos &&
                        prog.Graph.SurfaceFunction.find("surface.PixelDepthOffset") != std::string::npos,
                        "POM PDO MaterialGraph must lower KiteComputePOMWorldDepthOffset and surface.PixelDepthOffset");
        }

        if (compilerInitHere && RHIShaderCompiler::Get().IsInitialized()) {
            RHIShaderCompiler::Get().Shutdown();
        }
        return ok;
    }

    std::shared_ptr<RHITexture> UploadSolidOrFuncRGBA8(
        RHIDevice& device,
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
        rbDesc.DebugName = "M51FidelityReadback";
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

    struct RegionMetrics {
        double MeanLuma = 0.0;
        double MeanRed = 0.0;
        double MeanGreen = 0.0;
        double VarianceLuma = 0.0;
    };

    RegionMetrics MeasureRegion(const std::vector<uint32_t>& px, uint32_t w, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        RegionMetrics out{};
        double sumL = 0.0, sumL2 = 0.0, sumR = 0.0, sumG = 0.0;
        uint32_t n = 0u;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const uint32_t c = px[static_cast<size_t>(y) * w + x];
                const double r = static_cast<double>((c >> 0u) & 0xFFu);
                const double g = static_cast<double>((c >> 8u) & 0xFFu);
                const double b = static_cast<double>((c >> 16u) & 0xFFu);
                const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                sumL += l; sumL2 += l * l; sumR += r; sumG += g;
                ++n;
            }
        }
        if (n > 0u) {
            out.MeanLuma = sumL / n;
            out.MeanRed = sumR / n;
            out.MeanGreen = sumG / n;
            out.VarianceLuma = (std::max)(0.0, (sumL2 / n) - out.MeanLuma * out.MeanLuma);
        }
        return out;
    }

    RenderMeshRecord MakeMeshRec(const std::shared_ptr<RHIMesh>& m) {
        RenderMeshRecord rec{};
        rec.NativeMesh = m;
        rec.NativeView = m ? m->CaptureView() : nullptr;
        return rec;
    }

    RenderDirectionalLight MakeSun(const glm::vec3& dir, float intensity, float ambient) {
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(dir);
        sun.Color = { 1.0f, 1.0f, 1.0f };
        sun.Intensity = intensity;
        sun.AmbientIntensity = ambient;
        sun.CastsShadows = false;
        return sun;
    }

    bool RunBackendGPUFidelity(RHIType backend, const char* tag) {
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

        constexpr uint32_t kW = 192u, kH = 192u;
        RHITexture col, dep;
        auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M51UEFidelityCol");
        colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M51UEFidelityDep")),
                   std::string(tag) + ": RT creation failed")) {
            return false;
        }

        auto plane = RHIMesh::CreatePlane(24.0f, 24.0f, 2u, 2u);
        auto smallPlane = RHIMesh::CreatePlane(10.0f, 10.0f, 1u, 1u);
        if (!Check(plane && smallPlane, std::string(tag) + ": Mesh creation failed")) return false;
        const RenderMeshRecord planeRec = MakeMeshRec(plane);
        const RenderMeshRecord smallPlaneRec = MakeMeshRec(smallPlane);

        auto toByte = [](float v) { return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0l, 255l)); };
        auto whiteTex = UploadSolidOrFuncRGBA8(device, 4u, 4u, "M51White", std::vector<uint8_t>(64u, 255u));

        // Sloped normal (+0.65 Y) for FlipNormalY test
        const glm::vec3 slopedN = glm::normalize(glm::vec3(0.0f, 0.65f, 0.76f));
        std::vector<uint8_t> slopedBytes(64u * 64u * 4u, 255u);
        for (size_t i = 0u; i < 64u * 64u; ++i) {
            slopedBytes[i * 4u + 0u] = toByte(slopedN.x * 0.5f + 0.5f);
            slopedBytes[i * 4u + 1u] = toByte(slopedN.y * 0.5f + 0.5f);
            slopedBytes[i * 4u + 2u] = toByte(slopedN.z * 0.5f + 0.5f);
        }
        auto slopedNormalTex = UploadSolidOrFuncRGBA8(device, 64u, 64u, "M51SlopedNorm", std::move(slopedBytes));

        // High-frequency smooth ripple normal map for Specular AA test (survives mip0/mip1 cleanly)
        std::vector<uint8_t> hfBytes(128u * 128u * 4u, 255u);
        for (uint32_t y = 0u; y < 128u; ++y) {
            for (uint32_t x = 0u; x < 128u; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / 128.0f;
                const float v = (static_cast<float>(y) + 0.5f) / 128.0f;
                const float phase = 6.28318530718f * 6.0f;
                const float sx = std::cos(u * phase) * 0.90f;
                const float sy = std::sin(v * phase) * 0.90f;
                const glm::vec3 n = glm::normalize(glm::vec3(sx, sy, 0.45f));
                const size_t i = (static_cast<size_t>(y) * 128u + x) * 4u;
                hfBytes[i + 0u] = toByte(n.x * 0.5f + 0.5f);
                hfBytes[i + 1u] = toByte(n.y * 0.5f + 0.5f);
                hfBytes[i + 2u] = toByte(n.z * 0.5f + 0.5f);
            }
        }
        auto hfNormalTex = UploadSolidOrFuncRGBA8(device, 128u, 128u, "M51HFNorm", std::move(hfBytes));

        // Low-AO ORM texture (R=0.25, G=0.85, B=0.0) for MicroShadow test
        std::vector<uint8_t> lowAoBytes(16u * 16u * 4u, 255u);
        for (size_t i = 0u; i < 16u * 16u; ++i) {
            lowAoBytes[i * 4u + 0u] = 64u;
            lowAoBytes[i * 4u + 1u] = 217u;
            lowAoBytes[i * 4u + 2u] = 0u;
        }
        auto lowAoOrmTex = UploadSolidOrFuncRGBA8(device, 16u, 16u, "M51LowAoORM", std::move(lowAoBytes));

        // Valley heightmap (h=0.05) for POM PDO depth test
        std::vector<uint8_t> valleyHBytes(16u * 16u * 4u, 13u);
        for (size_t i = 0u; i < 16u * 16u; ++i) valleyHBytes[i * 4u + 3u] = 255u;
        auto valleyHeightTex = UploadSolidOrFuncRGBA8(device, 16u, 16u, "M51ValleyH", std::move(valleyHBytes));

        if (!Check(whiteTex && slopedNormalTex && hfNormalTex && lowAoOrmTex && valleyHeightTex,
                   std::string(tag) + ": Texture upload failed")) {
            return false;
        }

        auto renderView = [&](const RenderWorld& world,
                              const glm::vec3& eye,
                              const glm::vec3& target,
                              GeometryVisibilityMode mode,
                              std::vector<uint32_t>& outPx) {
            PerspectiveCamera cam(50.0f, 1.0f, 0.1f, 100.0f);
            cam.SetViewMatrix(glm::lookAt(eye, target, { 0.0f, 1.0f, 0.0f }), eye);
            SceneRenderSettings s = Kite::TestSupport::MakeMinimalRenderSettings();
            s.GeometryRouteMode = mode;
            s.EnableBindlessMaterials = true;
            s.EnableClusteredLighting = true;
            for (int f = 0; f < 2; ++f) {
                renderer.RenderWorldView(world, cam, &col, &dep, s, nullptr, {}, f == 0);
            }
            if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
            return ReadbackRGBA8(device, col, outPx);
        };

        bool ok = true;
        uint64_t nextRev = 200ull;

        // 1. FlipNormalY toggle
        {
            auto makeFlipWorld = [&](bool flipY) {
                RHIMaterialDesc md{};
                md.Name = "M51FlipY";
                md.TextureMode = TextureMode::SeparateMaps;
                md.ShadingModel = RHIShadingModel::TexturedPBR;
                md.BaseColor = { 0.8f, 0.8f, 0.8f, 1.0f };
                md.Roughness = 0.7f;
                md.NormalStrength = 1.0f;
                md.FlipNormalY = flipY;
                auto mat = std::make_shared<RHIMaterial>(md);
                mat->SetAlbedoTexture(whiteTex);
                mat->SetNormalTexture(slopedNormalTex);
                RenderWorld w{};
                w.DirectionalLight = MakeSun({ 0.0f, 0.35f, 0.936f }, 3.2f, 0.15f);
                RenderMeshInstance inst{}; inst.EntityID = 601u; inst.StableUUID = 601ull;
                RenderMaterialRecord rmat{}; rmat.RHIMaterialAsset = mat; rmat.ContentRevision = ++nextRev;
                rmat.AlbedoColor = md.BaseColor; rmat.PatternMode = 5;
                w.EmplaceMeshInstance(inst, planeRec, rmat);
                return w;
            };
            std::vector<uint32_t> fOff, fOn, vOff, vOn;
            const glm::vec3 eye{ 0.0f, 3.0f, 3.5f };
            ok &= Check(renderView(makeFlipWorld(false), eye, { 0, 0, 0 }, GeometryVisibilityMode::CPUForward, fOff) &&
                        renderView(makeFlipWorld(true), eye, { 0, 0, 0 }, GeometryVisibilityMode::CPUForward, fOn) &&
                        renderView(makeFlipWorld(false), eye, { 0, 0, 0 }, GeometryVisibilityMode::VisibilityIndexed, vOff) &&
                        renderView(makeFlipWorld(true), eye, { 0, 0, 0 }, GeometryVisibilityMode::VisibilityIndexed, vOn),
                        std::string(tag) + ": FlipNormalY renders failed");
            const double df = std::abs(MeasureRegion(fOn, kW, 48u, 48u, 144u, 144u).MeanLuma -
                                       MeasureRegion(fOff, kW, 48u, 48u, 144u, 144u).MeanLuma);
            const double dv = std::abs(MeasureRegion(vOn, kW, 48u, 48u, 144u, 144u).MeanLuma -
                                       MeasureRegion(vOff, kW, 48u, 48u, 144u, 144u).MeanLuma);
            const double pOn = ComputePSNR(fOn, vOn);
            std::cout << "[INFO] " << tag << " FlipNormalY: dFwd=" << df << " dVis=" << dv << " FwdVisPSNR=" << pOn << " dB\n";
            ok &= Check(df > 8.0 && dv > 8.0 && pOn >= 45.0, std::string(tag) + ": FlipNormalY contrast/parity failed");
        }

        // 2. Specular = 0.0 vs 0.5 vs 1.0 (dielectric F0 = 0.08 * Specular + EXTENDED_PBR routing)
        {
            auto renderSpec = [&](float spec, GeometryVisibilityMode mode, std::vector<uint32_t>& px) {
                RHIMaterialDesc md{};
                md.Name = "M51Spec";
                md.ShadingModel = RHIShadingModel::SolidColor;
                md.BaseColor = { 0.04f, 0.04f, 0.04f, 1.0f };
                md.Roughness = 0.14f;
                md.Metallic = 0.0f;
                md.Specular = spec;
                auto mat = std::make_shared<RHIMaterial>(md);
                RenderWorld w{};
                w.DirectionalLight = MakeSun({ 0.0f, 0.36f, -0.933f }, 4.5f, 0.05f);
                RenderMeshInstance inst{}; inst.EntityID = 602u; inst.StableUUID = 602ull;
                RenderMaterialRecord rmat{}; rmat.RHIMaterialAsset = mat; rmat.ContentRevision = ++nextRev;
                rmat.AlbedoColor = md.BaseColor; rmat.Roughness = md.Roughness; rmat.PatternMode = 3;
                w.EmplaceMeshInstance(inst, planeRec, rmat);
                return renderView(w, { 0.0f, 1.4f, 4.0f }, { 0.0f, 0.0f, 0.0f }, mode, px);
            };
            std::vector<uint32_t> f0, f5, f1, v0, v5, v1;
            ok &= Check(renderSpec(0.0f, GeometryVisibilityMode::CPUForward, f0) &&
                        renderSpec(0.5f, GeometryVisibilityMode::CPUForward, f5) &&
                        renderSpec(1.0f, GeometryVisibilityMode::CPUForward, f1) &&
                        renderSpec(0.0f, GeometryVisibilityMode::VisibilityIndexed, v0) &&
                        renderSpec(0.5f, GeometryVisibilityMode::VisibilityIndexed, v5) &&
                        renderSpec(1.0f, GeometryVisibilityMode::VisibilityIndexed, v1),
                        std::string(tag) + ": Specular renders failed");
            const double lf0 = MeasureRegion(f0, kW, 48u, 72u, 144u, 144u).MeanLuma;
            const double lf5 = MeasureRegion(f5, kW, 48u, 72u, 144u, 144u).MeanLuma;
            const double lf1 = MeasureRegion(f1, kW, 48u, 72u, 144u, 144u).MeanLuma;
            const double lv0 = MeasureRegion(v0, kW, 48u, 72u, 144u, 144u).MeanLuma;
            const double lv5 = MeasureRegion(v5, kW, 48u, 72u, 144u, 144u).MeanLuma;
            const double lv1 = MeasureRegion(v1, kW, 48u, 72u, 144u, 144u).MeanLuma;
            const double psnr1 = ComputePSNR(f1, v1);
            std::cout << "[INFO] " << tag << " Specular: Fwd(" << lf0 << "<" << lf5 << "<" << lf1 << ") Vis("
                      << lv0 << "<" << lv5 << "<" << lv1 << ") Spec1_PSNR=" << psnr1 << " dB\n";
            ok &= Check(lf0 + 2.0 < lf5 && lf5 + 2.0 < lf1 && lv0 + 2.0 < lv5 && lv5 + 2.0 < lv1 && psnr1 >= 45.0,
                        std::string(tag) + ": Specular monotonic progression or parity failed");
        }

        // 3. MicroShadowStrength = 0.0 vs 1.0 at low AO (0.25) and grazing sun
        {
            auto renderMicro = [&](float str, GeometryVisibilityMode mode, std::vector<uint32_t>& px) {
                RHIMaterialDesc md{};
                md.Name = "M51Micro";
                md.TextureMode = TextureMode::PackedORM;
                md.ShadingModel = RHIShadingModel::PackedORMTexturedPBR;
                md.BaseColor = { 0.78f, 0.78f, 0.78f, 1.0f };
                md.Roughness = 1.0f;
                md.MicroShadowStrength = str;
                auto mat = std::make_shared<RHIMaterial>(md);
                mat->SetAlbedoTexture(whiteTex);
                mat->SetRoughnessTexture(lowAoOrmTex);
                RenderWorld w{};
                w.DirectionalLight = MakeSun({ 0.985f, 0.174f, 0.0f }, 3.5f, 0.10f);
                RenderMeshInstance inst{}; inst.EntityID = 603u; inst.StableUUID = 603ull;
                RenderMaterialRecord rmat{}; rmat.RHIMaterialAsset = mat; rmat.ContentRevision = ++nextRev;
                rmat.AlbedoColor = md.BaseColor; rmat.PatternMode = 6;
                w.EmplaceMeshInstance(inst, planeRec, rmat);
                return renderView(w, { 0.0f, 3.0f, 3.5f }, { 0.0f, 0.0f, 0.0f }, mode, px);
            };
            std::vector<uint32_t> f0, f1, v0, v1;
            ok &= Check(renderMicro(0.0f, GeometryVisibilityMode::CPUForward, f0) &&
                        renderMicro(1.0f, GeometryVisibilityMode::CPUForward, f1) &&
                        renderMicro(0.0f, GeometryVisibilityMode::VisibilityIndexed, v0) &&
                        renderMicro(1.0f, GeometryVisibilityMode::VisibilityIndexed, v1),
                        std::string(tag) + ": MicroShadow renders failed");
            const double lf0 = MeasureRegion(f0, kW, 48u, 48u, 144u, 144u).MeanLuma;
            const double lf1 = MeasureRegion(f1, kW, 48u, 48u, 144u, 144u).MeanLuma;
            const double lv0 = MeasureRegion(v0, kW, 48u, 48u, 144u, 144u).MeanLuma;
            const double lv1 = MeasureRegion(v1, kW, 48u, 48u, 144u, 144u).MeanLuma;
            std::cout << "[INFO] " << tag << " MicroShadow: Fwd(" << lf0 << " -> " << lf1 << ") Vis(" << lv0 << " -> " << lv1 << ")\n";
            ok &= Check(lf1 + 5.0 < lf0 && lv1 + 5.0 < lv0 && ComputePSNR(f1, v1) >= 45.0,
                        std::string(tag) + ": MicroShadow darkening or parity failed");
        }

        // 4. SpecularAAStrength = 0.0 vs 1.0 on high-frequency normal map
        {
            auto renderSpecAA = [&](float aaStr, GeometryVisibilityMode mode, std::vector<uint32_t>& px) {
                RHIMaterialDesc md{};
                md.Name = "M51SpecAA";
                md.TextureMode = TextureMode::SeparateMaps;
                md.ShadingModel = RHIShadingModel::TexturedPBR;
                md.BaseColor = { 0.08f, 0.08f, 0.08f, 1.0f };
                md.Roughness = 0.06f;
                md.Specular = 1.0f;
                md.NormalStrength = 1.0f;
                md.UVScale = { 4.0f, 4.0f };
                md.SpecularAAStrength = aaStr;
                auto mat = std::make_shared<RHIMaterial>(md);
                mat->SetAlbedoTexture(whiteTex);
                mat->SetNormalTexture(hfNormalTex);
                RenderWorld w{};
                w.DirectionalLight = MakeSun({ 0.0f, 0.45f, -0.89f }, 5.0f, 0.10f);
                RenderMeshInstance inst{}; inst.EntityID = 604u; inst.StableUUID = 604ull;
                RenderMaterialRecord rmat{}; rmat.RHIMaterialAsset = mat; rmat.ContentRevision = ++nextRev;
                rmat.AlbedoColor = md.BaseColor; rmat.Roughness = md.Roughness;
                rmat.UVScale = md.UVScale; rmat.PatternMode = 5;
                w.EmplaceMeshInstance(inst, planeRec, rmat);
                return renderView(w, { 0.0f, 2.5f, 5.5f }, { 0.0f, 0.0f, 0.0f }, mode, px);
            };
            std::vector<uint32_t> f0, f1, v0, v1;
            ok &= Check(renderSpecAA(0.0f, GeometryVisibilityMode::CPUForward, f0) &&
                        renderSpecAA(1.0f, GeometryVisibilityMode::CPUForward, f1) &&
                        renderSpecAA(0.0f, GeometryVisibilityMode::VisibilityIndexed, v0) &&
                        renderSpecAA(1.0f, GeometryVisibilityMode::VisibilityIndexed, v1),
                        std::string(tag) + ": SpecularAA renders failed");
            const double psnrFwd = ComputePSNR(f0, f1);
            const double psnrVis = ComputePSNR(v0, v1);
            std::cout << "[INFO] " << tag << " SpecularAA: diffPSNR Fwd=" << psnrFwd << " dB, Vis=" << psnrVis << " dB\n";
            ok &= Check(psnrFwd < 45.0 && psnrVis < 45.0,
                        std::string(tag) + ": SpecularAA=1 must measurably filter high-frequency specular response");
        }

        // 5. TwoSidedFoliage back-lit transmission (dot(N, L) < 0)
        {
            const glm::mat4 verticalXform = glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            auto renderFoliage = [&](MaterialShadingModel sm, GeometryVisibilityMode mode, std::vector<uint32_t>& px) {
                RHIMaterialDesc md{};
                md.Name = "M51Foliage";
                md.ShadingModel = RHIShadingModel::SolidColor;
                md.BaseColor = { 0.25f, 0.55f, 0.20f, 1.0f };
                md.Roughness = 0.7f;
                md.CullMode = CullMode::None;
                md.SubsurfaceColor = { 0.35f, 0.90f, 0.25f };
                md.MaterialShadingModel = sm;
                auto mat = std::make_shared<RHIMaterial>(md);
                RenderWorld w{};
                w.DirectionalLight = MakeSun({ 0.0f, 0.12f, -0.992f }, 4.0f, 0.05f);
                RenderMeshInstance inst{}; inst.EntityID = 605u; inst.StableUUID = 605ull;
                inst.WorldTransform = verticalXform; inst.PrevWorldTransform = verticalXform;
                RenderMaterialRecord rmat{}; rmat.RHIMaterialAsset = mat; rmat.ContentRevision = ++nextRev;
                rmat.AlbedoColor = md.BaseColor; rmat.PatternMode = 3;
                w.EmplaceMeshInstance(inst, smallPlaneRec, rmat);
                return renderView(w, { 0.0f, 0.0f, 4.0f }, { 0.0f, 0.0f, 0.0f }, mode, px);
            };
            std::vector<uint32_t> fDef, fFol, vDef, vFol;
            ok &= Check(renderFoliage(MaterialShadingModel::DefaultLit, GeometryVisibilityMode::CPUForward, fDef) &&
                        renderFoliage(MaterialShadingModel::TwoSidedFoliage, GeometryVisibilityMode::CPUForward, fFol) &&
                        renderFoliage(MaterialShadingModel::DefaultLit, GeometryVisibilityMode::VisibilityIndexed, vDef) &&
                        renderFoliage(MaterialShadingModel::TwoSidedFoliage, GeometryVisibilityMode::VisibilityIndexed, vFol),
                        std::string(tag) + ": TwoSidedFoliage renders failed");
            const double gfDef = MeasureRegion(fDef, kW, 48u, 48u, 144u, 144u).MeanGreen;
            const double gfFol = MeasureRegion(fFol, kW, 48u, 48u, 144u, 144u).MeanGreen;
            const double gvDef = MeasureRegion(vDef, kW, 48u, 48u, 144u, 144u).MeanGreen;
            const double gvFol = MeasureRegion(vFol, kW, 48u, 48u, 144u, 144u).MeanGreen;
            const double pFol = ComputePSNR(fFol, vFol);
            std::cout << "[INFO] " << tag << " TwoSidedFoliage: Green Fwd(" << gfDef << " -> " << gfFol << ") Vis("
                      << gvDef << " -> " << gvFol << ") FwdVisPSNR=" << pFol << " dB\n";
            ok &= Check(gfFol > gfDef + 10.0 && gvFol > gvDef + 10.0 && pFol >= 45.0,
                        std::string(tag) + ": TwoSidedFoliage back-lit transmission or parity failed");
        }

        // Keep the same plane, mesh and sun direction for each pair.
        {
            auto& cache = renderer.GetCustomProgramCache();
            const char* standard = "materials/m52_standard.kiteasset";
            const char* leaf = "materials/m52_leaf.kiteasset";
            cache.SetPublishedMaterialGraph(standard, *BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kStandardPBR));
            cache.SetPublishedMaterialGraph(leaf, *BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kFoliage));
            auto record = [&](bool foliage, float control, float inactive) {
                RenderMaterialRecord m{};
                m.UseMaterialGraph = true;
                m.ContentRevision = ++nextRev;
                m.MaterialPath = foliage ? leaf : standard;
                m.GraphOverrides = {
                    {foliage ? "TwoSidedFoliage" : "Specular", RenderGraphOverrideType::Float, {control}},
                    {"Roughness", RenderGraphOverrideType::Float, {0.35f}}
                };
                if (foliage) {
                    m.GraphOverrides.push_back({"WindStrength", RenderGraphOverrideType::Float, {0.0f}});
                } else {
                    m.GraphOverrides.push_back({"BaseColor", RenderGraphOverrideType::Float3, {0.04f,0.04f,0.04f}});
                    for (auto field : {"HeightScale", "NormalStrength", "DetailNormalStrength", "POMSelfShadowStrength"})
                        m.GraphOverrides.push_back({field, RenderGraphOverrideType::Float, {inactive}});
                }
                return m;
            };
            for (auto mode : {GeometryVisibilityMode::CPUForward, GeometryVisibilityMode::VisibilityIndexed}) {
                auto capture = [&](bool foliage, float control, float inactive, float degrees, std::vector<uint32_t>& pixels) {
                    RenderWorld world{};
                    RenderMeshInstance inst{};
                    inst.EntityID = 670u; inst.StableUUID = 670ull;
                    const float a = glm::radians(degrees);
                    glm::vec3 eye{0, 4*std::cos(a), 4*std::sin(a)};
                    world.DirectionalLight = MakeSun({0,std::cos(a),-std::sin(a)}, 2.0f, 0.05f);
                    if (foliage) {
                        inst.WorldTransform = inst.PrevWorldTransform =
                            glm::rotate(glm::mat4(1), glm::radians(90.0f), glm::vec3(1,0,0));
                        eye = {0,0,4};
                        world.DirectionalLight = MakeSun({0,0.12f,-0.992f},4,0.05f);
                    }
                    world.EmplaceMeshInstance(inst, smallPlaneRec, record(foliage,control,inactive));
                    return renderView(world, eye, {}, mode, pixels) && pixels.size() == kW*kH;
                };
                std::vector<uint32_t> low, mid, high, inactive;
                auto center = [&](const auto& pixels) { return MeasureRegion(pixels,kW,72,72,120,120); };
                if (!capture(true,0,0,0,low) || !capture(true,1,0,0,high)) return false;
                const double dark = center(low).MeanGreen, lit = center(high).MeanGreen;
                std::cout << "[leaf] " << tag << " mode=" << int(mode) << " green=" << dark << " -> " << lit << "\n";
                ok &= Check(lit > dark + 10, "Graph foliage transmission did not respond to backlight");
                for (float angle : {10.f, 45.f, 65.f, 75.f, 82.f}) {
                    if (!capture(false,0,0,angle,low) || !capture(false,0.5f,0,angle,mid) ||
                        !capture(false,1,0,angle,high) || !capture(false,1,1,angle,inactive)) return false;
                    const auto l = center(low).MeanLuma, m = center(mid).MeanLuma, h = center(high).MeanLuma;
                    std::cout << "[plane] " << tag << " mode=" << int(mode) << " angle=" << angle
                              << " Y=" << l << "/" << m << "/" << h << " inactive=" << (high != inactive) << "\n";
                    ok &= Check(l < m && m < h && high == inactive, "Graph specular sweep or inactive feature changed");
                }
                auto pair = [&](bool swap, std::vector<uint32_t>& pixels) {
                    RenderWorld world{};
                    world.DirectionalLight = MakeSun({0,0.7f,-0.7f}, 3, 0.05f);
                    for (unsigned i=0; i<2; ++i) {
                        RenderMeshInstance inst{};
                        inst.EntityID = 680u+i; inst.StableUUID = 680ull+i;
                        inst.WorldTransform = inst.PrevWorldTransform = glm::scale(
                            glm::translate(glm::mat4(1), glm::vec3(i ? 1.f : -1.f, 0, 0)), glm::vec3(0.2f));
                        world.EmplaceMeshInstance(inst, smallPlaneRec, record(false, ((i != 0u) != swap) ? 1.f : 0.f, 0));
                    }
                    return renderView(world, {0,3,3}, {}, mode, pixels);
                };
                if (!pair(false,low) || !pair(true,high)) return false;
                auto left = [&](const auto& px) { return MeasureRegion(px,kW,54,82,88,110).MeanLuma; };
                auto right = [&](const auto& px) { return MeasureRegion(px,kW,104,82,138,110).MeanLuma; };
                std::cout << "[pair] " << tag << " left=" << left(low) << "/" << left(high)
                          << " right=" << right(low) << "/" << right(high) << "\n";
                ok &= Check(left(low) < left(high) && right(low) > right(high), "Shared mesh overrides leaked");
            }
            cache.ClearPublishedMaterialGraph(standard);
            cache.ClearPublishedMaterialGraph(leaf);
        }

        // Sample the same normal and AO fixtures through graph texture parameters.
        {
            auto& cache = renderer.GetCustomProgramCache();
            const auto* master = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kStandardPBR);
            for (bool flipped : {false,true}) {
                const char* path = flipped ? "materials/m52_flipped.kiteasset" : "materials/m52_maps.kiteasset";
                cache.SetPublishedMaterialGraph(path, MaterialGraph::ApplyStaticSwitchOverrides(*master,
                    {{"UseORMMap",true}, {"UseNormalMap",true}, {"FlipNormalY",flipped}}));
            }
            for (auto mode : {GeometryVisibilityMode::CPUForward, GeometryVisibilityMode::VisibilityIndexed}) {
                auto sample = [&](bool flip, float normal, float micro, float aa, bool frequency, std::vector<uint32_t>& out) {
                    RenderWorld world{};
                    world.DirectionalLight = normal == 0 ? MakeSun({0.985f,0.174f,0},3.5f,0.1f) :
                        frequency ? MakeSun({0,0.45f,-0.89f},5,0.1f) : MakeSun({0,0.35f,0.936f},3.2f,0.15f);
                    RenderMeshInstance inst{};
                    inst.EntityID = 690u; inst.StableUUID = 690ull;
                    RenderMaterialRecord m{};
                    m.UseMaterialGraph = true;
                    m.MaterialPath = flip ? "materials/m52_flipped.kiteasset" : "materials/m52_maps.kiteasset";
                    m.ContentRevision = ++nextRev;
                    m.ProceduralTextureOverrides = {{"NormalMap",frequency ? hfNormalTex : slopedNormalTex,nextRev},
                                                    {"ORMMap",lowAoOrmTex,nextRev}};
                    m.GraphOverrides = {{"NormalStrength",RenderGraphOverrideType::Float,{normal}},
                                        {"MicroShadowStrength",RenderGraphOverrideType::Float,{micro}},
                                        {"SpecularAAStrength",RenderGraphOverrideType::Float,{aa}},
                                        {"Roughness",RenderGraphOverrideType::Float,{frequency ? 0.17f : 1.f}},
                                        {"UVTiling",RenderGraphOverrideType::Float2,{4,4}}};
                    world.EmplaceMeshInstance(inst,planeRec,m);
                    return renderView(world,frequency ? glm::vec3(0,2.5f,5.5f) : glm::vec3(0,3,3.5f),{},mode,out)
                        && out.size() == kW*kH;
                };
                std::vector<uint32_t> a,b,c;
                auto mean = [&](const auto& px) { return MeasureRegion(px,kW,48,48,144,144).MeanLuma; };
                if (!sample(false,1,0,0,false,a) || !sample(true,1,0,0,false,b)) return false;
                const auto delta = std::abs(mean(a)-mean(b));
                if (!sample(false,0,0,0,false,a) || !sample(false,0,0.5f,0,false,b) ||
                    !sample(false,0,1,0,false,c)) return false;
                std::cout << "[maps] " << tag << " mode=" << int(mode) << " flip=" << delta
                          << " micro=" << mean(a) << "/" << mean(b) << "/" << mean(c) << "\n";
                ok &= Check(delta > 8 && mean(a) > mean(b) && mean(b) > mean(c), "Graph Normal Y or microshadow failed");
                if (!sample(false,1,0,0,true,a) || !sample(false,1,0,0.25f,true,b) ||
                    !sample(false,1,0,1,true,c)) return false;
                std::cout << "[aa] " << tag << " mode=" << int(mode) << " endpointPSNR=" << ComputePSNR(a,c) << "\n";
                ok &= Check(a != b && b != c && a != c, "Graph specular AA sweep failed");
            }
            cache.ClearPublishedMaterialGraph("materials/m52_flipped.kiteasset");
            cache.ClearPublishedMaterialGraph("materials/m52_maps.kiteasset");
        }

        // 6. POM PixelDepthOffset (SV_DepthLessEqual): recessed POM quad at y=0 exposes red ref quad at y=-0.05
        {
            const char* path = "materials/m52_pdo.kiteasset";
            const auto* master = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kStandardPBR);
            renderer.GetCustomProgramCache().SetPublishedMaterialGraph(path, MaterialGraph::ApplyStaticSwitchOverrides(
                *master, {{"EnableParallaxOcclusion",true}, {"EnablePOMPixelDepthOffset",true}}));
            auto renderPDO = [&](bool enablePdo, std::vector<uint32_t>& px, bool graph = false,
                                 GeometryVisibilityMode mode = GeometryVisibilityMode::CPUForward) {
                RHIMaterialDesc pomDesc{};
                pomDesc.Name = "M51POMPDO";
                pomDesc.TextureMode = TextureMode::SeparateMaps;
                pomDesc.ShadingModel = RHIShadingModel::TexturedPBR;
                pomDesc.BaseColor = { 0.25f, 0.25f, 0.25f, 1.0f };
                pomDesc.Roughness = 0.85f;
                pomDesc.ReliefMode = MaterialReliefMode::ParallaxOcclusion;
                pomDesc.UseHeightMap = true;
                pomDesc.HeightScale = 0.18f;
                pomDesc.ParallaxMinSteps = 8;
                pomDesc.ParallaxMaxSteps = 24;
                pomDesc.EnablePOMPixelDepthOffset = enablePdo;
                pomDesc.PixelDepthOffsetScale = 2.0f;
                auto pomMat = std::make_shared<RHIMaterial>(pomDesc);
                pomMat->SetAlbedoTexture(whiteTex);
                pomMat->SetHeightTexture(valleyHeightTex);

                RHIMaterialDesc refDesc{};
                refDesc.Name = "M51RedRef";
                refDesc.ShadingModel = RHIShadingModel::SolidColor;
                refDesc.BaseColor = { 0.0f, 0.0f, 0.0f, 1.0f };
                refDesc.EmissiveColor = { 0.95f, 0.0f, 0.0f };
                refDesc.EmissiveIntensity = 0.9f;
                auto refMat = std::make_shared<RHIMaterial>(refDesc);

                RenderWorld w{};
                w.DirectionalLight = MakeSun({ 0.4f, 0.85f, 0.3f }, 2.5f, 0.25f);

                RenderMeshInstance instA{}; instA.EntityID = 606u; instA.StableUUID = 606ull;
                RenderMaterialRecord rmatA{}; rmatA.RHIMaterialAsset = pomMat; rmatA.ContentRevision = ++nextRev;
                rmatA.AlbedoColor = pomDesc.BaseColor; rmatA.PatternMode = 5;
                if (graph) {
                    rmatA.RHIMaterialAsset.reset();
                    rmatA.UseMaterialGraph = true;
                    rmatA.MaterialPath = path;
                    rmatA.ProceduralTextureOverrides = {{"HeightMap",valleyHeightTex,nextRev}};
                    rmatA.GraphOverrides = {{"HeightScale", RenderGraphOverrideType::Float, {0.18f}},
                                            {"PixelDepthOffsetScale", RenderGraphOverrideType::Float, {enablePdo ? 2.f : 0.f}}};
                }
                w.EmplaceMeshInstance(instA, planeRec, rmatA);

                RenderMeshInstance instB{}; instB.EntityID = 607u; instB.StableUUID = 607ull;
                instB.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.05f, 0.0f));
                instB.PrevWorldTransform = instB.WorldTransform;
                RenderMaterialRecord rmatB{}; rmatB.RHIMaterialAsset = refMat; rmatB.ContentRevision = ++nextRev;
                rmatB.AlbedoColor = refDesc.BaseColor; rmatB.PatternMode = 3;
                w.EmplaceMeshInstance(instB, planeRec, rmatB);

                return renderView(w, { 0.0f, 3.5f, 2.5f }, { 0.0f, 0.0f, 0.0f }, mode, px);
            };
            std::vector<uint32_t> fOff, fOn;
            ok &= Check(renderPDO(false, fOff) && renderPDO(true, fOn),
                        std::string(tag) + ": POM PixelDepthOffset renders failed");
            const RegionMetrics mOff = MeasureRegion(fOff, kW, 48u, 48u, 144u, 144u);
            const RegionMetrics mOn = MeasureRegion(fOn, kW, 48u, 48u, 144u, 144u);
            const double rgOff = mOff.MeanRed - mOff.MeanGreen;
            const double rgOn = mOn.MeanRed - mOn.MeanGreen;
            std::cout << "[INFO] " << tag << " POM_PDO: (R-G) off=" << rgOff << " (R=" << mOff.MeanRed << ",G=" << mOff.MeanGreen
                      << ") -> on=" << rgOn << " (R=" << mOn.MeanRed << ",G=" << mOn.MeanGreen << ")\n";
            ok &= Check(rgOn > rgOff + 80.0,
                        std::string(tag) + ": POM PixelDepthOffset must push depth below y=-0.05 to expose red ref quad");
            if (!renderPDO(false,fOff,true) || !renderPDO(true,fOn,true)) return false;
            auto redness = [&](const auto& px) {
                auto region = MeasureRegion(px,kW,48,48,144,144);
                return region.MeanRed - region.MeanGreen;
            };
            std::cout << "[pdo] " << tag << " graph=" << redness(fOff) << "/" << redness(fOn) << "\n";
            ok &= Check(redness(fOn) > redness(fOff)+80, "Graph PDO must expose recessed reference");
            if (!renderPDO(false,fOff,true,GeometryVisibilityMode::VisibilityIndexed) ||
                !renderPDO(true,fOn,true,GeometryVisibilityMode::VisibilityIndexed)) return false;
            std::cout << "[pdo] " << tag << " visibility=" << redness(fOff) << "/" << redness(fOn) << "\n";
            ok &= Check(redness(fOn) > redness(fOff)+80, "Visibility view must route graph PDO to depth-writing raster");
            renderer.GetCustomProgramCache().ClearPublishedMaterialGraph(path);
        }

        const uint64_t valEnd = GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": Expected 0 RHI/NRI validation errors (got " + std::to_string(valEnd - valStart) + ")");
        return ok;
    }

    bool RunAllGPU() {
        const bool d3dOk = RunBackendGPUFidelity(RHIType::Direct3D12, "Direct3D12");
        const bool vkOk = RunBackendGPUFidelity(RHIType::Vulkan, "Vulkan");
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
        ok &= Check(TestSerializationAndContracts(), "TestSerializationAndContracts");
        ok &= Check(TestShadersAndMaterialGraphPDO(), "TestShadersAndMaterialGraphPDO");
    }
    if (runGpu) {
        ok &= Check(RunAllGPU(), "RunAllGPU");
    }
    if (!ok) {
        std::cerr << "[FAIL] KiteM51UEFidelityTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] KiteM51UEFidelityTests passed.\n";
    return 0;
}
