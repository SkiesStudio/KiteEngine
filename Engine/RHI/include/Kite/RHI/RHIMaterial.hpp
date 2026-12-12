#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>

#include <glm/glm.hpp>
#include <string>
#include <memory>
#include <array>
#include <filesystem>
#include <algorithm>

namespace Kite::RHI {

    class RHIDescriptorPool;
    class RHIPipelineLayout;

    // Shading model selector matching ForwardPBR.hlsl & OpenGL PatternMode
    enum class RHIShadingModel : uint32_t {
        WorldXZCaro       = 0, // Procedural World XZ Caro Pattern (Floor)
        ProceduralCaro    = 1, // 3D Procedural Checkerboard Pattern (Mesh default)
        SphericalCaro     = 2, // Spherical Caro Pattern (Spheres)
        SolidColor        = 3, // Solid / local Cook-Torrance GGX PBR
        MetallicRoughness = 3, // Alias for SolidColor PBR
        TerrainSplat      = 4, // Vertex Color Splatting (Heightfield)
        TexturedPBR       = 5, // Full 6-slot textured PBR (Albedo, Normal, Rough, Metal, AO, Emissive)
        PackedORMTexturedPBR = 6 // Channel-packed ORM PBR (R: AO, G: Roughness, B: Metallic)
    };

    // Standard 6 PBR Texture Map Slots
    enum class RHITextureSlot : uint32_t {
        Albedo    = 0, // Base Color / Diffuse reflectance (sRGB / linear)
        Normal    = 1, // MikkTSpace Tangent Space Normal (+Y, Tangent.w handedness)
        Roughness = 2, // Microfacet roughness (linear float, channel R)
        Metallic  = 3, // Conductor / Dielectric mask (linear float, channel R)
        AO        = 4, // Ambient Occlusion (linear float, channel R)
        Emissive  = 5, // Self-illumination radiance (linear RGB)
        Clearcoat = 6, // R: coat strength, G: glossiness (linear)
        AnisotropyFlow = 7,
        DetailNormal = 8,
        DetailMask = 9,
        Height    = 10,// Normalized height / displacement map (linear float, channel R)
        Count     = 11
    };

    struct RHIMaterialDesc {
        std::string Name = "PBR_Material";
        Kite::SurfaceType SurfaceType = Kite::SurfaceType::Opaque;
        Kite::CullMode CullMode = Kite::CullMode::Back;
        float AlphaCutoff = 0.5f;
        bool DepthWrite = true;
        glm::vec4 BaseColor{ 1.0f, 1.0f, 1.0f, 1.0f };
        float Roughness = 0.5f;       // Clamped to [0.04, 1.0]
        float Metallic = 0.0f;        // Clamped to [0.0, 1.0]
        float NormalStrength = 1.0f;  // Normal perturbation scale
        float AO = 1.0f;              // Clamped to [0.0, 1.0]
        glm::vec3 EmissiveColor{ 0.0f, 0.0f, 0.0f };
        float EmissiveIntensity = 0.0f;
        glm::vec2 UVScale{ 1.0f, 1.0f };
        glm::vec2 UVOffset{ 0.0f, 0.0f };
        Kite::TextureMode TextureMode = Kite::TextureMode::SeparateMaps;
        std::string ORMPath;
        std::string DetailMaskPath;
        std::string DetailNormalPath;
        std::string AnisotropyFlowPath;
        std::string ClearcoatPath;
        float DetailNormalStrength = 1.0f;
        glm::vec2 DetailUVScale = {1.0f,1.0f};
        glm::vec2 DetailUVOffset = {0.0f,0.0f};
        bool RefractionEnabled = false;
        float RefractionStrength = 1.0f;
        float RefractionIOR = 1.5f;
        float RefractionThickness = 0.1f;
        glm::vec3 RefractionTint = {1.0f,1.0f,1.0f};
        float ClearcoatStrength = 0.0f;
        float ClearcoatRoughness = 0.04f;
        float AnisotropyStrength = 0.0f;
        float AnisotropyRotation = 0.0f;
        // M14-U8 Advanced Materials: Sheen, Subsurface, Absorption
        bool SheenEnabled = false;
        glm::vec3 SheenColor{ 1.0f, 1.0f, 1.0f };
        float SheenRoughness = 0.5f;

        bool SubsurfaceEnabled = false;
        glm::vec3 SubsurfaceColor{ 1.0f, 0.8f, 0.7f };
        float SubsurfaceRadius = 1.0f;

        bool AbsorptionEnabled = false;
        glm::vec3 AbsorptionColor{ 0.0f, 0.0f, 0.0f };
        float Dispersion = 0.0f;

        uint32_t TextureEnableMask = (1u<<static_cast<uint32_t>(RHITextureSlot::Count))-1u;
        bool UseORMMap = true;
        bool EnableSpecularHighlights = true;
        bool EnableEnvironmentReflections = true;
        int RenderQueue = 2000;
        RHIShadingModel ShadingModel = RHIShadingModel::MetallicRoughness;

        // M51 Surface Relief & Displacement
        std::string HeightPath;
        bool UseHeightMap = false;
        Kite::MaterialReliefMode ReliefMode = Kite::MaterialReliefMode::None;
        float HeightScale = MaterialParameterBounds::DefaultHeightScale;
        int ParallaxMinSteps = MaterialParameterBounds::DefaultParallaxMinSteps;
        int ParallaxMaxSteps = MaterialParameterBounds::DefaultParallaxMaxSteps;
        float ParallaxReferencePlane = MaterialParameterBounds::DefaultParallaxReferencePlane;
        float POMSelfShadowStrength = MaterialParameterBounds::DefaultPOMSelfShadowStrength;
        float DisplacementMagnitude = MaterialParameterBounds::DefaultDisplacementMagnitude;
        float DisplacementCenter = MaterialParameterBounds::DefaultDisplacementCenter;
        bool PackORMHeightInAlpha = false;

        // M51 Part II UE5 PBR Fidelity & Normal Convention
        bool FlipNormalY = false;
        float Specular = MaterialParameterBounds::DefaultSpecular;
        float MicroShadowStrength = MaterialParameterBounds::DefaultMicroShadowStrength;
        float SpecularAAStrength = MaterialParameterBounds::DefaultSpecularAAStrength;
        bool EnablePOMPixelDepthOffset = false;
        float PixelDepthOffsetScale = MaterialParameterBounds::DefaultPixelDepthOffsetScale;
        Kite::MaterialShadingModel MaterialShadingModel = Kite::MaterialShadingModel::DefaultLit;

        // Optional texture map source paths
        std::string AlbedoPath;
        std::string NormalPath;
        std::string RoughnessPath;
        std::string MetallicPath;
        std::string AOPath;
        std::string EmissivePath;
    };

    class RHIMaterial {
    public:
        KITE_API RHIMaterial(const std::string& name = "RHIMaterial");
        KITE_API RHIMaterial(const RHIMaterialDesc& desc);
        ~RHIMaterial() = default;

        // Identification & Properties
        const std::string& GetName() const { return m_Desc.Name; }
        Kite::TextureMode GetTextureMode() const { return m_Desc.TextureMode; }
        void SetTextureMode(Kite::TextureMode mode) { m_Desc.TextureMode = mode; }
        const std::string& GetORMPath() const { return m_Desc.ORMPath; }
        void SetORMPath(const std::string& path) { m_Desc.ORMPath = path; }
        float GetClearcoatStrength() const { return m_Desc.ClearcoatStrength; }
        void SetClearcoatStrength(float val) {
            m_Desc.ClearcoatStrength = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinClearcoatStrength, MaterialParameterBounds::MaxClearcoatStrength, 0.0f);
        }
        float GetClearcoatRoughness() const { return m_Desc.ClearcoatRoughness; }
        void SetClearcoatRoughness(float val) {
            m_Desc.ClearcoatRoughness = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinClearcoatRoughness, MaterialParameterBounds::MaxClearcoatRoughness,
                MaterialParameterBounds::DefaultClearcoatRoughness);
        }
        float GetAnisotropyStrength() const { return m_Desc.AnisotropyStrength; }
        void SetAnisotropyStrength(float val) {
            m_Desc.AnisotropyStrength = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinAnisotropyStrength, MaterialParameterBounds::MaxAnisotropyStrength, 0.0f);
        }
        float GetAnisotropyRotation() const { return m_Desc.AnisotropyRotation; }
        void SetAnisotropyRotation(float val) {
            m_Desc.AnisotropyRotation = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinAnisotropyRotation, MaterialParameterBounds::MaxAnisotropyRotation, 0.0f);
        }
        void SetName(const std::string& name) { m_Desc.Name = name; }

        Kite::SurfaceType GetSurfaceType() const { return m_Desc.SurfaceType; }
        void SetSurfaceType(Kite::SurfaceType type) {
            m_Desc.SurfaceType = type;
            if (type == Kite::SurfaceType::Transparent || type == Kite::SurfaceType::Additive) m_Desc.DepthWrite = false;
            else m_Desc.DepthWrite = true;
        }

        Kite::CullMode GetCullMode() const { return m_Desc.CullMode; }
        void SetCullMode(Kite::CullMode mode) { m_Desc.CullMode = mode; }

        float GetAlphaCutoff() const { return m_Desc.AlphaCutoff; }
        void SetAlphaCutoff(float cutoff) {
            m_Desc.AlphaCutoff = MaterialParameterBounds::ClampFinite(
                cutoff, MaterialParameterBounds::MinAlphaCutoff, MaterialParameterBounds::MaxAlphaCutoff,
                MaterialParameterBounds::DefaultAlphaCutoff);
        }

        bool GetDepthWrite() const { return m_Desc.DepthWrite; }
        void SetDepthWrite(bool depthWrite) { m_Desc.DepthWrite = depthWrite; }

        const glm::vec2& GetUVTiling() const { return m_Desc.UVScale; }
        void SetUVTiling(const glm::vec2& tiling) { m_Desc.UVScale = MaterialParameterBounds::SanitizeVec2(tiling, glm::vec2(1.0f)); }

        const glm::vec4& GetBaseColor() const { return m_Desc.BaseColor; }
        void SetBaseColor(const glm::vec4& color) { m_Desc.BaseColor = MaterialParameterBounds::SanitizeAlbedo(color); }

        float GetRoughness() const { return m_Desc.Roughness; }
        void SetRoughness(float roughness) {
            m_Desc.Roughness = MaterialParameterBounds::ClampFinite(
                roughness, MaterialParameterBounds::MinScalarRoughness, MaterialParameterBounds::MaxRoughness,
                MaterialParameterBounds::DefaultRoughness);
        }

        float GetMetallic() const { return m_Desc.Metallic; }
        void SetMetallic(float metallic) {
            m_Desc.Metallic = MaterialParameterBounds::ClampFinite(
                metallic, MaterialParameterBounds::MinMetallic, MaterialParameterBounds::MaxMetallic,
                MaterialParameterBounds::DefaultMetallic);
        }

        float GetNormalStrength() const { return m_Desc.NormalStrength; }
        void SetNormalStrength(float strength) {
            m_Desc.NormalStrength = MaterialParameterBounds::ClampFinite(
                strength, MaterialParameterBounds::MinNormalStrength, MaterialParameterBounds::MaxNormalStrength,
                MaterialParameterBounds::DefaultNormalStrength);
        }

        float GetAO() const { return m_Desc.AO; }
        void SetAO(float ao) {
            m_Desc.AO = MaterialParameterBounds::ClampFinite(
                ao, MaterialParameterBounds::MinAO, MaterialParameterBounds::MaxAO, MaterialParameterBounds::DefaultAO);
        }

        const glm::vec3& GetEmissiveColor() const { return m_Desc.EmissiveColor; }
        void SetEmissiveColor(const glm::vec3& color) { m_Desc.EmissiveColor = MaterialParameterBounds::ClampMinVec3(color, 0.0f); }

        float GetEmissiveIntensity() const { return m_Desc.EmissiveIntensity; }
        void SetEmissiveIntensity(float intensity) {
            m_Desc.EmissiveIntensity = MaterialParameterBounds::ClampMinFinite(
                intensity, MaterialParameterBounds::MinEmissionIntensity, 0.0f);
        }

        const glm::vec2& GetUVScale() const { return m_Desc.UVScale; }
        void SetUVScale(const glm::vec2& scale) { m_Desc.UVScale = MaterialParameterBounds::SanitizeVec2(scale, glm::vec2(1.0f)); }

        const glm::vec2& GetUVOffset() const { return m_Desc.UVOffset; }
        void SetUVOffset(const glm::vec2& offset) { m_Desc.UVOffset = MaterialParameterBounds::SanitizeVec2(offset, glm::vec2(0.0f)); }

        RHIShadingModel GetShadingModel() const { return m_Desc.ShadingModel; }
        void SetShadingModel(RHIShadingModel model) { m_Desc.ShadingModel = model; }

        bool GetSheenEnabled() const { return m_Desc.SheenEnabled; }
        void SetSheenEnabled(bool val) { m_Desc.SheenEnabled = val; }
        const glm::vec3& GetSheenColor() const { return m_Desc.SheenColor; }
        void SetSheenColor(const glm::vec3& val) {
            m_Desc.SheenColor = MaterialParameterBounds::ClampVec3(val, 0.0f, 1.0f, glm::vec3(1.0f));
        }
        float GetSheenRoughness() const { return m_Desc.SheenRoughness; }
        void SetSheenRoughness(float val) {
            m_Desc.SheenRoughness = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinSheenRoughness, MaterialParameterBounds::MaxSheenRoughness,
                MaterialParameterBounds::DefaultSheenRoughness);
        }

        bool GetSubsurfaceEnabled() const { return m_Desc.SubsurfaceEnabled; }
        void SetSubsurfaceEnabled(bool val) { m_Desc.SubsurfaceEnabled = val; }
        const glm::vec3& GetSubsurfaceColor() const { return m_Desc.SubsurfaceColor; }
        void SetSubsurfaceColor(const glm::vec3& val) {
            m_Desc.SubsurfaceColor = MaterialParameterBounds::ClampVec3(val, 0.0f, 1.0f, glm::vec3(1.0f, 0.8f, 0.7f));
        }
        float GetSubsurfaceRadius() const { return m_Desc.SubsurfaceRadius; }
        void SetSubsurfaceRadius(float val) {
            m_Desc.SubsurfaceRadius = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinSubsurfaceRadius, MaterialParameterBounds::MaxSubsurfaceRadius,
                MaterialParameterBounds::DefaultSubsurfaceRadius);
        }

        bool GetAbsorptionEnabled() const { return m_Desc.AbsorptionEnabled; }
        void SetAbsorptionEnabled(bool val) { m_Desc.AbsorptionEnabled = val; }
        const glm::vec3& GetAbsorptionColor() const { return m_Desc.AbsorptionColor; }
        void SetAbsorptionColor(const glm::vec3& val) { m_Desc.AbsorptionColor = MaterialParameterBounds::ClampMinVec3(val, 0.0f); }
        float GetDispersion() const { return m_Desc.Dispersion; }
        void SetDispersion(float val) {
            m_Desc.Dispersion = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinDispersion, MaterialParameterBounds::MaxDispersion, 0.0f);
        }

        // M51 Surface Relief & Displacement
        const std::string& GetHeightPath() const { return m_Desc.HeightPath; }
        void SetHeightPath(const std::string& path) { m_Desc.HeightPath = path; m_Desc.UseHeightMap = !path.empty(); }
        bool IsHeightMapEnabled() const { return m_Desc.UseHeightMap; }
        void SetUseHeightMap(bool enable) { m_Desc.UseHeightMap = enable; }
        Kite::MaterialReliefMode GetReliefMode() const { return m_Desc.ReliefMode; }
        void SetReliefMode(Kite::MaterialReliefMode mode) { m_Desc.ReliefMode = mode; }
        float GetHeightScale() const { return m_Desc.HeightScale; }
        void SetHeightScale(float val) {
            m_Desc.HeightScale = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinHeightScale, MaterialParameterBounds::MaxHeightScale,
                MaterialParameterBounds::DefaultHeightScale);
        }
        int GetParallaxMinSteps() const { return m_Desc.ParallaxMinSteps; }
        void SetParallaxMinSteps(int steps) {
            m_Desc.ParallaxMinSteps = std::clamp(steps, MaterialParameterBounds::MinParallaxSteps, MaterialParameterBounds::MaxParallaxSteps);
            if (m_Desc.ParallaxMaxSteps < m_Desc.ParallaxMinSteps) m_Desc.ParallaxMaxSteps = m_Desc.ParallaxMinSteps;
        }
        int GetParallaxMaxSteps() const { return m_Desc.ParallaxMaxSteps; }
        void SetParallaxMaxSteps(int steps) {
            m_Desc.ParallaxMaxSteps = std::clamp(steps, m_Desc.ParallaxMinSteps, MaterialParameterBounds::MaxParallaxSteps);
        }
        float GetParallaxReferencePlane() const { return m_Desc.ParallaxReferencePlane; }
        void SetParallaxReferencePlane(float val) {
            m_Desc.ParallaxReferencePlane = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinParallaxReferencePlane, MaterialParameterBounds::MaxParallaxReferencePlane,
                MaterialParameterBounds::DefaultParallaxReferencePlane);
        }
        float GetPOMSelfShadowStrength() const { return m_Desc.POMSelfShadowStrength; }
        void SetPOMSelfShadowStrength(float val) {
            m_Desc.POMSelfShadowStrength = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinPOMSelfShadowStrength, MaterialParameterBounds::MaxPOMSelfShadowStrength,
                MaterialParameterBounds::DefaultPOMSelfShadowStrength);
        }
        float GetDisplacementMagnitude() const { return m_Desc.DisplacementMagnitude; }
        void SetDisplacementMagnitude(float val) {
            m_Desc.DisplacementMagnitude = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinDisplacementMagnitude, MaterialParameterBounds::MaxDisplacementMagnitude,
                MaterialParameterBounds::DefaultDisplacementMagnitude);
        }
        float GetDisplacementCenter() const { return m_Desc.DisplacementCenter; }
        void SetDisplacementCenter(float val) {
            m_Desc.DisplacementCenter = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinDisplacementCenter, MaterialParameterBounds::MaxDisplacementCenter,
                MaterialParameterBounds::DefaultDisplacementCenter);
        }
        bool GetPackORMHeightInAlpha() const { return m_Desc.PackORMHeightInAlpha; }
        void SetPackORMHeightInAlpha(bool enable) { m_Desc.PackORMHeightInAlpha = enable; }

        bool GetFlipNormalY() const { return m_Desc.FlipNormalY; }
        void SetFlipNormalY(bool flip) { m_Desc.FlipNormalY = flip; }
        float GetSpecular() const { return m_Desc.Specular; }
        void SetSpecular(float val) {
            m_Desc.Specular = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinSpecular, MaterialParameterBounds::MaxSpecular,
                MaterialParameterBounds::DefaultSpecular);
        }
        float GetMicroShadowStrength() const { return m_Desc.MicroShadowStrength; }
        void SetMicroShadowStrength(float val) {
            m_Desc.MicroShadowStrength = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinMicroShadowStrength, MaterialParameterBounds::MaxMicroShadowStrength,
                MaterialParameterBounds::DefaultMicroShadowStrength);
        }
        float GetSpecularAAStrength() const { return m_Desc.SpecularAAStrength; }
        void SetSpecularAAStrength(float val) {
            m_Desc.SpecularAAStrength = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinSpecularAAStrength, MaterialParameterBounds::MaxSpecularAAStrength,
                MaterialParameterBounds::DefaultSpecularAAStrength);
        }
        bool GetEnablePOMPixelDepthOffset() const { return m_Desc.EnablePOMPixelDepthOffset; }
        void SetEnablePOMPixelDepthOffset(bool enable) { m_Desc.EnablePOMPixelDepthOffset = enable; }
        float GetPixelDepthOffsetScale() const { return m_Desc.PixelDepthOffsetScale; }
        void SetPixelDepthOffsetScale(float val) {
            m_Desc.PixelDepthOffsetScale = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinPixelDepthOffsetScale, MaterialParameterBounds::MaxPixelDepthOffsetScale,
                MaterialParameterBounds::DefaultPixelDepthOffsetScale);
        }
        Kite::MaterialShadingModel GetMaterialShadingModel() const { return m_Desc.MaterialShadingModel; }
        void SetMaterialShadingModel(Kite::MaterialShadingModel model) { m_Desc.MaterialShadingModel = model; }

        RHIMaterialDesc& GetDesc() { return m_Desc; }
        const RHIMaterialDesc& GetDesc() const { return m_Desc; }

        // Texture Slots
        KITE_API void SetTexture(RHITextureSlot slot, const std::shared_ptr<RHITexture>& texture, const std::string& path = "");
        KITE_API std::shared_ptr<RHITexture> GetTexture(RHITextureSlot slot) const;
        KITE_API bool HasTexture(RHITextureSlot slot) const;
        KITE_API static std::shared_ptr<RHITexture> GetFallbackTexture(RHITextureSlot slot);
        KITE_API const std::string& GetTexturePath(RHITextureSlot slot) const;

        void SetAlbedoTexture(const std::shared_ptr<RHITexture>& tex, const std::string& path = "") { SetTexture(RHITextureSlot::Albedo, tex, path); }
        void SetNormalTexture(const std::shared_ptr<RHITexture>& tex, const std::string& path = "") { SetTexture(RHITextureSlot::Normal, tex, path); }
        void SetRoughnessTexture(const std::shared_ptr<RHITexture>& tex, const std::string& path = "") { SetTexture(RHITextureSlot::Roughness, tex, path); }
        void SetMetallicTexture(const std::shared_ptr<RHITexture>& tex, const std::string& path = "") { SetTexture(RHITextureSlot::Metallic, tex, path); }
        void SetAOTexture(const std::shared_ptr<RHITexture>& tex, const std::string& path = "") { SetTexture(RHITextureSlot::AO, tex, path); }
        void SetEmissiveTexture(const std::shared_ptr<RHITexture>& tex, const std::string& path = "") { SetTexture(RHITextureSlot::Emissive, tex, path); }
        void SetHeightTexture(const std::shared_ptr<RHITexture>& tex, const std::string& path = "") { SetTexture(RHITextureSlot::Height, tex, path); }

        // Shader Streaming: Applies PBR parameters to 128B RHIObjectPushConstants
        KITE_API void ApplyToPushConstants(RHIObjectPushConstants& pushConsts) const;
        KITE_API RHIMaterialConstants BuildConstants() const;

        // Static Default Textures (1x1 GPU resident fallbacks)
        KITE_API static std::shared_ptr<RHITexture> GetDefaultWhiteTexture();            // 0xFFFFFFFF (Albedo, AO)
        KITE_API static std::shared_ptr<RHITexture> GetDefaultWhiteTexture2DArray();     // 1x1x1 0xFFFFFFFF Texture2DArray fallback
        KITE_API static std::shared_ptr<RHITexture> GetDefaultFlatNormalTexture();        // 0xFFFF8080 (Flat MikkTSpace normal [0, 0, 1])
        KITE_API static std::shared_ptr<RHITexture> GetDefaultFlatNormalTexture2DArray(); // 1x1x1 0xFFFF8080 Texture2DArray fallback
        KITE_API static std::shared_ptr<RHITexture> GetDefaultRoughnessTexture();         // 0xFF808080 (0.5 Roughness)
        KITE_API static std::shared_ptr<RHITexture> GetDefaultBlackTexture();             // 0xFF000000 (0.0 Metallic / Emissive)
        KITE_API static std::shared_ptr<RHITexture> GetDefaultTransparentBlackTexture();  // 0x00000000 (Neutral zero-weight DBuffer fallback)
        KITE_API static std::shared_ptr<RHITexture> GetDefaultIrradianceCubemap();   // 1x1x6 Neutral Ambient Irradiance Cubemap
        KITE_API static std::shared_ptr<RHITexture> GetDefaultPrefilterCubemap();    // 1x1x6 Specular Prefiltered Cubemap (5 mips)
        KITE_API static std::shared_ptr<RHITexture> GetDefaultBRDFLUT();             // 1x1 Neutral BRDF Integration 2D LUT
        KITE_API static std::shared_ptr<RHITexture> GetDefaultEmptyFroxelVolumeTexture(); // 1x1x1 RGBA16F (0,0,0,1) Neutral 3D Froxel Volume
        KITE_API static void ReleaseDefaultTextures();

        // Automotive & Industrial PBR Presets
        KITE_API static std::shared_ptr<RHIMaterial> CreateCarPaintRed();
        KITE_API static std::shared_ptr<RHIMaterial> CreateCarPaintBlue();
        KITE_API static std::shared_ptr<RHIMaterial> CreateCarPaintSilver();
        KITE_API static std::shared_ptr<RHIMaterial> CreateChrome();
        KITE_API static std::shared_ptr<RHIMaterial> CreateGold();
        KITE_API static std::shared_ptr<RHIMaterial> CreateCopper();
        KITE_API static std::shared_ptr<RHIMaterial> CreateCarbonFiber();
        KITE_API static std::shared_ptr<RHIMaterial> CreateTireRubber();
        KITE_API static std::shared_ptr<RHIMaterial> CreateCastIron();
        KITE_API static std::shared_ptr<RHIMaterial> CreateHeadlightLED();
        KITE_API static std::shared_ptr<RHIMaterial> CreateGlass();
        KITE_API static std::shared_ptr<RHIMaterial> CreateFoliage();

        // Bindless Tier 2 indexing slot indices
        uint32_t GetBindlessIndex(RHITextureSlot slot) const {
            size_t idx = static_cast<size_t>(slot);
            return idx < m_BindlessIndices.size() ? m_BindlessIndices[idx] : 0;
        }
        void SetBindlessIndex(RHITextureSlot slot, uint32_t index) {
            size_t idx = static_cast<size_t>(slot);
            if (idx < m_BindlessIndices.size()) {
                m_BindlessIndices[idx] = index;
            }
        }

        // Builds or updates a 6-texture DescriptorSet for this material from RHIDescriptorPool
        KITE_API nri::DescriptorSet* CreateDescriptorSet(RHIDescriptorPool& pool, const RHIPipelineLayout& layout, nri::Descriptor* sampler = nullptr);

        // Serialization
        KITE_API bool Save(const std::filesystem::path& filepath) const;
        KITE_API bool Load(const std::filesystem::path& filepath);
        KITE_API static std::shared_ptr<RHIMaterial> LoadFromFile(const std::filesystem::path& filepath);

    private:
        RHIMaterialDesc m_Desc;
        std::array<std::shared_ptr<RHITexture>, static_cast<size_t>(RHITextureSlot::Count)> m_Textures;
        std::array<uint32_t, static_cast<size_t>(RHITextureSlot::Count)> m_BindlessIndices = { 0, 1, 2, 3, 0, 3, 0, 0, 1, 0, 2 };
    };

}
