#pragma once
#include <Kite/DataComponents.hpp>
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/RayTracingData.hpp>
#include <Kite/MeshVisibility.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/FileSystem.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <entt/entt.hpp>
#include <string>
#include <vector>
#include <memory>
#include <algorithm>
#include <cmath>
#include <Kite/RHI/RHIMaterial.hpp>

namespace Kite {
    struct KiteMeshSource;

    namespace RHI {
        class RHIMesh;
        class RHIMaterial;
    }

    struct MeshInstance3D {
        // Immutable imported geometry cache; authored identity remains AssetPath.
        std::shared_ptr<const KiteMeshSource> Source;
        std::string AssetPath;
        std::shared_ptr<RHI::RHIMesh> RHIMeshAsset = nullptr; // Multi-backend RHI Mesh (Direct3D 12 / Vulkan)
        std::shared_ptr<RHI::RHIMaterial> RHIMaterialAsset = nullptr; // Multi-backend RHI PBR Material

        // Visual Caro (Checkerboard) material properties
        int PatternMode = 1; // 0: World XZ Caro (Floor only), 1: Local 3D Caro (Default for 3D meshes), 2: Spherical Caro, 3: Solid Color
        float TileScale = 4.0f; // Default 4.0 so procedural checker tiles are immediately visible
        glm::vec4 Color1{ 0.88f, 0.89f, 0.92f, 1.0f }; // Titanium Silver
        glm::vec4 Color2{ 0.45f, 0.48f, 0.52f, 1.0f }; // Slate Graphite
        bool ReceiveDecals = true;
        uint32_t DecalReceiverMask = 0xFFFFFFFFu;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        float MaxWPOExtent = 0.0f;
        RTParticipationMode RTParticipation = RTParticipationMode::Default;
        bool CastRTShadows = true;
        bool VisibleInRTReflections = true;
        float MaxDrawDistance = 0.0f;
        float MinScreenSizePx = 0.0f;
        uint32_t WorldPartitionLayer = 0;
        HLODParticipationMode HLODParticipation = HLODParticipationMode::Include;

        MeshInstance3D() = default;
        MeshInstance3D(int patternMode, float tileScale, const glm::vec4& c1, const glm::vec4& c2)
            : PatternMode(patternMode), TileScale(tileScale), Color1(c1), Color2(c2) {}
        MeshInstance3D(const std::string& assetPath, int patternMode, float tileScale, const glm::vec4& c1, const glm::vec4& c2)
            : AssetPath(assetPath), PatternMode(patternMode), TileScale(tileScale), Color1(c1), Color2(c2) {}
        MeshInstance3D(const std::shared_ptr<RHI::RHIMesh>& rhiMesh, int patternMode, float tileScale, const glm::vec4& c1, const glm::vec4& c2)
            : RHIMeshAsset(rhiMesh), PatternMode(patternMode), TileScale(tileScale), Color1(c1), Color2(c2) {}
        MeshInstance3D(const std::shared_ptr<RHI::RHIMesh>& rhiMesh, const std::string& assetPath, int patternMode, float tileScale, const glm::vec4& c1, const glm::vec4& c2)
            : RHIMeshAsset(rhiMesh), AssetPath(assetPath), PatternMode(patternMode), TileScale(tileScale), Color1(c1), Color2(c2) {}
        MeshInstance3D(const std::shared_ptr<RHI::RHIMesh>& rhiMesh, const std::shared_ptr<RHI::RHIMaterial>& rhiMat)
            : RHIMeshAsset(rhiMesh), RHIMaterialAsset(rhiMat) {}
    };
    using MeshComponent = MeshInstance3D; // Backward compatibility alias

    struct MaterialComponent {
        UUID MaterialHandle = 0; // AssetHandle (0 = inline / custom / unlinked)
        std::shared_ptr<Material> MaterialAsset = nullptr; // Cached pointer for zero runtime lookup cost
        std::shared_ptr<RHI::RHIMaterial> RHIMaterialAsset = nullptr; // Multi-backend RHI PBR Material
        std::string AssetPath; // Unified .kiteasset file path

        // Surface Options (Unity / Unreal Standard)
        Kite::SurfaceType SurfaceType = Kite::SurfaceType::Opaque;
        Kite::CullMode CullMode = Kite::CullMode::Back;
        float AlphaCutoff = 0.5f;
        bool DepthWrite = true;
        glm::vec2 UVOffset{ 0.0f, 0.0f };

        // Advanced Options (Unity URP Standard)
        bool EnableSpecularHighlights = true;
        bool EnableEnvironmentReflections = true;
        int RenderQueue = 2000;

        // Custom HLSL Shader Overrides
        bool UseCustomShader = false;
        std::string CustomShaderPath;
        std::string CustomShaderDiagnostic; // Transient renderer/inspector status.
        uint64_t CustomShaderGeneration = 0;

        // Material Graph asset binding & per-instance overrides (M16 MAT-B4)
        bool UseMaterialGraph = false;
        MaterialGraphInstance GraphInstance;

        // Texture Mode (Separate Maps vs Packed ORM)
        Kite::TextureMode TextureMode = Kite::TextureMode::SeparateMaps;
        std::string ORMPath;
        bool UseORMMap = false;
        std::string ClearcoatPath;
        bool UseClearcoatMap=false;
        std::string AnisotropyFlowPath;
        bool UseAnisotropyFlowMap=false;
        std::string DetailNormalPath;
        bool UseDetailNormalMap=false;
        std::string DetailMaskPath;
        bool UseDetailMaskMap=false;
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

        // Local instance properties (active when MaterialHandle == 0 or when editing local values)
        std::string AlbedoPath;
        bool UseAlbedoMap = false;
        glm::vec4 AlbedoColor{ 1.0f, 1.0f, 1.0f, 1.0f };

        std::string NormalPath;
        bool UseNormalMap = false;
        float NormalStrength = 1.0f;

        std::string RoughnessPath;
        bool UseRoughnessMap = false;
        float Roughness = 0.5f;

        std::string MetallicPath;
        bool UseMetallicMap = false;
        float Metallic = 0.0f;

        std::string AOPath;
        bool UseAOMap = false;
        float AOStrength = 1.0f;

        std::string EmissivePath;
        bool UseEmissiveMap = false;

        // M51 Surface Relief & Displacement
        std::string HeightPath;
        bool UseHeightMap = false;
        MaterialReliefMode ReliefMode = MaterialReliefMode::None;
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
        MaterialShadingModel ShadingModelUE = MaterialShadingModel::DefaultLit;

        glm::vec3 EmissionColor{ 0.0f, 0.0f, 0.0f };
        float EmissionIntensity = 0.0f;

        glm::vec2 UVScale{ 1.0f, 1.0f };

        // Dynamic Shader Properties (Phase 38.2)
        std::vector<ShaderPropertyInstance> CustomProperties;

        // Transient runtime DynamicMaterialInstance state (never serialized)
        bool IsDynamicMaterialInstance = false;
        uint64_t DynamicInstanceId = 0ull;

        MaterialComponent() = default;

        MaterialComponent(UUID handle, const std::shared_ptr<Material>& asset)
            : MaterialHandle(handle), MaterialAsset(asset) {
            SyncFromAsset();
        }

        bool HasAsset() const { return (MaterialAsset && (MaterialHandle != 0 || !MaterialAsset->GetFilePath().empty())) || !AssetPath.empty(); }

        void SetAsset(UUID handle, const std::shared_ptr<Material>& asset) {
            MaterialHandle = handle;
            MaterialAsset = asset;
            UseMaterialGraph = false;
            GraphInstance.Overrides.clear();
            GraphInstance.TextureOverrides.clear();
            SyncFromAsset();
        }

        void SetMaterialGraphAsset(UUID handle, const std::string& assetPath) {
            MaterialHandle = handle;
            MaterialAsset.reset();
            AssetPath = assetPath;
            UseMaterialGraph = true;
            UseCustomShader = false;
            CustomShaderPath.clear();
            CustomProperties.clear();
            CustomShaderDiagnostic.clear();
            CustomShaderGeneration = 0;
            GraphInstance.Overrides.clear();
            GraphInstance.TextureOverrides.clear();
            SyncToRHI();
        }

        void ResetGraphOverridesToDefault() {
            GraphInstance.Overrides.clear();
            GraphInstance.TextureOverrides.clear();
        }

        void SyncFromAsset() {
            if (!MaterialAsset) return;
            TextureMode = MaterialAsset->GetTextureMode();
            ORMPath = MaterialAsset->GetORMPath();
            UseORMMap = MaterialAsset->IsORMMapEnabled();
            ClearcoatPath = MaterialAsset->GetClearcoatPath();
            UseClearcoatMap = MaterialAsset->IsClearcoatMapEnabled();
            AnisotropyFlowPath = MaterialAsset->GetAnisotropyFlowPath();
            UseAnisotropyFlowMap = MaterialAsset->IsAnisotropyFlowMapEnabled();
            DetailNormalPath = MaterialAsset->GetDetailNormalPath();
            UseDetailNormalMap = MaterialAsset->IsDetailNormalMapEnabled();
            DetailMaskPath = MaterialAsset->GetDetailMaskPath();
            UseDetailMaskMap = MaterialAsset->IsDetailMaskMapEnabled();
            DetailNormalStrength = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetDetailNormalStrength(), MaterialParameterBounds::MinDetailNormalStrength,
                MaterialParameterBounds::MaxDetailNormalStrength, MaterialParameterBounds::DefaultDetailNormalStrength);
            DetailUVScale = MaterialParameterBounds::SanitizeVec2(MaterialAsset->GetDetailUVScale(), glm::vec2(1.0f));
            DetailUVOffset = MaterialParameterBounds::SanitizeVec2(MaterialAsset->GetDetailUVOffset(), glm::vec2(0.0f));
            RefractionEnabled = MaterialAsset->GetRefractionEnabled();
            RefractionStrength = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetRefractionStrength(), MaterialParameterBounds::MinRefractionStrength,
                MaterialParameterBounds::MaxRefractionStrength, MaterialParameterBounds::DefaultRefractionStrength);
            RefractionIOR = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetRefractionIOR(), MaterialParameterBounds::MinRefractionIOR,
                MaterialParameterBounds::MaxRefractionIOR, MaterialParameterBounds::DefaultRefractionIOR);
            RefractionThickness = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetRefractionThickness(), MaterialParameterBounds::MinRefractionThickness,
                MaterialParameterBounds::MaxRefractionThickness, MaterialParameterBounds::DefaultRefractionThickness);
            RefractionTint = MaterialParameterBounds::ClampVec3(
                MaterialAsset->GetRefractionTint(), 0.0f, 1.0f, glm::vec3(1.0f));
            ClearcoatStrength = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetClearcoatStrength(), MaterialParameterBounds::MinClearcoatStrength,
                MaterialParameterBounds::MaxClearcoatStrength, 0.0f);
            ClearcoatRoughness = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetClearcoatRoughness(), MaterialParameterBounds::MinClearcoatRoughness,
                MaterialParameterBounds::MaxClearcoatRoughness, MaterialParameterBounds::DefaultClearcoatRoughness);
            AnisotropyStrength = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetAnisotropyStrength(), MaterialParameterBounds::MinAnisotropyStrength,
                MaterialParameterBounds::MaxAnisotropyStrength, 0.0f);
            AnisotropyRotation = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetAnisotropyRotation(), MaterialParameterBounds::MinAnisotropyRotation,
                MaterialParameterBounds::MaxAnisotropyRotation, 0.0f);
            SheenEnabled = MaterialAsset->GetSheenEnabled();
            SheenColor = MaterialParameterBounds::ClampVec3(MaterialAsset->GetSheenColor(), 0.0f, 1.0f, glm::vec3(1.0f));
            SheenRoughness = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetSheenRoughness(), MaterialParameterBounds::MinSheenRoughness,
                MaterialParameterBounds::MaxSheenRoughness, MaterialParameterBounds::DefaultSheenRoughness);
            SubsurfaceEnabled = MaterialAsset->GetSubsurfaceEnabled();
            SubsurfaceColor = MaterialParameterBounds::ClampVec3(
                MaterialAsset->GetSubsurfaceColor(), 0.0f, 1.0f, glm::vec3(1.0f, 0.8f, 0.7f));
            SubsurfaceRadius = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetSubsurfaceRadius(), MaterialParameterBounds::MinSubsurfaceRadius,
                MaterialParameterBounds::MaxSubsurfaceRadius, MaterialParameterBounds::DefaultSubsurfaceRadius);
            AbsorptionEnabled = MaterialAsset->GetAbsorptionEnabled();
            AbsorptionColor = MaterialParameterBounds::ClampMinVec3(MaterialAsset->GetAbsorptionColor(), 0.0f);
            Dispersion = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetDispersion(), MaterialParameterBounds::MinDispersion,
                MaterialParameterBounds::MaxDispersion, 0.0f);
            AlbedoColor = MaterialParameterBounds::SanitizeAlbedo(MaterialAsset->GetAlbedoColor());
            AlbedoPath = MaterialAsset->GetAlbedoPath();
            UseAlbedoMap = MaterialAsset->IsAlbedoMapEnabled();

            NormalPath = MaterialAsset->GetNormalPath();
            UseNormalMap = MaterialAsset->IsNormalMapEnabled();
            NormalStrength = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetNormalStrength(), MaterialParameterBounds::MinNormalStrength,
                MaterialParameterBounds::MaxNormalStrength, MaterialParameterBounds::DefaultNormalStrength);

            Roughness = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetRoughness(), 0.0f, MaterialParameterBounds::MaxRoughness,
                MaterialParameterBounds::DefaultRoughness);
            RoughnessPath = MaterialAsset->GetRoughnessPath();
            UseRoughnessMap = MaterialAsset->IsRoughnessMapEnabled();

            Metallic = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetMetallic(), MaterialParameterBounds::MinMetallic,
                MaterialParameterBounds::MaxMetallic, MaterialParameterBounds::DefaultMetallic);
            MetallicPath = MaterialAsset->GetMetallicPath();
            UseMetallicMap = MaterialAsset->IsMetallicMapEnabled();

            AOStrength = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetAO(), MaterialParameterBounds::MinAO,
                MaterialParameterBounds::MaxAO, MaterialParameterBounds::DefaultAO);
            AOPath = MaterialAsset->GetAOPath();
            UseAOMap = MaterialAsset->IsAOMapEnabled();

            EmissivePath = MaterialAsset->GetEmissivePath();
            UseEmissiveMap = MaterialAsset->IsEmissiveMapEnabled();

            EmissionColor = MaterialParameterBounds::ClampMinVec3(MaterialAsset->GetEmissionColor(), 0.0f);
            EmissionIntensity = MaterialParameterBounds::ClampMinFinite(
                MaterialAsset->GetEmissionIntensity(), MaterialParameterBounds::MinEmissionIntensity, 0.0f);
            UVScale = MaterialParameterBounds::SanitizeVec2(MaterialAsset->GetUVScale(), glm::vec2(1.0f));
            UVOffset = MaterialParameterBounds::SanitizeVec2(MaterialAsset->GetUVOffset(), glm::vec2(0.0f));
            SurfaceType = MaterialAsset->GetSurfaceType();
            CullMode = MaterialAsset->GetCullMode();
            AlphaCutoff = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetAlphaCutoff(), MaterialParameterBounds::MinAlphaCutoff,
                MaterialParameterBounds::MaxAlphaCutoff, MaterialParameterBounds::DefaultAlphaCutoff);
            DepthWrite = MaterialAsset->GetDepthWrite();
            EnableSpecularHighlights = MaterialAsset->GetEnableSpecularHighlights();
            EnableEnvironmentReflections = MaterialAsset->GetEnableEnvironmentReflections();
            HeightPath = MaterialAsset->GetHeightPath();
            UseHeightMap = MaterialAsset->IsHeightMapEnabled();
            ReliefMode = MaterialAsset->GetReliefMode();
            HeightScale = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetHeightScale(), MaterialParameterBounds::MinHeightScale,
                MaterialParameterBounds::MaxHeightScale, MaterialParameterBounds::DefaultHeightScale);
            ParallaxMinSteps = std::clamp(
                MaterialAsset->GetParallaxMinSteps(), MaterialParameterBounds::MinParallaxSteps,
                MaterialParameterBounds::MaxParallaxSteps);
            ParallaxMaxSteps = std::clamp(
                MaterialAsset->GetParallaxMaxSteps(), ParallaxMinSteps,
                MaterialParameterBounds::MaxParallaxSteps);
            ParallaxReferencePlane = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetParallaxReferencePlane(), MaterialParameterBounds::MinParallaxReferencePlane,
                MaterialParameterBounds::MaxParallaxReferencePlane, MaterialParameterBounds::DefaultParallaxReferencePlane);
            POMSelfShadowStrength = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetPOMSelfShadowStrength(), MaterialParameterBounds::MinPOMSelfShadowStrength,
                MaterialParameterBounds::MaxPOMSelfShadowStrength, MaterialParameterBounds::DefaultPOMSelfShadowStrength);
            DisplacementMagnitude = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetDisplacementMagnitude(), MaterialParameterBounds::MinDisplacementMagnitude,
                MaterialParameterBounds::MaxDisplacementMagnitude, MaterialParameterBounds::DefaultDisplacementMagnitude);
            DisplacementCenter = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetDisplacementCenter(), MaterialParameterBounds::MinDisplacementCenter,
                MaterialParameterBounds::MaxDisplacementCenter, MaterialParameterBounds::DefaultDisplacementCenter);
            PackORMHeightInAlpha = MaterialAsset->GetPackORMHeightInAlpha();
            FlipNormalY = MaterialAsset->GetFlipNormalY();
            Specular = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetSpecular(), MaterialParameterBounds::MinSpecular,
                MaterialParameterBounds::MaxSpecular, MaterialParameterBounds::DefaultSpecular);
            MicroShadowStrength = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetMicroShadowStrength(), MaterialParameterBounds::MinMicroShadowStrength,
                MaterialParameterBounds::MaxMicroShadowStrength, MaterialParameterBounds::DefaultMicroShadowStrength);
            SpecularAAStrength = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetSpecularAAStrength(), MaterialParameterBounds::MinSpecularAAStrength,
                MaterialParameterBounds::MaxSpecularAAStrength, MaterialParameterBounds::DefaultSpecularAAStrength);
            EnablePOMPixelDepthOffset = MaterialAsset->GetEnablePOMPixelDepthOffset();
            PixelDepthOffsetScale = MaterialParameterBounds::ClampFinite(
                MaterialAsset->GetPixelDepthOffsetScale(), MaterialParameterBounds::MinPixelDepthOffsetScale,
                MaterialParameterBounds::MaxPixelDepthOffsetScale, MaterialParameterBounds::DefaultPixelDepthOffsetScale);
            ShadingModelUE = MaterialAsset->GetMaterialShadingModel();
            RenderQueue = std::clamp(
                MaterialAsset->GetRenderQueue(), MaterialParameterBounds::MinRenderQueue, MaterialParameterBounds::MaxRenderQueue);
            UseCustomShader = MaterialAsset->GetUseCustomShader();
            CustomShaderPath = MaterialAsset->GetCustomShaderPath();
            CustomProperties = MaterialAsset->GetCustomProperties();

            SyncToRHI();
        }

        void SyncToRHI() {
            if (!RHIMaterialAsset || RHIMaterialAsset.use_count() > 1) {
                std::string name = MaterialAsset ? MaterialAsset->GetName() : "Material";
                RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>(name);
            }
            RHIMaterialAsset->SetTextureMode(TextureMode);
            RHIMaterialAsset->SetORMPath(ORMPath);
            RHIMaterialAsset->SetClearcoatStrength(ClearcoatStrength);
            RHIMaterialAsset->SetClearcoatRoughness(ClearcoatRoughness);
            RHIMaterialAsset->SetAnisotropyStrength(AnisotropyStrength);
            RHIMaterialAsset->SetAnisotropyRotation(AnisotropyRotation);
            RHIMaterialAsset->SetSurfaceType(SurfaceType);
            RHIMaterialAsset->SetCullMode(CullMode);
            RHIMaterialAsset->SetAlphaCutoff(AlphaCutoff);
            RHIMaterialAsset->SetDepthWrite(DepthWrite);
            RHIMaterialAsset->SetBaseColor(AlbedoColor);
            RHIMaterialAsset->SetRoughness(Roughness);
            RHIMaterialAsset->SetMetallic(Metallic);
            RHIMaterialAsset->SetNormalStrength(NormalStrength);
            RHIMaterialAsset->SetEmissiveColor(EmissionColor);
            RHIMaterialAsset->SetEmissiveIntensity(EmissionIntensity);
            RHIMaterialAsset->SetUVScale(UVScale);
            RHIMaterialAsset->SetUVOffset(UVOffset);
            RHIMaterialAsset->SetAO(AOStrength);
            auto& desc = RHIMaterialAsset->GetDesc();
            desc.EnableSpecularHighlights = EnableSpecularHighlights;
            desc.EnableEnvironmentReflections = EnableEnvironmentReflections;
            desc.TextureEnableMask=(1u<<static_cast<uint32_t>(RHI::RHITextureSlot::Count))-1u;
            desc.ClearcoatPath=UseClearcoatMap?ClearcoatPath:"";
            desc.AnisotropyFlowPath=UseAnisotropyFlowMap?AnisotropyFlowPath:"";
            desc.DetailNormalPath=UseDetailNormalMap?DetailNormalPath:"";
            desc.DetailMaskPath=UseDetailMaskMap?DetailMaskPath:"";
            desc.DetailNormalStrength = MaterialParameterBounds::ClampFinite(
                DetailNormalStrength, MaterialParameterBounds::MinDetailNormalStrength,
                MaterialParameterBounds::MaxDetailNormalStrength, MaterialParameterBounds::DefaultDetailNormalStrength);
            desc.DetailUVScale = MaterialParameterBounds::SanitizeVec2(DetailUVScale, glm::vec2(1.0f));
            desc.DetailUVOffset = MaterialParameterBounds::SanitizeVec2(DetailUVOffset, glm::vec2(0.0f));
            desc.RefractionEnabled = RefractionEnabled;
            desc.RefractionStrength = MaterialParameterBounds::ClampFinite(
                RefractionStrength, MaterialParameterBounds::MinRefractionStrength,
                MaterialParameterBounds::MaxRefractionStrength, MaterialParameterBounds::DefaultRefractionStrength);
            desc.RefractionIOR = MaterialParameterBounds::ClampFinite(
                RefractionIOR, MaterialParameterBounds::MinRefractionIOR,
                MaterialParameterBounds::MaxRefractionIOR, MaterialParameterBounds::DefaultRefractionIOR);
            desc.RefractionThickness = MaterialParameterBounds::ClampFinite(
                RefractionThickness, MaterialParameterBounds::MinRefractionThickness,
                MaterialParameterBounds::MaxRefractionThickness, MaterialParameterBounds::DefaultRefractionThickness);
            desc.RefractionTint = MaterialParameterBounds::ClampVec3(
                RefractionTint, 0.0f, 1.0f, glm::vec3(1.0f));
            desc.SheenEnabled = SheenEnabled;
            desc.SheenColor = MaterialParameterBounds::ClampVec3(SheenColor, 0.0f, 1.0f, glm::vec3(1.0f));
            desc.SheenRoughness = MaterialParameterBounds::ClampFinite(
                SheenRoughness, MaterialParameterBounds::MinSheenRoughness,
                MaterialParameterBounds::MaxSheenRoughness, MaterialParameterBounds::DefaultSheenRoughness);
            desc.SubsurfaceEnabled = SubsurfaceEnabled;
            desc.SubsurfaceColor = MaterialParameterBounds::ClampVec3(
                SubsurfaceColor, 0.0f, 1.0f, glm::vec3(1.0f, 0.8f, 0.7f));
            desc.SubsurfaceRadius = MaterialParameterBounds::ClampFinite(
                SubsurfaceRadius, MaterialParameterBounds::MinSubsurfaceRadius,
                MaterialParameterBounds::MaxSubsurfaceRadius, MaterialParameterBounds::DefaultSubsurfaceRadius);
            desc.AbsorptionEnabled = AbsorptionEnabled;
            desc.AbsorptionColor = MaterialParameterBounds::ClampMinVec3(AbsorptionColor, 0.0f);
            desc.Dispersion = MaterialParameterBounds::ClampFinite(
                Dispersion, MaterialParameterBounds::MinDispersion,
                MaterialParameterBounds::MaxDispersion, 0.0f);
            desc.RenderQueue = std::clamp(
                RenderQueue, MaterialParameterBounds::MinRenderQueue, MaterialParameterBounds::MaxRenderQueue);
            desc.UseORMMap = UseORMMap;
            desc.AlbedoPath = UseAlbedoMap ? AlbedoPath : "";
            desc.NormalPath = UseNormalMap ? NormalPath : "";
            desc.RoughnessPath = UseRoughnessMap ? RoughnessPath : "";
            desc.MetallicPath = UseMetallicMap ? MetallicPath : "";
            desc.AOPath = UseAOMap ? AOPath : "";
            desc.EmissivePath = UseEmissiveMap ? EmissivePath : "";
            desc.HeightPath = UseHeightMap ? HeightPath : "";
            desc.UseHeightMap = UseHeightMap;
            desc.ReliefMode = ReliefMode;
            desc.HeightScale = HeightScale;
            desc.ParallaxMinSteps = ParallaxMinSteps;
            desc.ParallaxMaxSteps = std::max(ParallaxMinSteps, ParallaxMaxSteps);
            desc.ParallaxReferencePlane = ParallaxReferencePlane;
            desc.POMSelfShadowStrength = POMSelfShadowStrength;
            desc.DisplacementMagnitude = DisplacementMagnitude;
            desc.DisplacementCenter = DisplacementCenter;
            desc.PackORMHeightInAlpha = PackORMHeightInAlpha;
            desc.FlipNormalY = FlipNormalY;
            desc.Specular = MaterialParameterBounds::ClampFinite(
                Specular, MaterialParameterBounds::MinSpecular,
                MaterialParameterBounds::MaxSpecular, MaterialParameterBounds::DefaultSpecular);
            desc.MicroShadowStrength = MaterialParameterBounds::ClampFinite(
                MicroShadowStrength, MaterialParameterBounds::MinMicroShadowStrength,
                MaterialParameterBounds::MaxMicroShadowStrength, MaterialParameterBounds::DefaultMicroShadowStrength);
            desc.SpecularAAStrength = MaterialParameterBounds::ClampFinite(
                SpecularAAStrength, MaterialParameterBounds::MinSpecularAAStrength,
                MaterialParameterBounds::MaxSpecularAAStrength, MaterialParameterBounds::DefaultSpecularAAStrength);
            desc.EnablePOMPixelDepthOffset = EnablePOMPixelDepthOffset;
            desc.PixelDepthOffsetScale = MaterialParameterBounds::ClampFinite(
                PixelDepthOffsetScale, MaterialParameterBounds::MinPixelDepthOffsetScale,
                MaterialParameterBounds::MaxPixelDepthOffsetScale, MaterialParameterBounds::DefaultPixelDepthOffsetScale);
            desc.MaterialShadingModel = ShadingModelUE;
            desc.ORMPath = UseORMMap ? ORMPath : "";
            bool hasMaps = !desc.DetailMaskPath.empty() || !desc.DetailNormalPath.empty() || !desc.AnisotropyFlowPath.empty() || !desc.ClearcoatPath.empty() || !desc.AlbedoPath.empty() || !desc.NormalPath.empty() || !desc.RoughnessPath.empty() ||
                !desc.MetallicPath.empty() || !desc.AOPath.empty() || !desc.EmissivePath.empty() || !desc.HeightPath.empty();
            desc.ShadingModel = TextureMode == Kite::TextureMode::PackedORM
                ? RHI::RHIShadingModel::PackedORMTexturedPBR
                : (hasMaps ? RHI::RHIShadingModel::TexturedPBR : RHI::RHIShadingModel::SolidColor);

        }

        void SyncToAsset() {
            if (!MaterialAsset) return;
            MaterialAsset->SetTextureMode(TextureMode);
            MaterialAsset->SetORMPath(ORMPath);
            MaterialAsset->SetUseORMMap(UseORMMap);
            MaterialAsset->SetClearcoatPath(ClearcoatPath);
            MaterialAsset->SetUseClearcoatMap(UseClearcoatMap);
            MaterialAsset->SetAnisotropyFlowPath(AnisotropyFlowPath);
            MaterialAsset->SetUseAnisotropyFlowMap(UseAnisotropyFlowMap);
            MaterialAsset->SetDetailNormalPath(DetailNormalPath);
            MaterialAsset->SetUseDetailNormalMap(UseDetailNormalMap);
            MaterialAsset->SetDetailMaskPath(DetailMaskPath);
            MaterialAsset->SetUseDetailMaskMap(UseDetailMaskMap);
            MaterialAsset->SetDetailNormalStrength(DetailNormalStrength);
            MaterialAsset->SetDetailUVScale(DetailUVScale);
            MaterialAsset->SetDetailUVOffset(DetailUVOffset);
            MaterialAsset->SetRefractionEnabled(RefractionEnabled);
            MaterialAsset->SetRefractionStrength(RefractionStrength);
            MaterialAsset->SetRefractionIOR(RefractionIOR);
            MaterialAsset->SetRefractionThickness(RefractionThickness);
            MaterialAsset->SetRefractionTint(RefractionTint);
            MaterialAsset->SetClearcoatStrength(ClearcoatStrength);
            MaterialAsset->SetClearcoatRoughness(ClearcoatRoughness);
            MaterialAsset->SetAnisotropyStrength(AnisotropyStrength);
            MaterialAsset->SetAnisotropyRotation(AnisotropyRotation);
            MaterialAsset->SetSheenEnabled(SheenEnabled);
            MaterialAsset->SetSheenColor(SheenColor);
            MaterialAsset->SetSheenRoughness(SheenRoughness);
            MaterialAsset->SetSubsurfaceEnabled(SubsurfaceEnabled);
            MaterialAsset->SetSubsurfaceColor(SubsurfaceColor);
            MaterialAsset->SetSubsurfaceRadius(SubsurfaceRadius);
            MaterialAsset->SetAbsorptionEnabled(AbsorptionEnabled);
            MaterialAsset->SetAbsorptionColor(AbsorptionColor);
            MaterialAsset->SetDispersion(Dispersion);
            MaterialAsset->SetSurfaceType(SurfaceType);
            MaterialAsset->SetCullMode(CullMode);
            MaterialAsset->SetAlphaCutoff(AlphaCutoff);
            MaterialAsset->SetDepthWrite(DepthWrite);
            MaterialAsset->SetEnableSpecularHighlights(EnableSpecularHighlights);
            MaterialAsset->SetEnableEnvironmentReflections(EnableEnvironmentReflections);
            MaterialAsset->SetRenderQueue(RenderQueue);
            MaterialAsset->SetUseCustomShader(UseCustomShader);
            MaterialAsset->SetCustomShaderPath(CustomShaderPath);
            MaterialAsset->SetUVOffset(UVOffset);
            MaterialAsset->SetCustomProperties(CustomProperties);

            MaterialAsset->SetAlbedoColor(AlbedoColor);
            MaterialAsset->SetAlbedoPath(AlbedoPath);
            MaterialAsset->SetUseAlbedoMap(UseAlbedoMap);

            MaterialAsset->SetNormalPath(NormalPath);
            MaterialAsset->SetUseNormalMap(UseNormalMap);
            MaterialAsset->SetNormalStrength(NormalStrength);

            MaterialAsset->SetRoughness(Roughness);
            MaterialAsset->SetRoughnessPath(RoughnessPath);
            MaterialAsset->SetUseRoughnessMap(UseRoughnessMap);

            MaterialAsset->SetMetallic(Metallic);
            MaterialAsset->SetMetallicPath(MetallicPath);
            MaterialAsset->SetUseMetallicMap(UseMetallicMap);

            MaterialAsset->SetAO(AOStrength);
            MaterialAsset->SetAOPath(AOPath);
            MaterialAsset->SetUseAOMap(UseAOMap);

            MaterialAsset->SetEmissivePath(EmissivePath);
            MaterialAsset->SetUseEmissiveMap(UseEmissiveMap);

            MaterialAsset->SetEmissionColor(EmissionColor);
            MaterialAsset->SetEmissionIntensity(EmissionIntensity);
            MaterialAsset->SetUVScale(UVScale);

            MaterialAsset->SetHeightPath(HeightPath);
            MaterialAsset->SetUseHeightMap(UseHeightMap);
            MaterialAsset->SetReliefMode(ReliefMode);
            MaterialAsset->SetHeightScale(HeightScale);
            MaterialAsset->SetParallaxMinSteps(ParallaxMinSteps);
            MaterialAsset->SetParallaxMaxSteps(ParallaxMaxSteps);
            MaterialAsset->SetParallaxReferencePlane(ParallaxReferencePlane);
            MaterialAsset->SetPOMSelfShadowStrength(POMSelfShadowStrength);
            MaterialAsset->SetDisplacementMagnitude(DisplacementMagnitude);
            MaterialAsset->SetDisplacementCenter(DisplacementCenter);
            MaterialAsset->SetPackORMHeightInAlpha(PackORMHeightInAlpha);
            MaterialAsset->SetFlipNormalY(FlipNormalY);
            MaterialAsset->SetSpecular(Specular);
            MaterialAsset->SetMicroShadowStrength(MicroShadowStrength);
            MaterialAsset->SetSpecularAAStrength(SpecularAAStrength);
            MaterialAsset->SetEnablePOMPixelDepthOffset(EnablePOMPixelDepthOffset);
            MaterialAsset->SetPixelDepthOffsetScale(PixelDepthOffsetScale);
            MaterialAsset->SetMaterialShadingModel(ShadingModelUE);
        }

        void MakeUnique() {
            MaterialHandle = 0;
            MaterialAsset.reset();
            AssetPath.clear();
            RHIMaterialAsset.reset();
            UseMaterialGraph = false;
            GraphInstance.Overrides.clear();

        }

        void ResetToDefault() {
            const UUID handle = MaterialHandle;
            const auto asset = MaterialAsset;
            const auto path = AssetPath;
            const bool isGraph = UseMaterialGraph;
            *this = MaterialComponent{};
            MaterialHandle = handle;
            MaterialAsset = asset;
            AssetPath = path;
            UseMaterialGraph = isGraph;
            if (MaterialAsset && !isGraph) MaterialAsset->ResetToDefault();
            SyncToRHI();
        }

        Kite::SurfaceType GetSurfaceType() const { return MaterialAsset ? MaterialAsset->GetSurfaceType() : SurfaceType; }
        Kite::CullMode GetCullMode() const { return MaterialAsset ? MaterialAsset->GetCullMode() : CullMode; }
        float GetAlphaCutoff() const { return MaterialAsset ? MaterialAsset->GetAlphaCutoff() : AlphaCutoff; }
        bool GetDepthWrite() const { return MaterialAsset ? MaterialAsset->GetDepthWrite() : DepthWrite; }
        float GetRoughness() const { return MaterialAsset ? MaterialAsset->GetRoughness() : Roughness; }
        float GetMetallic() const { return MaterialAsset ? MaterialAsset->GetMetallic() : Metallic; }
        float GetAO() const { return MaterialAsset ? MaterialAsset->GetAO() : AOStrength; }
        const glm::vec4& GetAlbedoColor() const { return MaterialAsset ? MaterialAsset->GetAlbedoColor() : AlbedoColor; }
        float GetNormalStrength() const { return MaterialAsset ? MaterialAsset->GetNormalStrength() : NormalStrength; }
        const glm::vec3& GetEmissionColor() const { return MaterialAsset ? MaterialAsset->GetEmissionColor() : EmissionColor; }
        float GetEmissionIntensity() const { return MaterialAsset ? MaterialAsset->GetEmissionIntensity() : EmissionIntensity; }
        const glm::vec2& GetUVScale() const { return MaterialAsset ? MaterialAsset->GetUVScale() : UVScale; }
        const glm::vec2& GetUVTiling() const { return MaterialAsset ? MaterialAsset->GetUVTiling() : UVScale; }
        const glm::vec2& GetUVOffset() const { return MaterialAsset ? MaterialAsset->GetUVOffset() : UVOffset; }

        void ResetTextures() {
            DetailMaskPath.clear(); UseDetailMaskMap = false;
            DetailNormalPath.clear(); UseDetailNormalMap = false;
            AnisotropyFlowPath.clear(); UseAnisotropyFlowMap = false;
            ClearcoatPath.clear(); UseClearcoatMap = false;

            AlbedoPath.clear();
            UseAlbedoMap = false;

            NormalPath.clear();
            UseNormalMap = false;

            RoughnessPath.clear();
            UseRoughnessMap = false;

            MetallicPath.clear();
            UseMetallicMap = false;

            AOPath.clear();
            UseAOMap = false;
            AOStrength = 1.0f;

            EmissivePath.clear();
            UseEmissiveMap = false;

            HeightPath.clear();
            UseHeightMap = false;
            ReliefMode = MaterialReliefMode::None;
            DisplacementMagnitude = MaterialParameterBounds::DefaultDisplacementMagnitude;
            PackORMHeightInAlpha = false;

            SurfaceType = SurfaceType::Opaque;
            CullMode = CullMode::Back;
            AlphaCutoff = 0.5f;
            DepthWrite = true;
            UVOffset = glm::vec2(0.0f);

            if (HasAsset()) SyncToAsset();
        }

        void SetPresetCarPaintRed() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.85f, 0.06f, 0.08f, 1.0f);
            Roughness = 0.15f;
            Metallic = 0.0f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetCarPaintBlue() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.08f, 0.28f, 0.65f, 1.0f);
            Roughness = 0.22f;
            Metallic = 0.75f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetCarPaintSilver() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.92f, 0.93f, 0.96f, 1.0f);
            Roughness = 0.14f;
            Metallic = 0.92f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetChrome() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.95f, 0.95f, 0.95f, 1.0f);
            Roughness = 0.04f;
            Metallic = 1.0f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetGold() {
            ResetTextures();
            AlbedoColor = glm::vec4(1.00f, 0.77f, 0.34f, 1.0f);
            Roughness = 0.18f;
            Metallic = 1.0f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetCopper() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.96f, 0.64f, 0.54f, 1.0f);
            Roughness = 0.35f;
            Metallic = 0.95f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetRubber() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.07f, 0.07f, 0.07f, 1.0f);
            Roughness = 0.85f;
            Metallic = 0.0f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetPlastic() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.80f, 0.80f, 0.80f, 1.0f);
            Roughness = 0.60f;
            Metallic = 0.0f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetCastIron() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.56f, 0.57f, 0.58f, 1.0f);
            Roughness = 0.45f;
            Metallic = 1.0f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetAluminum() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.97f, 0.96f, 0.92f, 1.0f);
            Roughness = 0.12f;
            Metallic = 1.0f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetObsidian() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.04f, 0.04f, 0.05f, 1.0f);
            Roughness = 0.08f;
            Metallic = 0.0f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetHeadlightLED() {
            ResetTextures();
            AlbedoColor = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
            Roughness = 0.10f;
            Metallic = 0.0f;
            EmissionColor = glm::vec3(0.9f, 0.95f, 1.0f);
            EmissionIntensity = 5.0f;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetTaillightLED() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.9f, 0.05f, 0.05f, 1.0f);
            Roughness = 0.20f;
            Metallic = 0.0f;
            EmissionColor = glm::vec3(1.0f, 0.05f, 0.05f);
            EmissionIntensity = 4.0f;
            SurfaceType = SurfaceType::Additive;
            DepthWrite = false;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetGlass() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.92f, 0.96f, 1.0f, 0.35f);
            Roughness = 0.04f;
            Metallic = 0.0f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            SurfaceType = SurfaceType::Transparent;
            CullMode = CullMode::None;
            DepthWrite = false;
            if (HasAsset()) SyncToAsset();
        }

        void SetPresetFoliage() {
            ResetTextures();
            AlbedoColor = glm::vec4(0.20f, 0.65f, 0.15f, 1.0f);
            Roughness = 0.60f;
            Metallic = 0.0f;
            EmissionColor = glm::vec3(0.0f);
            EmissionIntensity = 0.0f;
            SurfaceType = SurfaceType::Cutout;
            CullMode = CullMode::None;
            AlphaCutoff = 0.5f;
            DepthWrite = true;
            if (HasAsset()) SyncToAsset();
        }

        void SetORMMap(const std::string& path) {
            ORMPath = path;
            UseORMMap = !path.empty();
            if (HasAsset()) SyncToAsset();
        }

        void SetAlbedo(const std::string& path) {
            AlbedoPath = path;
            UseAlbedoMap = !path.empty();
            if (HasAsset()) SyncToAsset();
        }

        void SetNormal(const std::string& path) {
            NormalPath = path;
            UseNormalMap = !path.empty();
            if (HasAsset()) SyncToAsset();
        }

        void SetRoughnessMap(const std::string& path) {
            RoughnessPath = path;
            UseRoughnessMap = !path.empty();
            if (HasAsset()) SyncToAsset();
        }

        void SetMetallicMap(const std::string& path) {
            MetallicPath = path;
            UseMetallicMap = !path.empty();
            if (HasAsset()) SyncToAsset();
        }

        void SetAOMap(const std::string& path) {
            AOPath = path;
            UseAOMap = !path.empty();
            if (HasAsset()) SyncToAsset();
        }

        void SetEmissiveMap(const std::string& path) {
            EmissivePath = path;
            UseEmissiveMap = !path.empty();
            if (HasAsset()) SyncToAsset();
        }

        void SetHeight(const std::string& path) {
            HeightPath = path;
            UseHeightMap = !path.empty();
            if (HasAsset()) SyncToAsset();
        }
    };

}

