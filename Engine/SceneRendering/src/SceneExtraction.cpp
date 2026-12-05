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
#include <Kite/MaterialGraphSession.hpp>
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

namespace Kite {

    namespace {
        struct MaterialHash128 {
            uint64_t Lo = 14695981039346656037ull;
            uint64_t Hi = 0x9e3779b97f4a7c15ull;

            bool operator==(const MaterialHash128&) const = default;
        };

        struct MaterialHash128Hasher {
            size_t operator()(const MaterialHash128& h) const noexcept {
                return static_cast<size_t>(h.Lo ^ (h.Hi * 0x9e3779b97f4a7c15ull));
            }
        };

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
            const bool fromAsset = !isGraph && comp.HasAsset() && comp.MaterialAsset;
            MixBytes(h, isGraph);
            MixBytes(h, fromAsset);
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
                MixString(h, m.GetFilePath().generic_string());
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

        struct SceneExtractionMaterialCache {
            struct EntityEntry {
                MaterialHash128 Hash;
                bool FromMaterialComponent = false;
                RenderMaterialData Data;
            };
            std::unordered_map<uint32_t, EntityEntry> Entities;
            std::unordered_map<MaterialHash128, RenderMaterialData, MaterialHash128Hasher> SharedPool;
        };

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
                if (!matComp.AssetPath.empty() && matComp.AssetPath != "__studio_private_preview__") {
                    const auto resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(matComp.AssetPath));
                    if (MaterialGraphSession::InspectMaterialAssetFile(resolvedPath) == MaterialAssetFormat::Graph) {
                        MaterialGraphDocument doc;
                        if (MaterialGraph::Load(resolvedPath, doc)) {
                            matComp.SurfaceType = StringToSurfaceType(doc.SurfaceType);
                            matComp.CullMode = StringToCullMode(doc.CullMode);
                            matComp.DepthWrite = doc.DepthWrite;
                            matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                                : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                                : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
                        }
                    }
                }
                matComp.SyncToRHI();

                RenderMaterialData out;
                out.MaterialUUID = matComp.MaterialHandle;
                out.MaterialPath = matComp.AssetPath;
                out.RHIMaterialAsset = matComp.RHIMaterialAsset;
                out.UseMaterialGraph = true;
                out.GraphOverrides.reserve(srcComp.GraphInstance.Overrides.size());
                for (const auto& [name, val] : srcComp.GraphInstance.Overrides) {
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
                return out;
            }

            MaterialComponent matComp = srcComp;
            matComp.RHIMaterialAsset.reset();
            if (matComp.HasAsset() && matComp.MaterialAsset) matComp.SyncFromAsset();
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
            out.AO = matComp.AOStrength; out.AlbedoPath = matComp.AlbedoPath;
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
            return out;
        }
    }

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
        const auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeActive();
        const auto view = registry.view<TransformComponent, DDGIProbeGridComponent>();
        for (const auto entity : view) {
            if (!IsEntityVisible(registry, entity, isRuntime)) continue;
            const auto& ddgi = view.get<DDGIProbeGridComponent>(entity);
            if (!ddgi.Enabled) continue;
            const glm::mat4 worldMat = scene.GetWorldTransform(entity);
            RenderDDGIProbeGrid rgrid;
            rgrid.Enabled = true;
            rgrid.GridDimensions = ddgi.GridDimensions;
            rgrid.GridSpacing = ddgi.GridSpacing;
            rgrid.GridOrigin = glm::vec3(worldMat[3]) + ddgi.GridOrigin;
            rgrid.EnergyMultiplier = ddgi.EnergyMultiplier;
            rgrid.RaysPerProbe = ddgi.RaysPerProbe;
            rgrid.UpdateFraction = ddgi.UpdateFraction;
            rgrid.MaxProbesPerFrame = ddgi.MaxProbesPerFrame;
            rgrid.Hysteresis = ddgi.Hysteresis;
            rgrid.ViewBias = ddgi.ViewBias;
            rgrid.NormalBias = ddgi.NormalBias;
            return rgrid;
        }
        return std::nullopt;
    }

    static void ResolveBatchMaterialAndHeader(RenderVFXEmitterBatch& batch,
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

    namespace {
        static_assert(sizeof(RenderPackedBoneMatrix3x4) == sizeof(PackedBoneMatrix3x4),
                      "RenderPackedBoneMatrix3x4 must match PackedBoneMatrix3x4 size (48 bytes)");
        static_assert(offsetof(RenderPackedBoneMatrix3x4, Row0) == offsetof(PackedBoneMatrix3x4, Row0) &&
                      offsetof(RenderPackedBoneMatrix3x4, Row1) == offsetof(PackedBoneMatrix3x4, Row1) &&
                      offsetof(RenderPackedBoneMatrix3x4, Row2) == offsetof(PackedBoneMatrix3x4, Row2),
                      "RenderPackedBoneMatrix3x4 layout must match PackedBoneMatrix3x4");
        static_assert(sizeof(SkeletalVertex) == sizeof(RHI::RHISkinnedVertex3D) && sizeof(SkeletalVertex) == 48,
                      "SkeletalVertex must match RHISkinnedVertex3D size (48 bytes)");
        static_assert(offsetof(SkeletalVertex, Position) == offsetof(RHI::RHISkinnedVertex3D, Position) &&
                      offsetof(SkeletalVertex, NormalOct) == offsetof(RHI::RHISkinnedVertex3D, NormalOct) &&
                      offsetof(SkeletalVertex, TangentOct) == offsetof(RHI::RHISkinnedVertex3D, TangentOct) &&
                      offsetof(SkeletalVertex, TexCoord) == offsetof(RHI::RHISkinnedVertex3D, TexCoord) &&
                      offsetof(SkeletalVertex, Color) == offsetof(RHI::RHISkinnedVertex3D, Color) &&
                      offsetof(SkeletalVertex, JointIndices) == offsetof(RHI::RHISkinnedVertex3D, JointIndices) &&
                      offsetof(SkeletalVertex, JointWeights) == offsetof(RHI::RHISkinnedVertex3D, JointWeights) &&
                      offsetof(SkeletalVertex, TexCoord1) == offsetof(RHI::RHISkinnedVertex3D, TexCoord1) &&
                      offsetof(SkeletalVertex, MorphVertexIndexOrAux) == offsetof(RHI::RHISkinnedVertex3D, MorphVertexIndexOrAux),
                      "SkeletalVertex layout must match RHISkinnedVertex3D");

        struct SkinnedMeshCacheKey {
            std::uintptr_t MeshPtr = 0;
            uint32_t LODIndex = 0;
            uint64_t DeviceEpoch = 0;
            bool operator==(const SkinnedMeshCacheKey&) const = default;
        };

        struct SkinnedMeshCacheKeyHasher {
            size_t operator()(const SkinnedMeshCacheKey& k) const noexcept {
                const size_t h0 = static_cast<size_t>(k.MeshPtr);
                const size_t h1 = static_cast<size_t>(k.LODIndex) * 0x517cc1b727220a95ull;
                const size_t h2 = static_cast<size_t>(k.DeviceEpoch) * 0x9e3779b97f4a7c15ull;
                return h0 ^ h1 ^ h2;
            }
        };

        struct SkinnedMeshCacheEntry {
            std::weak_ptr<const SkeletalMesh> Owner;
            uint64_t DeviceEpoch = 0;
            std::shared_ptr<RHI::RHISkinnedMesh> Mesh;
        };

        std::mutex g_RHISkinnedMeshCacheMutex;
        std::unordered_map<SkinnedMeshCacheKey, SkinnedMeshCacheEntry, SkinnedMeshCacheKeyHasher> g_RHISkinnedMeshCache;

        std::shared_ptr<RHI::RHISkinnedMesh> AcquireRHISkinnedMesh(const std::shared_ptr<const SkeletalMesh>& mesh,
                                                                   uint32_t lodIndex = 0u) {
            if (!mesh || !RHI::RHIDevice::Get().CanCreateResources()) {
                return nullptr;
            }
            const ResolvedSkeletalLODView resolved = mesh->ResolveLODLevel(lodIndex);
            const uint64_t deviceEpoch = RHI::RHIDevice::Get().GetEpoch();
            const SkinnedMeshCacheKey key{
                reinterpret_cast<std::uintptr_t>(mesh.get()),
                resolved.SelectedLOD,
                deviceEpoch
            };

            {
                std::lock_guard<std::mutex> lock(g_RHISkinnedMeshCacheMutex);
                for (auto it = g_RHISkinnedMeshCache.begin(); it != g_RHISkinnedMeshCache.end(); ) {
                    if (it->second.Owner.expired() ||
                        it->second.DeviceEpoch != deviceEpoch ||
                        !it->second.Mesh ||
                        !it->second.Mesh->IsValid() ||
                        it->second.Mesh->GetDeviceEpoch() != deviceEpoch) {
                        it = g_RHISkinnedMeshCache.erase(it);
                    } else {
                        ++it;
                    }
                }
                if (const auto hit = g_RHISkinnedMeshCache.find(key); hit != g_RHISkinnedMeshCache.end()) {
                    return hit->second.Mesh;
                }
            }

            const auto srcVerts = resolved.Vertices;
            const auto srcIndices = resolved.Indices;
            if (srcVerts.empty() || srcIndices.empty()) {
                return nullptr;
            }

            std::vector<RHI::RHISkinnedVertex3D> rhiVerts(srcVerts.size());
            std::memcpy(rhiVerts.data(), srcVerts.data(), srcVerts.size() * sizeof(RHI::RHISkinnedVertex3D));

            const auto srcSubmeshes = resolved.Submeshes;
            const auto srcSlots = mesh->GetMaterialSlots();
            std::vector<RHI::RHISkinnedSubmesh> rhiSubmeshes;
            rhiSubmeshes.reserve(srcSubmeshes.size());
            for (size_t i = 0; i < srcSubmeshes.size(); ++i) {
                const auto& srcSub = srcSubmeshes[i];
                RHI::RHISkinnedSubmesh rSub;
                rSub.MaterialSlotIndex = srcSub.MaterialSlot;
                if (srcSub.MaterialSlot < srcSlots.size()) {
                    const auto& slot = srcSlots[srcSub.MaterialSlot];
                    rSub.SlotId = !slot.Id.empty() ? slot.Id : std::to_string(srcSub.MaterialSlot);
                    rSub.Name = !slot.Name.empty() ? slot.Name : (!slot.Id.empty() ? slot.Id : ("Submesh_" + std::to_string(i)));
                } else {
                    rSub.SlotId = std::to_string(srcSub.MaterialSlot);
                    rSub.Name = "Submesh_" + std::to_string(i);
                }
                rSub.IndexOffset = srcSub.FirstIndex;
                rSub.IndexCount = srcSub.IndexCount;
                rSub.VertexOffset = 0;
                rSub.VertexCount = static_cast<uint32_t>(srcVerts.size());

                glm::vec3 sMin(std::numeric_limits<float>::max());
                glm::vec3 sMax(std::numeric_limits<float>::lowest());
                bool hasVert = false;
                const size_t endIdx = std::min(srcIndices.size(),
                                               static_cast<size_t>(srcSub.FirstIndex) + static_cast<size_t>(srcSub.IndexCount));
                for (size_t k = srcSub.FirstIndex; k < endIdx; ++k) {
                    const uint32_t vIdx = srcIndices[k];
                    if (vIdx < srcVerts.size()) {
                        sMin = glm::min(sMin, srcVerts[vIdx].Position);
                        sMax = glm::max(sMax, srcVerts[vIdx].Position);
                        hasVert = true;
                    }
                }
                rSub.BoundingMin = hasVert ? sMin : resolved.BoundsMin;
                rSub.BoundingMax = hasVert ? sMax : resolved.BoundsMax;
                rhiSubmeshes.push_back(std::move(rSub));
            }

            auto uploaded = std::make_shared<RHI::RHISkinnedMesh>();
            const std::string baseDebugName = mesh->GetData().Name.empty() ? "SkeletalMesh" : mesh->GetData().Name;
            const std::string debugName = (resolved.SelectedLOD > 0u)
                ? (baseDebugName + "_LOD" + std::to_string(resolved.SelectedLOD))
                : baseDebugName;
            if (!uploaded->Init(rhiVerts, srcIndices, rhiSubmeshes, debugName)) {
                return nullptr;
            }
            if (resolved.SelectedLOD == 0u && mesh->HasClusterData()) {
                std::vector<uint8_t> scluBlob;
                std::string packErr;
                const auto* clusterData = mesh->GetClusterData();
                if (SkeletalClusterBuilder::PackGPUBlob(*clusterData, scluBlob, &packErr)) {
                    (void)uploaded->InitClusterMetadata(
                        scluBlob, static_cast<uint32_t>(clusterData->Clusters.size()));
                }
            }

            std::lock_guard<std::mutex> lock(g_RHISkinnedMeshCacheMutex);
            if (RHI::RHIDevice::Get().GetEpoch() != deviceEpoch) {
                return nullptr;
            }
            if (const auto hit = g_RHISkinnedMeshCache.find(key);
                hit != g_RHISkinnedMeshCache.end() && hit->second.Mesh && hit->second.Mesh->IsValid()) {
                return hit->second.Mesh;
            }
            g_RHISkinnedMeshCache[key] = SkinnedMeshCacheEntry{ mesh, deviceEpoch, uploaded };
            return uploaded;
        }

        void PackPaletteFromMatrices(const std::vector<glm::mat4>& matrices,
                                     std::vector<RenderPackedBoneMatrix3x4>& outPalette) {
            outPalette.resize(matrices.size());
            for (size_t i = 0; i < matrices.size(); ++i) {
                const glm::mat4& m = matrices[i];
                outPalette[i].Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
                outPalette[i].Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
                outPalette[i].Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
            }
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
            out.AlbedoPath = loaded.GetAlbedoPath();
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

        uint32_t GetProceduralPluginGeometryDomainId() {
            static const uint32_t s_DomainId = MemoryTelemetryRegistry::Get().RegisterCustomDomain(
                "ProceduralPluginGeometry", MemoryDomainKind::PhysicalBacking);
            return s_DomainId;
        }

        uint32_t GetFoliageInstancesDomainId() {
            static const uint32_t s_DomainId = MemoryTelemetryRegistry::Get().RegisterCustomDomain(
                "FoliageInstances", MemoryDomainKind::PhysicalBacking);
            return s_DomainId;
        }

        struct PersistentGrassBendState {
            std::mutex Mutex;
            PersistentGrassBendMap Map;
            float LastSceneTime = -1.0f;
            bool Initialized = false;
        };
        PersistentGrassBendState& GetPersistentGrassBendState() {
            static PersistentGrassBendState s_BendState;
            return s_BendState;
        }

        struct ProceduralMeshCacheKey {
            uint64_t OwnerId = 0;
            uint64_t ProxyId = 0;
            uint32_t LODIndex = 0;
            bool operator==(const ProceduralMeshCacheKey&) const = default;
        };
        struct ProceduralMeshCacheKeyHasher {
            size_t operator()(const ProceduralMeshCacheKey& k) const noexcept {
                size_t h = std::hash<uint64_t>{}(k.OwnerId);
                h ^= std::hash<uint64_t>{}(k.ProxyId) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                h ^= std::hash<uint32_t>{}(k.LODIndex) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                return h;
            }
        };
        struct ProceduralTextureCacheKey {
            uint64_t OwnerId = 0;
            uint64_t TextureId = 0;
            bool operator==(const ProceduralTextureCacheKey&) const = default;
        };
        struct ProceduralTextureCacheKeyHasher {
            size_t operator()(const ProceduralTextureCacheKey& k) const noexcept {
                size_t h = std::hash<uint64_t>{}(k.OwnerId);
                h ^= std::hash<uint64_t>{}(k.TextureId) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                return h;
            }
        };
        struct CachedProceduralMesh {
            uint64_t ContentRevision = 0;
            uint64_t ByteSize = 0;
            uint64_t LastUsedTick = 0;
            std::shared_ptr<RHI::RHIMesh> Mesh;
            std::shared_ptr<const RHI::RHIMeshView> View;
        };
        struct CachedProceduralTexture {
            uint64_t ContentRevision = 0;
            uint64_t ByteSize = 0;
            uint64_t LastUsedTick = 0;
            std::shared_ptr<const RHI::RHITexture> Texture;
        };
        struct ProceduralGPUCacheState {
            std::mutex Mutex;
            uint64_t DeviceEpoch = 0;
            uint64_t Tick = 0;
            std::unordered_map<ProceduralMeshCacheKey, CachedProceduralMesh, ProceduralMeshCacheKeyHasher> Meshes;
            std::unordered_map<ProceduralTextureCacheKey, CachedProceduralTexture, ProceduralTextureCacheKeyHasher> Textures;
        };
        ProceduralGPUCacheState& GetProceduralGPUCache() {
            static ProceduralGPUCacheState s_Cache;
            return s_Cache;
        }

        void CopyProceduralVerticesToRHI(const std::vector<ExtensionProceduralVertex>& src,
                                         std::vector<RHI::RHIVertex3D>& dst) {
            static_assert(sizeof(ExtensionProceduralVertex) == sizeof(RHI::RHIVertex3D) &&
                          offsetof(ExtensionProceduralVertex, Position) == offsetof(RHI::RHIVertex3D, Position) &&
                          offsetof(ExtensionProceduralVertex, Normal) == offsetof(RHI::RHIVertex3D, Normal) &&
                          offsetof(ExtensionProceduralVertex, Tangent) == offsetof(RHI::RHIVertex3D, Tangent) &&
                          offsetof(ExtensionProceduralVertex, TexCoord) == offsetof(RHI::RHIVertex3D, TexCoord) &&
                          offsetof(ExtensionProceduralVertex, Color) == offsetof(RHI::RHIVertex3D, Color),
                          "ExtensionProceduralVertex must match RHIVertex3D binary layout");
            dst.resize(src.size());
            if (!src.empty()) {
                std::memcpy(dst.data(), src.data(), src.size() * sizeof(RHI::RHIVertex3D));
            }
        }

        std::shared_ptr<const RHI::RHITexture> BuildProceduralRHITexture(const ExtensionProceduralTexture& desc,
                                                                         uint64_t& outBytes) {
            outBytes = 0;
            auto fallback = [&]() -> std::shared_ptr<const RHI::RHITexture> {
                return (desc.IsTextureArray || desc.ArrayLayers > 1u || desc.FromAssets)
                    ? RHI::RHIMaterial::GetDefaultWhiteTexture2DArray()
                    : RHI::RHIMaterial::GetDefaultWhiteTexture();
            };

            if (desc.FromAssets && !desc.AssetPaths.empty()) {
                std::vector<ImageSourceData> slices;
                slices.reserve(desc.AssetPaths.size());
                ImageDecodeOptions opt{};
                opt.FlipVertically = false;
                opt.SRGB = desc.SRGB;
                opt.GenerateMips = true;
                opt.UsageHint = desc.SRGB ? ImageUsageHint::Color_sRGB : ImageUsageHint::Data_Linear;

                uint32_t width = 0;
                uint32_t height = 0;
                uint32_t commonMips = std::numeric_limits<uint32_t>::max();
                CookedPixelFormat fmt = CookedPixelFormat::RGBA8_UNORM;
                for (size_t i = 0; i < desc.AssetPaths.size(); ++i) {
                    ImageSourceData src = LoadImageSource(PathFromUtf8(desc.AssetPaths[i]), opt);
                    if (!src.Image || src.Image->Mips.empty()) {
                        Log::LogFormatted(true, LogLevel::Warn, "ProceduralTextureArray: failed loading slice '{}'; falling back to 1x1x1", desc.AssetPaths[i]);
                        return fallback();
                    }
                    const auto& mip0 = src.Image->Mips[0];
                    const CookedPixelFormat sliceFmt = src.Image->EffectiveFormat();
                    if (mip0.Width == 0 || mip0.Height == 0) {
                        return fallback();
                    }
                    if (i == 0) {
                        width = mip0.Width;
                        height = mip0.Height;
                        fmt = sliceFmt;
                    } else if (mip0.Width != width || mip0.Height != height || sliceFmt != fmt) {
                        Log::LogFormatted(true, LogLevel::Warn, "ProceduralTextureArray: slice '{}' dimensions/format mismatch; falling back to 1x1x1", desc.AssetPaths[i]);
                        return fallback();
                    }
                    commonMips = std::min(commonMips, static_cast<uint32_t>(src.Image->Mips.size()));
                    slices.push_back(std::move(src));
                }
                if (commonMips == 0 || commonMips == std::numeric_limits<uint32_t>::max()) {
                    return fallback();
                }

                const RHI::RHITextureFormat rhiFmt = ImageTextureCache::ToRHIFormat(fmt);
                const uint32_t layers = static_cast<uint32_t>(slices.size());
                RHI::RHITextureDesc texDesc = RHI::RHITextureDesc::Texture2DArray(
                    width, height, layers, commonMips, rhiFmt, "ProceduralAssetTextureArray");
                texDesc.IsTextureArray = true;
                auto texture = std::make_shared<RHI::RHITexture>();
                if (!texture->Init(texDesc)) {
                    return fallback();
                }

                std::vector<nri::TextureSubresourceUploadDesc> subresources;
                subresources.reserve(static_cast<size_t>(layers) * commonMips);
                uint64_t totalBytes = 0;
                for (uint32_t layer = 0; layer < layers; ++layer) {
                    const auto& mips = slices[layer].Image->Mips;
                    for (uint32_t mip = 0; mip < commonMips; ++mip) {
                        const auto& mipData = mips[mip];
                        const uint32_t rowPitch = ComputeRowPitchBytes(fmt, mipData.Width);
                        const uint64_t sliceBytes = ComputeSliceSizeBytes(fmt, mipData.Width, mipData.Height);
                        if (rowPitch == 0u || sliceBytes == 0ull || mipData.Pixels.size() < sliceBytes ||
                            sliceBytes > std::numeric_limits<uint32_t>::max()) {
                            return fallback();
                        }
                        nri::TextureSubresourceUploadDesc sub{};
                        sub.slices = mipData.Pixels.data();
                        sub.sliceNum = 1u;
                        sub.rowPitch = rowPitch;
                        sub.slicePitch = static_cast<uint32_t>(sliceBytes);
                        subresources.push_back(sub);
                        totalBytes += sliceBytes;
                    }
                }
                nri::TextureUploadDesc upload{};
                upload.texture = texture->GetNative();
                upload.subresources = subresources.data();
                upload.planes = nri::PlaneBits::COLOR;
                upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
                if (RHI::RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                    return fallback();
                }
                outBytes = totalBytes;
                return texture;
            }

            if (desc.Width == 0u || desc.Height == 0u || !desc.Pixels) {
                return fallback();
            }
            const uint32_t layers = std::max(1u, desc.ArrayLayers);
            RHI::RHITextureFormat rhiFmt = RHI::RHITextureFormat::RGBA8_UNORM;
            switch (desc.Format) {
                case ExtensionProceduralTextureFormat::RGBA8_UNORM:
                    rhiFmt = desc.SRGB ? RHI::RHITextureFormat::RGBA8_SRGB : RHI::RHITextureFormat::RGBA8_UNORM;
                    break;
                case ExtensionProceduralTextureFormat::R8_UNORM:   rhiFmt = RHI::RHITextureFormat::R8_UNORM; break;
                case ExtensionProceduralTextureFormat::R16_UNORM:  rhiFmt = RHI::RHITextureFormat::R16_UNORM; break;
                case ExtensionProceduralTextureFormat::RG16_FLOAT: rhiFmt = RHI::RHITextureFormat::RG16_FLOAT; break;
                case ExtensionProceduralTextureFormat::R32_FLOAT:  rhiFmt = RHI::RHITextureFormat::R32_FLOAT; break;
            }
            const uint32_t rowPitch = RHI::ComputeTextureRowPitchBytes(rhiFmt, desc.Width);
            const uint64_t sliceBytes = RHI::ComputeTextureSliceSizeBytes(rhiFmt, desc.Width, desc.Height);
            if (rowPitch == 0u || sliceBytes == 0ull || sliceBytes > std::numeric_limits<uint32_t>::max() ||
                desc.Pixels->size() < sliceBytes * layers) {
                return fallback();
            }
            const bool isArray = desc.IsTextureArray || layers > 1u;
            RHI::RHITextureDesc texDesc{};
            if (isArray) {
                texDesc = RHI::RHITextureDesc::Texture2DArray(desc.Width, desc.Height, layers, 1u, rhiFmt, "ProceduralTextureArray");
            } else {
                texDesc.Width = desc.Width;
                texDesc.Height = desc.Height;
                texDesc.MipLevels = 1u;
                texDesc.ArrayLayers = 1u;
                texDesc.Format = rhiFmt;
                texDesc.Usage = RHI::RHITextureUsage::ShaderResource;
                texDesc.DebugName = "ProceduralTexture2D";
            }
            texDesc.IsTextureArray = isArray;
            auto texture = std::make_shared<RHI::RHITexture>();
            if (!texture->Init(texDesc)) {
                return fallback();
            }
            std::vector<nri::TextureSubresourceUploadDesc> subresources(layers);
            for (uint32_t layer = 0; layer < layers; ++layer) {
                subresources[layer].slices = desc.Pixels->data() + layer * sliceBytes;
                subresources[layer].sliceNum = 1u;
                subresources[layer].rowPitch = rowPitch;
                subresources[layer].slicePitch = static_cast<uint32_t>(sliceBytes);
            }
            nri::TextureUploadDesc upload{};
            upload.texture = texture->GetNative();
            upload.subresources = subresources.data();
            upload.planes = nri::PlaneBits::COLOR;
            upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
            if (RHI::RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                return fallback();
            }
            outBytes = sliceBytes * layers;
            return texture;
        }
    } // namespace

    bool ResolveRenderWorldResources(RenderWorld& world) {
        if (!world.ErrorMessage.empty()) return false;
        for (auto& instance : world.Meshes) {
            if(RHI::RHIDevice::Get().IsNativeReady()&&instance.NativeView) {
                if(!instance.NativeView->IsValid()){world.ErrorMessage="Stale captured mesh generation";return false;}
                continue;
            }
            MeshInstance3D candidate;
            candidate.AssetPath = instance.MeshURI; candidate.RHIMeshAsset = instance.NativeMesh;
            candidate.Source = instance.Source;
            if (!ResolveMeshResources(candidate)) { world.ErrorMessage = "Cannot resolve mesh: " + instance.MeshURI; return false; }
            instance.NativeMesh = candidate.RHIMeshAsset;
            if(instance.NativeMesh)instance.NativeView=instance.NativeMesh->CaptureView();
        }
        for (auto& skin : world.Skins) {
            const auto sourceMesh = std::static_pointer_cast<const SkeletalMesh>(skin.SourceSkinnedMesh);
            if (sourceMesh && skin.RequestedLOD != 0u && skin.SelectedLOD == 0u && !skin.UsedLODFallback) {
                const ResolvedSkeletalLODView resolved = sourceMesh->ResolveLODLevel(skin.RequestedLOD);
                skin.SelectedLOD = resolved.SelectedLOD;
                skin.CompactPrefixPalette = resolved.CompactPrefixPalette;
                skin.ActiveBoneCount = resolved.ActiveBoneCount;
                skin.UsedLODFallback = resolved.FellBackToBase;
                skin.LODDiagnostic = resolved.Diagnostic;
                if (resolved.CompactPrefixPalette && resolved.ActiveBoneCount > 0u) {
                    if (skin.CurrPalette.size() > resolved.ActiveBoneCount) {
                        skin.CurrPalette.resize(resolved.ActiveBoneCount);
                    }
                    if (skin.PrevPalette.size() > resolved.ActiveBoneCount) {
                        skin.PrevPalette.resize(resolved.ActiveBoneCount);
                    }
                    if (skin.BoneMatrices.size() > resolved.ActiveBoneCount) {
                        skin.BoneMatrices.resize(resolved.ActiveBoneCount);
                    }
                }
            }
            const uint32_t targetLOD = skin.SelectedLOD;
            if (RHI::RHIDevice::Get().IsNativeReady()) {
                const uint64_t currentEpoch = RHI::RHIDevice::Get().GetEpoch();
                if (skin.NativeView) {
                    if (!skin.NativeView->IsValid() || skin.NativeView->GetDeviceEpoch() != currentEpoch) {
                        skin.NativeMesh.reset();
                        skin.NativeView.reset();
                    }
                }
                if (sourceMesh && !skin.NativeView) {
                    skin.NativeMesh = AcquireRHISkinnedMesh(sourceMesh, targetLOD);
                    if (!skin.NativeMesh || !skin.NativeMesh->IsValid()) {
                        world.ErrorMessage = "Cannot resolve native skinned mesh: " + skin.MeshURI;
                        return false;
                    }
                    skin.NativeView = skin.NativeMesh->CaptureView();
                }
                if (sourceMesh && !skin.LockSelectedLOD && sourceMesh->GetLODCount() > 1u) {
                    const uint32_t lodCount = sourceMesh->GetLODCount();
                    bool needsEntries = skin.LODEntries.size() != lodCount;
                    if (!needsEntries) {
                        for (const auto& e : skin.LODEntries) {
                            if (!e.NativeView || !e.NativeView->IsValid() || e.NativeView->GetDeviceEpoch() != currentEpoch) {
                                needsEntries = true;
                                break;
                            }
                        }
                    }
                    if (needsEntries) {
                        skin.LODEntries.clear();
                        skin.LODEntries.reserve(lodCount);
                        const auto& chain = sourceMesh->GetData().LODChain;
                        for (uint32_t lod = 0u; lod < lodCount; ++lod) {
                            RenderSkinLODEntry entry;
                            entry.NativeMesh = (lod == targetLOD && skin.NativeMesh && skin.NativeMesh->IsValid())
                                ? skin.NativeMesh
                                : AcquireRHISkinnedMesh(sourceMesh, lod);
                            if (!entry.NativeMesh || !entry.NativeMesh->IsValid()) {
                                world.ErrorMessage = "Cannot resolve native skinned LOD mesh: " + skin.MeshURI;
                                return false;
                            }
                            entry.NativeView = (lod == targetLOD && skin.NativeView && skin.NativeView->IsValid())
                                ? skin.NativeView
                                : entry.NativeMesh->CaptureView();
                            const ResolvedSkeletalLODView resolved = sourceMesh->ResolveLODLevel(lod);
                            entry.ActiveBoneCount = resolved.ActiveBoneCount;
                            entry.CompactPrefixPalette = resolved.CompactPrefixPalette;
                            if (chain && lod < chain->Levels.size()) {
                                entry.RelativeError = chain->Levels[lod].RelativeError;
                                entry.ObjectSpaceError = chain->Levels[lod].ObjectSpaceError;
                            }
                            skin.LODEntries.push_back(std::move(entry));
                        }
                    }
                } else {
                    skin.LODEntries.clear();
                }
                for (auto& mat : skin.SubmeshMaterials) {
                    if (!mat.MaterialPath.empty() && !mat.RHIMaterialAsset) {
                        const auto resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(mat.MaterialPath));
                        if (!ApplyGraphMaterialToSkinSnapshot(resolvedPath, mat)) {
                            if (!mat.MaterialAsset) {
                                mat.MaterialAsset = MaterialCache::GetMaterial(resolvedPath);
                            }
                            if (mat.MaterialAsset) {
                                ApplyLoadedMaterialToSkinSnapshot(*mat.MaterialAsset, mat);
                            }
                            mat.RHIMaterialAsset = MaterialCache::GetRHIMaterial(resolvedPath);
                        }
                    }
                }
            }
        }
        for (auto& batch : world.VFX.Batches) {
            if (!batch.MaterialResolved) {
                ParticleEmitterConfig cfg = ParticleEmitterConfig::CreateNeutral();
                cfg.BlendMode = static_cast<ParticleBlendMode>(static_cast<uint8_t>(batch.BlendMode));
                cfg.ShadingModel = static_cast<ParticleShadingModel>(static_cast<uint8_t>(batch.ShadingModel));
                cfg.LightingEnabled = batch.LightingEnabled;
                cfg.WrapLighting = batch.WrapLighting;
                cfg.ScatteringFactor = batch.ScatteringFactor;
                cfg.NormalMapStrength = batch.NormalMapStrength;
                cfg.NearFadeStart = batch.NearFadeStart;
                cfg.NearFadeEnd = batch.NearFadeEnd;
                cfg.FarFadeStart = batch.FarFadeStart;
                cfg.FarFadeEnd = batch.FarFadeEnd;
                cfg.SoftnessDistance = batch.SoftnessDistance;
                cfg.Orientation = static_cast<ParticleOrientation>(static_cast<uint8_t>(batch.Orientation));
                cfg.SimulationSpace = static_cast<ParticleSimulationSpace>(static_cast<uint8_t>(batch.SimulationSpace));
                cfg.TextureCols = batch.TextureCols;
                cfg.TextureRows = batch.TextureRows;
                cfg.VelocityStretch = batch.VelocityStretch;
                cfg.CustomAxis = batch.CustomAxis;
                EmitterResources res;
                res.MaterialPath = batch.MaterialPath;
                res.TexturePath = batch.TexturePath;
                res.NormalMapPath = batch.NormalMapPath;
                res.UseTexture = batch.UseTexture;
                res.UseNormalMap = batch.UseNormalMap;
                VFXEmitterHeader hdr{};
                ResolveBatchMaterialAndHeader(batch, hdr, cfg, res);
                if (batch.HeaderIndex < world.VFX.EmitterHeaders.size()) {
                    world.VFX.EmitterHeaders[batch.HeaderIndex] = hdr;
                }
            }
            if (RHI::RHIDevice::Get().IsNativeReady() &&
                batch.GeometryMode == VFXGeometryMode::Mesh &&
                !batch.MeshPath.empty() &&
                (!batch.MeshView || !batch.MeshView->IsValid())) {
                batch.MeshAsset = RHIMeshRegistry::Get().GetOrCreateMesh(batch.MeshPath);
                if (batch.MeshAsset && batch.MeshAsset->IsValid()) {
                    batch.MeshView = batch.MeshAsset->CaptureView();
                } else {
                    batch.Material.Diagnostics.push_back({
                        true,
                        "VFX_RESOURCE_MISSING",
                        "meshRef",
                        "Referenced mesh asset not found or invalid: " + batch.MeshPath
                    });
                }
            }
            batch.IsOpaqueOrCutoutMesh = (batch.GeometryMode == VFXGeometryMode::Mesh && batch.Material.DepthWrite);
        }
        return true;
    }

    static bool PassesCullingMask(const entt::registry& registry, entt::entity entity, uint32_t cullingMask) {
        if (cullingMask == 0xFFFFFFFFu) return true;
        const uint8_t layer = GetEntityLayerIndex(registry, entity);
        return (cullingMask & (1u << (layer & 31u))) != 0u;
    }

    static RenderWorld ExtractInternal(const Scene& scene, const SceneExtractionOptions& options) {
        RenderWorld world;
        if (!scene.CanMutate()) { world.ErrorMessage = "Extraction requires the scene owner boundary"; return world; }
        const auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeActive();
        const bool isGameplayView = options.IsGameplayViewOverride.value_or(isRuntime);
        const float presentationAlpha = options.PresentationAlphaOverride.value_or(scene.GetPresentationAlpha());
        if (options.SceneTimeOverride) {
            world.SceneTime = *options.SceneTimeOverride;
            world.PrevSceneTime = options.PrevSceneTimeOverride.value_or(world.SceneTime);
        } else if (const auto* clock = scene.GetObservedSimulationClock(); clock != nullptr) {
            const double totalSim = clock->GetDiagnostics().TotalSimulationTime;
            const double frameDt = static_cast<double>(std::max(0.0f, clock->GetFrameSimulationDelta()));
            world.SceneTime = static_cast<float>(totalSim);
            world.PrevSceneTime = static_cast<float>(std::max(0.0, totalSim - frameDt));
        }
        world.SkipTargetTextureId = RuntimeRenderTargetRegistry::NormalizeTargetId(options.SkipTargetTextureId);

        auto hasInterpolatedRigAncestor = [&](entt::entity e) -> bool {
            entt::entity cur = e;
            for (int depth = 0; depth < 64 && registry.valid(cur); ++depth) {
                const auto* hc = registry.try_get<HierarchyComponent>(cur);
                if (!hc || hc->Parent == entt::null || !registry.valid(hc->Parent)) break;
                cur = hc->Parent;
                if (const auto* bsc = registry.try_get<BoneSocketComponent>(cur); bsc && bsc->Enabled) return true;
                if (const auto* ac = registry.try_get<AnimatorComponent>(cur); ac && ac->AnimatorInstance) return true;
            }
            return false;
        };
        auto resolvePresentationEntityWorldImpl = [&](auto& self, entt::entity e, int depth) -> glm::mat4 {
            if (!registry.valid(e) || depth > 64) return scene.GetWorldTransform(e);
            if (const auto* bsc = registry.try_get<BoneSocketComponent>(e); bsc && bsc->Enabled) {
                glm::mat4 socketWorld(1.0f);
                if (SceneAnimationSystem::ResolvePresentationSocketTransform(scene, e, presentationAlpha, socketWorld)) {
                    return socketWorld;
                }
            }
            if (const auto* ac = registry.try_get<AnimatorComponent>(e); ac && ac->AnimatorInstance) {
                if (const auto* cached = SceneAnimationSystem::GetOrSamplePresentationPose(scene, e, presentationAlpha)) {
                    return cached->WorldTransform;
                }
            }
            if (!hasInterpolatedRigAncestor(e)) {
                glm::mat4 sampledWorld(1.0f);
                if (scene.SamplePresentationWorldTransform(e, presentationAlpha, sampledWorld)) {
                    return sampledWorld;
                }
            }
            if (const auto* hc = registry.try_get<HierarchyComponent>(e);
                hc && hc->Parent != entt::null && registry.valid(hc->Parent) && registry.all_of<TransformComponent>(e)) {
                const glm::mat4 parentWorld = self(self, hc->Parent, depth + 1);
                return InheritedParentTransform(parentWorld, *hc) * registry.get<TransformComponent>(e).GetTransform();
            }
            return scene.GetWorldTransform(e);
        };
        auto resolvePresentationEntityWorld = [&](entt::entity e) -> glm::mat4 {
            return resolvePresentationEntityWorldImpl(resolvePresentationEntityWorldImpl, e, 0);
        };
        auto resolvePresentationEntityMotionImpl = [&](auto& self, entt::entity e, int depth,
                                                       glm::mat4& outCurr, glm::mat4& outPrev, bool& outHasPrev) -> void {
            if (!registry.valid(e) || depth > 64) {
                outCurr = scene.GetWorldTransform(e);
                outPrev = outCurr;
                outHasPrev = false;
                return;
            }
            if (const auto* bsc = registry.try_get<BoneSocketComponent>(e); bsc && bsc->Enabled) {
                glm::mat4 socketWorld(1.0f);
                if (SceneAnimationSystem::ResolvePresentationSocketTransform(scene, e, presentationAlpha, socketWorld)) {
                    outCurr = socketWorld;
                    outPrev = socketWorld;
                    outHasPrev = false;
                    return;
                }
            }
            if (const auto* ac = registry.try_get<AnimatorComponent>(e); ac && ac->AnimatorInstance) {
                if (const auto* cached = SceneAnimationSystem::GetOrSamplePresentationPose(scene, e, presentationAlpha)) {
                    outCurr = cached->WorldTransform;
                    outPrev = cached->PrevWorldTransform;
                    outHasPrev = true;
                    return;
                }
            }
            if (!hasInterpolatedRigAncestor(e)) {
                glm::mat4 sampledCurr(1.0f);
                glm::mat4 sampledPrev(1.0f);
                bool hasPair = false;
                if (scene.SamplePresentationWorldTransform(e, presentationAlpha, sampledCurr, &sampledPrev, &hasPair)) {
                    outCurr = sampledCurr;
                    outPrev = hasPair ? sampledPrev : sampledCurr;
                    outHasPrev = hasPair;
                    return;
                }
            }
            if (const auto* hc = registry.try_get<HierarchyComponent>(e);
                hc && hc->Parent != entt::null && registry.valid(hc->Parent) && registry.all_of<TransformComponent>(e)) {
                glm::mat4 parentCurr(1.0f), parentPrev(1.0f);
                bool parentHasPrev = false;
                self(self, hc->Parent, depth + 1, parentCurr, parentPrev, parentHasPrev);
                const glm::mat4 localMat = registry.get<TransformComponent>(e).GetTransform();
                outCurr = InheritedParentTransform(parentCurr, *hc) * localMat;
                outPrev = InheritedParentTransform(parentPrev, *hc) * localMat;
                outHasPrev = parentHasPrev;
                return;
            }
            outCurr = scene.GetWorldTransform(e);
            outPrev = outCurr;
            outHasPrev = false;
        };
        auto resolvePresentationEntityMotion = [&](entt::entity e, glm::mat4& outCurr, glm::mat4& outPrev, bool& outHasPrev) {
            resolvePresentationEntityMotionImpl(resolvePresentationEntityMotionImpl, e, 0, outCurr, outPrev, outHasPrev);
        };

        // 1. Camera extraction
        bool hasFrustumCullMatrix = false;
        glm::mat4 cameraFrustumVPZO(1.0f);
        if (options.CameraOverride) {
            world.Camera.Position = options.CameraOverride->GetPosition();
            world.Camera.ViewMatrix = options.CameraOverride->GetViewMatrix();
            world.Camera.ProjectionMatrix = options.CameraOverride->GetProjectionMatrix();
            world.Camera.ViewProjectionMatrix = options.CameraOverride->GetViewProjectionMatrix();
            world.Camera.NearClip = options.CameraOverride->GetNearClip();
            world.Camera.FarClip = options.CameraOverride->GetFarClip();
            world.Camera.FOV = options.CameraOverride->GetFOV();
            world.Camera.AspectRatio = options.CameraOverride->GetAspectRatio();
            cameraFrustumVPZO = options.CameraOverride->GetViewProjectionMatrixZO();
            hasFrustumCullMatrix = true;
        } else {
            // Find highest-priority active scene camera (tie-break Primary, then lowest UUID)
            auto cameraView = registry.view<TransformComponent, CameraComponent>();
            entt::entity bestEntity = entt::null;
            int bestPriority = std::numeric_limits<int>::min();
            bool bestPrimary = false;
            uint64_t bestUUID = std::numeric_limits<uint64_t>::max();
            for (auto entity : cameraView) {
                if (!IsEntityActive(registry, entity, isRuntime)) continue;
                const auto& cam = cameraView.get<CameraComponent>(entity);
                if (!cam.TargetTextureId.empty()) continue;
                const uint64_t uuid = registry.all_of<IDComponent>(entity)
                    ? static_cast<uint64_t>(registry.get<IDComponent>(entity).ID)
                    : static_cast<uint64_t>(static_cast<uint32_t>(entity));
                bool better = false;
                if (bestEntity == entt::null) {
                    better = true;
                } else if (cam.Priority != bestPriority) {
                    better = (cam.Priority > bestPriority);
                } else if (cam.Primary != bestPrimary) {
                    better = cam.Primary;
                } else {
                    better = (uuid < bestUUID);
                }
                if (better) {
                    bestEntity = entity;
                    bestPriority = cam.Priority;
                    bestPrimary = cam.Primary;
                    bestUUID = uuid;
                }
            }
            if (bestEntity != entt::null) {
                const auto& cam = cameraView.get<CameraComponent>(bestEntity);
                PerspectiveCamera extractedCam;
                cam.ApplyToCamera(extractedCam, options.FallbackAspectRatio);
                extractedCam.SetWorldTransform(resolvePresentationEntityWorld(bestEntity));
                world.Camera.Position = extractedCam.GetPosition();
                world.Camera.ViewMatrix = extractedCam.GetViewMatrix();
                world.Camera.ProjectionMatrix = extractedCam.GetProjectionMatrix();
                world.Camera.ViewProjectionMatrix = extractedCam.GetViewProjectionMatrix();
                world.Camera.NearClip = extractedCam.GetNearClip();
                world.Camera.FarClip = extractedCam.GetFarClip();
                world.Camera.FOV = extractedCam.GetFOV();
                world.Camera.AspectRatio = extractedCam.GetAspectRatio();
                cameraFrustumVPZO = extractedCam.GetViewProjectionMatrixZO();
                hasFrustumCullMatrix = true;
            }
        }

        // 2. Directional Light extraction
        auto dirLightView = registry.view<DirectionalLightComponent>();
        bool primaryDirFound = false;
        for (auto entity : dirLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& dl = dirLightView.get<DirectionalLightComponent>(entity);
            RenderDirectionalLight rdl;
            rdl.Color = dl.Color;
            rdl.Intensity = dl.Intensity;
            rdl.AmbientIntensity = dl.AmbientIntensity;
            rdl.CastsShadows = dl.CastShadows;
            rdl.ShadowQuality = dl.ShadowQuality; rdl.ShadowBias = dl.ShadowBias;
            rdl.ShadowSlopeBias = dl.ShadowSlopeBias; rdl.ShadowNormalBias = dl.ShadowNormalBias;
            rdl.ShadowFilterRadius = dl.ShadowFilterRadius; rdl.MaxShadowDistance = dl.MaxShadowDistance;
            rdl.CascadeSplitLambda = dl.CascadeSplitLambda; rdl.Exposure = dl.Exposure;
            rdl.Gamma = dl.Gamma; rdl.ToneMappingMode = dl.ToneMappingMode;

            if (registry.all_of<TransformComponent>(entity)) {
                glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
                rdl.Direction = glm::normalize(glm::mat3(worldMat) * dl.GetDirection());
            } else {
                rdl.Direction = dl.GetDirection();
            }

            if (!primaryDirFound) {
                world.DirectionalLight = rdl;
                primaryDirFound = true;
            } else {
                world.AdditionalDirectionalLights.push_back(rdl);
            }
        }

        // 3. Point Lights extraction
        auto pointLightView = registry.view<TransformComponent, PointLightComponent>();
        for (auto entity : pointLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& pl = pointLightView.get<PointLightComponent>(entity);
            glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
            RenderPointLight rpl;
            rpl.Shadows = pl.Shadows;
            rpl.EntityID = static_cast<uint32_t>(entity);
            rpl.Position = glm::vec3(worldMat[3]);
            rpl.Color = pl.Color;
            rpl.Intensity = pl.Intensity;
            rpl.Radius = pl.Radius;
            rpl.Falloff = pl.Falloff;
            world.PointLights.push_back(rpl);
        }

        // 4. Spot Lights extraction
        auto spotLightView = registry.view<TransformComponent, SpotLightComponent>();
        for (auto entity : spotLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& sl = spotLightView.get<SpotLightComponent>(entity);
            if (!sl.Enabled) continue;
            glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
            RenderSpotLight rsl;
            rsl.Shadows = sl.Shadows;
            rsl.EntityID = static_cast<uint32_t>(entity);
            rsl.Position = glm::vec3(worldMat[3]);
            rsl.Direction = glm::normalize(glm::mat3(worldMat) * glm::vec3(0.0f, 0.0f, -1.0f));
            rsl.Color = sl.Color;
            rsl.Intensity = sl.Intensity;
            rsl.Range = sl.Range;
            rsl.InnerAngle = sl.InnerConeAngle;
            rsl.OuterAngle = sl.OuterConeAngle;
            world.SpotLights.push_back(rsl);
        }

        // 4.1. Reflection Probes extraction
        auto probeView = registry.view<TransformComponent, ReflectionProbeComponent>();
        for (auto entity : probeView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& probe = probeView.get<ReflectionProbeComponent>(entity);
            if (!probe.Enabled) continue;
            glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
            RenderReflectionProbe rprobe;
            rprobe.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                rprobe.StableUUID = registry.get<IDComponent>(entity).ID;
                world.EntityToStableUUID[static_cast<uint32_t>(entity)] = rprobe.StableUUID;
            }
            rprobe.WorldTransform = worldMat;
            rprobe.Position = glm::vec3(worldMat[3]) + probe.BoxOffset;
            rprobe.BoxExtents = probe.BoxExtents;
            rprobe.BoxOffset = probe.BoxOffset;
            rprobe.Radius = probe.Radius;
            rprobe.Intensity = probe.Intensity;
            rprobe.Shape = static_cast<int>(probe.Shape);
            rprobe.ParallaxCorrected = probe.ParallaxCorrected;
            rprobe.CubemapPath = probe.CubemapPath;
            rprobe.DynamicCapture = probe.DynamicCapture;
            rprobe.CaptureResolution = probe.CaptureResolution;
            rprobe.CaptureShadows = probe.CaptureShadows;
            rprobe.CaptureNearPlane = probe.CaptureNearPlane;
            rprobe.CaptureFarPlane = probe.CaptureFarPlane;
            rprobe.CaptureMode = probe.CaptureMode;
            rprobe.StorageMode = probe.StorageMode;
            rprobe.BlendDistance = probe.BlendDistance;
            world.ReflectionProbes.push_back(rprobe);
        }

        // 4.1b. Planar Reflectors extraction (M15-U5-46)
        auto planarView = registry.view<TransformComponent, PlanarReflectionComponent>();
        for (auto entity : planarView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& pr = planarView.get<PlanarReflectionComponent>(entity);
            if (!pr.Enabled) continue;
            glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
            auto safeNormalize = [](const glm::vec3& v, const glm::vec3& fallback) {
                const float lenSq = glm::dot(v, v);
                return (std::isfinite(lenSq) && lenSq > 1e-12f) ? (v * (1.0f / std::sqrt(lenSq))) : fallback;
            };
            const glm::mat3 basis(worldMat);
            const float basisDet = glm::determinant(basis);
            const glm::mat3 normalMat = (std::isfinite(basisDet) && std::abs(basisDet) > 1e-8f)
                ? glm::transpose(glm::inverse(basis))
                : basis;
            const glm::vec3 n = safeNormalize(normalMat * glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::vec3 rawT = basis * glm::vec3(1.0f, 0.0f, 0.0f);
            glm::vec3 orthoT = rawT - n * glm::dot(rawT, n);
            if (glm::dot(orthoT, orthoT) <= 1e-10f) {
                const glm::vec3 fallbackAxis = (std::abs(n.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f);
                orthoT = glm::cross(fallbackAxis, n);
            }
            const glm::vec3 t = safeNormalize(orthoT, glm::vec3(1.0f, 0.0f, 0.0f));
            const glm::vec3 b = safeNormalize(glm::cross(n, t), glm::vec3(0.0f, 0.0f, 1.0f));

            RenderPlanarReflector rpr;
            rpr.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                rpr.StableUUID = registry.get<IDComponent>(entity).ID;
                world.EntityToStableUUID[static_cast<uint32_t>(entity)] = rpr.StableUUID;
            }
            rpr.Enabled = pr.Enabled;
            rpr.WorldTransform = worldMat;
            rpr.Position = glm::vec3(worldMat[3]);
            rpr.Normal = n;
            rpr.Tangent = t;
            rpr.Bitangent = b;
            rpr.HalfExtents = glm::vec2(
                std::isfinite(pr.HalfExtents.x) ? std::max(0.01f, pr.HalfExtents.x) : 5.0f,
                std::isfinite(pr.HalfExtents.y) ? std::max(0.01f, pr.HalfExtents.y) : 5.0f);
            rpr.ResolutionScale = std::isfinite(pr.ResolutionScale) ? std::clamp(pr.ResolutionScale, 0.25f, 1.0f) : 0.5f;
            rpr.ClipPlaneOffset = std::isfinite(pr.ClipPlaneOffset) ? pr.ClipPlaneOffset : 0.0f;
            rpr.EdgeFadeDistance = std::isfinite(pr.EdgeFadeDistance) ? std::max(0.0f, pr.EdgeFadeDistance) : 0.15f;
            rpr.MaxRoughness = std::isfinite(pr.MaxRoughness) ? std::clamp(pr.MaxRoughness, 0.02f, 1.0f) : 0.45f;
            rpr.Intensity = std::isfinite(pr.Intensity) ? std::clamp(pr.Intensity, 0.0f, 10.0f) : 1.0f;
            rpr.CaptureNearPlane = std::isfinite(pr.CaptureNearPlane) ? std::max(0.01f, pr.CaptureNearPlane) : 0.1f;
            rpr.CaptureFarPlane = std::isfinite(pr.CaptureFarPlane) ? std::max(rpr.CaptureNearPlane + 0.1f, pr.CaptureFarPlane) : 1000.0f;
            rpr.CaptureShadows = pr.CaptureShadows;
            rpr.CaptureSkybox = pr.CaptureSkybox;
            rpr.ClipToExtents = pr.ClipToExtents;
            rpr.CaptureMode = pr.CaptureMode;
            world.PlanarReflectors.push_back(rpr);
        }

        // 4.1c. Decal Volumes extraction (M24-A2.2)
        for (auto entity : registry.view<TransformComponent, DecalVolumeComponent>()) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            DecalVolumeComponent decal = registry.get<DecalVolumeComponent>(entity);
            if (!decal.Enabled) continue;
            if (isGameplayView && decal.EditorOnly) continue;
            SanitizeDecalVolumeComponent(decal);

            const glm::mat4 entityWorld = resolvePresentationEntityWorld(entity);
            const glm::mat4 scaledWorld = entityWorld * glm::scale(glm::mat4(1.0f), decal.BoxExtents);
            if (std::abs(glm::determinant(scaledWorld)) <= 1e-8f) continue;

            if (hasFrustumCullMatrix &&
                !FrustumIntersectsBounds(cameraFrustumVPZO, scaledWorld, glm::vec3(-0.5f), glm::vec3(0.5f))) {
                continue;
            }

            RenderDecalVolume rdecal;
            rdecal.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                rdecal.StableUUID = registry.get<IDComponent>(entity).ID;
                world.EntityToStableUUID[rdecal.EntityID] = rdecal.StableUUID;
            }
            rdecal.WorldTransform = scaledWorld;
            rdecal.WorldToLocal = glm::inverse(scaledWorld);
            rdecal.BoundsCenter = glm::vec3(scaledWorld[3]);
            const glm::vec3 halfX = glm::vec3(scaledWorld[0]) * 0.5f;
            const glm::vec3 halfY = glm::vec3(scaledWorld[1]) * 0.5f;
            const glm::vec3 halfZ = glm::vec3(scaledWorld[2]) * 0.5f;
            rdecal.BoundsRadius = glm::length(glm::abs(halfX) + glm::abs(halfY) + glm::abs(halfZ));
            rdecal.MaterialPath = decal.MaterialPath;
            rdecal.MaterialHandle = decal.MaterialHandle;
            rdecal.Priority = decal.Priority;
            rdecal.SortOrder = decal.SortOrder;
            rdecal.LayerMask = decal.LayerMask;
            rdecal.ChannelMask = decal.ChannelMask;
            rdecal.NormalBlendMode = decal.NormalBlendMode;
            rdecal.FadeDistance = decal.FadeDistance;
            rdecal.FadeRange = decal.FadeRange;
            rdecal.AngleFadeStart = decal.AngleFadeStart;
            rdecal.AngleFadeEnd = decal.AngleFadeEnd;
            rdecal.TintColor = decal.TintColor;
            rdecal.Opacity = decal.Opacity;
            rdecal.OverrideRoughness = decal.OverrideRoughness;
            rdecal.RoughnessOverride = decal.RoughnessOverride;
            rdecal.OverrideMetallic = decal.OverrideMetallic;
            rdecal.MetallicOverride = decal.MetallicOverride;
            rdecal.NormalStrength = decal.NormalStrength;
            rdecal.UVScale = decal.UVScale;
            rdecal.UVOffset = decal.UVOffset;
            rdecal.AffectStaticMeshes = decal.AffectStaticMeshes;
            rdecal.AffectSkeletalMeshes = decal.AffectSkeletalMeshes;
            rdecal.EditorOnly = decal.EditorOnly;
            rdecal.Selected = options.SelectedEntities &&
                              (options.SelectedEntities->find(rdecal.EntityID) != options.SelectedEntities->end());
            rdecal.DistanceToCamera = hasFrustumCullMatrix
                ? glm::distance(world.Camera.Position, rdecal.BoundsCenter)
                : glm::length(rdecal.BoundsCenter);
            world.Decals.push_back(std::move(rdecal));
        }
        std::sort(world.Decals.begin(), world.Decals.end(), [](const RenderDecalVolume& a, const RenderDecalVolume& b) {
            const int32_t orderA = GetEffectiveDecalSortOrder(a.Priority, a.SortOrder);
            const int32_t orderB = GetEffectiveDecalSortOrder(b.Priority, b.SortOrder);
            if (orderA != orderB) return orderA < orderB;
            if (a.StableUUID != b.StableUUID) return a.StableUUID < b.StableUUID;
            return a.EntityID < b.EntityID;
        });

        // 4.2. Rect Lights extraction
        auto rectLightView = registry.view<TransformComponent, RectLightComponent>();
        for (auto entity : rectLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& rl = rectLightView.get<RectLightComponent>(entity);
            if (!rl.Enabled) continue;
            glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
            auto safeNormalize = [](const glm::vec3& v, const glm::vec3& fallback) {
                const float lenSq = glm::dot(v, v);
                return (std::isfinite(lenSq) && lenSq > 1e-12f) ? (v * (1.0f / std::sqrt(lenSq))) : fallback;
            };
            const glm::mat3 basis(worldMat);
            const glm::vec3 rawDir = basis * glm::vec3(0.0f, 0.0f, -1.0f);
            const glm::vec3 rawUp = basis * glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3 dir = safeNormalize(rawDir, glm::vec3(0.0f, 0.0f, -1.0f));
            const glm::vec3 fallbackUpAxis = (std::abs(dir.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
            const glm::vec3 orthoUp = safeNormalize(rawUp - dir * glm::dot(rawUp, dir),
                safeNormalize(glm::cross(fallbackUpAxis, dir), glm::vec3(0.0f, 1.0f, 0.0f)));

            RenderRectLight rrl;
            rrl.EntityID = static_cast<uint32_t>(entity);
            rrl.Position = glm::vec3(worldMat[3]);
            rrl.Direction = dir;
            rrl.Up = orthoUp;
            rrl.Color = rl.Color;
            rrl.Intensity = rl.Intensity;
            rrl.Width = rl.Width;
            rrl.Height = rl.Height;
            rrl.Range = rl.Range;
            rrl.TwoSided = rl.TwoSided;
            rrl.Shape = rl.Shape;
            rrl.ShadowPolicy = rl.ShadowPolicy;
            world.RectLights.push_back(rrl);
        }

        // 4.3. Volumetric Fog extraction
        world.VolumetricFog = ExtractVolumetricFog(scene);

        // 4.4. DDGI Probe Grid extraction
        world.DDGIProbeGrid = ExtractDDGIProbeGrid(scene);

        // 5. Skybox extraction
        auto skyboxView = registry.view<SkyboxComponent>();
        for (auto entity : skyboxView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& sc = skyboxView.get<SkyboxComponent>(entity);
            world.Skybox.Authored = true;
            world.Skybox.EnvironmentLighting = sc.EnvironmentLighting;
            world.Skybox.SyncWithSun = sc.SyncWithSun;
            world.Skybox.CustomAzimuth = sc.CustomAzimuth;
            world.Skybox.CustomElevation = sc.CustomElevation;
            world.Skybox.Enabled = sc.Enabled;
            world.Skybox.HemisphereAmbient = sc.HemisphereAmbient;
            world.Skybox.Type = static_cast<int>(sc.Type);
            world.Skybox.HDRPath = sc.HDRPath;
            world.Skybox.Intensity = sc.Intensity;
            world.Skybox.Exposure = sc.Exposure;
            world.Skybox.EnvironmentRotation = sc.EnvironmentRotation;
            world.Skybox.SunSize = sc.SunSize; world.Skybox.SunGlow = sc.SunGlow; world.Skybox.Turbidity = sc.Turbidity;
            world.Skybox.ZenithColor = glm::vec4(sc.ZenithColor, 1.0f);
            world.Skybox.HorizonColor = glm::vec4(sc.HorizonColor, 1.0f);
            world.Skybox.GroundColor = glm::vec4(sc.GroundColor, 1.0f);
            if (world.DirectionalLight.has_value()) {
                world.Skybox.SunDirection = glm::vec4(world.DirectionalLight->Direction, 0.0f);
                world.Skybox.SunColor=glm::vec4(world.DirectionalLight->Color*world.DirectionalLight->Intensity,1);
            } else world.Skybox.SunColor=glm::vec4(0);
            if(!sc.SyncWithSun) {
                const float azimuth=glm::radians(sc.CustomAzimuth), elevation=glm::radians(sc.CustomElevation);
                world.Skybox.SunDirection=glm::vec4(std::cos(elevation)*std::sin(azimuth),std::sin(elevation),std::cos(elevation)*std::cos(azimuth),0);
            }
            break;
        }

        // 6. Mesh instances extraction
        std::shared_ptr<SceneExtractionMaterialCache> matCacheHolder;
        auto getMatCache = [&]() -> SceneExtractionMaterialCache* {
            if (!matCacheHolder) {
                matCacheHolder = AcquireSceneExtractionMaterialCache(scene);
            }
            return matCacheHolder.get();
        };
        auto meshView = registry.view<TransformComponent, MeshInstance3D>();
        for (auto entity : meshView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            const auto& mc = meshView.get<MeshInstance3D>(entity);
            // An empty component has no geometry assignment. It must not abort
            // otherwise valid meshes; nonempty missing references still fail.
            if(mc.AssetPath.empty()&&!mc.RHIMeshAsset&&!mc.Source)continue;
            RenderMeshInstance rmi;
            rmi.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                rmi.StableUUID = registry.get<IDComponent>(entity).ID;
            }
            world.EntityToStableUUID[rmi.EntityID] = rmi.StableUUID;

            if (registry.all_of<TagComponent>(entity)) {
                rmi.Tag = registry.get<TagComponent>(entity).Tag;
            }

            rmi.MeshURI = mc.AssetPath;
            rmi.BuiltinId = ParseBuiltinMesh(mc.AssetPath);
            rmi.NativeMesh = mc.RHIMeshAsset;
            if(rmi.NativeMesh)rmi.NativeView=rmi.NativeMesh->CaptureView();
            rmi.Source = mc.Source;
            resolvePresentationEntityMotion(entity, rmi.WorldTransform, rmi.PrevWorldTransform, rmi.HasMotionHistory);
            rmi.Selected = options.SelectedEntities && (options.SelectedEntities->find(rmi.EntityID) != options.SelectedEntities->end());

            // Material properties (cached as immutable shared handles per content fingerprint)
            auto* matCache = getMatCache();

            if (registry.all_of<MaterialComponent>(entity)) {
                const auto& srcMat = registry.get<MaterialComponent>(entity);
                const MaterialHash128 hash = ComputeEffectiveMaterialHash(srcMat, mc);
                auto& entry = matCache->Entities[rmi.EntityID];
                if (entry.FromMaterialComponent && entry.Hash == hash &&
                    (entry.Data.UseMaterialGraph || entry.Data.MaterialAsset) && entry.Data.RHIMaterialAsset) {
                    rmi.Material = entry.Data;
                } else {
                    if (const auto sharedIt = matCache->SharedPool.find(hash); sharedIt != matCache->SharedPool.end()) {
                        entry.Data = sharedIt->second;
                    } else {
                        entry.Data = BuildMaterialSnapshotUncached(srcMat, mc);
                        if (matCache->SharedPool.size() < 4096) {
                            matCache->SharedPool.emplace(hash, entry.Data);
                        }
                    }
                    entry.FromMaterialComponent = true;
                    entry.Hash = hash;
                    rmi.Material = entry.Data;
                }
            } else {
                if (mc.RHIMaterialAsset) {
                    const MaterialHash128 hash = ComputeMeshRHIMaterialHash(mc);
                    auto& entry = matCache->Entities[rmi.EntityID];
                    if (!entry.FromMaterialComponent && entry.Hash == hash && entry.Data.RHIMaterialAsset) {
                        rmi.Material = entry.Data;
                    } else {
                        RenderMaterialData data;
                        if (const auto sharedIt = matCache->SharedPool.find(hash); sharedIt != matCache->SharedPool.end()) {
                            data = sharedIt->second;
                        } else {
                            data.RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>(*mc.RHIMaterialAsset);
                            data.AlbedoColor = mc.Color1;
                            data.SecondaryColor = mc.Color2;
                            data.TileScale = glm::vec2(mc.TileScale);
                            data.PatternMode = mc.PatternMode;
                            if (matCache->SharedPool.size() < 4096) {
                                matCache->SharedPool.emplace(hash, data);
                            }
                        }
                        entry.FromMaterialComponent = false;
                        entry.Hash = hash;
                        entry.Data = data;
                        rmi.Material = entry.Data;
                    }
                } else {
                    rmi.Material.AlbedoColor = mc.Color1;
                    rmi.Material.SecondaryColor = mc.Color2;
                    rmi.Material.TileScale = glm::vec2(mc.TileScale);
                    rmi.Material.PatternMode = mc.PatternMode;
                }
            }

            const uint32_t entityLayerBit = 1u << (GetEntityLayerIndex(registry, entity) & 31u);
            rmi.DecalReceiverMask = mc.ReceiveDecals ? (mc.DecalReceiverMask & entityLayerBit) : 0u;
            rmi.MaxWPOExtent = std::max(0.0f, mc.MaxWPOExtent);
            world.Meshes.push_back(std::move(rmi));
        }

        // 6b. Procedural plugin meshes & textures (active in both Edit and Play modes)
        {
            const auto procTextures = scene.ExtractExtensionProceduralTextures();
            const auto procMeshes = scene.ExtractExtensionProceduralMeshes();
            const bool nativeReady = RHI::RHIDevice::Get().IsNativeReady();
            const uint64_t deviceEpoch = nativeReady ? RHI::RHIDevice::Get().GetEpoch() : 0ull;

            auto& gpuCache = GetProceduralGPUCache();
            std::lock_guard<std::mutex> cacheLock(gpuCache.Mutex);
            if (!nativeReady || gpuCache.DeviceEpoch != deviceEpoch) {
                gpuCache.Meshes.clear();
                gpuCache.Textures.clear();
                gpuCache.DeviceEpoch = deviceEpoch;
            }
            const uint64_t currentTick = ++gpuCache.Tick;

            std::unordered_map<ProceduralTextureCacheKey, std::pair<std::shared_ptr<const RHI::RHITexture>, uint64_t>, ProceduralTextureCacheKeyHasher> resolvedProcTextures;
            if (nativeReady && !procTextures.empty()) {
                resolvedProcTextures.reserve(procTextures.size());
                for (const auto& pt : procTextures) {
                    const ProceduralTextureCacheKey key{ pt.OwnerId, pt.TextureId };
                    auto& cached = gpuCache.Textures[key];
                    if (!cached.Texture || !cached.Texture->IsValid() || cached.ContentRevision != pt.ContentRevision) {
                        uint64_t bytes = 0;
                        cached.Texture = BuildProceduralRHITexture(pt, bytes);
                        cached.ContentRevision = pt.ContentRevision;
                        cached.ByteSize = bytes;
                    }
                    cached.LastUsedTick = currentTick;
                    if (cached.Texture) {
                        resolvedProcTextures.emplace(key, std::make_pair(cached.Texture, pt.ContentRevision));
                    }
                }
            }

            if (!procMeshes.empty()) {
                std::unordered_map<uint64_t, entt::entity> uuidToEntity;
                const auto idView = registry.view<IDComponent>();
                uuidToEntity.reserve(idView.size());
                for (const auto entity : idView) {
                    uuidToEntity.emplace(idView.get<IDComponent>(entity).ID, entity);
                }

                std::vector<RHI::RHIVertex3D> scratchVertices;
                for (const auto& pm : procMeshes) {
                    if (!pm.Visible || pm.LODCount == 0u) continue;

                    entt::entity linkedEntity = entt::null;
                    bool hasLinkedEntity = false;
                    if (pm.EntityHandle != 0ull) {
                        if (const auto entIt = uuidToEntity.find(pm.EntityHandle); entIt != uuidToEntity.end()) {
                            linkedEntity = entIt->second;
                            hasLinkedEntity = true;
                            if (!IsEntityVisible(registry, linkedEntity, isGameplayView) ||
                                !PassesCullingMask(registry, linkedEntity, options.CullingMask)) {
                                continue;
                            }
                        }
                    }

                    RenderMeshInstance rmi;
                    if (hasLinkedEntity) {
                        rmi.EntityID = static_cast<uint32_t>(linkedEntity);
                        rmi.StableUUID = pm.EntityHandle;
                        world.EntityToStableUUID[rmi.EntityID] = rmi.StableUUID;
                        rmi.Selected = options.SelectedEntities &&
                            (options.SelectedEntities->find(rmi.EntityID) != options.SelectedEntities->end());
                        if (registry.all_of<TagComponent>(linkedEntity)) {
                            rmi.Tag = registry.get<TagComponent>(linkedEntity).Tag;
                        }
                    }

                    if (pm.UseEntityTransform && hasLinkedEntity && registry.all_of<TransformComponent>(linkedEntity)) {
                        resolvePresentationEntityMotion(linkedEntity, rmi.WorldTransform, rmi.PrevWorldTransform, rmi.HasMotionHistory);
                    } else {
                        glm::quat q(pm.RotationWxyz[0], pm.RotationWxyz[1], pm.RotationWxyz[2], pm.RotationWxyz[3]);
                        if (glm::dot(q, q) > 1e-8f) {
                            q = glm::normalize(q);
                        } else {
                            q = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                        }
                        rmi.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(pm.Position[0], pm.Position[1], pm.Position[2])) *
                            glm::mat4_cast(q) *
                            glm::scale(glm::mat4(1.0f), glm::vec3(pm.Scale[0], pm.Scale[1], pm.Scale[2]));
                        rmi.PrevWorldTransform = rmi.WorldTransform;
                        rmi.HasMotionHistory = false;
                    }

                    const uint32_t lodCount = std::min(pm.LODCount, static_cast<uint32_t>(pm.LODs.size()));
                    const glm::vec3 localCenter = 0.5f * (
                        glm::vec3(pm.LocalBoundsMin[0], pm.LocalBoundsMin[1], pm.LocalBoundsMin[2]) +
                        glm::vec3(pm.LocalBoundsMax[0], pm.LocalBoundsMax[1], pm.LocalBoundsMax[2]));
                    const glm::vec3 worldCenter = glm::vec3(rmi.WorldTransform * glm::vec4(localCenter, 1.0f));
                    const float viewDist = glm::length(worldCenter - world.Camera.Position);

                    uint32_t chosenLOD = UINT32_MAX;
                    uint32_t lastValidLOD = UINT32_MAX;
                    for (uint32_t li = 0; li < lodCount; ++li) {
                        const auto& lod = pm.LODs[li];
                        if (!lod.Vertices || lod.Vertices->empty() || !lod.Indices || lod.Indices->empty()) {
                            continue;
                        }
                        lastValidLOD = li;
                        if (lod.MaxDistance <= 0.0f || viewDist <= lod.MaxDistance) {
                            chosenLOD = li;
                            break;
                        }
                    }
                    if (chosenLOD == UINT32_MAX) {
                        chosenLOD = lastValidLOD;
                    }
                    if (chosenLOD == UINT32_MAX) {
                        continue;
                    }

                    if (nativeReady) {
                        const ProceduralMeshCacheKey mkey{ pm.OwnerId, pm.ProxyId, chosenLOD };
                        auto& cachedMesh = gpuCache.Meshes[mkey];
                        const auto& lod = pm.LODs[chosenLOD];
                        if (!cachedMesh.Mesh || !cachedMesh.Mesh->IsValid() || !cachedMesh.View || !cachedMesh.View->IsValid() ||
                            cachedMesh.ContentRevision != pm.ContentRevision) {
                            CopyProceduralVerticesToRHI(*lod.Vertices, scratchVertices);
                            auto mesh = std::make_shared<RHI::RHIMesh>();
                            if (mesh->Init(scratchVertices, *lod.Indices, "ProceduralPluginMesh")) {
                                cachedMesh.Mesh = std::move(mesh);
                                cachedMesh.View = cachedMesh.Mesh->CaptureView();
                                cachedMesh.ByteSize = lod.Vertices->size() * sizeof(RHI::RHIVertex3D) +
                                    lod.Indices->size() * sizeof(uint32_t);
                            } else {
                                cachedMesh.Mesh.reset();
                                cachedMesh.View.reset();
                                cachedMesh.ByteSize = 0;
                            }
                            cachedMesh.ContentRevision = pm.ContentRevision;
                        }
                        cachedMesh.LastUsedTick = currentTick;
                        rmi.NativeMesh = cachedMesh.Mesh;
                        rmi.NativeView = cachedMesh.View;
                    }

                    rmi.MeshURI = "procedural://" + std::to_string(pm.OwnerId) + "/" + std::to_string(pm.ProxyId);
                    rmi.CastsShadows = pm.CastsShadows;
                    rmi.Material.MaterialPath = pm.MaterialPath;
                    if (!pm.MaterialPath.empty()) {
                        const auto resolvedMatPath = FileSystem::ResolveAssetPath(PathFromUtf8(pm.MaterialPath));
                        if (MaterialGraphSession::InspectMaterialAssetFile(resolvedMatPath) == MaterialAssetFormat::Graph) {
                            MaterialComponent matComp;
                            matComp.AssetPath = pm.MaterialPath;
                            matComp.UseMaterialGraph = true;
                            MaterialGraphDocument doc;
                            if (MaterialGraph::Load(resolvedMatPath, doc)) {
                                matComp.SurfaceType = StringToSurfaceType(doc.SurfaceType);
                                matComp.CullMode = StringToCullMode(doc.CullMode);
                                matComp.DepthWrite = doc.DepthWrite;
                                matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                                    : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                                    : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
                            }
                            matComp.SyncToRHI();
                            rmi.Material.UseMaterialGraph = true;
                            rmi.Material.RHIMaterialAsset = matComp.RHIMaterialAsset;
                        } else {
                            MaterialComponent matComp;
                            matComp.AssetPath = pm.MaterialPath;
                            matComp.MaterialAsset = MaterialCache::GetMaterial(resolvedMatPath);
                            if (matComp.MaterialAsset) {
                                matComp.SyncFromAsset();
                            }
                            matComp.SyncToRHI();
                            rmi.Material.MaterialAsset = matComp.MaterialAsset;
                            rmi.Material.RHIMaterialAsset = matComp.RHIMaterialAsset;
                        }
                    } else {
                        MaterialComponent defaultMat;
                        defaultMat.SyncToRHI();
                        rmi.Material.RHIMaterialAsset = defaultMat.RHIMaterialAsset;
                    }

                    rmi.Material.GraphOverrides.reserve(pm.ScalarOverrides.size());
                    for (const auto& sov : pm.ScalarOverrides) {
                        RenderGraphOverride rgo;
                        rgo.Name = sov.Name;
                        const uint8_t count = std::clamp<uint8_t>(sov.ComponentCount, 1u, 4u);
                        rgo.Type = static_cast<RenderGraphOverrideType>(count - 1u);
                        rgo.Value = sov.Value;
                        rmi.Material.GraphOverrides.push_back(std::move(rgo));
                    }
                    rmi.Material.ContentRevision = pm.ContentRevision;
                    rmi.Material.ProceduralTextureOverrides.reserve(pm.TextureBindings.size());
                    for (const auto& tb : pm.TextureBindings) {
                        const ProceduralTextureCacheKey tkey{ tb.OwnerId, tb.TextureId };
                        if (const auto texIt = resolvedProcTextures.find(tkey); texIt != resolvedProcTextures.end()) {
                            RenderProceduralTextureOverride rtov;
                            rtov.SlotName = tb.SlotName;
                            rtov.Texture = texIt->second.first;
                            rtov.ContentRevision = texIt->second.second;
                            rmi.Material.ContentRevision ^= (rtov.ContentRevision + 0x9e3779b97f4a7c15ull);
                            rmi.Material.ProceduralTextureOverrides.push_back(std::move(rtov));
                        }
                    }
                    world.Meshes.push_back(std::move(rmi));
                }
            }

            std::erase_if(gpuCache.Meshes, [&](const auto& kv) {
                return (currentTick - kv.second.LastUsedTick) > 240ull;
            });
            std::erase_if(gpuCache.Textures, [&](const auto& kv) {
                return (currentTick - kv.second.LastUsedTick) > 240ull;
            });
            uint64_t totalBytes = 0;
            for (const auto& kv : gpuCache.Meshes) totalBytes += kv.second.ByteSize;
            for (const auto& kv : gpuCache.Textures) totalBytes += kv.second.ByteSize;
            MemoryTelemetryRegistry::Get().SetGauge(GetProceduralPluginGeometryDomainId(), totalBytes);

            // 6c. Instanced foliage batches & Persistent Grass Bend Map (M35-A0.1)
            const auto instBatches = scene.ExtractExtensionInstancedBatches();
            const auto bendStamps = scene.ExtractExtensionFoliageBendStamps();

            world.FoliageBendStamps.reserve(bendStamps.size());
            for (const auto& st : bendStamps) {
                RenderFoliageBendStamp rbs;
                rbs.OwnerId = st.OwnerId;
                rbs.StampId = st.StampId;
                rbs.Position = glm::vec3(st.Position[0], st.Position[1], st.Position[2]);
                rbs.Radius = st.Radius;
                rbs.Velocity = glm::vec3(st.Velocity[0], st.Velocity[1], st.Velocity[2]);
                rbs.Strength = st.Strength;
                world.FoliageBendStamps.push_back(rbs);
            }

            {
                auto& bendState = GetPersistentGrassBendState();
                std::lock_guard<std::mutex> bendLock(bendState.Mutex);
                if (!bendState.Initialized) {
                    bendState.Map.Init(PersistentGrassBendMapDesc{});
                    bendState.Initialized = true;
                }
                const float dt = (bendState.LastSceneTime >= 0.0f && world.SceneTime >= bendState.LastSceneTime)
                    ? std::min(0.25f, world.SceneTime - bendState.LastSceneTime)
                    : 0.0f;
                bendState.LastSceneTime = world.SceneTime;
                bendState.Map.Step(glm::vec2(world.Camera.Position.x, world.Camera.Position.z),
                                   dt,
                                   world.FoliageBendStamps,
                                   nativeReady);
                world.GrassBendMap.WorldOriginXZ = bendState.Map.GetWorldOriginXZ();
                world.GrassBendMap.CoverageMeters = bendState.Map.GetCoverageMeters();
                world.GrassBendMap.Resolution = bendState.Map.GetResolution();
                world.GrassBendMap.RecoveryRate = bendState.Map.GetRecoveryRate();
                world.GrassBendMap.Texture = bendState.Map.GetTexture();
                world.GrassBendMap.ContentRevision = bendState.Map.GetContentRevision();
            }

            uint64_t foliageInstanceBytes = 0ull;
            world.InstancedBatches.reserve(instBatches.size());
            for (const auto& ib : instBatches) {
                if (!ib.Visible || !ib.Instances || ib.Instances->empty()) continue;
                RenderInstancedBatch rib;
                rib.OwnerId = ib.OwnerId;
                rib.BatchId = ib.BatchId;
                rib.ContentRevision = ib.ContentRevision;
                rib.BoundsMin = glm::vec3(ib.BoundsMin[0], ib.BoundsMin[1], ib.BoundsMin[2]);
                rib.BoundsMax = glm::vec3(ib.BoundsMax[0], ib.BoundsMax[1], ib.BoundsMax[2]);
                rib.ShadowPolicy = static_cast<RenderFoliageShadowPolicy>(ib.ShadowPolicy);
                rib.Visible = ib.Visible;
                rib.CullDistance = ib.CullDistance;
                rib.ScaleToZeroStart = ib.ScaleToZeroStart;
                rib.DitherTransitionWidth = ib.DitherTransitionWidth;
                rib.SpeciesId = ib.SpeciesId;
                rib.MeshPaths = ib.MeshPaths;
                rib.LODDistances = ib.LODDistances;
                rib.LODCount = ib.LODCount;
                rib.ImpostorAlbedoPath = ib.ImpostorAlbedoPath;
                rib.ImpostorNormalPath = ib.ImpostorNormalPath;
                rib.ImpostorDepthPath = ib.ImpostorDepthPath;
                rib.VisibilityBitmask = ib.VisibilityBitmask;

                auto copiedInstances = std::make_shared<std::vector<RenderFoliageInstancePOD>>(ib.Instances->size());
                static_assert(sizeof(RenderFoliageInstancePOD) == sizeof(ExtensionFoliageInstancePOD));
                std::memcpy(copiedInstances->data(), ib.Instances->data(),
                            ib.Instances->size() * sizeof(RenderFoliageInstancePOD));
                foliageInstanceBytes += static_cast<uint64_t>(copiedInstances->size()) * sizeof(RenderFoliageInstancePOD);
                rib.Instances = std::move(copiedInstances);

                if (nativeReady && ib.InlineLODCount > 0u && ib.InlineLODs[0].Vertices && !ib.InlineLODs[0].Vertices->empty() &&
                    ib.InlineLODs[0].Indices && !ib.InlineLODs[0].Indices->empty()) {
                    const ProceduralMeshCacheKey key{ ib.OwnerId, ib.BatchId ^ 0x464F4C4900000000ull, 0u };
                    auto& cached = gpuCache.Meshes[key];
                    if (!cached.Mesh || !cached.Mesh->IsValid() || !cached.View || !cached.View->IsValid() ||
                        cached.ContentRevision != ib.ContentRevision) {
                        std::vector<RHI::RHIVertex3D> scratchVertices;
                        CopyProceduralVerticesToRHI(*ib.InlineLODs[0].Vertices, scratchVertices);
                        auto rhiMesh = std::make_shared<RHI::RHIMesh>();
                        if (rhiMesh->Init(scratchVertices, *ib.InlineLODs[0].Indices,
                                          "FoliageBatch_" + std::to_string(ib.BatchId))) {
                            cached.Mesh = std::move(rhiMesh);
                            cached.View = cached.Mesh->CaptureView();
                            cached.ByteSize = static_cast<uint64_t>(scratchVertices.size() * sizeof(RHI::RHIVertex3D) +
                                                                    ib.InlineLODs[0].Indices->size() * sizeof(uint32_t));
                        } else {
                            cached.Mesh.reset();
                            cached.View.reset();
                            cached.ByteSize = 0u;
                        }
                        cached.ContentRevision = ib.ContentRevision;
                    }
                    cached.LastUsedTick = currentTick;
                    rib.NativeMesh = cached.Mesh;
                    rib.NativeView = cached.View;
                }

                world.InstancedBatches.push_back(std::move(rib));
            }
            if (!world.InstancedBatches.empty() || !world.FoliageBendStamps.empty()) {
                foliageInstanceBytes += GetPersistentGrassBendState().Map.GetBackingBytes();
            }
            MemoryTelemetryRegistry::Get().SetGauge(GetFoliageInstancesDomainId(), foliageInstanceBytes);
        }

        // Extract skinned instances strictly on CPU (GPU upload occurs in ResolveRenderWorldResources).
        for (auto entity : registry.view<TransformComponent, SkeletalMeshComponent>()) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            const auto& mesh = registry.get<SkeletalMeshComponent>(entity);
            if (!mesh.Visible || !mesh.Mesh) continue;

            auto* animator = registry.try_get<AnimatorComponent>(entity);
            const bool lockSelectedLOD = options.SkeletalLODOverride.has_value() || mesh.ForcedLOD >= 0;
            const uint32_t requestedLOD = options.SkeletalLODOverride.value_or(
                mesh.ForcedLOD >= 0
                    ? static_cast<uint32_t>(mesh.ForcedLOD)
                    : ((animator && animator->AnimatorInstance) ? static_cast<uint32_t>(animator->CurrentLOD) : 0u));
            const BoneLODPlan* activePlan = (animator && animator->ActiveLODPlan.TotalBoneCount > 0)
                ? &animator->ActiveLODPlan
                : nullptr;
            const ResolvedSkeletalLODView resolvedLOD = mesh.Mesh->ResolveLODLevel(requestedLOD, activePlan);

            RenderSkinInstance skin;
            skin.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                skin.StableUUID = registry.get<IDComponent>(entity).ID;
            }
            world.EntityToStableUUID[skin.EntityID] = skin.StableUUID;
            if (registry.all_of<TagComponent>(entity)) {
                skin.Tag = registry.get<TagComponent>(entity).Tag;
            }
            skin.MeshURI = mesh.AssetPath;
            skin.RequestedLOD = requestedLOD;
            skin.SelectedLOD = resolvedLOD.SelectedLOD;
            skin.LockSelectedLOD = lockSelectedLOD;
            skin.CompactPrefixPalette = resolvedLOD.CompactPrefixPalette;
            skin.ActiveBoneCount = resolvedLOD.ActiveBoneCount;
            skin.UsedLODFallback = resolvedLOD.FellBackToBase;
            skin.LODDiagnostic = resolvedLOD.Diagnostic;
            skin.RoutePolicy = options.SkinningRouteOverride.value_or(SkinningRoutePolicy::VertexShader);
            skin.SourceSkinnedMesh = mesh.Mesh;
            skin.Color = mesh.Color1;
            skin.CastsShadows = mesh.CastShadows;
            const uint32_t entityLayerBit = 1u << (GetEntityLayerIndex(registry, entity) & 31u);
            skin.DecalReceiverMask = mesh.ReceiveDecals ? (mesh.DecalReceiverMask & entityLayerBit) : 0u;
            skin.Selected = options.SelectedEntities && (options.SelectedEntities->find(skin.EntityID) != options.SelectedEntities->end());
            skin.Visible = mesh.Visible;
            skin.EnableNaniteDeformation = mesh.EnableNaniteDeformation;

            const auto submeshes = resolvedLOD.Submeshes;
            const auto slots = mesh.Mesh->GetMaterialSlots();
            const size_t submeshCount = std::max<size_t>(1, submeshes.size());
            skin.SubmeshMaterials.reserve(submeshCount);
            for (size_t s = 0; s < submeshCount; ++s) {
                const uint32_t slotIdx = submeshes.empty() ? 0u : submeshes[s].MaterialSlot;
                const std::string slotId = (slotIdx < slots.size() && !slots[slotIdx].Id.empty())
                    ? slots[slotIdx].Id
                    : std::to_string(slotIdx);
                std::string matRef;
                if (const auto ovIt = mesh.MaterialOverrides.find(slotId);
                    ovIt != mesh.MaterialOverrides.end() && !ovIt->second.empty()) {
                    matRef = ovIt->second;
                } else if (slotIdx < slots.size()) {
                    matRef = slots[slotIdx].DefaultMaterialRef;
                }
                RenderMaterialData subMat = BuildSkinSubmeshMaterialSnapshot(mesh, matRef);
                if (matRef.empty() && registry.all_of<MaterialComponent>(entity)) {
                    MeshInstance3D dummyMc;
                    dummyMc.TileScale = mesh.TileScale;
                    dummyMc.PatternMode = mesh.PatternMode;
                    subMat = BuildMaterialSnapshotUncached(registry.get<MaterialComponent>(entity), dummyMc);
                }
                skin.SubmeshMaterials.push_back(std::move(subMat));
            }

            const bool multiLODViewDynamic = !lockSelectedLOD && mesh.Mesh->GetLODCount() > 1u;
            const uint32_t compactPrefix = (!multiLODViewDynamic && resolvedLOD.CompactPrefixPalette)
                ? resolvedLOD.ActiveBoneCount
                : 0u;
            const std::span<const JointLocalBounds> jointBoundsForLOD = !resolvedLOD.JointBounds.empty()
                ? resolvedLOD.JointBounds
                : mesh.Mesh->GetJointBounds();

            skin.WorldTransform = resolvePresentationEntityWorld(entity);
            if (animator && animator->AnimatorInstance) {
                skin.InstanceGeneration = animator->AnimatorInstance->GetInstanceGeneration();
                skin.ContinuityEpoch = animator->ContinuityEpoch;

                const auto skel = animator->AnimatorInstance->GetSkeleton();
                const CachedPresentationPose* cachedPose =
                    SceneAnimationSystem::GetOrSamplePresentationPose(scene, entity, presentationAlpha, compactPrefix);
                const std::vector<glm::mat4>* globalsForBounds = nullptr;

                if (cachedPose) {
                    skin.WorldTransform = cachedPose->WorldTransform;
                    skin.BoneMatrices = cachedPose->SkinningMatrices;
                    skin.CurrPalette.resize(cachedPose->CurrPackedPalette.size());
                    if (!cachedPose->CurrPackedPalette.empty()) {
                        std::memcpy(skin.CurrPalette.data(), cachedPose->CurrPackedPalette.data(),
                                    cachedPose->CurrPackedPalette.size() * sizeof(RenderPackedBoneMatrix3x4));
                    }
                    skin.PrevPalette.resize(cachedPose->PrevPackedPalette.size());
                    if (!cachedPose->PrevPackedPalette.empty()) {
                        std::memcpy(skin.PrevPalette.data(), cachedPose->PrevPackedPalette.data(),
                                    cachedPose->PrevPackedPalette.size() * sizeof(RenderPackedBoneMatrix3x4));
                    }
                    skin.PrevWorldTransform = cachedPose->PrevWorldTransform;
                    skin.HasMotionHistory = cachedPose->HasMotionHistory;
                    globalsForBounds = &cachedPose->GlobalMatrices;
                } else {
                    skin.BoneMatrices = animator->AnimatorInstance->GetSkinningMatrices();
                    if (compactPrefix > 0u && compactPrefix < skin.BoneMatrices.size()) {
                        skin.BoneMatrices.resize(compactPrefix);
                    }
                    PackPaletteFromMatrices(skin.BoneMatrices, skin.CurrPalette);
                    skin.PrevPalette = skin.CurrPalette;
                    skin.PrevWorldTransform = skin.WorldTransform;
                    skin.HasMotionHistory = false;
                    globalsForBounds = &animator->AnimatorInstance->GetGlobalMatrices();
                }

                glm::vec3 localMin = resolvedLOD.BoundsMin;
                glm::vec3 localMax = resolvedLOD.BoundsMax;
                if (skel && !jointBoundsForLOD.empty() && globalsForBounds && !globalsForBounds->empty()) {
                    glm::vec3 defMin(0.0f), defMax(0.0f);
                    if (AnimationPose::ComputeDeformedBounds(*skel, jointBoundsForLOD,
                                                             *globalsForBounds, defMin, defMax)) {
                        localMin = defMin;
                        localMax = defMax;
                    }
                }
                TransformLocalAABBToWorld(localMin, localMax, skin.WorldTransform,
                                          skin.WorldBoundsMin, skin.WorldBoundsMax);
                skin.HasValidBounds = true;
            } else {
                const auto skel = mesh.Mesh->GetSkeleton();
                const size_t totalBoneCount = std::max<size_t>(1, mesh.Mesh->GetBoneCount());
                const size_t emitBoneCount = (compactPrefix > 0u && compactPrefix < totalBoneCount)
                    ? static_cast<size_t>(compactPrefix)
                    : totalBoneCount;
                std::vector<glm::mat4> bindGlobals;
                glm::vec3 localMin = resolvedLOD.BoundsMin;
                glm::vec3 localMax = resolvedLOD.BoundsMax;
                if (skel && skel->ComputeBindPoseGlobalTransforms(bindGlobals)) {
                    // Apply bind-pose skinning so rigs carrying unit-conversion root transforms
                    // (where GlobalBind * InverseBindMatrix != I) render at posed scale/orientation.
                    const auto& bones = skel->GetBones();
                    const size_t activeBones = std::min({ emitBoneCount, bindGlobals.size(), bones.size() });
                    skin.BoneMatrices.assign(emitBoneCount, glm::mat4(1.0f));
                    for (size_t i = 0; i < activeBones; ++i) {
                        skin.BoneMatrices[i] = bindGlobals[i] * bones[i].InverseBindMatrix;
                    }
                    if (!jointBoundsForLOD.empty()) {
                        glm::vec3 defMin(0.0f), defMax(0.0f);
                        if (AnimationPose::ComputeDeformedBounds(*skel, jointBoundsForLOD,
                                                                 bindGlobals, defMin, defMax)) {
                            localMin = defMin;
                            localMax = defMax;
                        }
                    }
                    PackPaletteFromMatrices(skin.BoneMatrices, skin.CurrPalette);
                } else {
                    skin.BoneMatrices.assign(emitBoneCount, glm::mat4(1.0f));
                    skin.CurrPalette.assign(emitBoneCount, RenderPackedBoneMatrix3x4{});
                }
                skin.PrevPalette = skin.CurrPalette;
                skin.PrevWorldTransform = skin.WorldTransform;
                skin.HasMotionHistory = false;
                TransformLocalAABBToWorld(localMin, localMax,
                                          skin.WorldTransform, skin.WorldBoundsMin, skin.WorldBoundsMax);
                skin.HasValidBounds = true;
            }

            world.Skins.push_back(std::move(skin));
        }
        const auto& vfxSystem = scene.GetVFXSystem();
        uint32_t nextStableOrder = 0;
        auto appendStack = [&](uint32_t entityId,
                               const VFXRuntimeInstance* parentInst,
                               const VFXRuntimeEmitterStack& stack,
                               const glm::vec3& pos,
                               const glm::quat& rot,
                               const glm::vec3& scale,
                               float maxRenderDistance) {
            const bool isGpuIndirect = (stack.ResolvedRoute == VFXExecutionRoute::GPU &&
                                        stack.GpuPoolKey != 0ull &&
                                        stack.GpuPoolCapacity > 0u);
            if (!stack.Visible || !stack.Enabled || (!isGpuIndirect && !stack.System)) return;
            const auto& ribbonOut = stack.RibbonBuilder.GetOutput();
            const bool isRibbon = (stack.OutputKind == VFXOutputKind::Ribbon);
            if (!isGpuIndirect) {
                const auto& pool = stack.System->GetPool();
                const uint32_t activeCount = pool.GetActiveCount();
                if (isRibbon ? ribbonOut.Indices.empty() : (activeCount == 0)) return;
            } else if (isRibbon) {
                return;
            }

            EmitterResources resources = stack.Resources;
            if (resources.MaterialPath.empty()) resources.MaterialPath = stack.Config.MaterialPath;

            RenderVFXEmitterBatch batch{};
            batch.EntityID = entityId;
            if (entityId != static_cast<uint32_t>(entt::null)) {
                if (const auto uuidIt = world.EntityToStableUUID.find(entityId); uuidIt != world.EntityToStableUUID.end()) {
                    batch.EntityUUID = static_cast<uint64_t>(uuidIt->second);
                }
            }
            batch.EmitterStableOrder = nextStableOrder++;
            batch.HeaderIndex = static_cast<uint32_t>(world.VFX.EmitterHeaders.size());
            batch.MaxRenderDistance = maxRenderDistance;
            const auto transform = stack.GetWorldTransform(pos, rot, scale);
            if (parentInst && VFXBounds::ValidateLocalBounds(parentInst->WorldBoundsMin, parentInst->WorldBoundsMax)) {
                batch.BoundsMin = parentInst->WorldBoundsMin;
                batch.BoundsMax = parentInst->WorldBoundsMax;
                batch.HasValidBounds = true;
            }
            if (isRibbon) {
                batch.GeometryMode = VFXGeometryMode::Ribbon;
                batch.RibbonAxial = (stack.Config.Ribbon.Alignment == VFXRibbonAlignment::Axial);
                batch.MaxMiterRatio = stack.Config.Ribbon.MaxMiterRatio;
                batch.CustomAxis = batch.RibbonAxial ? stack.Config.Ribbon.AxialAxis : stack.Config.CustomAxis;
                VFXRenderPlanner::PackRibbonOutput(
                    ribbonOut, world.VFX.RibbonNodes, world.VFX.RibbonIndices,
                    batch.RibbonNodeOffset, batch.RibbonNodeCount,
                    batch.RibbonIndexOffset, batch.RibbonIndexCount);
                if (batch.RibbonIndexCount == 0u) return;
                if (ribbonOut.HasBounds) {
                    if (batch.HasValidBounds) {
                        batch.BoundsMin = glm::min(batch.BoundsMin, ribbonOut.BoundsMin);
                        batch.BoundsMax = glm::max(batch.BoundsMax, ribbonOut.BoundsMax);
                    } else {
                        batch.BoundsMin = ribbonOut.BoundsMin;
                        batch.BoundsMax = ribbonOut.BoundsMax;
                        batch.HasValidBounds = true;
                    }
                }
            } else {
                uint32_t particleOffset = 0u;
                uint32_t packedCount = 0u;
                if (isGpuIndirect) {
                    batch.IsGpuIndirect = true;
                    batch.RequiresViewSort = false;
                    batch.GpuPoolKey = stack.GpuPoolKey;
                    batch.GpuPoolCapacity = stack.GpuPoolCapacity;
                    batch.ParticleOffset = 0u;
                    batch.ParticleCount = 1u;
                    batch.CustomDataOffset = 0u;
                    batch.CustomDataCount = 0u;
                } else {
                    const auto& pool = stack.System->GetPool();
                    particleOffset = static_cast<uint32_t>(world.VFX.Particles.size());
                    const uint32_t customOffset = static_cast<uint32_t>(world.VFX.CustomData.size());
                    packedCount = VFXRenderPlanner::PackPoolParticles(pool, stack.Config, world.VFX.Particles, &world.VFX.CustomData);
                    if (packedCount == 0) return;

                    batch.ParticleOffset = particleOffset;
                    batch.ParticleCount = packedCount;
                    batch.CustomDataOffset = customOffset;
                    batch.CustomDataCount = packedCount;
                }
                batch.GeometryMode = (stack.OutputKind == VFXOutputKind::Mesh)
                    ? VFXGeometryMode::Mesh
                    : VFXGeometryMode::Billboard;
                batch.CustomAxis = stack.Config.CustomAxis;
                batch.MeshPath = stack.MeshRef;
                batch.CastShadows = stack.Config.CastShadows;
                if (batch.GeometryMode == VFXGeometryMode::Mesh &&
                    RHI::RHIDevice::Get().IsNativeReady() &&
                    !batch.MeshPath.empty()) {
                    batch.MeshAsset = RHIMeshRegistry::Get().GetOrCreateMesh(batch.MeshPath);
                    if (batch.MeshAsset && batch.MeshAsset->IsValid()) {
                        batch.MeshView = batch.MeshAsset->CaptureView();
                    }
                }

                // Expand conservative bounds around live particles in world space so manually placed
                // particles are retained even if beyond default local BoundsMin/Max, while preserving
                // authored bounds when no particle has strayed outside.
                const bool simLocal = (stack.Config.SimulationSpace == ParticleSimulationSpace::Local);
                const glm::mat4 l2w = glm::translate(glm::mat4(1.0f), transform.Translation) *
                                      glm::mat4_cast(transform.Rotation) *
                                      glm::scale(glm::mat4(1.0f), transform.Scale);
                if (isGpuIndirect) {
                    const glm::vec3 halfExt(5.0f);
                    const glm::vec3 pMin = transform.Translation - halfExt;
                    const glm::vec3 pMax = transform.Translation + halfExt;
                    if (!batch.HasValidBounds) {
                        batch.BoundsMin = pMin;
                        batch.BoundsMax = pMax;
                        batch.HasValidBounds = true;
                    } else {
                        batch.BoundsMin = glm::min(batch.BoundsMin, pMin);
                        batch.BoundsMax = glm::max(batch.BoundsMax, pMax);
                    }
                } else {
                    for (uint32_t pi = 0; pi < packedCount; ++pi) {
                        const VFXRenderParticle& rp = world.VFX.Particles[particleOffset + pi];
                        const glm::vec3 wp = simLocal ? glm::vec3(l2w * glm::vec4(rp.Position, 1.0f)) : rp.Position;
                        const float pad = std::max({std::abs(rp.ScaleX), std::abs(rp.ScaleY), std::abs(rp.ScaleZ), 0.1f});
                        const glm::vec3 pMin = wp - glm::vec3(pad);
                        const glm::vec3 pMax = wp + glm::vec3(pad);
                        if (!batch.HasValidBounds) {
                            batch.BoundsMin = pMin;
                            batch.BoundsMax = pMax;
                            batch.HasValidBounds = true;
                        } else {
                            batch.BoundsMin = glm::min(batch.BoundsMin, pMin);
                            batch.BoundsMax = glm::max(batch.BoundsMax, pMax);
                        }
                    }
                }
            }

            batch.Orientation = ToVFXOrientationMode(stack.Config.Orientation);
            batch.SimulationSpace = ToVFXSimulationSpaceMode(stack.Config.SimulationSpace);
            batch.SortLayer = stack.SortLayer != 0 ? stack.SortLayer : stack.Config.SortLayer;
            batch.SortOrder = stack.SortOrder != 0 ? stack.SortOrder : stack.Config.SortOrder;
            batch.IncludeInReflectionCaptures = stack.Config.IncludeInReflectionCaptures;
            batch.HasLocalWorldRaycast = false;
            batch.SubFrameBlending = stack.Config.SubFrameBlending;
            batch.NearFadeEnabled = stack.Config.NearFadeEnabled;
            batch.NearFadeStart = stack.Config.NearFadeStart;
            batch.NearFadeEnd = stack.Config.NearFadeEnd;
            batch.FarFadeEnabled = stack.Config.FarFadeEnabled;
            batch.FarFadeStart = stack.Config.FarFadeStart;
            batch.FarFadeEnd = stack.Config.FarFadeEnd;
            batch.SoftnessDistance = stack.Config.SoftnessDistance;
            batch.VelocityStretch = stack.Config.VelocityStretch;
            batch.TextureCols = stack.Config.TextureCols;
            batch.TextureRows = stack.Config.TextureRows;
            batch.EmitterName = stack.Name;
            batch.MaterialPath = resources.MaterialPath;
            batch.TexturePath = resources.TexturePath;
            batch.NormalMapPath = resources.NormalMapPath;
            batch.UseTexture = resources.UseTexture;
            batch.UseNormalMap = resources.UseNormalMap;

            batch.Position = transform.Translation;
            batch.Rotation = transform.Rotation;
            batch.Scale = transform.Scale;

            VFXEmitterHeader header{};
            ResolveBatchMaterialAndHeader(batch, header, stack.Config, resources);
            batch.IsOpaqueOrCutoutMesh = (batch.GeometryMode == VFXGeometryMode::Mesh && batch.Material.DepthWrite);
            batch.RequiresViewSort = batch.IsGpuIndirect && !batch.IsOpaqueOrCutoutMesh &&
                (batch.BlendMode == VFXBlendMode::AlphaBlend ||
                 batch.BlendMode == VFXBlendMode::PremultipliedAlpha ||
                 batch.BlendMode == VFXBlendMode::Multiply);
            const uint32_t batchIndex = static_cast<uint32_t>(world.VFX.Batches.size());
            const bool emitGpuStep = batch.IsGpuIndirect;
            const bool batchRequiresSort = batch.RequiresViewSort;
            world.VFX.EmitterHeaders.push_back(header);
            world.VFX.Batches.push_back(std::move(batch));

            if (emitGpuStep) {
                RenderVFXGpuEmitterStep step{};
                step.RequiresViewSort = batchRequiresSort;
                step.PersistentPoolKey = stack.GpuPoolKey;
                step.CustomShaderKey = stack.GpuCustomShaderKey;
                step.LogicalTickID = stack.GpuLogicalTickID;
                step.PoolCapacity = stack.GpuPoolCapacity;
                step.BatchIndex = batchIndex;
                step.BridgeSpawnOffset = static_cast<uint32_t>(world.VFX.GpuBridgeSpawns.size());
                step.BridgeSpawnCount = static_cast<uint32_t>(stack.GpuBridgePositionsAndScales.size());
                for (size_t bi = 0; bi < step.BridgeSpawnCount; ++bi) {
                    VFXGpuBridgeSpawn bs{};
                    const glm::vec4 ps = stack.GpuBridgePositionsAndScales[bi];
                    const glm::vec4 vs = stack.GpuBridgeVelocitiesAndSalts[bi];
                    bs.Position = glm::vec3(ps);
                    bs.Scale = ps.w;
                    bs.Velocity = glm::vec3(vs);
                    std::memcpy(&bs.SeedSalt, &vs.w, sizeof(uint32_t));
                    bs.Color = stack.GpuBridgeColors[bi];
                    world.VFX.GpuBridgeSpawns.push_back(bs);
                }
                step.ResetPool = stack.GpuResetPending;
                step.SimulateStep = (step.ResetPool ||
                                     stack.GpuLogicalTickID > stack.GpuConsumedTickID ||
                                     stack.GpuPendingDeltaTime > 0.0f ||
                                     stack.GpuPendingSpawns > 0u ||
                                     step.BridgeSpawnCount > 0u);

                auto& params = step.Params;
                params.LocalToWorld = header.LocalToWorld;
                params.ConstantAccelAndGravity = glm::vec4(
                    stack.Config.Modules.Forces ? stack.Config.ConstantAcceleration : glm::vec3(0.0f),
                    stack.Config.Modules.Forces ? (stack.Config.GravityModifier * -9.81f) : 0.0f);
                params.TimeAndDrag = glm::vec4(
                    stack.GpuPendingDeltaTime,
                    stack.GpuSimulationTime,
                    stack.Config.Modules.Forces ? std::max(0.0f, stack.Config.Drag) : 0.0f,
                    stack.Config.EmissionRate);
                params.Ranges0 = glm::vec4(
                    std::max(0.01f, stack.Config.Lifetime.Min),
                    std::max(std::max(0.01f, stack.Config.Lifetime.Min), stack.Config.Lifetime.Max),
                    stack.Config.InitialSpeed.Min,
                    std::max(stack.Config.InitialSpeed.Min, stack.Config.InitialSpeed.Max));
                params.Ranges1 = glm::vec4(
                    stack.Config.StartSize.Min,
                    std::max(stack.Config.StartSize.Min, stack.Config.StartSize.Max),
                    stack.Config.EndSize.Min,
                    std::max(stack.Config.EndSize.Min, stack.Config.EndSize.Max));
                params.RotRanges = glm::vec4(
                    stack.Config.StartRotation.Min,
                    std::max(stack.Config.StartRotation.Min, stack.Config.StartRotation.Max),
                    stack.Config.AngularVelocity.Min,
                    std::max(stack.Config.AngularVelocity.Min, stack.Config.AngularVelocity.Max));
                params.StartColor = stack.Config.Modules.Color
                    ? (stack.Config.ColorOverLifetime.ColorKeys.empty()
                        ? stack.Config.StartColor
                        : glm::vec4(stack.Config.ColorOverLifetime.Evaluate(0.0f)))
                    : glm::vec4(1.0f);
                params.EndColor = stack.Config.Modules.Color
                    ? stack.Config.ColorOverLifetime.Evaluate(1.0f)
                    : glm::vec4(1.0f);

                const glm::vec3 rawDir = stack.Config.Shape.Direction;
                const float dirLen = glm::length(rawDir);
                const glm::vec3 normDir = (dirLen > 1e-5f) ? (rawDir / dirLen) : glm::vec3(0.0f, 1.0f, 0.0f);
                if (stack.Config.Shape.Type == ParticleEmitterShapeType::Box) {
                    params.ShapeParams = glm::vec4(stack.Config.Shape.BoxExtents, stack.Config.Shape.LineLength);
                } else {
                    params.ShapeParams = glm::vec4(
                        stack.Config.Shape.Radius,
                        stack.Config.Shape.Radius,
                        stack.Config.Shape.ConeAngle,
                        stack.Config.Shape.LineLength);
                }
                params.ShapeDirAndSurface = glm::vec4(normDir, stack.Config.Shape.SurfaceOnly ? 1.0f : 0.0f);

                const std::string& eid = stack.Id.empty() ? stack.Name : stack.Id;
                const uint32_t emitterSalt = VFXHashPRNG::HashString32(eid);
                params.CountsAndSeed = glm::uvec4(
                    stack.GpuPoolCapacity,
                    stack.GpuPendingSpawns,
                    parentInst ? parentInst->Seed : 1u,
                    emitterSalt);

                uint32_t simFlags = 0u;
                if (stack.Config.Modules.Size) simFlags |= 1u;
                if (stack.Config.Modules.Color || stack.Config.Modules.Alpha) simFlags |= 2u;
                if (step.ResetPool) simFlags |= 4u;
                if (stack.Config.FollowSceneWind && stack.Config.Modules.Forces) simFlags |= 16u;
                const uint32_t packedWindInf = static_cast<uint32_t>(
                    std::clamp(stack.Config.WindInfluence, 0.0f, 16.0f) * 4095.0f + 0.5f);
                simFlags |= (packedWindInf & 0xFFFFu) << 16u;
                params.FlagsAndBridge = glm::uvec4(
                    (stack.Config.SimulationSpace == ParticleSimulationSpace::Local) ? 1u : 0u,
                    static_cast<uint32_t>(stack.Config.Shape.Type),
                    step.BridgeSpawnCount,
                    simFlags);

                uint32_t flipFlags = (std::max(1u, stack.Config.TextureCols) & 0xFFu) |
                                     ((std::max(1u, stack.Config.TextureRows) & 0xFFu) << 8u);
                if (stack.Config.FlipbookLoopMode == ParticleFlipbookLoopMode::Clamp) flipFlags |= (1u << 16u);
                if (stack.Config.SubFrameBlending) flipFlags |= (1u << 17u);
                params.IndirectAndFlipbook = glm::uvec4(
                    6u,
                    std::max(1u, stack.Config.TotalFrames),
                    static_cast<uint32_t>(std::max(0.0f, stack.Config.AnimationCycles) * 1000.0f),
                    flipFlags);

                uint32_t exposedCount = 0u;
                if (parentInst) {
                    const auto bindings = VFXEffectCompiler::BuildExposedParamBindings(parentInst->EffectiveDefinition);
                    exposedCount = static_cast<uint32_t>(std::min<size_t>(bindings.size(), kVFXMaxExposedParamSlots));
                    for (uint32_t bi = 0u; bi < exposedCount; ++bi) {
                        const auto& binding = bindings[bi];
                        glm::vec4 packedVal = binding.DefaultPacked;
                        VFXTypedValue resolvedVal;
                        if (parentInst->ResolvedBlackboard.GetValue(binding.ParamId, resolvedVal)) {
                            packedVal = VFXEffectCompiler::PackExposedParamValue(resolvedVal);
                        }
                        if (binding.SlotIndex < kVFXMaxExposedParamSlots) {
                            params.ExposedParams[binding.SlotIndex] = packedVal;
                        }
                    }
                }
                params.BridgeSliceAndReserved = glm::uvec4(step.BridgeSpawnOffset, exposedCount, 0u, 0u);

                world.VFX.GpuEmitters.push_back(std::move(step));
            }
        };
        auto appendSystem = [&](uint32_t entityId, const std::shared_ptr<ParticleSystem>& system) {
            if (!system) return;
            const auto& pool = system->GetPool();
            const uint32_t activeCount = pool.GetActiveCount();
            if (activeCount == 0) return;

            const auto& cfg = system->GetConfig();
            const uint32_t particleOffset = static_cast<uint32_t>(world.VFX.Particles.size());
            const uint32_t customOffset = static_cast<uint32_t>(world.VFX.CustomData.size());
            const uint32_t packedCount = VFXRenderPlanner::PackPoolParticles(pool, cfg, world.VFX.Particles, &world.VFX.CustomData);
            if (packedCount == 0) return;

            RenderVFXEmitterBatch batch{};
            batch.EntityID = entityId;
            if (const auto uuidIt = world.EntityToStableUUID.find(entityId); uuidIt != world.EntityToStableUUID.end()) {
                batch.EntityUUID = static_cast<uint64_t>(uuidIt->second);
            }
            batch.EmitterStableOrder = nextStableOrder++;
            batch.ParticleOffset = particleOffset;
            batch.ParticleCount = packedCount;
            batch.HeaderIndex = static_cast<uint32_t>(world.VFX.EmitterHeaders.size());
            batch.CustomDataOffset = customOffset;
            batch.CustomDataCount = packedCount;
            batch.GeometryMode = VFXGeometryMode::Billboard;
            batch.Orientation = ToVFXOrientationMode(cfg.Orientation);
            batch.SimulationSpace = ToVFXSimulationSpaceMode(cfg.SimulationSpace);
            batch.SortLayer = cfg.SortLayer;
            batch.SortOrder = cfg.SortOrder;
            batch.IncludeInReflectionCaptures = cfg.IncludeInReflectionCaptures;
            batch.HasLocalWorldRaycast = false;
            batch.SubFrameBlending = cfg.SubFrameBlending;
            batch.NearFadeEnabled = cfg.NearFadeEnabled;
            batch.NearFadeStart = cfg.NearFadeStart;
            batch.NearFadeEnd = cfg.NearFadeEnd;
            batch.FarFadeEnabled = cfg.FarFadeEnabled;
            batch.FarFadeStart = cfg.FarFadeStart;
            batch.FarFadeEnd = cfg.FarFadeEnd;
            batch.SoftnessDistance = cfg.SoftnessDistance;
            batch.VelocityStretch = cfg.VelocityStretch;
            batch.TextureCols = cfg.TextureCols;
            batch.TextureRows = cfg.TextureRows;
            batch.CustomAxis = cfg.CustomAxis;
            batch.EmitterName = cfg.Name;

            EmitterResources res;
            res.MaterialPath = cfg.MaterialPath;
            VFXEmitterHeader header{};
            ResolveBatchMaterialAndHeader(batch, header, cfg, res);
            world.VFX.EmitterHeaders.push_back(header);
            world.VFX.Batches.push_back(std::move(batch));
        };
        for (auto entity : registry.view<TransformComponent, VFXComponent>()) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            const auto& vfx = registry.get<VFXComponent>(entity);
            if (!vfx.Visible) continue;
            const auto* inst = vfxSystem.GetInstance(vfx.RuntimeHandle);
            if (!inst) continue;
            if (registry.all_of<IDComponent>(entity)) {
                world.EntityToStableUUID[static_cast<uint32_t>(entity)] = registry.get<IDComponent>(entity).ID;
            }
            const auto owner = resolvePresentationEntityWorld(entity);
            glm::vec3 scale(glm::length(glm::vec3(owner[0])), glm::length(glm::vec3(owner[1])), glm::length(glm::vec3(owner[2])));
            auto axes = glm::mat3(owner);
            for (int a = 0; a < 3; ++a) axes[a] /= std::max(scale[a], 0.0001f);
            const glm::quat ownerRot = glm::quat_cast(axes);
            const glm::vec3 ownerPos = glm::vec3(owner[3]);
            for (const auto& stack : inst->Emitters) {
                appendStack(static_cast<uint32_t>(entity), inst, stack, ownerPos, ownerRot, scale, vfx.MaxRenderDistance);
            }
        }
        for (const auto& tInst : vfxSystem.GetTransientInstances()) {
            if (!tInst.Handle.IsValid() || !tInst.Playing) continue;
            for (const auto& stack : tInst.Emitters) {
                appendStack(static_cast<uint32_t>(entt::null), &tInst, stack,
                            tInst.LastWorldPosition, tInst.LastWorldRotation, tInst.LastWorldScale,
                            tInst.MaxRenderDistance);
            }
        }
        for (auto entity : registry.view<CharacterVFXComponent>()) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            const auto& vfx = registry.get<CharacterVFXComponent>(entity);
            if (!vfx.Enabled) continue;
            if (registry.all_of<IDComponent>(entity)) {
                world.EntityToStableUUID[static_cast<uint32_t>(entity)] = registry.get<IDComponent>(entity).ID;
            }
            for (VFXInstanceHandle h : {vfx.FootstepHandle, vfx.LandingHandle}) {
                const auto* inst = vfxSystem.GetInstance(h);
                if (!inst) continue;
                for (const auto& stack : inst->Emitters) {
                    if (stack.Enabled) appendSystem(static_cast<uint32_t>(entity), stack.System);
                }
            }
        }

        // Pack deterministic Wind environment & top-16 spatial zones into RenderWorld::Wind.
        {
            const WindField& windField = scene.GetWindField();
            const GlobalWindComponent effGlobal = windField.GetEffectiveGlobalWind();
            world.Wind = {};
            world.Wind.GlobalDirAndSpeed = glm::vec4(effGlobal.Direction, effGlobal.BaseSpeed);
            world.Wind.GlobalGustAndTurb = glm::vec4(
                effGlobal.GustStrength,
                effGlobal.GustFrequency,
                effGlobal.TurbulenceStrength,
                effGlobal.TurbulenceFrequency);
            world.Wind.Enabled = effGlobal.Enabled ? 1u : 0u;
            world.Wind.WindSimTime = static_cast<float>(scene.GetInterpolatedWindSimTimeSeconds());

            const auto& allZones = windField.GetSortedZones();
            if (!allZones.empty()) {
                struct RankedWindZone {
                    size_t Index = 0;
                    int32_t Priority = 0;
                    float DistSqToCamera = 0.0f;
                    uint64_t UUID = 0;
                };
                std::vector<RankedWindZone> ranked;
                ranked.reserve(allZones.size());
                for (size_t i = 0; i < allZones.size(); ++i) {
                    const auto& z = allZones[i];
                    const glm::vec3 diff = z.WorldPos - world.Camera.Position;
                    ranked.push_back(RankedWindZone{
                        i,
                        z.Priority,
                        glm::dot(diff, diff),
                        z.EntityUUID
                    });
                }
                const size_t keepCount = std::min<size_t>(ranked.size(), kMaxRenderWindZones);
                if (ranked.size() > keepCount) {
                    std::nth_element(ranked.begin(), ranked.begin() + keepCount, ranked.end(),
                        [](const RankedWindZone& a, const RankedWindZone& b) {
                            if (a.Priority != b.Priority) return a.Priority > b.Priority;
                            if (a.DistSqToCamera != b.DistSqToCamera) return a.DistSqToCamera < b.DistSqToCamera;
                            return a.UUID < b.UUID;
                        });
                    ranked.resize(keepCount);
                }
                // Re-sort the retained zones in ascending Priority (+ UUID tie-break) so GPU evaluation order matches CPU.
                std::sort(ranked.begin(), ranked.end(), [](const RankedWindZone& a, const RankedWindZone& b) {
                    if (a.Priority != b.Priority) return a.Priority < b.Priority;
                    return a.UUID < b.UUID;
                });

                world.Wind.ZoneCount = static_cast<uint32_t>(ranked.size());
                for (size_t i = 0; i < ranked.size(); ++i) {
                    const WindZoneSnapshot& src = allZones[ranked[i].Index];
                    RenderWindZoneGPU& dst = world.Wind.Zones[i];
                    dst.WorldPosAndRadius = glm::vec4(src.WorldPos, src.Radius);
                    dst.WorldDirAndStrength = glm::vec4(src.WorldDir, src.Strength);
                    dst.HalfExtentsAndTurb = glm::vec4(src.HalfExtents, src.Turbulence);
                    dst.GustFrequency = src.GustFrequency;
                    dst.GustAmplitude = src.GustAmplitude;
                    dst.PackedFlags =
                        (src.Shape & 0x3u) |
                        ((src.Mode & 0x3u) << 2u) |
                        ((src.Falloff & 0x3u) << 4u);
                    dst.AffectLayerMask = src.AffectLayerMask;
                }
            }
        }

        world.SceneRevision = scene.GetEffectiveTransformRevision();
        world.ViewSceneRevision = scene.GetSceneGeneration();
        world.SceneInstanceID = scene.GetInstanceId();
        const auto sceneLifetime = scene.GetLifetime();
        world.SceneLifetimeEpoch = sceneLifetime ? sceneLifetime->Epoch.load(std::memory_order_relaxed) : 0;
        for (const auto& line : scene.ExtractExtensionDebug()) {
            if (!options.DebugDraw.IsChannelEnabled(line.Channel)) {
                continue;
            }
            world.DebugLines.push_back({
                line.CodeLease,
                {line.From[0], line.From[1], line.From[2]},
                {line.To[0], line.To[1], line.To[2]},
                {line.Color[0], line.Color[1], line.Color[2], line.Color[3]},
                line.DepthTest && options.DebugDraw.DepthTestEnabled});
        }
        if (options.DebugDraw.Enabled) {
            const bool baseDepthTest = options.DebugDraw.DepthTestEnabled;
            auto pushLine = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec4& color, bool depthTest) {
                world.DebugLines.push_back({ {}, a, b, color, depthTest && baseDepthTest });
            };
            auto emitWireBox = [&](const glm::vec3& bmin, const glm::vec3& bmax, const glm::vec4& color, bool depthTest) {
                const glm::vec3 c[8] = {
                    { bmin.x, bmin.y, bmin.z }, { bmax.x, bmin.y, bmin.z },
                    { bmax.x, bmax.y, bmin.z }, { bmin.x, bmax.y, bmin.z },
                    { bmin.x, bmin.y, bmax.z }, { bmax.x, bmin.y, bmax.z },
                    { bmax.x, bmax.y, bmax.z }, { bmin.x, bmax.y, bmax.z }
                };
                pushLine(c[0], c[1], color, depthTest); pushLine(c[1], c[2], color, depthTest);
                pushLine(c[2], c[3], color, depthTest); pushLine(c[3], c[0], color, depthTest);
                pushLine(c[4], c[5], color, depthTest); pushLine(c[5], c[6], color, depthTest);
                pushLine(c[6], c[7], color, depthTest); pushLine(c[7], c[4], color, depthTest);
                pushLine(c[0], c[4], color, depthTest); pushLine(c[1], c[5], color, depthTest);
                pushLine(c[2], c[6], color, depthTest); pushLine(c[3], c[7], color, depthTest);
            };
            auto emitWireCircle = [&](const glm::vec3& center, float radius, const glm::vec3& normal,
                                      const glm::vec4& color, int segments, bool depthTest) {
                if (radius <= 1e-4f || segments < 3) return;
                const glm::vec3 n = glm::normalize(normal);
                const glm::vec3 upRef = (std::abs(n.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                const glm::vec3 t = glm::normalize(glm::cross(n, upRef));
                const glm::vec3 b = glm::normalize(glm::cross(n, t));
                const float step = 6.283185307f / static_cast<float>(segments);
                glm::vec3 prev = center + t * radius;
                for (int s = 1; s <= segments; ++s) {
                    const float ang = static_cast<float>(s) * step;
                    const glm::vec3 cur = center + (t * std::cos(ang) + b * std::sin(ang)) * radius;
                    pushLine(prev, cur, color, depthTest);
                    prev = cur;
                }
            };

            if (options.DebugDraw.ShowEntityBounds) {
                for (const auto& mesh : world.Meshes) {
                    const auto bounds = scene.ComputeEntityWorldBounds(static_cast<entt::entity>(mesh.EntityID));
                    if (glm::any(glm::greaterThan(bounds.Max, bounds.Min))) {
                        const glm::vec4 col = mesh.Selected
                            ? glm::vec4(1.0f, 0.9f, 0.15f, 1.0f)
                            : glm::vec4(0.15f, 0.85f, 1.0f, 0.85f);
                        emitWireBox(bounds.Min, bounds.Max, col, !mesh.Selected);
                    }
                }
                for (const auto& skin : world.Skins) {
                    if (skin.HasValidBounds && glm::any(glm::greaterThan(skin.WorldBoundsMax, skin.WorldBoundsMin))) {
                        const glm::vec4 col = skin.Selected
                            ? glm::vec4(1.0f, 0.9f, 0.15f, 1.0f)
                            : glm::vec4(0.25f, 1.0f, 0.6f, 0.85f);
                        emitWireBox(skin.WorldBoundsMin, skin.WorldBoundsMax, col, !skin.Selected);
                    }
                }
            }

            if (options.DebugDraw.ShowLightVolumes) {
                const glm::vec4 pointCol(1.0f, 0.80f, 0.25f, 0.90f);
                for (const auto& pl : world.PointLights) {
                    emitWireCircle(pl.Position, pl.Radius, {1.0f, 0.0f, 0.0f}, pointCol, 16, true);
                    emitWireCircle(pl.Position, pl.Radius, {0.0f, 1.0f, 0.0f}, pointCol, 16, true);
                    emitWireCircle(pl.Position, pl.Radius, {0.0f, 0.0f, 1.0f}, pointCol, 16, true);
                }
                const glm::vec4 spotCol(1.0f, 0.55f, 0.15f, 0.90f);
                for (const auto& sl : world.SpotLights) {
                    const glm::vec3 dir = (glm::length(sl.Direction) > 1e-4f)
                        ? glm::normalize(sl.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
                    const glm::vec3 endCenter = sl.Position + dir * sl.Range;
                    const float baseRadius = std::tan(glm::radians(std::clamp(sl.OuterAngle, 1.0f, 89.0f))) * sl.Range;
                    const glm::vec3 upRef = (std::abs(dir.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                    const glm::vec3 right = glm::normalize(glm::cross(dir, upRef)) * baseRadius;
                    const glm::vec3 up = glm::normalize(glm::cross(right, dir)) * baseRadius;
                    pushLine(sl.Position, endCenter, spotCol, true);
                    pushLine(sl.Position, endCenter + right, spotCol, true);
                    pushLine(sl.Position, endCenter - right, spotCol, true);
                    pushLine(sl.Position, endCenter + up, spotCol, true);
                    pushLine(sl.Position, endCenter - up, spotCol, true);
                    emitWireCircle(endCenter, baseRadius, dir, spotCol, 16, true);
                }
                const glm::vec4 rectCol(1.0f, 0.92f, 0.40f, 0.90f);
                for (const auto& rl : world.RectLights) {
                    const glm::vec3 dir = (glm::length(rl.Direction) > 1e-4f)
                        ? glm::normalize(rl.Direction) : glm::vec3(0.0f, 0.0f, -1.0f);
                    const glm::vec3 up = (glm::length(rl.Up) > 1e-4f)
                        ? glm::normalize(rl.Up) : glm::vec3(0.0f, 1.0f, 0.0f);
                    const glm::vec3 right = glm::normalize(glm::cross(dir, up)) * (rl.Width * 0.5f);
                    const glm::vec3 halfUp = up * (rl.Height * 0.5f);
                    const glm::vec3 p0 = rl.Position - right - halfUp;
                    const glm::vec3 p1 = rl.Position + right - halfUp;
                    const glm::vec3 p2 = rl.Position + right + halfUp;
                    const glm::vec3 p3 = rl.Position - right + halfUp;
                    pushLine(p0, p1, rectCol, true); pushLine(p1, p2, rectCol, true);
                    pushLine(p2, p3, rectCol, true); pushLine(p3, p0, rectCol, true);
                    pushLine(rl.Position, rl.Position + dir * std::max(0.5f, rl.Range * 0.2f), rectCol, true);
                }
            }

            if (options.DebugDraw.ShowReflectionProbes) {
                const glm::vec4 probeCol(0.35f, 0.85f, 1.0f, 0.90f);
                const glm::vec4 probeXRay(0.55f, 0.95f, 1.0f, 1.0f);
                for (const auto& rp : world.ReflectionProbes) {
                    const glm::vec3 center = rp.Position + rp.BoxOffset;
                    if (rp.Shape == 0) {
                        const glm::vec3 halfExt = rp.BoxExtents * 0.5f;
                        emitWireBox(center - halfExt, center + halfExt, probeCol, true);
                    } else {
                        emitWireCircle(rp.Position, rp.Radius, {1.0f, 0.0f, 0.0f}, probeCol, 16, true);
                        emitWireCircle(rp.Position, rp.Radius, {0.0f, 1.0f, 0.0f}, probeCol, 16, true);
                        emitWireCircle(rp.Position, rp.Radius, {0.0f, 0.0f, 1.0f}, probeCol, 16, true);
                    }
                    constexpr float kCross = 0.25f;
                    pushLine(rp.Position - glm::vec3(kCross, 0.0f, 0.0f), rp.Position + glm::vec3(kCross, 0.0f, 0.0f), probeXRay, false);
                    pushLine(rp.Position - glm::vec3(0.0f, kCross, 0.0f), rp.Position + glm::vec3(0.0f, kCross, 0.0f), probeXRay, false);
                    pushLine(rp.Position - glm::vec3(0.0f, 0.0f, kCross), rp.Position + glm::vec3(0.0f, 0.0f, kCross), probeXRay, false);
                }
            }

            if (options.DebugDraw.ShowNavMesh) {
                if (const Navigation::NavigationWorld* navWorld = scene.GetNavigationWorld()) {
                    uint32_t drawMask = Navigation::NavDebugDraw_None;
                    if (options.DebugDraw.IsNavChannelEnabled("NavMeshPolys"))       drawMask |= Navigation::NavDebugDraw_Polys;
                    if (options.DebugDraw.IsNavChannelEnabled("NavMeshTileBorders")) drawMask |= Navigation::NavDebugDraw_TileBorders;
                    if (options.DebugDraw.IsNavChannelEnabled("NavMeshObstacles"))   drawMask |= Navigation::NavDebugDraw_Obstacles;
                    if (options.DebugDraw.IsNavChannelEnabled("NavOffMeshLinks"))    drawMask |= Navigation::NavDebugDraw_OffMeshLinks;
                    if (options.DebugDraw.IsNavChannelEnabled("NavAgentPaths"))      drawMask |= Navigation::NavDebugDraw_AgentPaths;
                    if (drawMask != Navigation::NavDebugDraw_None) {
                        std::vector<Navigation::NavDebugLine> navLines;
                        navWorld->ExtractDebugLines(drawMask, navLines);
                        for (const auto& line : navLines) {
                            const float r = static_cast<float>(line.ColorABGR & 0xFFu) / 255.0f;
                            const float g = static_cast<float>((line.ColorABGR >> 8u) & 0xFFu) / 255.0f;
                            const float b = static_cast<float>((line.ColorABGR >> 16u) & 0xFFu) / 255.0f;
                            const float a = static_cast<float>((line.ColorABGR >> 24u) & 0xFFu) / 255.0f;
                            pushLine(line.Start, line.End, glm::vec4(r, g, b, a), true);
                        }
                    }
                }
            }

            if (options.DebugDraw.IsWindChannelEnabled()) {
                if (const Scene* runtimeScene = scene.GetRuntimeScene()) {
                    const WindField& wf = runtimeScene->GetWindField();
                    const double windTime = runtimeScene->GetInterpolatedWindSimTimeSeconds();
                    constexpr float kGridSpacing = 4.0f;
                    const glm::vec3 gridOrigin = glm::floor(world.Camera.Position / kGridSpacing) * kGridSpacing;
                    for (int iy = -1; iy <= 1; ++iy) {
                        for (int iz = -3; iz <= 3; ++iz) {
                            for (int ix = -3; ix <= 3; ++ix) {
                                const glm::vec3 p = gridOrigin + glm::vec3(
                                    static_cast<float>(ix) * kGridSpacing,
                                    static_cast<float>(iy) * kGridSpacing,
                                    static_cast<float>(iz) * kGridSpacing);
                                const WindSample ws = wf.Sample(p, windTime);
                                if (!(ws.Speed > 1e-3f) || !std::isfinite(ws.Speed)) continue;
                                const glm::vec3 dir = ws.Velocity / ws.Speed;
                                const float arrowLen = std::clamp(ws.Speed * 0.25f, 0.35f, 3.0f);
                                const glm::vec3 tip = p + dir * arrowLen;
                                const float tCol = std::clamp(ws.Speed / 25.0f, 0.0f, 1.0f);
                                const glm::vec4 col = (tCol < 0.5f)
                                    ? glm::mix(glm::vec4(0.20f, 0.85f, 1.00f, 0.90f), glm::vec4(1.00f, 0.90f, 0.20f, 0.95f), tCol * 2.0f)
                                    : glm::mix(glm::vec4(1.00f, 0.90f, 0.20f, 0.95f), glm::vec4(1.00f, 0.25f, 0.20f, 1.00f), (tCol - 0.5f) * 2.0f);
                                pushLine(p, tip, col, true);
                                const glm::vec3 upRef = (std::abs(dir.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                                const glm::vec3 side = glm::normalize(glm::cross(dir, upRef));
                                const glm::vec3 headBase = tip - dir * (arrowLen * 0.25f);
                                const float headWidth = arrowLen * 0.14f;
                                pushLine(tip, headBase + side * headWidth, col, true);
                                pushLine(tip, headBase - side * headWidth, col, true);
                            }
                        }
                    }

                    const glm::vec4 zoneCol(0.25f, 0.90f, 0.95f, 0.70f);
                    for (const auto& z : wf.GetSortedZones()) {
                        if (z.Shape == static_cast<uint32_t>(WindZoneShape::Spherical)) {
                            emitWireCircle(z.WorldPos, z.Radius, {1.0f, 0.0f, 0.0f}, zoneCol, 20, true);
                            emitWireCircle(z.WorldPos, z.Radius, {0.0f, 1.0f, 0.0f}, zoneCol, 20, true);
                            emitWireCircle(z.WorldPos, z.Radius, {0.0f, 0.0f, 1.0f}, zoneCol, 20, true);
                        } else {
                            emitWireBox(z.WorldPos - z.HalfExtents, z.WorldPos + z.HalfExtents, zoneCol, true);
                        }
                    }
                }
            }
        }
        if (auto* matCache = matCacheHolder.get()) {
            if (matCache->Entities.size() > world.Meshes.size() * 2 + 64) {
                std::erase_if(matCache->Entities, [&](const auto& kv) {
                    return world.EntityToStableUUID.find(kv.first) == world.EntityToStableUUID.end();
                });
                if (matCache->SharedPool.size() > 4096) matCache->SharedPool.clear();
            }
        }
        world.TotalEntities = registry.storage<entt::entity>() ? static_cast<uint32_t>(registry.storage<entt::entity>()->size()) : 0;

        return world;
    }

    bool RenderWorldNeedsResourceResolution(const RenderWorld& world, bool forNativeRHI) {
        if (!world.ErrorMessage.empty()) return true;
        for (const auto& mesh : world.Meshes) {
            if (forNativeRHI) {
                if (!mesh.NativeMesh || !mesh.NativeMesh->IsValid() || !mesh.NativeView || !mesh.NativeView->IsValid()) {
                    if (!mesh.MeshURI.empty() || mesh.BuiltinId || mesh.Source) return true;
                }
            }
        }
        for (const auto& skin : world.Skins) {
            if (forNativeRHI && skin.SourceSkinnedMesh) {
                const auto sourceMesh = std::static_pointer_cast<const SkeletalMesh>(skin.SourceSkinnedMesh);
                if (!skin.NativeMesh || !skin.NativeMesh->IsValid() || !skin.NativeView || !skin.NativeView->IsValid()) {
                    return true;
                }
                if (!skin.LockSelectedLOD && sourceMesh && sourceMesh->GetLODCount() > 1u &&
                    skin.LODEntries.size() != sourceMesh->GetLODCount()) {
                    return true;
                }
                for (const auto& mat : skin.SubmeshMaterials) {
                    if (!mat.MaterialPath.empty() && !mat.RHIMaterialAsset) {
                        return true;
                    }
                }
            }
        }
        for (const auto& batch : world.VFX.Batches) {
            if (batch.ParticleCount == 0) continue;
            if (!batch.MaterialResolved) return true;
        }
        return false;
    }

    RenderWorld ExtractRenderWorld(Scene& scene, const SceneExtractionOptions& options) {
        if (!scene.CanMutate()) { RenderWorld rejected; rejected.ErrorMessage = "Extraction requires the scene owner boundary"; return rejected; }
        if (options.UpdateTransforms) scene.UpdateWorldTransforms();
        return ExtractInternal(scene, options);
    }

    RenderWorld ExtractRenderWorld(const Scene& scene, const SceneExtractionOptions& options) {
        return ExtractInternal(scene, options);
    }

}
