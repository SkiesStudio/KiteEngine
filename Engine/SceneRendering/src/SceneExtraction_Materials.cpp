#include <Kite/SceneExtraction.hpp>
#include <Kite/PersistentGrassBendMap.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/LocalShadowMap.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/SimulationClock.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/WindField.hpp>
#include <Kite/WindRenderTypes.hpp>
#include <Kite/VFXMaterialBinding.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/AnimationPose.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>
#include <type_traits>
#include <unordered_map>

#include "SceneExtractionInternal.hpp"

namespace Kite {
    bool SceneRequiresSubsurfacePass(const Scene& scene, const SceneRenderSettings& settings, uint8_t sampleCount) {
        if (!settings.EnableSubsurfaceScattering || sampleCount != 1u) {
            return false;
        }
        const auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeActive();
        const auto view = registry.view<TransformComponent, MeshInstance3D>();
        for (const auto entity : view) {
            if (!IsEntityVisible(registry, entity, isRuntime)) continue;
            const auto& mc = view.get<MeshInstance3D>(entity);
            if (mc.AssetPath.empty() && !mc.RHIMeshAsset && !mc.Source) continue;
            if (registry.all_of<MaterialComponent>(entity)) {
                const auto& mat = registry.get<MaterialComponent>(entity);
                const SurfaceType surf = (mat.HasAsset() && mat.MaterialAsset)
                    ? mat.MaterialAsset->GetSurfaceType() : mat.SurfaceType;
                const bool sssEnabled = (mat.HasAsset() && mat.MaterialAsset)
                    ? mat.MaterialAsset->GetSubsurfaceEnabled() : mat.SubsurfaceEnabled;
                const float sssRadius = (mat.HasAsset() && mat.MaterialAsset)
                    ? mat.MaterialAsset->GetSubsurfaceRadius() : mat.SubsurfaceRadius;
                const bool customSurface = mat.UseMaterialGraph ||
                    ((mat.HasAsset() && mat.MaterialAsset) ? mat.MaterialAsset->GetUseCustomShader() : mat.UseCustomShader);
                if (surf < SurfaceType::Transparent && (customSurface || (sssEnabled && sssRadius > 0.0f))) {
                    return true;
                }
            } else if (mc.RHIMaterialAsset) {
                const auto& desc = mc.RHIMaterialAsset->GetDesc();
                if (desc.SurfaceType < SurfaceType::Transparent &&
                    desc.SubsurfaceEnabled && desc.SubsurfaceRadius > 0.0f) {
                    return true;
                }
            }
        }
        return false;
    }

    std::optional<RenderVolumetricFog> ExtractVolumetricFog(const Scene& scene) {
        const auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeActive();
        const auto view = registry.view<VolumetricFogComponent>();
        for (const auto entity : view) {
            if (!IsEntityVisible(registry, entity, isRuntime)) continue;
            const auto& fog = view.get<VolumetricFogComponent>(entity);
            if (!fog.Enabled) continue;
            RenderVolumetricFog result;
            result.Enabled = true;
            result.Density = fog.Density;
            result.HeightFalloff = fog.HeightFalloff;
            result.ScatteringAsymmetry = fog.ScatteringAsymmetry;
            result.Color = fog.Color;
            result.MaxDistance = fog.MaxDistance;
            result.Intensity = fog.Intensity;
            return result;
        }
        return std::nullopt;
    }

    std::optional<RenderDDGIProbeGrid> ExtractDDGIProbeGrid(const Scene& scene) {
        return Detail::SceneExtract::ExtractDDGIProbeGridWithOrigin(scene, glm::dvec3(0.0));
    }

    namespace Detail::SceneExtract {

        std::optional<RenderDDGIProbeGrid> ExtractDDGIProbeGridWithOrigin(const Scene& scene, const glm::dvec3& viewOriginD) {
            const auto& registry = scene.GetRegistry();
            const bool isRuntime = scene.IsRuntimeActive();
            const auto view = registry.view<TransformComponent, DDGIProbeGridComponent>();
            for (const auto entity : view) {
                if (!IsEntityVisible(registry, entity, isRuntime)) continue;
                const auto& ddgi = view.get<DDGIProbeGridComponent>(entity);
                if (!ddgi.Enabled) continue;
                const glm::dvec3 worldPosD = view.get<TransformComponent>(entity).GetWorldTranslationD();
                RenderDDGIProbeGrid rgrid;
                rgrid.Enabled = true;
                rgrid.GridDimensions = ddgi.GridDimensions;
                rgrid.GridSpacing = ddgi.GridSpacing;
                rgrid.GridOrigin = glm::vec3(worldPosD - viewOriginD + glm::dvec3(ddgi.GridOrigin));
                rgrid.EnergyMultiplier = ddgi.EnergyMultiplier;
                rgrid.RaysPerProbe = ddgi.RaysPerProbe;
                rgrid.UpdateFraction = ddgi.UpdateFraction;
                rgrid.MaxProbesPerFrame = ddgi.MaxProbesPerFrame;
                rgrid.Hysteresis = ddgi.Hysteresis;
                rgrid.ViewBias = ddgi.ViewBias;
                rgrid.NormalBias = ddgi.NormalBias;
                rgrid.CascadeCount = ddgi.CascadeCount;
                rgrid.CascadeSpacingScale = ddgi.CascadeSpacingScale;
                rgrid.FollowCamera = ddgi.FollowCamera;
                rgrid.CascadeBlendFraction = ddgi.CascadeBlendFraction;
                rgrid.EnableProbeRelocation = ddgi.EnableProbeRelocation;
                rgrid.EnableProbeClassification = ddgi.EnableProbeClassification;
                rgrid.RelocationMinFrontfaceDist = ddgi.RelocationMinFrontfaceDist;
                rgrid.RelocationMaxOffsetFraction = ddgi.RelocationMaxOffsetFraction;
                rgrid.UseCoarseLODCapture = ddgi.UseCoarseLODCapture;
                rgrid.BackendMode = ddgi.BackendMode;
                return rgrid;
            }
            return std::nullopt;
        }

        template<typename T>
        void MixBytes(MaterialHash128& h, const T& val) {
            static_assert(std::is_trivially_copyable_v<T>);
            const auto* bytes = reinterpret_cast<const uint8_t*>(&val);
            for (size_t i = 0; i < sizeof(T); ++i) {
                h.Lo ^= bytes[i];
                h.Lo *= 1099511628211ull;
                h.Hi ^= static_cast<uint64_t>(bytes[i]) + 0x517cc1b727220a95ull + (h.Hi << 6) + (h.Hi >> 2);
            }
        }

        void MixString(MaterialHash128& h, const std::string& s) {
            const size_t len = s.size();
            MixBytes(h, len);
            for (unsigned char c : s) {
                MixBytes(h, c);
            }
        }

        void MixTexture(MaterialHash128& h, const std::string& path, bool enabled) {
            MixBytes(h, enabled);
            MixString(h, path);
        }

        void MixProperties(MaterialHash128& h, const std::vector<ShaderPropertyInstance>& props) {
            const size_t count = props.size();
            MixBytes(h, count);
            for (const auto& prop : props) {
                MixString(h, prop.Desc.Name);
                MixString(h, prop.Desc.DisplayName);
                MixBytes(h, prop.Desc.Type);
                MixBytes(h, prop.Desc.MinValue);
                MixBytes(h, prop.Desc.MaxValue);
                MixBytes(h, prop.Desc.HasRange);
                MixString(h, prop.Desc.Header);
                MixString(h, prop.Desc.Tooltip);
                MixBytes(h, prop.Desc.DefaultFloat);
                MixBytes(h, prop.Desc.DefaultVec4);
                MixBytes(h, prop.Desc.DefaultInt);
                MixBytes(h, prop.Desc.DefaultBool);
                MixString(h, prop.Desc.DefaultTexturePath);
                MixBytes(h, prop.Desc.TextureColorSpace);
                MixString(h, prop.Desc.SamplerName);
                MixBytes(h, prop.Desc.SamplerPolicy);
                MixBytes(h, prop.Desc.Offset);
                MixBytes(h, prop.Desc.Size);
                MixString(h, prop.Desc.ConstantBufferName);
                MixBytes(h, prop.FloatVal);
                MixBytes(h, prop.Vec4Val);
                MixBytes(h, prop.IntVal);
                MixBytes(h, prop.BoolVal);
                MixString(h, prop.TexturePath);
            }
        }

        MaterialHash128 ComputeEffectiveMaterialHash(const MaterialComponent& comp, const MeshInstance3D& mc) {
            MaterialHash128 h;
            const bool isGraph = comp.UseMaterialGraph;
            const bool fromAsset = !isGraph && !comp.IsDynamicMaterialInstance && comp.HasAsset() && comp.MaterialAsset;
            MixBytes(h, isGraph);
            MixBytes(h, fromAsset);
            MixBytes(h, comp.IsDynamicMaterialInstance);
            MixBytes(h, comp.DynamicInstanceId);
            MixBytes(h, comp.MaterialHandle);
            MixString(h, comp.AssetPath);
            MixBytes(h, mc.TileScale);
            MixBytes(h, mc.PatternMode);

            if (isGraph) {
                MixBytes(h, comp.SurfaceType);
                MixBytes(h, comp.CullMode);
                MixBytes(h, comp.DepthWrite);
                MixBytes(h, comp.RenderQueue);
                const size_t overrideCount = comp.GraphInstance.Overrides.size();
                MixBytes(h, overrideCount);
                for (const auto& [name, val] : comp.GraphInstance.Overrides) {
                    MixString(h, name);
                    MixBytes(h, val.Type);
                    const size_t compCount = val.Components.size();
                    MixBytes(h, compCount);
                    for (float c : val.Components) {
                        MixBytes(h, c);
                    }
                }
                const size_t texOverrideCount = comp.GraphInstance.TextureOverrides.size();
                MixBytes(h, texOverrideCount);
                for (const auto& [name, texPath] : comp.GraphInstance.TextureOverrides) {
                    MixString(h, name);
                    MixString(h, texPath);
                }
                const bool isPrivatePreview = (comp.AssetPath == "__studio_private_preview__");
                if (!comp.AssetPath.empty() && !isPrivatePreview) {
                    const auto stat = FileSystem::StatFile(FileSystem::ResolveAssetPath(PathFromUtf8(comp.AssetPath)));
                    MixBytes(h, stat.Exists);
                    MixBytes(h, stat.IsRegularFile);
                    MixBytes(h, stat.Size);
                    MixBytes(h, stat.LastWriteTicks);
                    MixBytes(h, stat.WriteRevision);
                }
                return h;
            }

            if (fromAsset) {
                const Material& m = *comp.MaterialAsset;
                MixBytes(h, m.GetHandle());
                MixString(h, m.GetName());
                {
                    const auto& nativePath = m.GetFilePath().native();
                    const size_t pathLen = nativePath.size();
                    MixBytes(h, pathLen);
                    for (const auto ch : nativePath) {
                        MixBytes(h, ch);
                    }
                }
                MixBytes(h, m.GetTextureMode());
                MixTexture(h, m.GetORMPath(), m.IsORMMapEnabled());
                MixTexture(h, m.GetClearcoatPath(), m.IsClearcoatMapEnabled());
                MixTexture(h, m.GetAnisotropyFlowPath(), m.IsAnisotropyFlowMapEnabled());
                MixTexture(h, m.GetDetailNormalPath(), m.IsDetailNormalMapEnabled());
                MixTexture(h, m.GetDetailMaskPath(), m.IsDetailMaskMapEnabled());
                MixTexture(h, m.GetAlbedoPath(), m.IsAlbedoMapEnabled());
                MixTexture(h, m.GetNormalPath(), m.IsNormalMapEnabled());
                MixTexture(h, m.GetRoughnessPath(), m.IsRoughnessMapEnabled());
                MixTexture(h, m.GetMetallicPath(), m.IsMetallicMapEnabled());
                MixTexture(h, m.GetAOPath(), m.IsAOMapEnabled());
                MixTexture(h, m.GetEmissivePath(), m.IsEmissiveMapEnabled());
                MixBytes(h, m.GetDetailNormalStrength());
                MixBytes(h, m.GetDetailUVScale());
                MixBytes(h, m.GetDetailUVOffset());
                MixBytes(h, m.GetRefractionEnabled());
                MixBytes(h, m.GetRefractionStrength());
                MixBytes(h, m.GetRefractionIOR());
                MixBytes(h, m.GetRefractionThickness());
                MixBytes(h, m.GetRefractionTint());
                MixBytes(h, m.GetClearcoatStrength());
                MixBytes(h, m.GetClearcoatRoughness());
                MixBytes(h, m.GetAnisotropyStrength());
                MixBytes(h, m.GetAnisotropyRotation());
                MixBytes(h, m.GetSheenEnabled());
                MixBytes(h, m.GetSheenColor());
                MixBytes(h, m.GetSheenRoughness());
                MixBytes(h, m.GetSubsurfaceEnabled());
                MixBytes(h, m.GetSubsurfaceColor());
                MixBytes(h, m.GetSubsurfaceRadius());
                MixBytes(h, m.GetAbsorptionEnabled());
                MixBytes(h, m.GetAbsorptionColor());
                MixBytes(h, m.GetDispersion());
                MixBytes(h, m.GetAlbedoColor());
                MixBytes(h, m.GetNormalStrength());
                MixBytes(h, m.GetRoughness());
                MixBytes(h, m.GetMetallic());
                MixBytes(h, m.GetAO());
                MixBytes(h, m.GetEmissionColor());
                MixBytes(h, m.GetEmissionIntensity());
                MixBytes(h, m.GetUVScale());
                MixBytes(h, m.GetUVOffset());
                MixBytes(h, m.GetSurfaceType());
                MixBytes(h, m.GetCullMode());
                MixBytes(h, m.GetAlphaCutoff());
                MixBytes(h, m.GetDepthWrite());
                MixBytes(h, m.GetEnableSpecularHighlights());
                MixBytes(h, m.GetEnableEnvironmentReflections());
                MixBytes(h, m.GetRenderQueue());
                MixBytes(h, m.GetUseCustomShader());
                MixString(h, m.GetCustomShaderPath());
                MixProperties(h, m.GetCustomProperties());
                MixTexture(h, m.GetHeightPath(), m.IsHeightMapEnabled());
                MixBytes(h, m.GetReliefMode());
                MixBytes(h, m.GetHeightScale());
                MixBytes(h, m.GetParallaxMinSteps());
                MixBytes(h, m.GetParallaxMaxSteps());
                MixBytes(h, m.GetParallaxReferencePlane());
                MixBytes(h, m.GetPOMSelfShadowStrength());
                MixBytes(h, m.GetDisplacementMagnitude());
                MixBytes(h, m.GetDisplacementCenter());
                MixBytes(h, m.GetPackORMHeightInAlpha());
                MixBytes(h, m.GetFlipNormalY());
                MixBytes(h, m.GetSpecular());
                MixBytes(h, m.GetMicroShadowStrength());
                MixBytes(h, m.GetSpecularAAStrength());
                MixBytes(h, m.GetEnablePOMPixelDepthOffset());
                MixBytes(h, m.GetPixelDepthOffsetScale());
                MixBytes(h, m.GetMaterialShadingModel());
            } else {
                MixBytes(h, comp.TextureMode);
                MixTexture(h, comp.ORMPath, comp.UseORMMap);
                MixTexture(h, comp.ClearcoatPath, comp.UseClearcoatMap);
                MixTexture(h, comp.AnisotropyFlowPath, comp.UseAnisotropyFlowMap);
                MixTexture(h, comp.DetailNormalPath, comp.UseDetailNormalMap);
                MixTexture(h, comp.DetailMaskPath, comp.UseDetailMaskMap);
                MixTexture(h, comp.AlbedoPath, comp.UseAlbedoMap);
                MixTexture(h, comp.NormalPath, comp.UseNormalMap);
                MixTexture(h, comp.RoughnessPath, comp.UseRoughnessMap);
                MixTexture(h, comp.MetallicPath, comp.UseMetallicMap);
                MixTexture(h, comp.AOPath, comp.UseAOMap);
                MixTexture(h, comp.EmissivePath, comp.UseEmissiveMap);
                MixBytes(h, comp.DetailNormalStrength);
                MixBytes(h, comp.DetailUVScale);
                MixBytes(h, comp.DetailUVOffset);
                MixBytes(h, comp.RefractionEnabled);
                MixBytes(h, comp.RefractionStrength);
                MixBytes(h, comp.RefractionIOR);
                MixBytes(h, comp.RefractionThickness);
                MixBytes(h, comp.RefractionTint);
                MixBytes(h, comp.ClearcoatStrength);
                MixBytes(h, comp.ClearcoatRoughness);
                MixBytes(h, comp.AnisotropyStrength);
                MixBytes(h, comp.AnisotropyRotation);
                MixBytes(h, comp.SheenEnabled);
                MixBytes(h, comp.SheenColor);
                MixBytes(h, comp.SheenRoughness);
                MixBytes(h, comp.SubsurfaceEnabled);
                MixBytes(h, comp.SubsurfaceColor);
                MixBytes(h, comp.SubsurfaceRadius);
                MixBytes(h, comp.AbsorptionEnabled);
                MixBytes(h, comp.AbsorptionColor);
                MixBytes(h, comp.Dispersion);
                MixBytes(h, comp.AlbedoColor);
                MixBytes(h, comp.NormalStrength);
                MixBytes(h, comp.Roughness);
                MixBytes(h, comp.Metallic);
                MixBytes(h, comp.AOStrength);
                MixBytes(h, comp.EmissionColor);
                MixBytes(h, comp.EmissionIntensity);
                MixBytes(h, comp.UVScale);
                MixBytes(h, comp.UVOffset);
                MixBytes(h, comp.SurfaceType);
                MixBytes(h, comp.CullMode);
                MixBytes(h, comp.AlphaCutoff);
                MixBytes(h, comp.DepthWrite);
                MixBytes(h, comp.EnableSpecularHighlights);
                MixBytes(h, comp.EnableEnvironmentReflections);
                MixBytes(h, comp.RenderQueue);
                MixBytes(h, comp.UseCustomShader);
                MixString(h, comp.CustomShaderPath);
                MixProperties(h, comp.CustomProperties);
                MixTexture(h, comp.HeightPath, comp.UseHeightMap);
                MixBytes(h, comp.ReliefMode);
                MixBytes(h, comp.HeightScale);
                MixBytes(h, comp.ParallaxMinSteps);
                MixBytes(h, comp.ParallaxMaxSteps);
                MixBytes(h, comp.ParallaxReferencePlane);
                MixBytes(h, comp.POMSelfShadowStrength);
                MixBytes(h, comp.DisplacementMagnitude);
                MixBytes(h, comp.DisplacementCenter);
                MixBytes(h, comp.PackORMHeightInAlpha);
                MixBytes(h, comp.FlipNormalY);
                MixBytes(h, comp.Specular);
                MixBytes(h, comp.MicroShadowStrength);
                MixBytes(h, comp.SpecularAAStrength);
                MixBytes(h, comp.EnablePOMPixelDepthOffset);
                MixBytes(h, comp.PixelDepthOffsetScale);
                MixBytes(h, comp.ShadingModelUE);
            }
            return h;
        }

        MaterialHash128 ComputeMeshRHIMaterialHash(const MeshInstance3D& mc) {
            MaterialHash128 h;
            const uintptr_t ptr = reinterpret_cast<uintptr_t>(mc.RHIMaterialAsset.get());
            const uint64_t rhiGen = mc.RHIMaterialAsset ? MaterialResolver::ComputeGeneration(*mc.RHIMaterialAsset) : 0ull;
            MixBytes(h, ptr);
            MixBytes(h, rhiGen);
            MixBytes(h, mc.Color1);
            MixBytes(h, mc.Color2);
            MixBytes(h, mc.TileScale);
            MixBytes(h, mc.PatternMode);
            return h;
        }

        struct SceneExtractionMaterialCacheBucket {
            std::weak_ptr<const SceneLifetime> Lifetime;
            uint64_t Epoch = 0;
            std::shared_ptr<SceneExtractionMaterialCache> Cache;
        };

        std::shared_ptr<SceneExtractionMaterialCache> AcquireSceneExtractionMaterialCache(const Scene& scene) {
            static std::mutex s_CacheMutex;
            static std::unordered_map<uint64_t, SceneExtractionMaterialCacheBucket> s_Buckets;

            const uint64_t instanceId = scene.GetInstanceId();
            const auto lifetime = scene.GetLifetime();
            const uint64_t epoch = lifetime ? lifetime->Epoch.load(std::memory_order_relaxed) : 0;

            std::scoped_lock lock(s_CacheMutex);
            std::erase_if(s_Buckets, [](const auto& kv) {
                return kv.second.Lifetime.expired();
            });
            auto& bucket = s_Buckets[instanceId];
            if (!bucket.Cache || bucket.Epoch != epoch || bucket.Lifetime.expired()) {
                bucket.Lifetime = lifetime;
                bucket.Epoch = epoch;
                bucket.Cache = std::make_shared<SceneExtractionMaterialCache>();
            }
            return bucket.Cache;
        }

        RenderMaterialData BuildMaterialSnapshotUncached(const MaterialComponent& srcComp, const MeshInstance3D& mc) {
            if (srcComp.UseMaterialGraph) {
                MaterialComponent matComp = srcComp;
                matComp.MaterialAsset.reset();
                matComp.RHIMaterialAsset.reset();
                matComp.UseCustomShader = false;
                matComp.CustomShaderPath.clear();

                ResolvedMaterialInstance resolvedInstance;
                bool hasResolvedInstance = false;
                bool instanceFailed = false;
                MaterialGraphDiagnostic instanceDiag;

                bool usesDisplacement = false;
                float dispMagHint = 0.0f;
                float dispCenterHint = 0.5f;
                auto inspectDocDisplacement = [&](const MaterialGraphDocument& d,
                                                const std::map<std::string, MaterialValue, std::less<>>* ovPrimary,
                                                const std::map<std::string, MaterialValue>* ovSecondary) {
                    const MaterialGraphNode* outNode = nullptr;
                    for (const auto& n : d.Nodes) {
                        if (n.Type == "PBRMasterOutput") { outNode = &n; break; }
                    }
                    if (!outNode) return;
                    const MaterialGraphPin* dispPin = nullptr;
                    const MaterialGraphPin* magPin = nullptr;
                    const MaterialGraphPin* centerPin = nullptr;
                    for (const auto& inp : outNode->Inputs) {
                        if (inp.Name == "Displacement") dispPin = &inp;
                        else if (inp.Name == "DisplacementMagnitude") magPin = &inp;
                        else if (inp.Name == "DisplacementCenter") centerPin = &inp;
                    }
                    auto findConn = [&](std::string_view pinName) -> std::optional<uint64_t> {
                        for (const auto& c : d.Connections) {
                            if (c.To.NodeID == outNode->ID && c.To.Pin == pinName) {
                                return c.From.NodeID;
                            }
                        }
                        return std::nullopt;
                    };
                    auto hasNonZeroDefault = [](const MaterialGraphPin* pin) {
                        if (!pin || !pin->Default) return false;
                        for (float v : pin->Default->Components) {
                            if (std::abs(v) > 1e-6f) return true;
                        }
                        return false;
                    };
                    const auto dispFrom = findConn("Displacement");
                    const auto magFrom = findConn("DisplacementMagnitude");
                    const auto centerFrom = findConn("DisplacementCenter");
                    if (!dispFrom && !hasNonZeroDefault(dispPin) && !magFrom && !hasNonZeroDefault(magPin)) {
                        return;
                    }
                    auto tryConstOrParamNode = [&](uint64_t rootNodeID, float& outVal, bool& outIsParam) -> bool {
                        auto evalRec = [&](auto& self, uint64_t nodeID, int depth, float& val, bool& isParam) -> bool {
                            if (depth > 16) return false;
                            for (const auto& n : d.Nodes) {
                                if (n.ID != nodeID) continue;
                                if (n.Type == "Constant") {
                                    for (const auto& prop : n.Properties) {
                                        if (prop.Name == "value" && std::holds_alternative<MaterialValue>(prop.Value)) {
                                            const auto& mv = std::get<MaterialValue>(prop.Value);
                                            if (!mv.Components.empty()) {
                                                val = mv.Components[0];
                                                isParam = false;
                                                return true;
                                            }
                                        }
                                    }
                                } else if (n.Type == "ParameterRef") {
                                    isParam = true;
                                    std::string paramName;
                                    for (const auto& attr : n.Attributes) {
                                        if (attr.Name == "parameter" && std::holds_alternative<std::string>(attr.Value)) {
                                            paramName = std::get<std::string>(attr.Value);
                                            break;
                                        }
                                    }
                                    if (paramName.empty()) {
                                        for (const auto& prop : n.Properties) {
                                            if (prop.Name == "parameter" && std::holds_alternative<std::string>(prop.Value)) {
                                                paramName = std::get<std::string>(prop.Value);
                                                break;
                                            }
                                        }
                                    }
                                    if (!paramName.empty()) {
                                        if (ovPrimary) {
                                            if (auto it = ovPrimary->find(paramName);
                                                it != ovPrimary->end() && !it->second.Components.empty()) {
                                                val = it->second.Components[0];
                                                return true;
                                            }
                                        }
                                        if (ovSecondary) {
                                            if (auto it = ovSecondary->find(paramName);
                                                it != ovSecondary->end() && !it->second.Components.empty()) {
                                                val = it->second.Components[0];
                                                return true;
                                            }
                                        }
                                        for (const auto& p : d.Parameters) {
                                            if (p.Name == paramName && !p.Default.Components.empty()) {
                                                val = p.Default.Components[0];
                                                return true;
                                            }
                                        }
                                    }
                                } else if (n.Type == "StaticSwitch") {
                                    bool takeTrue = false;
                                    for (const auto& prop : n.Properties) {
                                        if (prop.Name == "defaultValue") {
                                            if (const auto* b = std::get_if<bool>(&prop.Value)) {
                                                takeTrue = *b;
                                            }
                                            break;
                                        }
                                    }
                                    const std::string_view activePin = takeTrue ? "true" : "false";
                                    for (const auto& c : d.Connections) {
                                        if (c.To.NodeID == n.ID && c.To.Pin == activePin) {
                                            return self(self, c.From.NodeID, depth + 1, val, isParam);
                                        }
                                    }
                                    for (const auto& inp : n.Inputs) {
                                        if (inp.Name == activePin && inp.Default && !inp.Default->Components.empty()) {
                                            val = inp.Default->Components[0];
                                            isParam = false;
                                            return true;
                                        }
                                    }
                                }
                                break;
                            }
                            return false;
                        };
                        outIsParam = false;
                        return evalRec(evalRec, rootNodeID, 0, outVal, outIsParam);
                    };
                    float magVal = 0.25f;
                    bool resolvedZero = false;
                    if (magFrom) {
                        float v = 0.25f;
                        bool isParam = false;
                        if (tryConstOrParamNode(*magFrom, v, isParam)) {
                            magVal = std::max(0.0f, std::abs(v));
                            if (magVal <= 1e-6f) {
                                resolvedZero = true;
                            }
                        }
                    } else if (magPin && magPin->Default && !magPin->Default->Components.empty()) {
                        magVal = std::max(0.0f, std::abs(magPin->Default->Components[0]));
                        if (magVal <= 1e-6f && dispFrom) {
                            float dv = 0.0f;
                            bool dIsParam = false;
                            if (tryConstOrParamNode(*dispFrom, dv, dIsParam) && !dIsParam && std::abs(dv) <= 1e-6f) {
                                resolvedZero = true;
                            }
                        }
                    }
                    if (resolvedZero) {
                        usesDisplacement = false;
                        dispMagHint = 0.0f;
                        return;
                    }
                    usesDisplacement = true;
                    dispMagHint = (magVal > 1e-6f) ? magVal : 0.25f;
                    if (centerFrom) {
                        float v = 0.5f;
                        bool isParam = false;
                        if (tryConstOrParamNode(*centerFrom, v, isParam)) dispCenterHint = v;
                    } else if (centerPin && centerPin->Default && !centerPin->Default->Components.empty()) {
                        dispCenterHint = centerPin->Default->Components[0];
                    }
                };

                MaterialGraphDocument loadedDoc;
                const MaterialGraphDocument* paramSchemaDoc = nullptr;
                if (!matComp.AssetPath.empty() && matComp.AssetPath != "__studio_private_preview__") {
                    if (const auto* builtinDoc = BuiltinMasterMaterials::FindBuiltin(matComp.AssetPath)) {
                        matComp.SurfaceType = StringToSurfaceType(builtinDoc->SurfaceType);
                        matComp.CullMode = StringToCullMode(builtinDoc->CullMode);
                        matComp.DepthWrite = builtinDoc->DepthWrite;
                        matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                            : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                            : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
                        paramSchemaDoc = builtinDoc;
                        inspectDocDisplacement(*builtinDoc, &srcComp.GraphInstance.Overrides, nullptr);
                    } else {
                        const auto resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(matComp.AssetPath));
                        const MaterialAssetFormat fmt = MaterialGraphSession::InspectMaterialAssetFile(resolvedPath);
                        if (fmt == MaterialAssetFormat::Graph) {
                            if (MaterialGraph::Load(resolvedPath, loadedDoc)) {
                                matComp.SurfaceType = StringToSurfaceType(loadedDoc.SurfaceType);
                                matComp.CullMode = StringToCullMode(loadedDoc.CullMode);
                                matComp.DepthWrite = loadedDoc.DepthWrite;
                                matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                                    : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                                    : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
                                paramSchemaDoc = &loadedDoc;
                                inspectDocDisplacement(loadedDoc, &srcComp.GraphInstance.Overrides, nullptr);
                            }
                        } else if (fmt == MaterialAssetFormat::Instance) {
                            if (MaterialInstanceResolver::ResolveFromPath(resolvedPath, resolvedInstance, &instanceDiag)) {
                                hasResolvedInstance = true;
                                matComp.SurfaceType = StringToSurfaceType(resolvedInstance.EffectiveMasterGraph.SurfaceType);
                                matComp.CullMode = StringToCullMode(resolvedInstance.EffectiveMasterGraph.CullMode);
                                matComp.DepthWrite = resolvedInstance.EffectiveMasterGraph.DepthWrite;
                                matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                                    : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                                    : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
                                paramSchemaDoc = &resolvedInstance.EffectiveMasterGraph;
                                inspectDocDisplacement(resolvedInstance.EffectiveMasterGraph, &srcComp.GraphInstance.Overrides, &resolvedInstance.EffectiveScalarOverrides);
                            } else {
                                instanceFailed = true;
                            }
                        }
                    }
                }

                if (instanceFailed) {
                    matComp.UseMaterialGraph = false;
                    matComp.AlbedoColor = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);
                    matComp.EmissionColor = glm::vec3(1.0f, 0.0f, 1.0f);
                    matComp.EmissionIntensity = 1.0f;
                    matComp.Roughness = 0.9f;
                    matComp.Metallic = 0.0f;
                    matComp.SyncToRHI();

                    RenderMaterialData out;
                    out.MaterialUUID = matComp.MaterialHandle;
                    out.MaterialPath = matComp.AssetPath;
                    out.MaterialInstancePath = matComp.AssetPath;
                    out.RHIMaterialAsset = matComp.RHIMaterialAsset;
                    out.UseMaterialGraph = false;
                    out.MaterialInstanceError = true;
                    out.MaterialInstanceDiagnostic = instanceDiag.Code.empty()
                        ? instanceDiag.Message
                        : (instanceDiag.Code + ": " + instanceDiag.Message);
                    out.AlbedoColor = matComp.AlbedoColor;
                    out.SecondaryColor = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);
                    out.Roughness = matComp.Roughness;
                    out.Metallic = matComp.Metallic;
                    out.Emission = matComp.EmissionIntensity;
                    out.TileScale = glm::vec2(mc.TileScale);
                    out.PatternMode = mc.PatternMode;
                    return out;
                }

                matComp.SyncToRHI();

                RenderMaterialData out;
                out.MaterialUUID = matComp.MaterialHandle;
                out.MaterialPath = hasResolvedInstance
                    ? (resolvedInstance.HasLayerStack ? resolvedInstance.InstancePath : resolvedInstance.RootMasterPath)
                    : matComp.AssetPath;
                if (hasResolvedInstance) {
                    out.MaterialInstancePath = resolvedInstance.InstancePath;
                    out.GraphPermutationKey = resolvedInstance.HasLayerStack
                        ? std::string{}
                        : resolvedInstance.PermutationKey;
                    for (const auto& [name, texPath] : resolvedInstance.EffectiveTextureOverrides) {
                        out.GraphTextureOverrides.push_back({name, texPath, 0ull});
                    }
                }
                for (const auto& [name, texPath] : srcComp.GraphInstance.TextureOverrides) {
                    bool updated = false;
                    for (auto& existing : out.GraphTextureOverrides) {
                        if (existing.ParameterName == name) {
                            existing.TexturePath = texPath;
                            updated = true;
                            break;
                        }
                    }
                    if (!updated) {
                        out.GraphTextureOverrides.push_back({name, texPath, 0ull});
                    }
                }
                out.RHIMaterialAsset = matComp.RHIMaterialAsset;
                out.UseMaterialGraph = true;

                std::map<std::string, MaterialValue> mergedScalars;
                if (hasResolvedInstance) {
                    mergedScalars = resolvedInstance.EffectiveScalarOverrides;
                }
                for (const auto& [name, val] : srcComp.GraphInstance.Overrides) {
                    MaterialValue coerced = val;
                    if (paramSchemaDoc != nullptr) {
                        for (const auto& p : paramSchemaDoc->Parameters) {
                            if (p.Name == name && coerced.Type != p.Default.Type &&
                                p.Default.Type != MaterialValueType::MaterialAttributes) {
                                const size_t dstCount = static_cast<size_t>(p.Default.Type) + 1u;
                                MaterialValue adjusted{};
                                adjusted.Type = p.Default.Type;
                                adjusted.Components.resize(dstCount, 0.0f);
                                if (coerced.Type == MaterialValueType::Float && !coerced.Components.empty()) {
                                    std::fill(adjusted.Components.begin(), adjusted.Components.end(), coerced.Components[0]);
                                } else {
                                    for (size_t i = 0; i < dstCount && i < coerced.Components.size(); ++i) {
                                        adjusted.Components[i] = coerced.Components[i];
                                    }
                                }
                                coerced = std::move(adjusted);
                                break;
                            }
                        }
                    }
                    mergedScalars[name] = std::move(coerced);
                }
                out.GraphOverrides.reserve(mergedScalars.size());
                for (const auto& [name, val] : mergedScalars) {
                    RenderGraphOverride ov;
                    ov.Name = name;
                    ov.Type = static_cast<RenderGraphOverrideType>(val.Type);
                    for (size_t i = 0; i < 4 && i < val.Components.size(); ++i) {
                        ov.Value[i] = val.Components[i];
                    }
                    out.GraphOverrides.push_back(std::move(ov));
                }
                out.UVScale = matComp.UVScale; out.UVOffset = matComp.UVOffset;
                out.AO = matComp.AOStrength;
                out.AlbedoColor = matComp.AlbedoColor;
                out.SecondaryColor = matComp.AlbedoColor * 0.85f;
                out.Roughness = matComp.Roughness;
                out.Metallic = matComp.Metallic;
                out.Emission = matComp.EmissionIntensity;
                out.TileScale = glm::vec2(mc.TileScale);
                out.PatternMode = mc.PatternMode;
                out.UsesDisplacement = usesDisplacement;
                out.MaxDisplacementExtent = dispMagHint;
                out.DisplacementCenter = dispCenterHint;
                return out;
            }

            MaterialComponent matComp = srcComp;
            matComp.RHIMaterialAsset.reset();
            if (!matComp.IsDynamicMaterialInstance && matComp.HasAsset() && matComp.MaterialAsset) matComp.SyncFromAsset();
            else matComp.SyncToRHI();
            matComp.MaterialAsset = std::make_shared<Material>("Render snapshot", matComp.MaterialHandle);
            matComp.SyncToAsset();

            RenderMaterialData out;
            out.MaterialUUID = matComp.MaterialHandle;
            out.MaterialPath = matComp.AssetPath;
            out.MaterialAsset = matComp.MaterialAsset;
            out.RHIMaterialAsset = matComp.RHIMaterialAsset;
            out.CustomProperties = matComp.CustomProperties;
            out.UVScale = matComp.UVScale; out.UVOffset = matComp.UVOffset;
            out.AO = matComp.AOStrength;
            out.AlbedoMapPath = matComp.AlbedoPath;
            out.UseAlbedoMap = matComp.UseAlbedoMap;
            out.UseCustomShader = matComp.UseCustomShader;
            out.CustomShaderPath = matComp.CustomShaderPath;
            out.AlbedoColor = matComp.AlbedoColor;
            out.SecondaryColor = matComp.AlbedoColor * 0.85f;
            out.Roughness = matComp.Roughness;
            out.Metallic = matComp.Metallic;
            out.Emission = matComp.EmissionIntensity;
            out.SheenEnabled = matComp.SheenEnabled;
            out.SheenColor = glm::clamp(matComp.SheenColor, glm::vec3(0.0f), glm::vec3(1.0f));
            out.SheenRoughness = std::clamp(matComp.SheenRoughness, 0.01f, 1.0f);
            out.SubsurfaceEnabled = matComp.SubsurfaceEnabled;
            out.SubsurfaceColor = glm::clamp(matComp.SubsurfaceColor, glm::vec3(0.0f), glm::vec3(1.0f));
            out.SubsurfaceRadius = std::clamp(matComp.SubsurfaceRadius, 0.0f, 16.0f);
            out.AbsorptionEnabled = matComp.AbsorptionEnabled;
            out.AbsorptionColor = glm::max(matComp.AbsorptionColor, glm::vec3(0.0f));
            out.Dispersion = std::clamp(matComp.Dispersion, 0.0f, 1.0f);
            out.TileScale = glm::vec2(mc.TileScale);
            out.PatternMode = mc.PatternMode;
            const bool wantsTess = (matComp.ReliefMode == MaterialReliefMode::NaniteTessellation) ||
                                   (matComp.ReliefMode == MaterialReliefMode::Auto && matComp.DisplacementMagnitude > 1e-5f);
            const bool hasHeightSource = (matComp.UseHeightMap && !matComp.HeightPath.empty()) ||
                                         (matComp.TextureMode == TextureMode::PackedORM && matComp.UseORMMap && !matComp.ORMPath.empty()) ||
                                         matComp.PackORMHeightInAlpha;
            if (wantsTess && hasHeightSource && matComp.DisplacementMagnitude > 1e-5f) {
                out.UsesDisplacement = true;
                out.MaxDisplacementExtent = std::clamp(matComp.DisplacementMagnitude,
                    MaterialParameterBounds::MinDisplacementMagnitude, MaterialParameterBounds::MaxDisplacementMagnitude);
                out.DisplacementCenter = std::clamp(matComp.DisplacementCenter,
                    MaterialParameterBounds::MinDisplacementCenter, MaterialParameterBounds::MaxDisplacementCenter);
            }
            return out;
        }

        void ResolveBatchMaterialAndHeader(RenderVFXEmitterBatch& batch,
                                              VFXEmitterHeader& header,
                                              const ParticleEmitterConfig& config,
                                              const EmitterResources& resources) {
        batch.Material = VFXMaterialBinding::Resolve(config, resources, [](const auto& path) {
            if (auto authored = MaterialCache::FindLoadedMaterial(path)) {
                return std::make_shared<Material>(*authored);
            }
            auto material = std::make_shared<Material>();
            return material->Load(FileSystem::ResolveAssetPath(path), false) ? material : nullptr;
        });
        batch.BlendMode = batch.Material.BlendMode;
        batch.ShadingModel = batch.Material.ShadingModel;
        batch.LightingEnabled = batch.Material.LightingEnabled;
        batch.WrapLighting = batch.Material.WrapLighting;
        batch.ScatteringFactor = batch.Material.ScatteringFactor;
        batch.NormalMapStrength = batch.Material.NormalMapStrength;
        batch.TexturePath = batch.Material.TexturePath;
        batch.NormalMapPath = batch.Material.NormalMapPath;
        batch.UseTexture = batch.Material.UseTexture;
        batch.UseNormalMap = batch.Material.UseNormalMap;
        batch.MaterialResolved = true;
        header = VFXRenderPlanner::BuildEmitterHeader(config, batch.Material, batch.Position, batch.Rotation, batch.Scale);
    }

        void TransformLocalAABBToWorld(const glm::vec3& localMin,
                                       const glm::vec3& localMax,
                                       const glm::mat4& worldTransform,
                                       glm::vec3& outWorldMin,
                                       glm::vec3& outWorldMax) {
            const glm::vec3 center = 0.5f * (localMin + localMax);
            const glm::vec3 extent = 0.5f * (localMax - localMin);
            const glm::vec3 worldCenter = glm::vec3(worldTransform * glm::vec4(center, 1.0f));
            const glm::vec3 worldExtent =
                glm::abs(glm::vec3(worldTransform[0])) * extent.x +
                glm::abs(glm::vec3(worldTransform[1])) * extent.y +
                glm::abs(glm::vec3(worldTransform[2])) * extent.z;
            outWorldMin = worldCenter - worldExtent;
            outWorldMax = worldCenter + worldExtent;
        }

        void ApplyLoadedMaterialToSkinSnapshot(const Material& loaded, RenderMaterialData& out) {
            if (loaded.GetHandle() != 0) {
                out.MaterialUUID = loaded.GetHandle();
            }
            out.AlbedoColor = loaded.GetAlbedoColor();
            out.SecondaryColor = out.AlbedoColor * 0.85f;
            out.AlbedoMapPath = loaded.GetAlbedoPath();
            out.NormalMapPath = loaded.GetNormalPath();
            out.MetallicRoughnessMapPath = loaded.GetRoughnessPath();
            out.EmissiveMapPath = loaded.GetEmissivePath();
            out.UseAlbedoMap = loaded.IsAlbedoMapEnabled();
            out.Roughness = loaded.GetRoughness();
            out.Metallic = loaded.GetMetallic();
            out.AO = loaded.GetAO();
            out.Emission = loaded.GetEmissionIntensity();
            out.UVScale = loaded.GetUVScale();
            out.UVOffset = loaded.GetUVOffset();
            out.UseCustomShader = loaded.GetUseCustomShader();
            out.CustomShaderPath = loaded.GetCustomShaderPath();
            out.CustomProperties = loaded.GetCustomProperties();
            out.SheenEnabled = loaded.GetSheenEnabled();
            out.SheenColor = glm::clamp(loaded.GetSheenColor(), glm::vec3(0.0f), glm::vec3(1.0f));
            out.SheenRoughness = std::clamp(loaded.GetSheenRoughness(), 0.01f, 1.0f);
            out.SubsurfaceEnabled = loaded.GetSubsurfaceEnabled();
            out.SubsurfaceColor = glm::clamp(loaded.GetSubsurfaceColor(), glm::vec3(0.0f), glm::vec3(1.0f));
            out.SubsurfaceRadius = std::clamp(loaded.GetSubsurfaceRadius(), 0.0f, 16.0f);
            out.AbsorptionEnabled = loaded.GetAbsorptionEnabled();
            out.AbsorptionColor = glm::max(loaded.GetAbsorptionColor(), glm::vec3(0.0f));
            out.Dispersion = std::clamp(loaded.GetDispersion(), 0.0f, 1.0f);
        }

        bool ApplyGraphMaterialToSkinSnapshot(const std::filesystem::path& resolvedPath, RenderMaterialData& out) {
            if (MaterialGraphSession::InspectMaterialAssetFile(resolvedPath) != MaterialAssetFormat::Graph) {
                return false;
            }
            out.UseMaterialGraph = true;
            out.UseCustomShader = false;
            out.CustomShaderPath.clear();
            MaterialGraphDocument doc;
            if (MaterialGraph::Load(resolvedPath, doc)) {
                RHI::RHIMaterialDesc desc;
                desc.Name = doc.Name.empty() ? PathToUtf8(resolvedPath.stem()) : doc.Name;
                desc.SurfaceType = StringToSurfaceType(doc.SurfaceType);
                desc.CullMode = StringToCullMode(doc.CullMode);
                desc.DepthWrite = doc.DepthWrite;
                desc.RenderQueue = (desc.SurfaceType == SurfaceType::Transparent) ? 3000
                    : (desc.SurfaceType == SurfaceType::Additive) ? 3100
                    : (desc.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
                out.RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>(desc);
            }
            return true;
        }

        RenderMaterialData BuildSkinSubmeshMaterialSnapshot(const SkeletalMeshComponent& meshComp,
                                                            const std::string& matRef) {
            RenderMaterialData out;
            out.MaterialPath = matRef;
            out.AlbedoColor = meshComp.Color1;
            out.SecondaryColor = meshComp.Color2;
            out.TileScale = glm::vec2(meshComp.TileScale);
            out.PatternMode = meshComp.PatternMode;
            if (matRef.empty()) {
                return out;
            }
            const auto resolved = FileSystem::ResolveAssetPath(PathFromUtf8(matRef));
            if (ApplyGraphMaterialToSkinSnapshot(resolved, out)) {
                return out;
            }
            if (auto loaded = MaterialCache::FindLoadedMaterial(resolved)) {
                out.MaterialAsset = loaded;
                ApplyLoadedMaterialToSkinSnapshot(*loaded, out);
            }
            return out;
        }

    } // namespace Detail::SceneExtract

} // namespace Kite
