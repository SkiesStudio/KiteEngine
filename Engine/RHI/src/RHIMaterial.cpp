#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/Log.hpp>

namespace Kite::RHI {

    static std::shared_ptr<RHITexture> s_DefaultWhite;
    static std::shared_ptr<RHITexture> s_DefaultWhiteArray;
    static std::shared_ptr<RHITexture> s_DefaultFlatNormal;
    static std::shared_ptr<RHITexture> s_DefaultFlatNormalArray;
    static std::shared_ptr<RHITexture> s_DefaultRoughness;
    static std::shared_ptr<RHITexture> s_DefaultBlack;
    static std::shared_ptr<RHITexture> s_DefaultTransparentBlack;
    static std::shared_ptr<RHITexture> s_DefaultIrradianceCubemap;
    static std::shared_ptr<RHITexture> s_DefaultPrefilterCubemap;
    static std::shared_ptr<RHITexture> s_DefaultBRDFLUT;
    static std::shared_ptr<RHITexture> s_DefaultEmptyFroxelVolume;

    // All fallback subresources must contain defined pixels, including cube faces
    // and every prefilter mip; allocating an image alone leaves undefined data.
    static bool FillFallback(const std::shared_ptr<RHITexture>& texture, std::array<uint8_t, 4> color) {
        if (!texture || !texture->IsValid()) return false;
        const auto& desc = texture->GetDesc();
        std::vector<std::vector<uint8_t>> pixels;
        std::vector<nri::TextureSubresourceUploadDesc> subresources;
        const uint32_t count = desc.ArrayLayers * desc.MipLevels;
        pixels.reserve(count);
        subresources.reserve(count);
        for (uint32_t layer = 0; layer < desc.ArrayLayers; ++layer) {
            for (uint32_t mip = 0; mip < desc.MipLevels; ++mip) {
                uint32_t width = (std::max)(1u, desc.Width >> mip);
                uint32_t height = (std::max)(1u, desc.Height >> mip);
                pixels.emplace_back(static_cast<size_t>(width) * height * 4);
                auto& data = pixels.back();
                for (size_t i = 0; i < data.size(); i += 4) std::copy(color.begin(), color.end(), data.begin()+i);
                nri::TextureSubresourceUploadDesc subresource{};
                subresource.slices = data.data();
                subresource.sliceNum = 1;
                subresource.rowPitch = width * 4;
                subresource.slicePitch = width * height * 4;
                subresources.push_back(subresource);
            }
        }
        auto& device = RHIDevice::Get();
        nri::TextureUploadDesc upload{};
        upload.subresources = subresources.data();
        upload.texture = texture->GetNative();
        upload.planes = nri::PlaneBits::COLOR;
        upload.after.access = nri::AccessBits::SHADER_RESOURCE;
        upload.after.layout = nri::Layout::SHADER_RESOURCE;
        upload.after.stages = nri::StageBits::FRAGMENT_SHADER;
        const auto& helper = device.GetNRIHelper();
        if (!device.GetGraphicsQueue() || !helper.UploadData || device.UploadData(&upload, 1, nullptr, 0) != nri::Result::SUCCESS)
        {
            KITE_CORE_ERROR("Could not initialize material fallback texture {0}", desc.DebugName);
            return false;
        }
        return true;
    }

    RHIMaterial::RHIMaterial(const std::string& name) {
        m_Desc.Name = name;
    }

    RHIMaterial::RHIMaterial(const RHIMaterialDesc& desc)
        : m_Desc(desc) {
    }

    void RHIMaterial::SetTexture(RHITextureSlot slot, const std::shared_ptr<RHITexture>& texture, const std::string& path) {
        auto index = static_cast<size_t>(slot);
        if (index >= m_Textures.size()) return;

        m_Textures[index] = texture;
        switch (slot) {
            case RHITextureSlot::AnisotropyFlow: m_Desc.AnisotropyFlowPath = path; break;
            case RHITextureSlot::DetailNormal: m_Desc.DetailNormalPath = path; break;
            case RHITextureSlot::DetailMask: m_Desc.DetailMaskPath = path; break;
            case RHITextureSlot::Clearcoat: m_Desc.ClearcoatPath = path; break;
            case RHITextureSlot::Albedo:    m_Desc.AlbedoPath = path; break;
            case RHITextureSlot::Normal:    m_Desc.NormalPath = path; break;
            case RHITextureSlot::Roughness: m_Desc.RoughnessPath = path; break;
            case RHITextureSlot::Metallic:  m_Desc.MetallicPath = path; break;
            case RHITextureSlot::AO:        m_Desc.AOPath = path; break;
            case RHITextureSlot::Emissive:  m_Desc.EmissivePath = path; break;
            case RHITextureSlot::Height:    m_Desc.HeightPath = path; m_Desc.UseHeightMap = !path.empty() || texture != nullptr; break;
            default: break;
        }

        if (texture != nullptr) {
            m_Desc.ShadingModel = (m_Desc.TextureMode == TextureMode::PackedORM)
                ? RHIShadingModel::PackedORMTexturedPBR
                : RHIShadingModel::TexturedPBR;
        }
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetTexture(RHITextureSlot slot) const {
        auto index = static_cast<size_t>(slot);
        if (index < m_Textures.size() && m_Textures[index] != nullptr) {
            return m_Textures[index];
        }

        return GetFallbackTexture(slot);
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetFallbackTexture(RHITextureSlot slot) {
        switch (slot) {
            case RHITextureSlot::DetailNormal: return GetDefaultFlatNormalTexture();

            case RHITextureSlot::Albedo:    return GetDefaultWhiteTexture();
            case RHITextureSlot::Normal:    return GetDefaultFlatNormalTexture();
            case RHITextureSlot::Roughness: return GetDefaultRoughnessTexture();
            case RHITextureSlot::Metallic:  return GetDefaultBlackTexture();
            case RHITextureSlot::AO:        return GetDefaultWhiteTexture();
            case RHITextureSlot::Emissive:  return GetDefaultBlackTexture();
            case RHITextureSlot::Height:    return GetDefaultRoughnessTexture();
            default:                        return GetDefaultWhiteTexture();
        }
    }

    bool RHIMaterial::HasTexture(RHITextureSlot slot) const {
        auto index = static_cast<size_t>(slot);
        return (index < m_Textures.size() && m_Textures[index] != nullptr);
    }

    const std::string& RHIMaterial::GetTexturePath(RHITextureSlot slot) const {
        switch (slot) {
            case RHITextureSlot::AnisotropyFlow: return m_Desc.AnisotropyFlowPath;
            case RHITextureSlot::DetailNormal: return m_Desc.DetailNormalPath;
            case RHITextureSlot::DetailMask: return m_Desc.DetailMaskPath;
            case RHITextureSlot::Clearcoat: return m_Desc.ClearcoatPath;
            case RHITextureSlot::Albedo:    return m_Desc.AlbedoPath;
            case RHITextureSlot::Normal:    return m_Desc.NormalPath;
            case RHITextureSlot::Roughness: return m_Desc.RoughnessPath;
            case RHITextureSlot::Metallic:  return m_Desc.MetallicPath;
            case RHITextureSlot::AO:        return m_Desc.AOPath;
            case RHITextureSlot::Emissive:  return m_Desc.EmissivePath;
            case RHITextureSlot::Height:    return m_Desc.HeightPath;
            default: {
                static std::string empty;
                return empty;
            }
        }
    }

    void RHIMaterial::ApplyToPushConstants(RHIObjectPushConstants& pushConsts) const {
        pushConsts.ColorPrimary = m_Desc.BaseColor;
        pushConsts.ColorSecondary = glm::vec4(m_Desc.EmissiveColor, m_Desc.EmissiveIntensity);
        float shadingModelVal = static_cast<float>(m_Desc.ShadingModel);
        float surfaceTypeVal = static_cast<float>(m_Desc.SurfaceType);
        if (m_Desc.TextureMode == Kite::TextureMode::PackedORM) {
            shadingModelVal = static_cast<float>(RHIShadingModel::PackedORMTexturedPBR);
        }
        pushConsts.Params = glm::vec4(m_Desc.UVScale.x,
                                      shadingModelVal,
                                      m_Desc.Roughness,
                                      m_Desc.Metallic);
        pushConsts.MaterialExtra = glm::vec4(m_Desc.UVOffset, m_Desc.AlphaCutoff, surfaceTypeVal);

    }

    RHIMaterialConstants RHIMaterial::BuildConstants() const {
        RHIMaterialConstants data;
        data.Refraction = glm::vec4(std::clamp(m_Desc.RefractionStrength,0.0f,1.0f),std::clamp(m_Desc.RefractionIOR,1.0f,3.0f),std::max(0.0f,m_Desc.RefractionThickness),m_Desc.RefractionEnabled?1.0f:0.0f);
        data.RefractionTint = glm::clamp(m_Desc.RefractionTint, glm::vec3(0), glm::vec3(1));
        const float clampedSpec = MaterialParameterBounds::ClampFinite(
            m_Desc.Specular, MaterialParameterBounds::MinSpecular,
            MaterialParameterBounds::MaxSpecular, MaterialParameterBounds::DefaultSpecular);
        const float clampedMicroShadow = MaterialParameterBounds::ClampFinite(
            m_Desc.MicroShadowStrength, MaterialParameterBounds::MinMicroShadowStrength,
            MaterialParameterBounds::MaxMicroShadowStrength, MaterialParameterBounds::DefaultMicroShadowStrength);
        const float clampedSpecAA = MaterialParameterBounds::ClampFinite(
            m_Desc.SpecularAAStrength, MaterialParameterBounds::MinSpecularAAStrength,
            MaterialParameterBounds::MaxSpecularAAStrength, MaterialParameterBounds::DefaultSpecularAAStrength);
        const float clampedPdoScale = MaterialParameterBounds::ClampFinite(
            m_Desc.PixelDepthOffsetScale, MaterialParameterBounds::MinPixelDepthOffsetScale,
            MaterialParameterBounds::MaxPixelDepthOffsetScale, MaterialParameterBounds::DefaultPixelDepthOffsetScale);
        data.PackedFidelityParams = PackMaterialFidelityParams(clampedSpec, clampedMicroShadow, clampedSpecAA, clampedPdoScale);
        data.DetailUVTransform=glm::vec4(m_Desc.DetailUVScale,m_Desc.DetailUVOffset);
        data.DetailParameters = glm::vec4(
            m_Desc.DetailNormalStrength,
            MaterialParameterBounds::ClampFinite(
                m_Desc.HeightScale, MaterialParameterBounds::MinHeightScale,
                MaterialParameterBounds::MaxHeightScale, MaterialParameterBounds::DefaultHeightScale),
            MaterialParameterBounds::ClampFinite(
                m_Desc.ParallaxReferencePlane, MaterialParameterBounds::MinParallaxReferencePlane,
                MaterialParameterBounds::MaxParallaxReferencePlane, MaterialParameterBounds::DefaultParallaxReferencePlane),
            MaterialParameterBounds::ClampFinite(
                m_Desc.POMSelfShadowStrength, MaterialParameterBounds::MinPOMSelfShadowStrength,
                MaterialParameterBounds::MaxPOMSelfShadowStrength, MaterialParameterBounds::DefaultPOMSelfShadowStrength));
        data.UVTransform = glm::vec4(m_Desc.UVScale, m_Desc.UVOffset);
        data.Surface = glm::vec4(m_Desc.NormalStrength, m_Desc.AO,
            m_Desc.EnableSpecularHighlights ? 1.0f : 0.0f, m_Desc.EnableEnvironmentReflections ? 1.0f : 0.0f);
        data.CoatAnisotropy = glm::vec4(m_Desc.ClearcoatStrength, m_Desc.ClearcoatRoughness,
            m_Desc.AnisotropyStrength, m_Desc.AnisotropyRotation);
        if (m_Desc.SheenEnabled) {
            data.Sheen = glm::vec4(glm::clamp(m_Desc.SheenColor, glm::vec3(0.0f), glm::vec3(1.0f)), std::clamp(m_Desc.SheenRoughness, 0.01f, 1.0f));
        } else {
            data.Sheen = glm::vec4(0.0f, 0.0f, 0.0f, -1.0f);
        }
        if (m_Desc.SubsurfaceEnabled) {
            data.Subsurface = glm::vec4(glm::clamp(m_Desc.SubsurfaceColor, glm::vec3(0.0f), glm::vec3(1.0f)), std::clamp(m_Desc.SubsurfaceRadius, 0.0f, 16.0f));
        } else {
            data.Subsurface = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        data.Absorption = glm::vec4(
            m_Desc.AbsorptionEnabled ? glm::max(glm::vec3(0.0f), m_Desc.AbsorptionColor) : glm::vec3(0.0f),
            (m_Desc.AbsorptionEnabled || m_Desc.RefractionEnabled) ? std::clamp(m_Desc.Dispersion, 0.0f, 1.0f) : 0.0f);
        for (uint32_t i = 0; i < static_cast<uint32_t>(RHITextureSlot::Count); ++i) {
            if ((m_Desc.TextureEnableMask & (1u << i)) && (!GetTexturePath(static_cast<RHITextureSlot>(i)).empty() || HasTexture(static_cast<RHITextureSlot>(i))))
                data.Flags.x |= 1u << i;
        }
        if (m_Desc.TextureMode == Kite::TextureMode::PackedORM) {
            data.Flags.x &= ~(1u << 2);
            if (m_Desc.UseORMMap && (!m_Desc.ORMPath.empty() || HasTexture(RHITextureSlot::Roughness))) {
                data.Flags.x |= 1u << 2;
            }
        }
        const bool hasHeightTex = (data.Flags.x & (1u << static_cast<uint32_t>(RHITextureSlot::Height))) != 0u;
        const bool packOrmHeight = m_Desc.PackORMHeightInAlpha ||
            (m_Desc.TextureMode == Kite::TextureMode::PackedORM && m_Desc.UseORMMap &&
             (!m_Desc.ORMPath.empty() || HasTexture(RHITextureSlot::Roughness)));
        const bool usePomShadow = m_Desc.POMSelfShadowStrength > 1e-4f;
        data.Flags.y = 1u;
        data.Flags.z = PackMaterialReliefMeta(
            static_cast<uint32_t>(m_Desc.ReliefMode),
            static_cast<uint32_t>(m_Desc.ParallaxMinSteps),
            static_cast<uint32_t>(m_Desc.ParallaxMaxSteps),
            hasHeightTex,
            packOrmHeight,
            usePomShadow,
            m_Desc.FlipNormalY,
            m_Desc.EnablePOMPixelDepthOffset,
            clampedMicroShadow > 1e-4f,
            clampedSpecAA > 1e-4f,
            m_Desc.MaterialShadingModel == Kite::MaterialShadingModel::TwoSidedFoliage,
            false,
            true);
        const float clampedDispMag = MaterialParameterBounds::ClampFinite(
            m_Desc.DisplacementMagnitude, MaterialParameterBounds::MinDisplacementMagnitude,
            MaterialParameterBounds::MaxDisplacementMagnitude, MaterialParameterBounds::DefaultDisplacementMagnitude);
        data.Flags.w = FloatToRawUint(clampedDispMag);
        data.RefractionFrame.w = MaterialParameterBounds::ClampFinite(
            m_Desc.DisplacementCenter, MaterialParameterBounds::MinDisplacementCenter,
            MaterialParameterBounds::MaxDisplacementCenter, MaterialParameterBounds::DefaultDisplacementCenter);
        return data;
    }

    static std::shared_ptr<RHITexture> DefaultTexture(std::shared_ptr<RHITexture>& cached,
        const RHITextureDesc& desc, std::array<uint8_t, 4> color) {
        if (!RHIDevice::Get().CanCreateResources()) return {};
        if (cached && cached->IsValid()) return cached;
        auto candidate = std::make_shared<RHITexture>();
        if (!candidate->Init(desc) || !FillFallback(candidate, color)) return {};
        cached = std::move(candidate);
        return cached;
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultWhiteTexture() {
        RHITextureDesc desc; desc.Width = desc.Height = 1;
        desc.Format = RHITextureFormat::RGBA8_UNORM; desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = "RHIDefault_White_1x1";
        return DefaultTexture(s_DefaultWhite, desc, {255, 255, 255, 255});
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultWhiteTexture2DArray() {
        const auto desc = RHITextureDesc::Texture2DArray(1, 1, 1, 1, RHITextureFormat::RGBA8_UNORM, "RHIDefault_White_1x1x1");
        return DefaultTexture(s_DefaultWhiteArray, desc, {255, 255, 255, 255});
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultFlatNormalTexture() {
        RHITextureDesc desc; desc.Width = desc.Height = 1;
        desc.Format = RHITextureFormat::RGBA8_UNORM; desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = "RHIDefault_FlatNormal_1x1";
        return DefaultTexture(s_DefaultFlatNormal, desc, {128, 128, 255, 255});
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultFlatNormalTexture2DArray() {
        const auto desc = RHITextureDesc::Texture2DArray(1, 1, 1, 1, RHITextureFormat::RGBA8_UNORM, "RHIDefault_FlatNormal_1x1x1");
        return DefaultTexture(s_DefaultFlatNormalArray, desc, {128, 128, 255, 255});
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultRoughnessTexture() {
        RHITextureDesc desc; desc.Width = desc.Height = 1;
        desc.Format = RHITextureFormat::RGBA8_UNORM; desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = "RHIDefault_Roughness_1x1";
        return DefaultTexture(s_DefaultRoughness, desc, {128, 128, 128, 255});
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultBlackTexture() {
        RHITextureDesc desc; desc.Width = desc.Height = 1;
        desc.Format = RHITextureFormat::RGBA8_UNORM; desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = "RHIDefault_Black_1x1";
        return DefaultTexture(s_DefaultBlack, desc, {0, 0, 0, 255});
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultTransparentBlackTexture() {
        RHITextureDesc desc; desc.Width = desc.Height = 1;
        desc.Format = RHITextureFormat::RGBA8_UNORM; desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = "RHIDefault_TransparentBlack_1x1";
        return DefaultTexture(s_DefaultTransparentBlack, desc, {0, 0, 0, 0});
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultIrradianceCubemap() {
        const auto desc = RHITextureDesc::Cubemap(16, 1, RHITextureFormat::RGBA8_UNORM, "RHIDefault_Irradiance_Cubemap");
        return DefaultTexture(s_DefaultIrradianceCubemap, desc, {128, 128, 128, 255});
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultPrefilterCubemap() {
        const auto desc = RHITextureDesc::Cubemap(16, 5, RHITextureFormat::RGBA8_UNORM, "RHIDefault_Prefilter_Cubemap");
        return DefaultTexture(s_DefaultPrefilterCubemap, desc, {128, 128, 128, 255});
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultBRDFLUT() {
        RHITextureDesc desc; desc.Width = desc.Height = 16;
        desc.Format = RHITextureFormat::RGBA8_UNORM; desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = "RHIDefault_BRDFLUT_16x16";
        return DefaultTexture(s_DefaultBRDFLUT, desc, {255, 0, 0, 255});
    }

    std::shared_ptr<RHITexture> RHIMaterial::GetDefaultEmptyFroxelVolumeTexture() {
        if (!RHIDevice::Get().CanCreateResources()) return {};
        if (s_DefaultEmptyFroxelVolume && s_DefaultEmptyFroxelVolume->IsValid()) return s_DefaultEmptyFroxelVolume;
        RHITextureDesc desc;
        desc.Width = 1;
        desc.Height = 1;
        desc.Depth = 1;
        desc.IsVolume = true;
        desc.Format = RHITextureFormat::RGBA16_FLOAT;
        desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = "RHIDefault_EmptyFroxelVolume_1x1x1";
        auto candidate = std::make_shared<RHITexture>();
        if (!candidate->Init(desc)) return {};
        static constexpr std::array<uint16_t, 4> kNeutralTexel{ 0x0000u, 0x0000u, 0x0000u, 0x3C00u };
        nri::TextureSubresourceUploadDesc subresource{};
        subresource.slices = kNeutralTexel.data();
        subresource.sliceNum = 1;
        subresource.rowPitch = sizeof(kNeutralTexel);
        subresource.slicePitch = sizeof(kNeutralTexel);
        nri::TextureUploadDesc upload{};
        upload.subresources = &subresource;
        upload.texture = candidate->GetNative();
        upload.planes = nri::PlaneBits::COLOR;
        upload.after.access = nri::AccessBits::SHADER_RESOURCE;
        upload.after.layout = nri::Layout::SHADER_RESOURCE;
        upload.after.stages = nri::StageBits::FRAGMENT_SHADER;
        auto& device = RHIDevice::Get();
        const auto& helper = device.GetNRIHelper();
        if (!device.GetGraphicsQueue() || !helper.UploadData || device.UploadData(&upload, 1, nullptr, 0) != nri::Result::SUCCESS) {
            KITE_CORE_ERROR("Could not initialize default empty 3D froxel volume texture");
            return {};
        }
        s_DefaultEmptyFroxelVolume = std::move(candidate);
        return s_DefaultEmptyFroxelVolume;
    }

    void RHIMaterial::ReleaseDefaultTextures() {
        if (s_DefaultWhite) { s_DefaultWhite->Shutdown(); s_DefaultWhite = nullptr; }
        if (s_DefaultWhiteArray) { s_DefaultWhiteArray->Shutdown(); s_DefaultWhiteArray = nullptr; }
        if (s_DefaultFlatNormal) { s_DefaultFlatNormal->Shutdown(); s_DefaultFlatNormal = nullptr; }
        if (s_DefaultFlatNormalArray) { s_DefaultFlatNormalArray->Shutdown(); s_DefaultFlatNormalArray = nullptr; }
        if (s_DefaultRoughness) { s_DefaultRoughness->Shutdown(); s_DefaultRoughness = nullptr; }
        if (s_DefaultBlack) { s_DefaultBlack->Shutdown(); s_DefaultBlack = nullptr; }
        if (s_DefaultTransparentBlack) { s_DefaultTransparentBlack->Shutdown(); s_DefaultTransparentBlack = nullptr; }
        if (s_DefaultIrradianceCubemap) { s_DefaultIrradianceCubemap->Shutdown(); s_DefaultIrradianceCubemap = nullptr; }
        if (s_DefaultPrefilterCubemap) { s_DefaultPrefilterCubemap->Shutdown(); s_DefaultPrefilterCubemap = nullptr; }
        if (s_DefaultBRDFLUT) { s_DefaultBRDFLUT->Shutdown(); s_DefaultBRDFLUT = nullptr; }
        if (s_DefaultEmptyFroxelVolume) { s_DefaultEmptyFroxelVolume->Shutdown(); s_DefaultEmptyFroxelVolume = nullptr; }
    }

    // Presets
    std::shared_ptr<RHIMaterial> RHIMaterial::CreateCarPaintRed() {
        auto mat = std::make_shared<RHIMaterial>("CarPaint_Red");
        mat->SetBaseColor(glm::vec4(0.85f, 0.06f, 0.08f, 1.0f));
        mat->SetRoughness(0.15f);
        mat->SetMetallic(0.0f);
        mat->SetNormalStrength(1.0f);
        mat->SetAO(1.0f);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateCarPaintBlue() {
        auto mat = std::make_shared<RHIMaterial>("CarPaint_Blue");
        mat->SetBaseColor(glm::vec4(0.08f, 0.28f, 0.65f, 1.0f));
        mat->SetRoughness(0.22f);
        mat->SetMetallic(0.75f);
        mat->SetNormalStrength(1.0f);
        mat->SetAO(1.0f);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateCarPaintSilver() {
        auto mat = std::make_shared<RHIMaterial>("CarPaint_Silver");
        mat->SetBaseColor(glm::vec4(0.92f, 0.93f, 0.96f, 1.0f));
        mat->SetRoughness(0.14f);
        mat->SetMetallic(0.92f);
        mat->SetNormalStrength(1.0f);
        mat->SetAO(1.0f);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateChrome() {
        auto mat = std::make_shared<RHIMaterial>("Chrome");
        mat->SetBaseColor(glm::vec4(0.95f, 0.95f, 0.95f, 1.0f));
        mat->SetRoughness(0.04f);
        mat->SetMetallic(1.0f);
        mat->SetNormalStrength(1.0f);
        mat->SetAO(1.0f);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateGold() {
        auto mat = std::make_shared<RHIMaterial>("Gold");
        mat->SetBaseColor(glm::vec4(1.0f, 0.84f, 0.0f, 1.0f));
        mat->SetRoughness(0.25f);
        mat->SetMetallic(1.0f);
        mat->SetNormalStrength(1.0f);
        mat->SetAO(1.0f);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateCopper() {
        auto mat = std::make_shared<RHIMaterial>("Copper");
        mat->SetBaseColor(glm::vec4(0.95f, 0.64f, 0.54f, 1.0f));
        mat->SetRoughness(0.30f);
        mat->SetMetallic(0.95f);
        mat->SetNormalStrength(1.0f);
        mat->SetAO(1.0f);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateCarbonFiber() {
        auto mat = std::make_shared<RHIMaterial>("CarbonFiber");
        mat->SetBaseColor(glm::vec4(0.12f, 0.12f, 0.12f, 1.0f));
        mat->SetRoughness(0.35f);
        mat->SetMetallic(0.05f);
        mat->SetUVScale(glm::vec2(8.0f, 8.0f));
        mat->SetAO(0.9f);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateTireRubber() {
        auto mat = std::make_shared<RHIMaterial>("TireRubber");
        mat->SetBaseColor(glm::vec4(0.05f, 0.05f, 0.05f, 1.0f));
        mat->SetRoughness(0.85f);
        mat->SetMetallic(0.0f);
        mat->SetAO(1.0f);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateCastIron() {
        auto mat = std::make_shared<RHIMaterial>("CastIron");
        mat->SetBaseColor(glm::vec4(0.35f, 0.35f, 0.35f, 1.0f));
        mat->SetRoughness(0.70f);
        mat->SetMetallic(0.85f);
        mat->SetAO(0.95f);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateHeadlightLED() {
        auto mat = std::make_shared<RHIMaterial>("HeadlightLED");
        mat->SetBaseColor(glm::vec4(1.0f, 1.0f, 1.0f, 1.0f));
        mat->SetRoughness(0.1f);
        mat->SetMetallic(0.0f);
        mat->SetEmissiveColor(glm::vec3(1.0f, 1.0f, 1.0f));
        mat->SetEmissiveIntensity(5.0f);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateGlass() {
        auto mat = std::make_shared<RHIMaterial>("Glass");
        mat->SetBaseColor(glm::vec4(0.92f, 0.96f, 1.0f, 0.35f));
        mat->SetRoughness(0.04f);
        mat->SetMetallic(0.0f);
        mat->SetSurfaceType(SurfaceType::Transparent);
        mat->SetCullMode(CullMode::None);
        mat->SetDepthWrite(false);
        return mat;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::CreateFoliage() {
        auto mat = std::make_shared<RHIMaterial>("Foliage");
        mat->SetBaseColor(glm::vec4(0.20f, 0.65f, 0.15f, 1.0f));
        mat->SetRoughness(0.60f);
        mat->SetMetallic(0.0f);
        mat->SetSurfaceType(SurfaceType::Cutout);
        mat->SetCullMode(CullMode::None);
        mat->SetAlphaCutoff(0.5f);
        mat->SetDepthWrite(true);
        return mat;
    }

    nri::DescriptorSet* RHIMaterial::CreateDescriptorSet(RHIDescriptorPool& pool, const RHIPipelineLayout& layout, nri::Descriptor* sampler) {
        if (!pool.IsValid() || !layout.IsValid()) return nullptr;

        nri::DescriptorSet* set = pool.AllocateDescriptorSet(layout, 0);
        if (!set) return nullptr;

        auto whiteTex = GetDefaultWhiteTexture();
        auto normalTex = GetDefaultFlatNormalTexture();
        auto roughTex = GetDefaultRoughnessTexture();
        auto blackTex = GetDefaultBlackTexture();

        nri::Descriptor* albedoSRV = m_Textures[0] ? m_Textures[0]->GetSRV() : (whiteTex ? whiteTex->GetSRV() : nullptr);
        nri::Descriptor* normalSRV = m_Textures[1] ? m_Textures[1]->GetSRV() : (normalTex ? normalTex->GetSRV() : nullptr);
        nri::Descriptor* roughSRV  = m_Textures[2] ? m_Textures[2]->GetSRV() : (roughTex ? roughTex->GetSRV() : nullptr);
        nri::Descriptor* metalSRV  = m_Textures[3] ? m_Textures[3]->GetSRV() : (blackTex ? blackTex->GetSRV() : nullptr);
        nri::Descriptor* aoSRV     = m_Textures[4] ? m_Textures[4]->GetSRV() : (whiteTex ? whiteTex->GetSRV() : nullptr);
        nri::Descriptor* emissSRV  = m_Textures[5] ? m_Textures[5]->GetSRV() : (blackTex ? blackTex->GetSRV() : nullptr);

        std::vector<nri::Descriptor*> srvs = { albedoSRV, normalSRV, roughSRV, metalSRV, aoSRV, emissSRV };
        if (!pool.UpdateTextureRange(set, 0, 0, srvs)) return nullptr;

        if (sampler && !pool.UpdateSampler(set, 1, 0, sampler)) return nullptr;

        return set;
    }

}
