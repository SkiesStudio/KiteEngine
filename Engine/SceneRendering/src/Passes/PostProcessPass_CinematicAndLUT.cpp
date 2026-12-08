#include "PostProcessPassInternal.hpp"
#include <Kite/ColorGradingLUT.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIMaterial.hpp>

namespace Kite::Passes {
    using namespace RHI;

    bool PostProcessPass::InitDOF(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("DepthOfField.hlsl", shaderPath, shaderSource, "PostProcessPass::DOF")) return false;
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                m_DOFVertexShader, "PostProcessPass DOF VS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                m_DOFPixelShader, "PostProcessPass DOF PS")) {
            return false;
        }

        nri::RootDescriptorDesc rootDesc{};
        rootDesc.registerIndex = 0;
        rootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc ranges[3]{};
        ranges[0].baseRegisterIndex = 0;
        ranges[0].descriptorNum = 2; // t0: HDR color, t1: Depth
        ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        ranges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[1].baseRegisterIndex = 0;
        ranges[1].descriptorNum = 1; // s0: Linear
        ranges[1].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[2].baseRegisterIndex = 1;
        ranges[2].descriptorNum = 1; // s1: Point
        ranges[2].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[2].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[2].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc descSet{};
        descSet.registerSpace = 1;
        descSet.ranges = ranges;
        descSet.rangeNum = 3;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootDesc;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &descSet;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_DOFPipelineLayout.Init(layoutDesc)) return false;

        m_DOFPipelineSDR = GetOrCreateDOFPipeline(nri::Format::RGBA8_UNORM);
        m_DOFPipelineHDR = GetOrCreateDOFPipeline(nri::Format::RGBA16_SFLOAT);
        if (!m_DOFPipelineSDR || !m_DOFPipelineHDR) return false;

        if (!m_DOFLinearSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge)) ||
            !m_DOFPointSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize DOF samplers.");
            return false;
        }
        RHIDescriptorRingDesc dofRingDesc{};
        dofRingDesc.PoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(64, 16);
        dofRingDesc.MinSlots = 3;
        dofRingDesc.MaxSlots = 8;
        dofRingDesc.DebugName = "DOFDescriptorRing";
        return m_DOFDescriptorRing.Init(dofRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
            auto* set = pool.AllocateDescriptorSet(m_DOFPipelineLayout, 0);
            if (!set ||
                !pool.UpdateSampler(set, 1, 0, m_DOFLinearSampler.GetNative()) ||
                !pool.UpdateSampler(set, 2, 0, m_DOFPointSampler.GetNative())) {
                return false;
            }
            sets.push_back(set);
            return true;
        });
    }

    bool PostProcessPass::InitMotionBlur(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("MotionBlur.hlsl", shaderPath, shaderSource, "PostProcessPass::MotionBlur")) return false;
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                m_MotionBlurVertexShader, "PostProcessPass MotionBlur VS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                m_MotionBlurPixelShader, "PostProcessPass MotionBlur PS")) {
            return false;
        }

        nri::RootDescriptorDesc rootDesc{};
        rootDesc.registerIndex = 0;
        rootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc ranges[3]{};
        ranges[0].baseRegisterIndex = 0;
        ranges[0].descriptorNum = 3; // t0: HDR color, t1: Depth, t2: Velocity
        ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        ranges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[1].baseRegisterIndex = 0;
        ranges[1].descriptorNum = 1; // s0: Linear
        ranges[1].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[2].baseRegisterIndex = 1;
        ranges[2].descriptorNum = 1; // s1: Point
        ranges[2].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[2].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[2].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc descSet{};
        descSet.registerSpace = 1;
        descSet.ranges = ranges;
        descSet.rangeNum = 3;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootDesc;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &descSet;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_MotionBlurPipelineLayout.Init(layoutDesc)) return false;

        m_MotionBlurPipelineSDR = GetOrCreateMotionBlurPipeline(nri::Format::RGBA8_UNORM);
        m_MotionBlurPipelineHDR = GetOrCreateMotionBlurPipeline(nri::Format::RGBA16_SFLOAT);
        if (!m_MotionBlurPipelineSDR || !m_MotionBlurPipelineHDR) return false;

        if (!m_MotionBlurLinearSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge)) ||
            !m_MotionBlurPointSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize MotionBlur samplers.");
            return false;
        }
        RHIDescriptorRingDesc mbRingDesc{};
        mbRingDesc.PoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(64, 16);
        mbRingDesc.MinSlots = 3;
        mbRingDesc.MaxSlots = 8;
        mbRingDesc.DebugName = "MotionBlurDescriptorRing";
        return m_MotionBlurDescriptorRing.Init(mbRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
            auto* set = pool.AllocateDescriptorSet(m_MotionBlurPipelineLayout, 0);
            if (!set ||
                !pool.UpdateSampler(set, 1, 0, m_MotionBlurLinearSampler.GetNative()) ||
                !pool.UpdateSampler(set, 2, 0, m_MotionBlurPointSampler.GetNative())) {
                return false;
            }
            sets.push_back(set);
            return true;
        });
    }

    RHITexture* PostProcessPass::EnsureFallbackDOFTarget(uint32_t width, uint32_t height) {
        const uint32_t safeW = (std::max)(1u, width);
        const uint32_t safeH = (std::max)(1u, height);
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (!m_FallbackDOFTarget.IsValid() ||
            m_FallbackDOFTarget.GetWidth() != safeW ||
            m_FallbackDOFTarget.GetHeight() != safeH ||
            m_FallbackDOFTarget.GetHandle().Epoch != epoch) {
            m_FallbackDOFTarget.Shutdown();
            auto desc = RHITextureDesc::RenderTarget2D(safeW, safeH, RHITextureFormat::RGBA16_FLOAT, "PostProcess_FallbackDOF");
            if (!m_FallbackDOFTarget.Init(desc)) {
                return nullptr;
            }
        }
        return &m_FallbackDOFTarget;
    }

    RHITexture* PostProcessPass::EnsureFallbackMotionBlurTarget(uint32_t width, uint32_t height) {
        const uint32_t safeW = (std::max)(1u, width);
        const uint32_t safeH = (std::max)(1u, height);
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (!m_FallbackMotionBlurTarget.IsValid() ||
            m_FallbackMotionBlurTarget.GetWidth() != safeW ||
            m_FallbackMotionBlurTarget.GetHeight() != safeH ||
            m_FallbackMotionBlurTarget.GetHandle().Epoch != epoch) {
            m_FallbackMotionBlurTarget.Shutdown();
            auto desc = RHITextureDesc::RenderTarget2D(safeW, safeH, RHITextureFormat::RGBA16_FLOAT, "PostProcess_FallbackMotionBlur");
            if (!m_FallbackMotionBlurTarget.Init(desc)) {
                return nullptr;
            }
        }
        return &m_FallbackMotionBlurTarget;
    }

    bool PostProcessPass::PrepareTAADescriptors(nri::Descriptor* currentSRV,
                                                nri::Descriptor* depthSRV,
                                                nri::Descriptor* historyReadSRV,
                                                nri::Descriptor* velocitySRV,
                                                nri::Descriptor* reactiveSRV,
                                                nri::Descriptor* historyDepthSRV,
                                                nri::Descriptor* motionPrevDepthSRV) {
        if (!PrepareTAADescriptorSet()) {
            return false;
        }
        auto* pool = m_TAADescriptorRing.GetActivePool();
        auto* taaSet = m_TAADescriptorRing.GetActiveSet(0);
        if (!pool || !taaSet) return false;
        return pool->UpdateTexture(taaSet, 0, 0, currentSRV) &&
               pool->UpdateTexture(taaSet, 1, 0, depthSRV) &&
               pool->UpdateTexture(taaSet, 2, 0, historyReadSRV) &&
               pool->UpdateTexture(taaSet, 3, 0, velocitySRV) &&
               pool->UpdateTexture(taaSet, 4, 0, reactiveSRV) &&
               pool->UpdateTexture(taaSet, 5, 0, historyDepthSRV) &&
               pool->UpdateTexture(taaSet, 6, 0, motionPrevDepthSRV) &&
               pool->UpdateSampler(taaSet, 7, 0, m_TAALinearSampler.GetNative()) &&
               pool->UpdateSampler(taaSet, 8, 0, m_TAAPointSampler.GetNative());
    }

    nri::Pipeline* PostProcessPass::GetOrCreateBloomApplyPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_BloomApplyPipelineSDR) return m_BloomApplyPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_BloomApplyPipelineHDR) return m_BloomApplyPipelineHDR;
        if (!m_BloomApplyPipelineLayout.IsValid() || !m_BloomApplyVertexShader.IsValid() || !m_BloomApplyPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_BloomApplyPipelineLayout, m_BloomApplyVertexShader, m_BloomApplyPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* PostProcessPass::GetOrCreateTAAPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_TAAPipelineSDR) return m_TAAPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_TAAPipelineHDR) return m_TAAPipelineHDR;
        if (!m_TAAPipelineLayout.IsValid() || !m_TAAVertexShader.IsValid() || !m_TAAPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_TAAPipelineLayout, m_TAAVertexShader, m_TAAPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* PostProcessPass::GetOrCreateDOFPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_DOFPipelineSDR) return m_DOFPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_DOFPipelineHDR) return m_DOFPipelineHDR;
        if (!m_DOFPipelineLayout.IsValid() || !m_DOFVertexShader.IsValid() || !m_DOFPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_DOFPipelineLayout, m_DOFVertexShader, m_DOFPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* PostProcessPass::GetOrCreateMotionBlurPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_MotionBlurPipelineSDR) return m_MotionBlurPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_MotionBlurPipelineHDR) return m_MotionBlurPipelineHDR;
        if (!m_MotionBlurPipelineLayout.IsValid() || !m_MotionBlurVertexShader.IsValid() || !m_MotionBlurPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_MotionBlurPipelineLayout, m_MotionBlurVertexShader, m_MotionBlurPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* PostProcessPass::GetOrCreateToneMappingPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_ToneMappingPipelineSDR) return m_ToneMappingPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_ToneMappingPipelineHDR) return m_ToneMappingPipelineHDR;
        if (!m_ToneMappingPipelineLayout.IsValid() || !m_ToneMappingVertexShader.IsValid() || !m_ToneMappingPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_ToneMappingPipelineLayout, m_ToneMappingVertexShader, m_ToneMappingPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* PostProcessPass::GetOrCreateFXAAPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_FXAAPipelineSDR) return m_FXAAPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_FXAAPipelineHDR) return m_FXAAPipelineHDR;
        if (!m_FXAAPipelineLayout.IsValid() || !m_FXAAVertexShader.IsValid() || !m_FXAAPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_FXAAPipelineLayout, m_FXAAVertexShader, m_FXAAPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    RHIToneMappingConstants PostProcessPass::BuildToneMappingConstants(const SceneRenderSettings& settings,
                                                                       bool useAutoExposure,
                                                                       bool hasColorLUT) {
        RHIToneMappingConstants constants{};
        float baseExposure = (std::isfinite(settings.Exposure) && settings.Exposure > 0.0f)
            ? settings.Exposure : 1.0f;
        float evCompScale = std::exp2(std::clamp(
            std::isfinite(settings.ExposureCompensationEV) ? settings.ExposureCompensationEV : 0.0f,
            -8.0f, 8.0f));
        if (settings.UsePhysicalCameraExposure) {
            const float ev100 = ComputePhysicalCameraEV100(
                settings.CameraAperture, settings.CameraShutterSpeed, settings.CameraISO);
            baseExposure = ComputePhysicalExposureMultiplier(ev100, settings.ExposureCompensationEV);
            // If AutoExposure is also active, EV compensation will scale adapted exposure in shader;
            // if manual physical camera is active, baseExposure already includes ExposureCompensationEV.
            if (!useAutoExposure) {
                evCompScale = 1.0f;
            }
        } else if (!useAutoExposure && std::abs(settings.ExposureCompensationEV) <= 1e-4f) {
            evCompScale = 1.0f;
        }

        const int clampedMode = std::clamp(settings.ToneMappingMode, 0, kMaxToneMappingMode);
        const float safeGamma = (std::isfinite(settings.Gamma) && settings.Gamma > 0.0f) ? settings.Gamma : 2.2f;
        const float safeWhite = (std::isfinite(settings.WhitePoint) && settings.WhitePoint > 0.0f) ? settings.WhitePoint : 4.0f;
        constants.Params = glm::vec4(baseExposure, safeGamma, static_cast<float>(clampedMode), safeWhite);

        const float lutIntensity = hasColorLUT
            ? std::clamp(std::isfinite(settings.ColorLUTIntensity) ? settings.ColorLUTIntensity : 0.0f, 0.0f, 1.0f)
            : 0.0f;
        constants.ColorGrading = glm::vec4(
            std::clamp(std::isfinite(settings.ColorContrast) ? settings.ColorContrast : 1.0f, 0.25f, 2.5f),
            std::clamp(std::isfinite(settings.ColorSaturation) ? settings.ColorSaturation : 1.0f, 0.0f, 2.5f),
            std::clamp(std::isfinite(settings.VignetteIntensity) ? settings.VignetteIntensity : 0.0f, 0.0f, 1.0f),
            lutIntensity);

        constants.FlagsAndWhiteBalance = glm::vec4(
            useAutoExposure ? 1.0f : 0.0f,
            settings.AgXPunchy ? 1.0f : 0.0f,
            std::clamp(std::isfinite(settings.WhiteBalanceTemperature) ? settings.WhiteBalanceTemperature : 6500.0f, 2000.0f, 12000.0f),
            std::clamp(std::isfinite(settings.WhiteBalanceTint) ? settings.WhiteBalanceTint : 0.0f, -1.0f, 1.0f));

        constants.ColorLift = glm::vec4(
            glm::clamp(settings.ColorLift, glm::vec3(-0.5f), glm::vec3(0.5f)),
            evCompScale);
        constants.ColorGamma = glm::vec4(
            glm::clamp(settings.ColorGamma, glm::vec3(0.2f), glm::vec3(3.0f)),
            static_cast<float>(kCanonicalColorLUTSize));
        constants.ColorGain = glm::vec4(
            glm::clamp(settings.ColorGain, glm::vec3(0.0f), glm::vec3(4.0f)),
            settings.UseExactSRGBOETF ? 1.0f : 0.0f);
        constants.Reserved[0].x = static_cast<float>(static_cast<uint8_t>(settings.AtmoDebugView));
        return constants;
    }

    bool PostProcessPass::SetColorGradingLUTFromCubeText(std::string_view cubeText, std::string* outError) {
        ColorGradingLUTData parsed;
        std::string parseError;
        if (!ParseCubeLUTText(cubeText, parsed, &parseError)) {
            m_CustomColorLUT.Shutdown();
            m_HasProgrammaticColorLUT = false;
            m_LoadedColorLUTPath.clear();
            m_LastColorLUTDiagnostic = "color_lut_load_failed:" + parseError;
            KITE_CORE_WARN("PostProcessPass: {}", m_LastColorLUTDiagnostic);
            if (outError) *outError = parseError;
            return false;
        }
        std::vector<uint16_t> baked;
        if (!BakeColorGradingLUTToRGBA16F(parsed, baked, kCanonicalColorLUTSize)) {
            const std::string err = "Failed to resample .cube LUT to 32x32x32 RGBA16F";
            m_CustomColorLUT.Shutdown();
            m_HasProgrammaticColorLUT = false;
            m_LoadedColorLUTPath.clear();
            m_LastColorLUTDiagnostic = "color_lut_load_failed:" + err;
            if (outError) *outError = err;
            return false;
        }
        const auto lutDesc = RHITextureDesc::Volume3D(
            kCanonicalColorLUTSize, kCanonicalColorLUTSize, kCanonicalColorLUTSize,
            RHITextureFormat::RGBA16_FLOAT, "PostProcess_CustomColorLUT_32");
        RHITexture uploaded;
        if (!uploaded.Init(lutDesc) ||
            !uploaded.UploadVolume3D(baked.data(), baked.size() * sizeof(uint16_t), nri::StageBits::FRAGMENT_SHADER)) {
            const std::string err = "Failed to upload custom 3D Color LUT to GPU";
            m_CustomColorLUT.Shutdown();
            m_HasProgrammaticColorLUT = false;
            m_LoadedColorLUTPath.clear();
            m_LastColorLUTDiagnostic = "color_lut_load_failed:" + err;
            if (outError) *outError = err;
            return false;
        }
        m_CustomColorLUT = std::move(uploaded);
        m_HasProgrammaticColorLUT = true;
        m_LoadedColorLUTPath.clear();
        m_LastColorLUTDiagnostic.clear();
        if (outError) outError->clear();
        return true;
    }

    bool PostProcessPass::LoadColorGradingLUTFile(const std::filesystem::path& path, std::string* outError) {
        auto failLUT = [&](const std::string& errMsg) -> bool {
            m_CustomColorLUT.Shutdown();
            m_HasProgrammaticColorLUT = false;
            m_LastColorLUTDiagnostic = "color_lut_load_failed:" + errMsg;
            KITE_CORE_WARN("PostProcessPass: {}", m_LastColorLUTDiagnostic);
            if (outError) *outError = errMsg;
            return false;
        };

        if (path.empty()) {
            return failLUT("Empty color LUT path");
        }

        // Strict VFS fast-path: resolve pre-cooked 32x32x32 RGBA16F .kitetex from CookManifest or direct .kitetex file.
        {
            std::shared_ptr<const DecodedImage> cookedImg;
            ImageDecodeOptions opts{};
            opts.ForceFloat = true;
            opts.UsageHint = ImageUsageHint::ColorLUT_3D;
            ImageSourceData cookedData;
            if (TryLoadCookedTexture(path, opts, cookedData) && cookedData.Image) {
                cookedImg = std::move(cookedData.Image);
            } else {
                std::string extLower = PathToUtf8(path.extension());
                std::transform(extLower.begin(), extLower.end(), extLower.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                if (extLower == ".kitetex") {
                    const std::vector<uint8_t> rawKiteTex = FileSystem::ReadBinaryFile(path);
                    if (rawKiteTex.empty()) {
                        return failLUT("Missing cooked 3D Color LUT '" + PathToUtf8(path) + "'");
                    }
                    std::shared_ptr<DecodedImage> deserialized;
                    std::string deserErr;
                    if (!CookedTextureCodec::Deserialize(rawKiteTex, deserialized, &deserErr) || !deserialized) {
                        return failLUT(deserErr.empty() ? "Corrupt cooked 3D Color LUT .kitetex" : deserErr);
                    }
                    cookedImg = std::move(deserialized);
                }
            }

            if (cookedImg) {
                const size_t expectedBytes = static_cast<size_t>(kCanonicalColorLUTSize) *
                                             kCanonicalColorLUTSize * kCanonicalColorLUTSize * 8u;
                if (!cookedImg->IsVolume3D ||
                    cookedImg->EffectiveFormat() != CookedPixelFormat::RGBA16_FLOAT ||
                    cookedImg->Mips.empty() ||
                    cookedImg->Mips[0].Width != kCanonicalColorLUTSize ||
                    cookedImg->Mips[0].Height != kCanonicalColorLUTSize ||
                    cookedImg->Mips[0].Depth != kCanonicalColorLUTSize ||
                    cookedImg->Mips[0].Pixels.size() != expectedBytes) {
                    return failLUT("Cooked 3D Color LUT must be 32x32x32 RGBA16_FLOAT");
                }
                const auto lutDesc = RHITextureDesc::Volume3D(
                    kCanonicalColorLUTSize, kCanonicalColorLUTSize, kCanonicalColorLUTSize,
                    RHITextureFormat::RGBA16_FLOAT, "PostProcess_CustomColorLUT_32");
                RHITexture uploaded;
                if (!uploaded.Init(lutDesc) ||
                    !uploaded.UploadVolume3D(cookedImg->Mips[0].Pixels.data(), cookedImg->Mips[0].Pixels.size(), nri::StageBits::FRAGMENT_SHADER)) {
                    return failLUT("Failed to upload cooked 3D Color LUT to GPU");
                }
                m_CustomColorLUT = std::move(uploaded);
                m_HasProgrammaticColorLUT = false;
                m_LoadedColorLUTPath = PathToUtf8(path);
                m_LastColorLUTDiagnostic.clear();
                if (outError) outError->clear();
                return true;
            }
        }

        ColorGradingLUTData parsed;
        std::string loadError;
        if (!LoadCubeLUTFile(path, parsed, &loadError)) {
            return failLUT(loadError);
        }
        std::vector<uint16_t> baked;
        if (!BakeColorGradingLUTToRGBA16F(parsed, baked, kCanonicalColorLUTSize)) {
            return failLUT("Failed to resample .cube LUT to 32x32x32 RGBA16F");
        }
        const auto lutDesc = RHITextureDesc::Volume3D(
            kCanonicalColorLUTSize, kCanonicalColorLUTSize, kCanonicalColorLUTSize,
            RHITextureFormat::RGBA16_FLOAT, "PostProcess_CustomColorLUT_32");
        RHITexture uploaded;
        if (!uploaded.Init(lutDesc) ||
            !uploaded.UploadVolume3D(baked.data(), baked.size() * sizeof(uint16_t), nri::StageBits::FRAGMENT_SHADER)) {
            return failLUT("Failed to upload custom 3D Color LUT to GPU");
        }
        m_CustomColorLUT = std::move(uploaded);
        m_HasProgrammaticColorLUT = false;
        m_LoadedColorLUTPath = PathToUtf8(path);
        m_LastColorLUTDiagnostic.clear();
        if (outError) outError->clear();
        return true;
    }

    bool PostProcessPass::SyncColorGradingLUT(const std::string& path) {
        if (path.empty()) {
            if (!m_HasProgrammaticColorLUT && !m_LoadedColorLUTPath.empty()) {
                m_CustomColorLUT.Shutdown();
                m_LoadedColorLUTPath.clear();
                m_LastColorLUTDiagnostic.clear();
            }
            return true;
        }
        if (path == m_LoadedColorLUTPath && !m_HasProgrammaticColorLUT) {
            return m_CustomColorLUT.IsValid();
        }
        m_LoadedColorLUTPath = path;
        m_HasProgrammaticColorLUT = false;
        return LoadColorGradingLUTFile(path, nullptr);
    }

    void PostProcessPass::ClearColorGradingLUT() {
        m_CustomColorLUT.Shutdown();
        m_LoadedColorLUTPath.clear();
        m_LastColorLUTDiagnostic.clear();
        m_HasProgrammaticColorLUT = false;
    }

    nri::Descriptor* PostProcessPass::GetActiveColorLUTSRV() const {
        if (m_CustomColorLUT.IsValid() && m_CustomColorLUT.GetSRV()) {
            return m_CustomColorLUT.GetSRV();
        }
        return m_IdentityColorLUT.IsValid() ? m_IdentityColorLUT.GetSRV() : nullptr;
    }

    bool PostProcessPass::RenderToneMapping(RHICommandBuffer& cmd,
                                            nri::Descriptor* inputHDR_SRV,
                                            nri::Texture* outputTarget,
                                            nri::Descriptor* outputRTV,
                                            uint32_t width, uint32_t height,
                                            nri::Format outFormat,
                                            const RHIToneMappingConstants& constants,
                                            RHIBuffer* frameConstants,
                                            nri::Descriptor* exposureSRV,
                                            nri::Descriptor* colorLUTSRV,
                                            nri::Descriptor* atmoTransSRV,
                                            nri::Descriptor* atmoSkyViewSRV,
                                            nri::Descriptor* atmoAerialSRV,
                                            nri::Descriptor* atmoIBLCubeSRV) {
        if (!IsInitialized() || !inputHDR_SRV || !outputTarget || !outputRTV || width == 0 || height == 0) return false;

        auto* constantBuffer = frameConstants ? frameConstants : m_ToneMappingConstantRing.AcquireIdle();
        if (!constantBuffer || !constantBuffer->UpdateData(&constants, sizeof(RHIToneMappingConstants)) ||
            !m_ToneMappingDescriptorRing.EnsureIdleSlot(false)) {
            return false;
        }
        auto* tonePool = m_ToneMappingDescriptorRing.GetActivePool();
        auto* toneSet = m_ToneMappingDescriptorRing.GetActiveSet(0);
        nri::Descriptor* activeLUT = colorLUTSRV ? colorLUTSRV : GetActiveColorLUTSRV();
        auto fallback2D = m_AtmoFallback2D ? m_AtmoFallback2D : RHIMaterial::GetDefaultWhiteTexture();
        auto fallback3D = m_AtmoFallback3D ? m_AtmoFallback3D : RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        auto fallbackCube = m_AtmoFallbackCube ? m_AtmoFallbackCube : RHIMaterial::GetDefaultIrradianceCubemap();
        nri::Descriptor* safeTrans = atmoTransSRV ? atmoTransSRV : (fallback2D ? fallback2D->GetSRV() : inputHDR_SRV);
        nri::Descriptor* safeSkyView = atmoSkyViewSRV ? atmoSkyViewSRV : (fallback2D ? fallback2D->GetSRV() : inputHDR_SRV);
        nri::Descriptor* safeAerial = atmoAerialSRV ? atmoAerialSRV : (fallback3D ? fallback3D->GetSRV() : activeLUT);
        nri::Descriptor* safeIBLCube = atmoIBLCubeSRV ? atmoIBLCubeSRV : (fallbackCube ? fallbackCube->GetSRV() : nullptr);
        if (!tonePool || !tonePool->IsValid() || !toneSet || !activeLUT ||
            !safeTrans || !safeSkyView || !safeAerial || !safeIBLCube) {
            KITE_CORE_ERROR("PostProcessPass::RenderToneMapping: missing descriptor resources "
                            "(pool={}, set={}, lut={}, t3={}, t4={}, t5={}, t6={})",
                            tonePool != nullptr, toneSet != nullptr, activeLUT != nullptr,
                            safeTrans != nullptr, safeSkyView != nullptr, safeAerial != nullptr, safeIBLCube != nullptr);
            return false;
        }
        if (!tonePool->UpdateTexture(toneSet, 0, 0, inputHDR_SRV) ||
            !tonePool->UpdateTexture(toneSet, 0, 1, exposureSRV ? exposureSRV : inputHDR_SRV) ||
            !tonePool->UpdateTexture(toneSet, 0, 2, activeLUT)) {
            KITE_CORE_ERROR("PostProcessPass::RenderToneMapping: failed updating base t0..t2 descriptors");
            return false;
        }
        if (!tonePool->UpdateTextureRange(toneSet, 0, 3, { safeTrans, safeSkyView, safeAerial, safeIBLCube })) {
            KITE_CORE_ERROR("PostProcessPass::RenderToneMapping: failed updating t3..t6 atmo LUT descriptors");
            return false;
        }
        if (m_ToneMappingSampler.IsValid() &&
            !tonePool->UpdateSampler(toneSet, 1, 0, m_ToneMappingSampler.GetNative())) {
            return false;
        }

        nri::Pipeline* activePipeline = GetOrCreateToneMappingPipeline(outFormat);
        if (!activePipeline) return false;

        if (!RHIDevice::Get().GetResources().HasAccessValidator(cmd.GetNative())) {
            cmd.TransitionTexture(outputTarget, RHIResourceLayout::ShaderResource, RHIResourceLayout::ColorAttachment);
        }

        nri::AttachmentDesc colorAttachment{};
        colorAttachment.descriptor = outputRTV;
        colorAttachment.loadOp = nri::LoadOp::CLEAR;
        colorAttachment.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc renderingDesc{};
        renderingDesc.colors = &colorAttachment;
        renderingDesc.colorNum = 1;
        cmd.BeginRendering(renderingDesc);

        cmd.SetViewport({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
        cmd.SetScissor({0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height)});
        cmd.SetPipeline(activePipeline);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_ToneMappingPipelineLayout);
        if (constantBuffer->IsValid() && constantBuffer->GetCBV()) {
            cmd.SetRootDescriptor(0, constantBuffer->GetCBV());
        }
        tonePool->Bind(cmd.GetNative());
        RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, toneSet);
        cmd.Draw(3, 1, 0, 0);
        cmd.EndRendering();

        if (!RHIDevice::Get().GetResources().HasAccessValidator(cmd.GetNative())) {
            cmd.TransitionTexture(outputTarget, RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
        }
        return cmd.IsRecording();
    }

    bool PostProcessPass::RenderFXAA(RHICommandBuffer& cmd,
                                     nri::Descriptor* inputSRV,
                                     nri::Texture* outputTarget,
                                     nri::Descriptor* outputRTV,
                                     uint32_t width, uint32_t height,
                                     nri::Format outFormat,
                                     const RHIFXAAConstants& constants,
                                     nri::Descriptor* depthSRV,
                                     RHIBuffer* frameConstants) {
        if (!IsInitialized() || !inputSRV || !outputTarget || !outputRTV || width == 0 || height == 0) return false;

        auto* constantBuffer = frameConstants ? frameConstants : m_FXAAConstantRing.AcquireIdle();
        if (!constantBuffer || !constantBuffer->UpdateData(&constants, sizeof(RHIFXAAConstants)) ||
            !m_FXAADescriptorRing.EnsureIdleSlot(false)) {
            return false;
        }
        auto* fxaaPool = m_FXAADescriptorRing.GetActivePool();
        auto* fxaaSet = m_FXAADescriptorRing.GetActiveSet(0);
        if (!fxaaPool || !fxaaPool->IsValid() || !fxaaSet) {
            return false;
        }
        if (!fxaaPool->UpdateTexture(fxaaSet, 0, 0, inputSRV) ||
            !fxaaPool->UpdateTexture(fxaaSet, 1, 0,
                depthSRV ? depthSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV())) {
            return false;
        }
        if (m_FXAASampler.IsValid() &&
            !fxaaPool->UpdateSampler(fxaaSet, 2, 0, m_FXAASampler.GetNative())) {
            return false;
        }

        nri::Pipeline* activePipeline = GetOrCreateFXAAPipeline(outFormat);
        if (!activePipeline) return false;

        if (!RHIDevice::Get().GetResources().HasAccessValidator(cmd.GetNative())) {
            cmd.TransitionTexture(outputTarget, RHIResourceLayout::ShaderResource, RHIResourceLayout::ColorAttachment);
        }

        nri::AttachmentDesc colorAttachment{};
        colorAttachment.descriptor = outputRTV;
        colorAttachment.loadOp = nri::LoadOp::CLEAR;
        colorAttachment.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc renderingDesc{};
        renderingDesc.colors = &colorAttachment;
        renderingDesc.colorNum = 1;
        cmd.BeginRendering(renderingDesc);

        cmd.SetViewport({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
        cmd.SetScissor({0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height)});
        cmd.SetPipeline(activePipeline);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_FXAAPipelineLayout);
        if (constantBuffer->IsValid() && constantBuffer->GetCBV()) {
            cmd.SetRootDescriptor(0, constantBuffer->GetCBV());
        }
        fxaaPool->Bind(cmd.GetNative());
        RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, fxaaSet);
        cmd.Draw(3, 1, 0, 0);
        cmd.EndRendering();

        if (!RHIDevice::Get().GetResources().HasAccessValidator(cmd.GetNative())) {
            cmd.TransitionTexture(outputTarget, RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
        }
        return cmd.IsRecording();
    }

} // namespace Kite::Passes
