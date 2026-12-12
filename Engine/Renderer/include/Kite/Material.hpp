#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/ShaderPropertyReflection.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>
#include <glm/glm.hpp>
#include <string>
#include <memory>
#include <filesystem>
#include <algorithm>

namespace Kite {

    class Material {
    public:
        KITE_API Material(const std::string& name = "New Material", UUID handle = 0);
        ~Material() = default;
        const std::string& GetCustomShaderDiagnostic() const { return m_CustomShaderDiagnostic; }
        void SetCustomShaderDiagnostic(std::string diagnostic) { m_CustomShaderDiagnostic=std::move(diagnostic); }

        // Identification
        UUID GetHandle() const { return m_Handle; }
        void SetHandle(UUID handle) { m_Handle = handle; }

        const std::string& GetName() const { return m_Name; }
        void SetName(const std::string& name) { m_Name = name; }

        const std::filesystem::path& GetFilePath() const { return m_FilePath; }
        void SetFilePath(const std::filesystem::path& path) { m_FilePath = path; }

        // Texture Mode (Separate vs Packed ORM)
        TextureMode GetTextureMode() const { return m_TextureMode; }
        TextureMode& GetTextureModeRef() { return m_TextureMode; }
        void SetTextureMode(TextureMode mode) { m_TextureMode = mode; }

        const std::string& GetORMPath() const { return m_ORMPath; }
        bool UseORMMap() const { return m_UseORMMap && !m_ORMPath.empty(); }
        bool IsORMMapEnabled() const { return m_UseORMMap; }
        void SetUseORMMap(bool use) { m_UseORMMap = use; }
        KITE_API void SetORMPath(const std::string& path);
        KITE_API void ClearORMTexture();

        const std::string& GetClearcoatPath() const { return m_ClearcoatPath; }
        bool UseClearcoatMap() const { return m_UseClearcoatMap && !m_ClearcoatPath.empty(); }
        bool IsClearcoatMapEnabled() const { return m_UseClearcoatMap; }
        void SetUseClearcoatMap(bool value) { m_UseClearcoatMap = value; }
        void SetClearcoatPath(const std::string& path) { m_ClearcoatPath = path; m_UseClearcoatMap = !path.empty(); }

        const std::string& GetAnisotropyFlowPath() const { return m_AnisotropyFlowPath; }
        bool UseAnisotropyFlowMap() const { return m_UseAnisotropyFlowMap && !m_AnisotropyFlowPath.empty(); }
        bool IsAnisotropyFlowMapEnabled() const { return m_UseAnisotropyFlowMap; }
        void SetUseAnisotropyFlowMap(bool value) { m_UseAnisotropyFlowMap = value; }
        void SetAnisotropyFlowPath(const std::string& path) { m_AnisotropyFlowPath = path; m_UseAnisotropyFlowMap = !path.empty(); }

        const std::string& GetDetailNormalPath() const { return m_DetailNormalPath; }
        bool UseDetailNormalMap() const { return m_UseDetailNormalMap && !m_DetailNormalPath.empty(); }
        bool IsDetailNormalMapEnabled() const { return m_UseDetailNormalMap; }
        void SetUseDetailNormalMap(bool value) { m_UseDetailNormalMap = value; }
        void SetDetailNormalPath(const std::string& path) { m_DetailNormalPath = path; m_UseDetailNormalMap = !path.empty(); }

        const std::string& GetDetailMaskPath() const { return m_DetailMaskPath; }
        bool UseDetailMaskMap() const { return m_UseDetailMaskMap && !m_DetailMaskPath.empty(); }
        bool IsDetailMaskMapEnabled() const { return m_UseDetailMaskMap; }
        void SetUseDetailMaskMap(bool value) { m_UseDetailMaskMap = value; }
        void SetDetailMaskPath(const std::string& path) { m_DetailMaskPath = path; m_UseDetailMaskMap = !path.empty(); }

        float GetDetailNormalStrength() const { return m_DetailNormalStrength; }
        void SetDetailNormalStrength(float value) {
            m_DetailNormalStrength = MaterialParameterBounds::ClampFinite(
                value, MaterialParameterBounds::MinDetailNormalStrength, MaterialParameterBounds::MaxDetailNormalStrength,
                MaterialParameterBounds::DefaultDetailNormalStrength);
        }
        glm::vec2 GetDetailUVScale() const { return m_DetailUVScale; }
        void SetDetailUVScale(glm::vec2 value) { m_DetailUVScale = MaterialParameterBounds::SanitizeVec2(value, glm::vec2(1.0f)); }
        glm::vec2 GetDetailUVOffset() const { return m_DetailUVOffset; }
        void SetDetailUVOffset(glm::vec2 value) { m_DetailUVOffset = MaterialParameterBounds::SanitizeVec2(value, glm::vec2(0.0f)); }

        bool GetRefractionEnabled() const { return m_RefractionEnabled; }
        void SetRefractionEnabled(bool value) { m_RefractionEnabled = value; }
        float GetRefractionStrength() const { return m_RefractionStrength; }
        void SetRefractionStrength(float value) {
            m_RefractionStrength = MaterialParameterBounds::ClampFinite(
                value, MaterialParameterBounds::MinRefractionStrength, MaterialParameterBounds::MaxRefractionStrength,
                MaterialParameterBounds::DefaultRefractionStrength);
        }
        float GetRefractionIOR() const { return m_RefractionIOR; }
        void SetRefractionIOR(float value) {
            m_RefractionIOR = MaterialParameterBounds::ClampFinite(
                value, MaterialParameterBounds::MinRefractionIOR, MaterialParameterBounds::MaxRefractionIOR,
                MaterialParameterBounds::DefaultRefractionIOR);
        }
        float GetRefractionThickness() const { return m_RefractionThickness; }
        void SetRefractionThickness(float value) {
            m_RefractionThickness = MaterialParameterBounds::ClampFinite(
                value, MaterialParameterBounds::MinRefractionThickness, MaterialParameterBounds::MaxRefractionThickness,
                MaterialParameterBounds::DefaultRefractionThickness);
        }
        glm::vec3 GetRefractionTint() const { return m_RefractionTint; }
        void SetRefractionTint(glm::vec3 value) {
            m_RefractionTint = MaterialParameterBounds::ClampVec3(value, 0.0f, 1.0f, glm::vec3(1.0f));
        }

        // M14-U8 Advanced Materials: Sheen, Subsurface, Absorption
        bool GetSheenEnabled() const { return m_SheenEnabled; }
        void SetSheenEnabled(bool value) { m_SheenEnabled = value; }
        const glm::vec3& GetSheenColor() const { return m_SheenColor; }
        void SetSheenColor(const glm::vec3& value) {
            m_SheenColor = MaterialParameterBounds::ClampVec3(value, 0.0f, 1.0f, glm::vec3(1.0f));
        }
        float GetSheenRoughness() const { return m_SheenRoughness; }
        void SetSheenRoughness(float value) {
            m_SheenRoughness = MaterialParameterBounds::ClampFinite(
                value, MaterialParameterBounds::MinSheenRoughness, MaterialParameterBounds::MaxSheenRoughness,
                MaterialParameterBounds::DefaultSheenRoughness);
        }

        bool GetSubsurfaceEnabled() const { return m_SubsurfaceEnabled; }
        void SetSubsurfaceEnabled(bool value) { m_SubsurfaceEnabled = value; }
        const glm::vec3& GetSubsurfaceColor() const { return m_SubsurfaceColor; }
        void SetSubsurfaceColor(const glm::vec3& value) {
            m_SubsurfaceColor = MaterialParameterBounds::ClampVec3(value, 0.0f, 1.0f, glm::vec3(1.0f, 0.8f, 0.7f));
        }
        float GetSubsurfaceRadius() const { return m_SubsurfaceRadius; }
        void SetSubsurfaceRadius(float value) {
            m_SubsurfaceRadius = MaterialParameterBounds::ClampFinite(
                value, MaterialParameterBounds::MinSubsurfaceRadius, MaterialParameterBounds::MaxSubsurfaceRadius,
                MaterialParameterBounds::DefaultSubsurfaceRadius);
        }

        bool GetAbsorptionEnabled() const { return m_AbsorptionEnabled; }
        void SetAbsorptionEnabled(bool value) { m_AbsorptionEnabled = value; }
        const glm::vec3& GetAbsorptionColor() const { return m_AbsorptionColor; }
        void SetAbsorptionColor(const glm::vec3& value) {
            m_AbsorptionColor = MaterialParameterBounds::ClampMinVec3(value, 0.0f);
        }
        float GetDispersion() const { return m_Dispersion; }
        void SetDispersion(float value) {
            m_Dispersion = MaterialParameterBounds::ClampFinite(
                value, MaterialParameterBounds::MinDispersion, MaterialParameterBounds::MaxDispersion, 0.0f);
        }

        // Automotive & Advanced Shading (Clearcoat & Anisotropy)
        float GetClearcoatStrength() const { return m_ClearcoatStrength; }
        float& GetClearcoatStrengthRef() { return m_ClearcoatStrength; }
        void SetClearcoatStrength(float val) {
            m_ClearcoatStrength = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinClearcoatStrength, MaterialParameterBounds::MaxClearcoatStrength, 0.0f);
        }

        float GetClearcoatRoughness() const { return m_ClearcoatRoughness; }
        float& GetClearcoatRoughnessRef() { return m_ClearcoatRoughness; }
        void SetClearcoatRoughness(float val) {
            m_ClearcoatRoughness = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinClearcoatRoughness, MaterialParameterBounds::MaxClearcoatRoughness,
                MaterialParameterBounds::DefaultClearcoatRoughness);
        }

        float GetAnisotropyStrength() const { return m_AnisotropyStrength; }
        float& GetAnisotropyStrengthRef() { return m_AnisotropyStrength; }
        void SetAnisotropyStrength(float val) {
            m_AnisotropyStrength = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinAnisotropyStrength, MaterialParameterBounds::MaxAnisotropyStrength, 0.0f);
        }

        float GetAnisotropyRotation() const { return m_AnisotropyRotation; }
        float& GetAnisotropyRotationRef() { return m_AnisotropyRotation; }
        void SetAnisotropyRotation(float val) {
            m_AnisotropyRotation = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinAnisotropyRotation, MaterialParameterBounds::MaxAnisotropyRotation, 0.0f);
        }

        // Custom HLSL Shader Overrides
        bool GetUseCustomShader() const { return m_UseCustomShader; }
        bool& GetUseCustomShaderRef() { return m_UseCustomShader; }
        void SetUseCustomShader(bool use) { m_UseCustomShader = use; }

        const std::string& GetCustomShaderPath() const { return m_CustomShaderPath; }
        std::string& GetCustomShaderPathRef() { return m_CustomShaderPath; }
        void SetCustomShaderPath(const std::string& path) { m_CustomShaderPath = path; }

        // Surface Options (Unity / Unreal Standard)
        SurfaceType GetSurfaceType() const { return m_SurfaceType; }
        void SetSurfaceType(SurfaceType type) {
            m_SurfaceType = type;
            if (type == SurfaceType::Transparent || type == SurfaceType::Additive) m_DepthWrite = false;
            else m_DepthWrite = true;
        }

        CullMode GetCullMode() const { return m_CullMode; }
        void SetCullMode(CullMode mode) { m_CullMode = mode; }

        float GetAlphaCutoff() const { return m_AlphaCutoff; }
        float& GetAlphaCutoffRef() { return m_AlphaCutoff; }
        void SetAlphaCutoff(float cutoff) {
            m_AlphaCutoff = MaterialParameterBounds::ClampFinite(
                cutoff, MaterialParameterBounds::MinAlphaCutoff, MaterialParameterBounds::MaxAlphaCutoff,
                MaterialParameterBounds::DefaultAlphaCutoff);
        }

        bool GetDepthWrite() const { return m_DepthWrite; }
        bool& GetDepthWriteRef() { return m_DepthWrite; }
        void SetDepthWrite(bool depthWrite) { m_DepthWrite = depthWrite; }

        // Advanced Options (Unity URP Standard)
        bool GetEnableSpecularHighlights() const { return m_EnableSpecularHighlights; }
        bool& GetEnableSpecularHighlightsRef() { return m_EnableSpecularHighlights; }
        void SetEnableSpecularHighlights(bool enable) { m_EnableSpecularHighlights = enable; }

        bool GetEnableEnvironmentReflections() const { return m_EnableEnvironmentReflections; }
        bool& GetEnableEnvironmentReflectionsRef() { return m_EnableEnvironmentReflections; }
        void SetEnableEnvironmentReflections(bool enable) { m_EnableEnvironmentReflections = enable; }

        int GetRenderQueue() const { return m_RenderQueue; }
        int& GetRenderQueueRef() { return m_RenderQueue; }
        void SetRenderQueue(int queue) {
            m_RenderQueue = std::clamp(queue, MaterialParameterBounds::MinRenderQueue, MaterialParameterBounds::MaxRenderQueue);
        }

        // Dynamic Shader Properties (Phase 38.2)
        const std::vector<ShaderPropertyInstance>& GetCustomProperties() const { return m_CustomProperties; }
        std::vector<ShaderPropertyInstance>& GetCustomPropertiesRef() { return m_CustomProperties; }
        void SetCustomProperties(const std::vector<ShaderPropertyInstance>& props) { m_CustomProperties = props; }
        KITE_API void SetCustomFloat(const std::string& name, float value);
        KITE_API float GetCustomFloat(const std::string& name, float defaultVal = 0.0f) const;
        KITE_API void SetCustomVec4(const std::string& name, const glm::vec4& value);
        KITE_API glm::vec4 GetCustomVec4(const std::string& name, const glm::vec4& defaultVal = glm::vec4(0.0f)) const;
        KITE_API void SetCustomTexture(const std::string& name, const std::string& path);
        KITE_API std::string GetCustomTexture(const std::string& name) const;

        // PBR Core Properties
        const glm::vec4& GetAlbedoColor() const { return m_AlbedoColor; }
        glm::vec4& GetAlbedoColorRef() { return m_AlbedoColor; }
        void SetAlbedoColor(const glm::vec4& color) { m_AlbedoColor = MaterialParameterBounds::SanitizeAlbedo(color); }

        float GetRoughness() const { return m_Roughness; }
        float& GetRoughnessRef() { return m_Roughness; }
        void SetRoughness(float roughness) {
            m_Roughness = MaterialParameterBounds::ClampFinite(
                roughness, 0.0f, MaterialParameterBounds::MaxRoughness, MaterialParameterBounds::DefaultRoughness);
        }

        float GetMetallic() const { return m_Metallic; }
        float& GetMetallicRef() { return m_Metallic; }
        void SetMetallic(float metallic) {
            m_Metallic = MaterialParameterBounds::ClampFinite(
                metallic, MaterialParameterBounds::MinMetallic, MaterialParameterBounds::MaxMetallic,
                MaterialParameterBounds::DefaultMetallic);
        }

        float GetNormalStrength() const { return m_NormalStrength; }
        float& GetNormalStrengthRef() { return m_NormalStrength; }
        void SetNormalStrength(float strength) {
            m_NormalStrength = MaterialParameterBounds::ClampFinite(
                strength, MaterialParameterBounds::MinNormalStrength, MaterialParameterBounds::MaxNormalStrength,
                MaterialParameterBounds::DefaultNormalStrength);
        }

        const glm::vec3& GetEmissionColor() const { return m_EmissionColor; }
        glm::vec3& GetEmissionColorRef() { return m_EmissionColor; }
        void SetEmissionColor(const glm::vec3& color) { m_EmissionColor = MaterialParameterBounds::ClampMinVec3(color, 0.0f); }

        float GetEmissionIntensity() const { return m_EmissionIntensity; }
        float& GetEmissionIntensityRef() { return m_EmissionIntensity; }
        void SetEmissionIntensity(float intensity) {
            m_EmissionIntensity = MaterialParameterBounds::ClampMinFinite(
                intensity, MaterialParameterBounds::MinEmissionIntensity, 0.0f);
        }

        const glm::vec2& GetUVScale() const { return m_UVScale; }
        glm::vec2& GetUVScaleRef() { return m_UVScale; }
        void SetUVScale(const glm::vec2& uvScale) { m_UVScale = MaterialParameterBounds::SanitizeVec2(uvScale, glm::vec2(1.0f)); }

        const glm::vec2& GetUVTiling() const { return m_UVScale; }
        glm::vec2& GetUVTilingRef() { return m_UVScale; }
        void SetUVTiling(const glm::vec2& uvTiling) { m_UVScale = MaterialParameterBounds::SanitizeVec2(uvTiling, glm::vec2(1.0f)); }

        const glm::vec2& GetUVOffset() const { return m_UVOffset; }
        glm::vec2& GetUVOffsetRef() { return m_UVOffset; }
        void SetUVOffset(const glm::vec2& uvOffset) { m_UVOffset = MaterialParameterBounds::SanitizeVec2(uvOffset, glm::vec2(0.0f)); }

        // Texture Slots
        const std::string& GetAlbedoPath() const { return m_AlbedoPath; }
        bool UseAlbedoMap() const { return m_UseAlbedoMap && !m_AlbedoPath.empty(); }
        bool IsAlbedoMapEnabled() const { return m_UseAlbedoMap; }
        void SetUseAlbedoMap(bool use) { m_UseAlbedoMap = use; }
        KITE_API void SetAlbedoPath(const std::string& path);
        KITE_API void ClearAlbedoTexture();

        const std::string& GetNormalPath() const { return m_NormalPath; }
        bool UseNormalMap() const { return m_UseNormalMap && !m_NormalPath.empty(); }
        bool IsNormalMapEnabled() const { return m_UseNormalMap; }
        void SetUseNormalMap(bool use) { m_UseNormalMap = use; }
        KITE_API void SetNormalPath(const std::string& path);
        KITE_API void ClearNormalTexture();

        const std::string& GetRoughnessPath() const { return m_RoughnessPath; }
        bool UseRoughnessMap() const { return m_UseRoughnessMap && !m_RoughnessPath.empty(); }
        bool IsRoughnessMapEnabled() const { return m_UseRoughnessMap; }
        void SetUseRoughnessMap(bool use) { m_UseRoughnessMap = use; }
        KITE_API void SetRoughnessPath(const std::string& path);
        KITE_API void ClearRoughnessTexture();

        const std::string& GetMetallicPath() const { return m_MetallicPath; }
        bool UseMetallicMap() const { return m_UseMetallicMap && !m_MetallicPath.empty(); }
        bool IsMetallicMapEnabled() const { return m_UseMetallicMap; }
        void SetUseMetallicMap(bool use) { m_UseMetallicMap = use; }
        KITE_API void SetMetallicPath(const std::string& path);
        KITE_API void ClearMetallicTexture();

        float GetAO() const { return m_AOStrength; }
        float& GetAORef() { return m_AOStrength; }
        void SetAO(float ao) {
            m_AOStrength = MaterialParameterBounds::ClampFinite(
                ao, MaterialParameterBounds::MinAO, MaterialParameterBounds::MaxAO, MaterialParameterBounds::DefaultAO);
        }
        const std::string& GetAOPath() const { return m_AOPath; }
        bool UseAOMap() const { return m_UseAOMap && !m_AOPath.empty(); }
        bool IsAOMapEnabled() const { return m_UseAOMap; }
        void SetUseAOMap(bool use) { m_UseAOMap = use; }
        KITE_API void SetAOPath(const std::string& path);
        KITE_API void ClearAOTexture();

        const std::string& GetEmissivePath() const { return m_EmissivePath; }
        bool UseEmissiveMap() const { return m_UseEmissiveMap && !m_EmissivePath.empty(); }
        bool IsEmissiveMapEnabled() const { return m_UseEmissiveMap; }
        void SetUseEmissiveMap(bool use) { m_UseEmissiveMap = use; }
        KITE_API void SetEmissivePath(const std::string& path);
        KITE_API void ClearEmissiveTexture();

        // M51 Surface Relief & Displacement (Height / POM / Nanite Tessellation)
        const std::string& GetHeightPath() const { return m_HeightPath; }
        bool UseHeightMap() const { return m_UseHeightMap && !m_HeightPath.empty(); }
        bool IsHeightMapEnabled() const { return m_UseHeightMap; }
        void SetUseHeightMap(bool use) { m_UseHeightMap = use; }
        KITE_API void SetHeightPath(const std::string& path);
        KITE_API void ClearHeightTexture();

        MaterialReliefMode GetReliefMode() const { return m_ReliefMode; }
        void SetReliefMode(MaterialReliefMode mode) { m_ReliefMode = mode; }

        float GetHeightScale() const { return m_HeightScale; }
        float& GetHeightScaleRef() { return m_HeightScale; }
        void SetHeightScale(float val) {
            m_HeightScale = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinHeightScale, MaterialParameterBounds::MaxHeightScale,
                MaterialParameterBounds::DefaultHeightScale);
        }

        int GetParallaxMinSteps() const { return m_ParallaxMinSteps; }
        int& GetParallaxMinStepsRef() { return m_ParallaxMinSteps; }
        void SetParallaxMinSteps(int steps) {
            m_ParallaxMinSteps = std::clamp(steps, MaterialParameterBounds::MinParallaxSteps, MaterialParameterBounds::MaxParallaxSteps);
            if (m_ParallaxMaxSteps < m_ParallaxMinSteps) m_ParallaxMaxSteps = m_ParallaxMinSteps;
        }

        int GetParallaxMaxSteps() const { return m_ParallaxMaxSteps; }
        int& GetParallaxMaxStepsRef() { return m_ParallaxMaxSteps; }
        void SetParallaxMaxSteps(int steps) {
            m_ParallaxMaxSteps = std::clamp(steps, m_ParallaxMinSteps, MaterialParameterBounds::MaxParallaxSteps);
        }

        float GetParallaxReferencePlane() const { return m_ParallaxReferencePlane; }
        float& GetParallaxReferencePlaneRef() { return m_ParallaxReferencePlane; }
        void SetParallaxReferencePlane(float val) {
            m_ParallaxReferencePlane = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinParallaxReferencePlane, MaterialParameterBounds::MaxParallaxReferencePlane,
                MaterialParameterBounds::DefaultParallaxReferencePlane);
        }

        float GetPOMSelfShadowStrength() const { return m_POMSelfShadowStrength; }
        float& GetPOMSelfShadowStrengthRef() { return m_POMSelfShadowStrength; }
        void SetPOMSelfShadowStrength(float val) {
            m_POMSelfShadowStrength = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinPOMSelfShadowStrength, MaterialParameterBounds::MaxPOMSelfShadowStrength,
                MaterialParameterBounds::DefaultPOMSelfShadowStrength);
        }

        float GetDisplacementMagnitude() const { return m_DisplacementMagnitude; }
        float& GetDisplacementMagnitudeRef() { return m_DisplacementMagnitude; }
        void SetDisplacementMagnitude(float val) {
            m_DisplacementMagnitude = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinDisplacementMagnitude, MaterialParameterBounds::MaxDisplacementMagnitude,
                MaterialParameterBounds::DefaultDisplacementMagnitude);
        }

        float GetDisplacementCenter() const { return m_DisplacementCenter; }
        float& GetDisplacementCenterRef() { return m_DisplacementCenter; }
        void SetDisplacementCenter(float val) {
            m_DisplacementCenter = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinDisplacementCenter, MaterialParameterBounds::MaxDisplacementCenter,
                MaterialParameterBounds::DefaultDisplacementCenter);
        }

        bool GetPackORMHeightInAlpha() const { return m_PackORMHeightInAlpha; }
        bool& GetPackORMHeightInAlphaRef() { return m_PackORMHeightInAlpha; }
        void SetPackORMHeightInAlpha(bool enable) { m_PackORMHeightInAlpha = enable; }

        // M51 Part II UE5 PBR Fidelity & Normal Convention
        bool GetFlipNormalY() const { return m_FlipNormalY; }
        bool& GetFlipNormalYRef() { return m_FlipNormalY; }
        void SetFlipNormalY(bool flip) { m_FlipNormalY = flip; }

        float GetSpecular() const { return m_Specular; }
        float& GetSpecularRef() { return m_Specular; }
        void SetSpecular(float val) {
            m_Specular = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinSpecular, MaterialParameterBounds::MaxSpecular,
                MaterialParameterBounds::DefaultSpecular);
        }

        float GetMicroShadowStrength() const { return m_MicroShadowStrength; }
        float& GetMicroShadowStrengthRef() { return m_MicroShadowStrength; }
        void SetMicroShadowStrength(float val) {
            m_MicroShadowStrength = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinMicroShadowStrength, MaterialParameterBounds::MaxMicroShadowStrength,
                MaterialParameterBounds::DefaultMicroShadowStrength);
        }

        float GetSpecularAAStrength() const { return m_SpecularAAStrength; }
        float& GetSpecularAAStrengthRef() { return m_SpecularAAStrength; }
        void SetSpecularAAStrength(float val) {
            m_SpecularAAStrength = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinSpecularAAStrength, MaterialParameterBounds::MaxSpecularAAStrength,
                MaterialParameterBounds::DefaultSpecularAAStrength);
        }

        bool GetEnablePOMPixelDepthOffset() const { return m_EnablePOMPixelDepthOffset; }
        bool& GetEnablePOMPixelDepthOffsetRef() { return m_EnablePOMPixelDepthOffset; }
        void SetEnablePOMPixelDepthOffset(bool enable) { m_EnablePOMPixelDepthOffset = enable; }

        float GetPixelDepthOffsetScale() const { return m_PixelDepthOffsetScale; }
        float& GetPixelDepthOffsetScaleRef() { return m_PixelDepthOffsetScale; }
        void SetPixelDepthOffsetScale(float val) {
            m_PixelDepthOffsetScale = MaterialParameterBounds::ClampFinite(
                val, MaterialParameterBounds::MinPixelDepthOffsetScale, MaterialParameterBounds::MaxPixelDepthOffsetScale,
                MaterialParameterBounds::DefaultPixelDepthOffsetScale);
        }

        MaterialShadingModel GetMaterialShadingModel() const { return m_MaterialShadingModel; }
        void SetMaterialShadingModel(MaterialShadingModel model) { m_MaterialShadingModel = model; }

        KITE_API void ResetTextures();
        KITE_API void ResetToDefault();

        // Presets
        KITE_API void SetPresetCarPaintRed();
        KITE_API void SetPresetCarPaintBlue();
        KITE_API void SetPresetCarPaintSilver();
        KITE_API void SetPresetChrome();
        KITE_API void SetPresetGold();
        KITE_API void SetPresetCopper();
        KITE_API void SetPresetRubber();
        KITE_API void SetPresetAluminum();
        KITE_API void SetPresetObsidian();
        KITE_API void SetPresetPlastic();
        KITE_API void SetPresetCastIron();
        KITE_API void SetPresetHeadlightLED();
        KITE_API void SetPresetTaillightLED();
        KITE_API void SetPresetGlass();
        KITE_API void SetPresetFoliage();

        // Serialization
        KITE_API bool Save(const std::filesystem::path& filepath) const;
        // Metadata-only loading preserves extraction without GPU allocation.
        KITE_API bool Load(const std::filesystem::path& filepath, bool resolveTextures = true);

        // Factory
        KITE_API static std::shared_ptr<Material> Create(const std::string& name = "Material", UUID handle = 0);
        KITE_API static std::shared_ptr<Material> LoadFromFile(const std::filesystem::path& filepath);

    private:
        std::string m_CustomShaderDiagnostic; // Transient renderer status; never serialized.
        mutable UUID m_Handle = 0; // Cached file identity, assigned only after successful persistence.
        std::string m_Name;
        std::filesystem::path m_FilePath;

        SurfaceType m_SurfaceType = SurfaceType::Opaque;
        CullMode m_CullMode = CullMode::Back;
        float m_AlphaCutoff = 0.5f;
        bool m_DepthWrite = true;
        bool m_EnableSpecularHighlights = true;
        bool m_EnableEnvironmentReflections = true;
        int m_RenderQueue = 2000;
        bool m_UseCustomShader = false;
        std::string m_CustomShaderPath;
        std::vector<ShaderPropertyInstance> m_CustomProperties;

        glm::vec4 m_AlbedoColor{ 1.0f, 1.0f, 1.0f, 1.0f };
        float m_Roughness = 0.5f;
        float m_Metallic = 0.0f;
        float m_NormalStrength = 1.0f;
        float m_DetailNormalStrength = 1.0f;
        glm::vec2 m_DetailUVScale = {1.0f,1.0f};
        glm::vec2 m_DetailUVOffset = {0.0f,0.0f};
        bool m_RefractionEnabled = false;
        float m_RefractionStrength = 1.0f;
        float m_RefractionIOR = 1.5f;
        float m_RefractionThickness = 0.1f;
        glm::vec3 m_RefractionTint = {1.0f,1.0f,1.0f};
        bool m_SheenEnabled = false;
        glm::vec3 m_SheenColor{ 1.0f, 1.0f, 1.0f };
        float m_SheenRoughness = 0.5f;
        bool m_SubsurfaceEnabled = false;
        glm::vec3 m_SubsurfaceColor{ 1.0f, 0.8f, 0.7f };
        float m_SubsurfaceRadius = 1.0f;
        bool m_AbsorptionEnabled = false;
        glm::vec3 m_AbsorptionColor{ 0.0f, 0.0f, 0.0f };
        float m_Dispersion = 0.0f;
        float m_ClearcoatStrength = 0.0f;
        float m_ClearcoatRoughness = 0.04f;
        float m_AnisotropyStrength = 0.0f;
        float m_AnisotropyRotation = 0.0f;
        glm::vec3 m_EmissionColor{ 0.0f, 0.0f, 0.0f };
        float m_EmissionIntensity = 0.0f;
        glm::vec2 m_UVScale{ 1.0f, 1.0f };
        glm::vec2 m_UVOffset{ 0.0f, 0.0f };

        TextureMode m_TextureMode = TextureMode::SeparateMaps;
        std::string m_ClearcoatPath;
        bool m_UseClearcoatMap = false;
        std::string m_AnisotropyFlowPath;
        bool m_UseAnisotropyFlowMap = false;
        std::string m_DetailNormalPath;
        bool m_UseDetailNormalMap = false;
        std::string m_DetailMaskPath;
        bool m_UseDetailMaskMap = false;
        std::string m_ORMPath;
        bool m_UseORMMap = false;

        std::string m_AlbedoPath;
        bool m_UseAlbedoMap = false;

        std::string m_NormalPath;
        bool m_UseNormalMap = false;

        std::string m_RoughnessPath;
        bool m_UseRoughnessMap = false;

        std::string m_MetallicPath;
        bool m_UseMetallicMap = false;

        float m_AOStrength = 1.0f;
        std::string m_AOPath;
        bool m_UseAOMap = false;

        std::string m_EmissivePath;
        bool m_UseEmissiveMap = false;

        std::string m_HeightPath;
        bool m_UseHeightMap = false;
        MaterialReliefMode m_ReliefMode = MaterialReliefMode::None;
        float m_HeightScale = MaterialParameterBounds::DefaultHeightScale;
        int m_ParallaxMinSteps = MaterialParameterBounds::DefaultParallaxMinSteps;
        int m_ParallaxMaxSteps = MaterialParameterBounds::DefaultParallaxMaxSteps;
        float m_ParallaxReferencePlane = MaterialParameterBounds::DefaultParallaxReferencePlane;
        float m_POMSelfShadowStrength = MaterialParameterBounds::DefaultPOMSelfShadowStrength;
        float m_DisplacementMagnitude = MaterialParameterBounds::DefaultDisplacementMagnitude;
        float m_DisplacementCenter = MaterialParameterBounds::DefaultDisplacementCenter;
        bool m_PackORMHeightInAlpha = false;
        bool m_FlipNormalY = false;
        float m_Specular = MaterialParameterBounds::DefaultSpecular;
        float m_MicroShadowStrength = MaterialParameterBounds::DefaultMicroShadowStrength;
        float m_SpecularAAStrength = MaterialParameterBounds::DefaultSpecularAAStrength;
        bool m_EnablePOMPixelDepthOffset = false;
        float m_PixelDepthOffsetScale = MaterialParameterBounds::DefaultPixelDepthOffsetScale;
        MaterialShadingModel m_MaterialShadingModel = MaterialShadingModel::DefaultLit;
    };

}
