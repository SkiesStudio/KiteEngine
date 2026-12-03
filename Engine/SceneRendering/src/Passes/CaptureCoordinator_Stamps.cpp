#include "CaptureCoordinatorInternal.hpp"

namespace Kite::Passes {
    namespace {
        constexpr uint64_t kFNVOffset = 1469598103934665603ull;
        constexpr uint64_t kFNVPrime = 1099511628211ull;

        void MixBytes(uint64_t& hash, const void* data, size_t size) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) {
                hash ^= bytes[i];
                hash *= kFNVPrime;
            }
        }

        template<typename... Ts>
        void MixVal(uint64_t& hash, const Ts&... values) {
            (MixBytes(hash, &values, sizeof(values)), ...);
        }

        void MixText(uint64_t& hash, const std::string& value) {
            MixVal(hash, value.size());
            for (char c : value) {
                MixVal(hash, c);
            }
        }

        void MixSkinCaptureIdentity(uint64_t& geometryHash, uint64_t& materialHash, const RenderSkinInstance& skin) {
            const auto vertHandle = skin.NativeView ? skin.NativeView->GetVertexHandle() : RHIResourceHandle{};
            const auto idxHandle = skin.NativeView ? skin.NativeView->GetIndexHandle() : RHIResourceHandle{};
            MixVal(geometryHash,
                skin.EntityID,
                static_cast<uint64_t>(skin.StableUUID),
                skin.Visible,
                skin.CastsShadows,
                skin.CaptureSurfaceMask,
                vertHandle.Epoch, vertHandle.Slot, vertHandle.Generation,
                idxHandle.Epoch, idxHandle.Slot, idxHandle.Generation,
                skin.WorldTransform,
                skin.Color,
                skin.CurrPalette.size(),
                skin.BoneMatrices.size());
            if (!skin.CurrPalette.empty()) {
                MixBytes(geometryHash, skin.CurrPalette.data(), skin.CurrPalette.size() * sizeof(RenderPackedBoneMatrix3x4));
            }
            if (!skin.BoneMatrices.empty()) {
                MixBytes(geometryHash, skin.BoneMatrices.data(), skin.BoneMatrices.size() * sizeof(glm::mat4));
            }
            MixVal(materialHash, skin.SubmeshMaterials.size());
            for (const auto& subMat : skin.SubmeshMaterials) {
                const uintptr_t rhiPtr = reinterpret_cast<uintptr_t>(subMat.RHIMaterialAsset.get());
                const uintptr_t matPtr = reinterpret_cast<uintptr_t>(subMat.MaterialAsset.get());
                const uint8_t surfaceVal = subMat.RHIMaterialAsset
                    ? static_cast<uint8_t>(subMat.RHIMaterialAsset->GetSurfaceType())
                    : static_cast<uint8_t>(SurfaceType::Opaque);
                MixVal(materialHash,
                    rhiPtr, matPtr, subMat.ContentRevision, static_cast<uint64_t>(subMat.MaterialUUID),
                    subMat.AlbedoColor, subMat.Roughness, subMat.Metallic, surfaceVal);
                MixText(materialHash, subMat.MaterialPath);
                MixText(materialHash, subMat.AlbedoPath);
            }
        }

        void MixDecalFastIdentity(uint64_t& digest, const RenderDecalVolume& decal) {
            MixVal(digest,
                decal.EntityID,
                static_cast<uint64_t>(decal.StableUUID),
                decal.WorldTransform,
                decal.WorldToLocal,
                decal.BoundsCenter,
                decal.BoundsRadius,
                static_cast<uint64_t>(decal.MaterialHandle),
                decal.Priority,
                decal.SortOrder,
                decal.LayerMask,
                static_cast<uint32_t>(decal.ChannelMask),
                static_cast<uint8_t>(decal.NormalBlendMode),
                decal.FadeDistance,
                decal.FadeRange,
                decal.AngleFadeStart,
                decal.AngleFadeEnd,
                decal.TintColor,
                decal.Opacity,
                decal.RoughnessOverride,
                decal.MetallicOverride,
                decal.NormalStrength,
                decal.UVScale,
                decal.UVOffset,
                decal.AffectStaticMeshes,
                decal.AffectSkeletalMeshes,
                decal.EditorOnly);
            MixText(digest, decal.MaterialPath);
        }

        void MixDecalCaptureIdentity(
            uint64_t& geometryHash,
            uint64_t& materialHash,
            uint64_t& assetHash,
            const RenderDecalVolume& decal,
            uint64_t(*evalPathHash)(void*, const std::string&),
            void* evalCtx,
            std::vector<std::string>& trackedPaths) {
            MixVal(geometryHash,
                decal.EntityID,
                static_cast<uint64_t>(decal.StableUUID),
                decal.WorldTransform,
                decal.WorldToLocal,
                decal.BoundsCenter,
                decal.BoundsRadius,
                decal.Priority,
                decal.SortOrder,
                decal.LayerMask,
                static_cast<uint32_t>(decal.ChannelMask),
                static_cast<uint8_t>(decal.NormalBlendMode),
                decal.AffectStaticMeshes,
                decal.AffectSkeletalMeshes,
                decal.EditorOnly);
            MixVal(materialHash,
                static_cast<uint64_t>(decal.MaterialHandle),
                decal.FadeDistance,
                decal.FadeRange,
                decal.AngleFadeStart,
                decal.AngleFadeEnd,
                decal.TintColor,
                decal.Opacity,
                decal.RoughnessOverride,
                decal.MetallicOverride,
                decal.NormalStrength,
                decal.UVScale,
                decal.UVOffset);
            MixText(materialHash, decal.MaterialPath);
            if (!decal.MaterialPath.empty()) {
                MixVal(assetHash, evalPathHash(evalCtx, decal.MaterialPath));
                trackedPaths.push_back(decal.MaterialPath);
            }
        }
    } // namespace

    namespace CaptureCoordinatorInternal {
        uint64_t ComputeStaticMeshGeometryStamp(const RenderWorld& world) {
            uint64_t h = kFNVOffset;
            MixVal(h, world.Meshes.size());
            for (const auto& mesh : world.Meshes) {
                const int builtinVal = mesh.BuiltinId ? static_cast<int>(*mesh.BuiltinId) : -1;
                MixVal(h,
                    mesh.EntityID,
                    static_cast<uint64_t>(mesh.StableUUID),
                    mesh.WorldTransform,
                    mesh.CastsShadows,
                    mesh.MeshSourceUUID,
                    builtinVal);
                MixText(h, mesh.MeshURI);
            }
            return h;
        }

        ReflectionCaptureContract::ReflectionCapturePolicy BuildDefaultCapturePolicy(const RenderReflectionProbe& probe) {
            ReflectionCaptureContract::ReflectionCapturePolicy policy;
            policy.Resolution = probe.CaptureResolution;
            policy.SampleCount = 1u;
            policy.ColorFormat = nri::Format::RGBA16_SFLOAT;
            policy.DepthFormat = nri::Format::D32_SFLOAT;
            policy.IncludeOpaqueAndCutout = true;
            policy.IncludeSkybox = true;
            policy.IncludeSelectedShadows = probe.CaptureShadows;
            policy.IncludeDirectionalShadows = probe.CaptureShadows;
            policy.IncludeLocalShadows = probe.CaptureShadows;
            policy.IncludeTransparent = false;
            policy.IncludeParticles = false;
            policy.IncludeEditorOverlays = false;
            policy.AllowSSR = false;
            policy.AllowProbeSampling = false;
            policy.IsolateMainViewTAA = true;
            policy.NearPlane = probe.CaptureNearPlane;
            policy.FarPlane = probe.CaptureFarPlane;
            policy.ExcludeEntityID = probe.EntityID;
            return policy;
        }
    } // namespace CaptureCoordinatorInternal

    namespace {
        uint64_t ComputeCaptureWorldMeshFastDigest(const RenderWorld& world, uint64_t excludeEntity, UUID excludeUUID) {
            uint64_t h = kFNVOffset;
            MixVal(h, world.Meshes.size(), world.Skins.size(), world.Decals.size(), excludeEntity, static_cast<uint64_t>(excludeUUID));
            for (const auto& decal : world.Decals) {
                if ((excludeEntity != 0 && decal.EntityID == excludeEntity) ||
                    (excludeUUID != UUID(0) && decal.StableUUID == excludeUUID)) {
                    continue;
                }
                MixDecalFastIdentity(h, decal);
            }
            for (const auto& mesh : world.Meshes) {
                if (excludeEntity != 0 && mesh.EntityID == excludeEntity) continue;
                if (excludeUUID != UUID(0) && mesh.StableUUID == excludeUUID) continue;
                const int builtinVal = mesh.BuiltinId ? static_cast<int>(*mesh.BuiltinId) : -1;
                const uintptr_t rhiPtr = reinterpret_cast<uintptr_t>(mesh.Material.RHIMaterialAsset.get());
                const uintptr_t matPtr = reinterpret_cast<uintptr_t>(mesh.Material.MaterialAsset.get());
                const auto view = mesh.NativeView ? mesh.NativeView : mesh.NativeMesh ? mesh.NativeMesh->CaptureView() : nullptr;
                const auto handle = view ? view->GetVertexHandle() : RHIResourceHandle{};
                const auto indices = view ? view->GetIndexHandle() : RHIResourceHandle{};
                const auto& m = mesh.Material;
                MixVal(h, mesh.EntityID, static_cast<uint64_t>(mesh.StableUUID), mesh.WorldTransform,
                    mesh.CastsShadows, mesh.DecalReceiverMask, mesh.MeshSourceUUID, builtinVal, rhiPtr, matPtr,
                    m.ContentRevision, static_cast<uint64_t>(m.MaterialUUID),
                    handle.Epoch, handle.Slot, handle.Generation,
                    indices.Epoch, indices.Slot, indices.Generation,
                    m.AlbedoColor, m.SecondaryColor, m.TileScale, m.PatternMode,
                    m.Roughness, m.Metallic, m.Emission, m.UVScale, m.UVOffset, m.AO,
                    m.UseAlbedoMap, m.UseCustomShader, m.UseMaterialGraph, m.SheenEnabled, m.SheenColor, m.SheenRoughness,
                    m.SubsurfaceEnabled, m.SubsurfaceColor, m.SubsurfaceRadius,
                    m.AbsorptionEnabled, m.AbsorptionColor, m.Dispersion);
                MixText(h, mesh.MeshURI);
                MixText(h, m.MaterialPath);
                MixText(h, m.AlbedoMapPath);
                MixText(h, m.NormalMapPath);
                MixText(h, m.MetallicRoughnessMapPath);
                MixText(h, m.EmissiveMapPath);
                MixText(h, m.AlbedoPath);
                MixText(h, m.CustomShaderPath);
                for (const auto& ov : m.GraphOverrides) {
                    MixText(h, ov.Name);
                    MixVal(h, ov.Type, ov.Value);
                }
                for (const auto& prop : m.CustomProperties) {
                    MixText(h, prop.Desc.Name);
                    MixVal(h, prop.FloatVal, prop.Vec4Val, prop.IntVal, prop.BoolVal);
                    MixText(h, prop.TexturePath);
                }
            }
            for (const auto& skin : world.Skins) {
                if (excludeEntity != 0 && skin.EntityID == excludeEntity) continue;
                if (excludeUUID != UUID(0) && skin.StableUUID == excludeUUID) continue;
                MixSkinCaptureIdentity(h, h, skin);
            }
            return h;
        }

        template<typename TStamp>
        void HashLightingAndSkyDomain(TStamp& stamps,
                                      const RenderWorld& world,
                                      const SceneRenderSettings& settings,
                                      const EnvironmentCoordinator* env,
                                      const SkyboxAndResolvePass* skyboxPass,
                                      uint64_t (*evalFileTime)(void*, const std::string&),
                                      void* evalCtx) {
            MixVal(stamps.AssetStamp, stamps.DeviceEpoch);
            if (env) {
                for (const auto& texture : {env->GetIrradianceMap(), env->GetPrefilterMap(), env->GetBRDFLUT()}) {
                    const auto handle = texture ? texture->GetHandle() : RHIResourceHandle{};
                    MixVal(stamps.AssetStamp, handle.Epoch, handle.Slot, handle.Generation);
                }
            } else {
                const RHIResourceHandle empty{};
                for (int i = 0; i < 3; ++i) {
                    MixVal(stamps.AssetStamp, empty.Epoch, empty.Slot, empty.Generation);
                }
            }

            const bool useIBL = env ? env->GetUseIBL() : false;
            const bool iblAllowed = env ? env->IsIBLAllowed() : true;
            MixVal(stamps.LightingStamp,
                useIBL,
                iblAllowed,
                settings.EnableShadows,
                settings.EnableSkybox,
                settings.LocalShadowResolution,
                settings.MaxShadowedPointLights,
                settings.MaxShadowedSpotLights,
                settings.LocalShadowDistance,
                settings.ShadowCascadeCount,
                settings.EnableStudioLightLobes);

            const auto hashDirectional = [&](const RenderDirectionalLight& light) {
                MixVal(stamps.LightingStamp,
                    light.Direction, light.Color, light.Intensity, light.AmbientIntensity, light.SolarAngularRadius,
                    light.CastsShadows, light.ShadowQuality, light.ShadowBias, light.ShadowSlopeBias,
                    light.ShadowNormalBias, light.ShadowFilterRadius, light.MaxShadowDistance, light.CascadeSplitLambda);
            };
            MixVal(stamps.LightingStamp, world.DirectionalLight.has_value());
            if (world.DirectionalLight) {
                hashDirectional(*world.DirectionalLight);
            }
            MixVal(stamps.LightingStamp, world.AdditionalDirectionalLights.size());
            for (const auto& light : world.AdditionalDirectionalLights) {
                hashDirectional(light);
            }
            const auto hashShadow = [&](const LocalShadowSettings& s) {
                MixVal(stamps.LightingStamp, s.CastShadows, s.Bias, s.SlopeBias, s.NormalBias, s.FilterRadius, s.NearPlane);
            };
            MixVal(stamps.LightingStamp, world.PointLights.size(), world.SpotLights.size(), world.RectLights.size());
            for (const auto& light : world.PointLights) {
                MixVal(stamps.LightingStamp, light.EntityID, light.Position, light.Color, light.Intensity, light.Radius, light.Falloff);
                hashShadow(light.Shadows);
            }
            for (const auto& light : world.SpotLights) {
                MixVal(stamps.LightingStamp, light.EntityID, light.Position, light.Direction, light.Color, light.Intensity, light.Range, light.InnerAngle, light.OuterAngle);
                hashShadow(light.Shadows);
            }
            for (const auto& light : world.RectLights) {
                MixVal(stamps.LightingStamp, light.EntityID, light.Position, light.Direction, light.Up, light.Color, light.Intensity, light.Width, light.Height, light.Range, light.TwoSided, light.Shape, light.ShadowPolicy);
            }

            const auto& sky = world.Skybox;
            MixVal(stamps.LightingStamp,
                sky.Authored, sky.Enabled, sky.EnvironmentLighting, sky.SyncWithSun, sky.CustomAzimuth, sky.CustomElevation,
                sky.HemisphereAmbient, sky.SunSize, sky.SunGlow, sky.Turbidity, sky.Type, sky.SunDirection, sky.SunColor,
                sky.ZenithColor, sky.HorizonColor, sky.GroundColor, sky.Intensity, sky.Exposure, sky.EnvironmentRotation);
            if (!sky.HDRPath.empty()) {
                MixText(stamps.LightingStamp, sky.HDRPath);
            }
            MixVal(stamps.AssetStamp, evalFileTime(evalCtx, sky.HDRPath));
            if (!sky.Authored && skyboxPass) {
                const auto& sp = skyboxPass->GetSkyboxParameters();
                MixVal(stamps.LightingStamp,
                    sp.Enabled, sp.Type, sp.Intensity, sp.Exposure,
                    sp.ZenithColor, sp.HorizonColor, sp.GroundColor, sp.SunSize,
                    sp.SunGlow, sp.Turbidity, sp.EnvironmentRotation);
            }
        }
    } // namespace

    using namespace Kite::Passes::CaptureCoordinatorInternal;

    ReflectionCaptureDomainStamps CaptureCoordinator::ComputeDynamicCaptureDomainStamps(
        const RenderWorld& world,
        const RenderReflectionProbe& probe,
        const SceneRenderSettings& settings) const {
        struct MemoEvalCtx {
            CaptureFrameMemo* Memo;
        } evalCtx{m_ActiveCaptureMemo};

        const auto evalPathFileTimeHash = [](void* rawCtx, const std::string& path) -> uint64_t {
            auto* ctx = static_cast<MemoEvalCtx*>(rawCtx);
            if (ctx->Memo) {
                if (const auto it = ctx->Memo->PathFileTimeHashes.find(path);
                    it != ctx->Memo->PathFileTimeHashes.end()) {
                    return it->second;
                }
            }
            uint64_t fh = kFNVOffset;
            MixText(fh, path);
            if (!path.empty()) {
                const auto resolved = FileSystem::ResolveAssetPath(PathFromUtf8(path));
                const auto stat = FileSystem::StatFile(resolved);
                MixVal(fh, stat.Exists, stat.IsRegularFile, stat.Size, stat.LastWriteTicks, stat.WriteRevision);
            }
            if (ctx->Memo) {
                ctx->Memo->PathFileTimeHashes.emplace(path, fh);
            }
            return fh;
        };

        ReflectionCaptureDomainStamps stamps{};
        stamps.TransformStamp = kFNVOffset;
        stamps.GeometryStamp = kFNVOffset;
        stamps.MaterialStamp = kFNVOffset;
        stamps.LightingStamp = kFNVOffset;
        stamps.AssetStamp = kFNVOffset;
        stamps.SettingsStamp = kFNVOffset;
        stamps.SceneRevision = world.SceneRevision;
        stamps.SceneInstanceID = world.SceneInstanceID;
        stamps.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        stamps.DeviceEpoch = m_Device ? m_Device->GetEpoch() : 0ull;

        MixVal(stamps.TransformStamp,
            probe.EntityID,
            static_cast<uint64_t>(probe.StableUUID),
            probe.Position,
            probe.BoxOffset,
            probe.BoxExtents,
            probe.Radius,
            probe.Shape,
            probe.WorldTransform,
            probe.ParallaxCorrected);

        MixVal(stamps.SettingsStamp,
            probe.CaptureResolution,
            probe.CaptureNearPlane,
            probe.CaptureFarPlane,
            probe.CaptureShadows,
            static_cast<uint8_t>(probe.CaptureMode),
            static_cast<uint8_t>(probe.StorageMode),
            static_cast<uint8_t>(settings.ProbeStorageMode),
            probe.Intensity);

        HashLightingAndSkyDomain(stamps, world, settings, m_Env, m_SkyboxPass, evalPathFileTimeHash, &evalCtx);

        const uint64_t sourceGeneration = FileSystem::GetSourceGeneration();
        const uint64_t fastDigest = (world.SceneInstanceID != 0 && m_DynamicViewCache)
            ? ComputeCaptureWorldMeshFastDigest(world, 0, UUID(0))
            : 0ull;
        bool dynamicMeshCacheHit = false;
        if (world.SceneInstanceID != 0 && m_DynamicViewCache && m_CustomProgramCache) {
            const auto& cached = m_DynamicViewCache->WorldMeshStampCache;
            if (cached.Valid &&
                cached.SceneInstanceID == world.SceneInstanceID &&
                cached.SceneLifetimeEpoch == world.SceneLifetimeEpoch &&
                cached.SceneRevision == world.SceneRevision &&
                cached.ViewSceneRevision == world.ViewSceneRevision &&
                cached.DeviceEpoch == stamps.DeviceEpoch &&
                cached.SourceGeneration == sourceGeneration &&
                cached.MeshCount == world.Meshes.size() &&
                cached.SkinCount == world.Skins.size() &&
                cached.DecalCount == world.Decals.size() &&
                cached.FastDigest == fastDigest) {
                bool assetsValid = true;
                for (size_t i = 0; i < world.Meshes.size(); ++i) {
                    if (world.Meshes[i].Material.RHIMaterialAsset.get() != cached.MaterialPtrs[i]) {
                        assetsValid = false;
                        break;
                    }
                }
                if (assetsValid) {
                    for (const auto& [path, expectedStat] : cached.AssetFileStats) {
                        const auto stat = FileSystem::StatFile(FileSystem::ResolveAssetPath(PathFromUtf8(path)));
                        if (stat.Exists != expectedStat.Exists ||
                            stat.IsRegularFile != expectedStat.IsRegularFile ||
                            stat.Size != expectedStat.Size ||
                            stat.LastWriteTicks != expectedStat.LastWriteTicks ||
                            stat.WriteRevision != expectedStat.WriteRevision) {
                            assetsValid = false;
                            break;
                        }
                    }
                }
                if (assetsValid) {
                    for (const auto& [key, expectedFp] : cached.CustomFingerprints) {
                        if (m_CustomProgramCache->ComputeFingerprint(key) != expectedFp) {
                            assetsValid = false;
                            break;
                        }
                    }
                }
                if (assetsValid) {
                    stamps.GeometryStamp = cached.GeometryStamp;
                    stamps.MaterialStamp = cached.MaterialStamp;
                    stamps.AssetStamp ^= cached.WorldAssetStamp;
                    stamps.AssetStamp *= kFNVPrime;
                    dynamicMeshCacheHit = true;
                }
            }
        }

        if (!dynamicMeshCacheHit) {
            const uint64_t assetBaseStamp = stamps.AssetStamp;
            uint64_t worldMeshAssetStamp = kFNVOffset;
            std::vector<std::string> trackedPaths;
            std::vector<CustomProgramKey> trackedCustomKeys;
            MixVal(stamps.GeometryStamp, world.Meshes.size(), world.Skins.size(), world.Decals.size());
            MixVal(stamps.MaterialStamp, world.Meshes.size());
            for (const auto& mesh : world.Meshes) {
                const int builtinVal = mesh.BuiltinId ? static_cast<int>(*mesh.BuiltinId) : -1;
                MixVal(stamps.GeometryStamp,
                    mesh.EntityID,
                    static_cast<uint64_t>(mesh.StableUUID),
                    mesh.WorldTransform,
                    mesh.CastsShadows,
                    mesh.DecalReceiverMask,
                    mesh.MeshSourceUUID,
                    builtinVal);
                MixText(stamps.GeometryStamp, mesh.MeshURI);

                uint64_t surfaceGen = 0;
                const std::vector<std::string>* cachedTexPaths = nullptr;
                std::vector<std::string> localTexPaths;
                if (m_ActiveCaptureMemo && mesh.Material.RHIMaterialAsset && mesh.Material.ContentRevision == 0) {
                    const auto* rhiPtr = mesh.Material.RHIMaterialAsset.get();
                    if (const auto it = m_ActiveCaptureMemo->AuthoredMaterialCache.find(rhiPtr);
                        it != m_ActiveCaptureMemo->AuthoredMaterialCache.end()) {
                        surfaceGen = it->second.Generation;
                        cachedTexPaths = &it->second.TexturePaths;
                    } else {
                        const auto resolved = MaterialResolver::Resolve(mesh.Material);
                        CaptureMaterialSummary summary;
                        summary.Generation = resolved.Generation;
                        summary.TexturePaths.reserve(resolved.Textures.size());
                        for (const auto& b : resolved.Textures) summary.TexturePaths.push_back(b.Path);
                        auto [insIt, _] = m_ActiveCaptureMemo->AuthoredMaterialCache.emplace(rhiPtr, std::move(summary));
                        surfaceGen = insIt->second.Generation;
                        cachedTexPaths = &insIt->second.TexturePaths;
                    }
                } else {
                    const auto resolved = MaterialResolver::Resolve(mesh.Material);
                    surfaceGen = resolved.Generation;
                    localTexPaths.reserve(resolved.Textures.size());
                    for (const auto& b : resolved.Textures) localTexPaths.push_back(b.Path);
                    cachedTexPaths = &localTexPaths;
                }
                MixVal(stamps.MaterialStamp,
                    mesh.EntityID,
                    surfaceGen,
                    static_cast<uint64_t>(mesh.Material.MaterialUUID),
                    mesh.Material.AlbedoColor,
                    mesh.Material.SecondaryColor,
                    mesh.Material.TileScale,
                    mesh.Material.PatternMode,
                    mesh.Material.Roughness,
                    mesh.Material.Metallic,
                    mesh.Material.Emission,
                    mesh.Material.UVScale,
                    mesh.Material.UVOffset,
                    mesh.Material.AO,
                    mesh.Material.UseAlbedoMap,
                    mesh.Material.UseCustomShader,
                    mesh.Material.UseMaterialGraph,
                    mesh.Material.SheenEnabled,
                    mesh.Material.SheenColor,
                    mesh.Material.SheenRoughness,
                    mesh.Material.SubsurfaceEnabled,
                    mesh.Material.SubsurfaceColor,
                    mesh.Material.SubsurfaceRadius,
                    mesh.Material.AbsorptionEnabled,
                    mesh.Material.AbsorptionColor,
                    mesh.Material.Dispersion);
                MixText(stamps.MaterialStamp, mesh.Material.MaterialPath);
                MixText(stamps.MaterialStamp, mesh.Material.CustomShaderPath);
                for (const auto& ov : mesh.Material.GraphOverrides) {
                    MixText(stamps.MaterialStamp, ov.Name);
                    MixVal(stamps.MaterialStamp, ov.Type, ov.Value);
                }

                for (const auto& texPath : *cachedTexPaths) {
                    MixText(stamps.MaterialStamp, texPath);
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, texPath));
                    if (!texPath.empty()) trackedPaths.push_back(texPath);
                }

                const auto view = mesh.NativeView ? mesh.NativeView : mesh.NativeMesh ? mesh.NativeMesh->CaptureView() : nullptr;
                const auto handle = view ? view->GetVertexHandle() : RHIResourceHandle{};
                MixVal(worldMeshAssetStamp, handle.Epoch, handle.Slot, handle.Generation);
                const auto indices = view ? view->GetIndexHandle() : RHIResourceHandle{};
                MixVal(worldMeshAssetStamp, indices.Epoch, indices.Slot, indices.Generation);

                MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, mesh.Material.CustomShaderPath));
                if (!mesh.Material.CustomShaderPath.empty()) trackedPaths.push_back(mesh.Material.CustomShaderPath);
                if (mesh.Material.UseMaterialGraph && !mesh.Material.MaterialPath.empty() &&
                    mesh.Material.MaterialPath != "__studio_private_preview__") {
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, mesh.Material.MaterialPath));
                    trackedPaths.push_back(mesh.Material.MaterialPath);
                    if (m_CustomProgramCache) {
                        const auto fp = m_CustomProgramCache->ComputeMaterialGraphFingerprint(
                            mesh.Material.MaterialPath, m_Device ? m_Device->GetBackend() : RHIType::None);
                        MixText(worldMeshAssetStamp, fp);
                    }
                }
                if (mesh.Material.UseCustomShader && !mesh.Material.CustomShaderPath.empty() && m_CustomProgramCache) {
                    CustomProgramKey key;
                    key.ShaderPath = PathToUtf8(FileSystem::ResolveAssetPath(PathFromUtf8(mesh.Material.CustomShaderPath)).lexically_normal());
                    key.Backend = m_Device ? m_Device->GetBackend() : RHIType::None;
                    std::string fp;
                    if (m_ActiveCaptureMemo) {
                        if (const auto fpIt = m_ActiveCaptureMemo->CustomFingerprints.find(key);
                            fpIt != m_ActiveCaptureMemo->CustomFingerprints.end()) {
                            fp = fpIt->second;
                        } else {
                            fp = m_CustomProgramCache->ComputeFingerprint(key);
                            m_ActiveCaptureMemo->CustomFingerprints.emplace(key, fp);
                        }
                    } else {
                        fp = m_CustomProgramCache->ComputeFingerprint(key);
                    }
                    MixText(worldMeshAssetStamp, fp);
                    trackedCustomKeys.push_back(key);
                }
                for (const auto& property : mesh.Material.CustomProperties) {
                    MixText(stamps.MaterialStamp, property.Desc.Name);
                    MixVal(stamps.MaterialStamp, property.FloatVal, property.Vec4Val, property.IntVal, property.BoolVal);
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, property.TexturePath));
                    if (!property.TexturePath.empty()) trackedPaths.push_back(property.TexturePath);
                }
            }

            for (const auto& skin : world.Skins) {
                MixSkinCaptureIdentity(stamps.GeometryStamp, stamps.MaterialStamp, skin);
            }
            for (const auto& decal : world.Decals) {
                MixDecalCaptureIdentity(
                    stamps.GeometryStamp, stamps.MaterialStamp, worldMeshAssetStamp,
                    decal, evalPathFileTimeHash, &evalCtx, trackedPaths);
            }

            stamps.AssetStamp = assetBaseStamp;
            stamps.AssetStamp ^= worldMeshAssetStamp;
            stamps.AssetStamp *= kFNVPrime;

            if (world.SceneInstanceID != 0 && m_DynamicViewCache && m_CustomProgramCache) {
                auto& cached = m_DynamicViewCache->WorldMeshStampCache;
                cached.Valid = true;
                cached.SceneInstanceID = world.SceneInstanceID;
                cached.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
                cached.SceneRevision = world.SceneRevision;
                cached.ViewSceneRevision = world.ViewSceneRevision;
                cached.DeviceEpoch = stamps.DeviceEpoch;
                cached.SourceGeneration = sourceGeneration;
                cached.ExcludeEntityID = 0;
                cached.ExcludeUUID = 0;
                cached.MeshCount = world.Meshes.size();
                cached.SkinCount = world.Skins.size();
                cached.DecalCount = world.Decals.size();
                cached.FastDigest = fastDigest;
                cached.MaterialPtrs.resize(world.Meshes.size());
                for (size_t i = 0; i < world.Meshes.size(); ++i) cached.MaterialPtrs[i] = world.Meshes[i].Material.RHIMaterialAsset.get();
                std::sort(trackedPaths.begin(), trackedPaths.end());
                trackedPaths.erase(std::unique(trackedPaths.begin(), trackedPaths.end()), trackedPaths.end());
                cached.AssetFileStats.clear();
                cached.AssetFileStats.reserve(trackedPaths.size());
                for (const auto& p : trackedPaths) {
                    cached.AssetFileStats.emplace_back(p, FileSystem::StatFile(FileSystem::ResolveAssetPath(PathFromUtf8(p))));
                }
                cached.CustomFingerprints.clear();
                for (const auto& key : trackedCustomKeys) {
                    if (std::none_of(cached.CustomFingerprints.begin(), cached.CustomFingerprints.end(),
                            [&](const auto& item) { return item.first == key; })) {
                        cached.CustomFingerprints.emplace_back(key, m_CustomProgramCache->ComputeFingerprint(key));
                    }
                }
                cached.GeometryStamp = stamps.GeometryStamp;
                cached.MaterialStamp = stamps.MaterialStamp;
                cached.WorldAssetStamp = worldMeshAssetStamp;
            }
        }

        stamps.CombinedStamp = kFNVOffset;
        MixVal(stamps.CombinedStamp,
            stamps.TransformStamp,
            stamps.SceneRevision,
            stamps.SceneInstanceID,
            stamps.SceneLifetimeEpoch,
            stamps.GeometryStamp,
            stamps.MaterialStamp,
            stamps.LightingStamp,
            stamps.AssetStamp,
            stamps.SettingsStamp,
            stamps.DeviceEpoch);
        if (stamps.CombinedStamp == 0) {
            stamps.CombinedStamp = 1;
        }
        return stamps;
    }

    uint64_t CaptureCoordinator::ComputeDynamicCaptureStamp(
        const RenderWorld& world,
        const RenderReflectionProbe& probe,
        const SceneRenderSettings& settings) const {
        return ComputeDynamicCaptureDomainStamps(world, probe, settings).CombinedStamp;
    }

    PlanarReflectionDomainStamps CaptureCoordinator::ComputePlanarCaptureDomainStamps(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        uint32_t targetWidth,
        uint32_t targetHeight,
        const SceneRenderSettings& settings) const {
        struct MemoEvalCtx {
            CaptureFrameMemo* Memo;
        } evalCtx{m_ActiveCaptureMemo};

        const auto evalPathFileTimeHash = [](void* rawCtx, const std::string& path) -> uint64_t {
            auto* ctx = static_cast<MemoEvalCtx*>(rawCtx);
            if (ctx->Memo) {
                if (const auto it = ctx->Memo->PathFileTimeHashes.find(path);
                    it != ctx->Memo->PathFileTimeHashes.end()) {
                    return it->second;
                }
            }
            uint64_t fh = kFNVOffset;
            MixText(fh, path);
            if (!path.empty()) {
                const auto resolved = FileSystem::ResolveAssetPath(PathFromUtf8(path));
                const auto stat = FileSystem::StatFile(resolved);
                MixVal(fh, stat.Exists, stat.IsRegularFile, stat.Size, stat.LastWriteTicks, stat.WriteRevision);
            }
            if (ctx->Memo) {
                ctx->Memo->PathFileTimeHashes.emplace(path, fh);
            }
            return fh;
        };

        PlanarReflectionContract::PlanarReflectionDomainStamps stamps{};
        stamps.PlaneStamp = kFNVOffset;
        stamps.CameraStamp = kFNVOffset;
        stamps.GeometryStamp = kFNVOffset;
        stamps.MaterialStamp = kFNVOffset;
        stamps.LightingStamp = kFNVOffset;
        stamps.AssetStamp = kFNVOffset;
        stamps.SettingsStamp = kFNVOffset;
        stamps.SceneRevision = world.SceneRevision;
        stamps.SceneInstanceID = world.SceneInstanceID;
        stamps.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        stamps.DeviceEpoch = m_Device ? m_Device->GetEpoch() : 0ull;
        stamps.TargetWidth = targetWidth;
        stamps.TargetHeight = targetHeight;

        MixVal(stamps.PlaneStamp,
            reflector.EntityID,
            static_cast<uint64_t>(reflector.StableUUID),
            reflector.Enabled,
            reflector.WorldTransform,
            reflector.Position,
            reflector.Normal,
            reflector.Tangent,
            reflector.Bitangent,
            reflector.HalfExtents,
            reflector.ClipPlaneOffset,
            reflector.ClipToExtents);

        const glm::mat4 camView = mainCamera.GetViewMatrix();
        const glm::mat4 camProj = mainCamera.GetProjectionMatrixZO();
        MixVal(stamps.CameraStamp,
            mainCamera.GetPosition(),
            mainCamera.GetFOV(),
            mainCamera.GetAspectRatio(),
            mainCamera.GetNearClip(),
            mainCamera.GetFarClip(),
            camView,
            camProj);

        MixVal(stamps.SettingsStamp,
            reflector.ResolutionScale,
            reflector.CaptureNearPlane,
            reflector.CaptureFarPlane,
            reflector.CaptureShadows,
            reflector.CaptureSkybox,
            static_cast<uint8_t>(reflector.CaptureMode),
            reflector.EdgeFadeDistance,
            reflector.MaxRoughness,
            reflector.Intensity,
            settings.EnableShadows,
            settings.EnableSkybox,
            settings.EnableStudioLightLobes);

        HashLightingAndSkyDomain(stamps, world, settings, m_Env, m_SkyboxPass, evalPathFileTimeHash, &evalCtx);

        const uint64_t sourceGeneration = FileSystem::GetSourceGeneration();
        const uint64_t fastDigest = (world.SceneInstanceID != 0 && m_PlanarViewCache)
            ? ComputeCaptureWorldMeshFastDigest(world, reflector.EntityID, reflector.StableUUID)
            : 0ull;
        bool planarMeshCacheHit = false;
        if (world.SceneInstanceID != 0 && m_PlanarViewCache && m_CustomProgramCache) {
            const auto& cached = m_PlanarViewCache->WorldMeshStampCache;
            if (cached.Valid &&
                cached.SceneInstanceID == world.SceneInstanceID &&
                cached.SceneLifetimeEpoch == world.SceneLifetimeEpoch &&
                cached.SceneRevision == world.SceneRevision &&
                cached.ViewSceneRevision == world.ViewSceneRevision &&
                cached.DeviceEpoch == stamps.DeviceEpoch &&
                cached.SourceGeneration == sourceGeneration &&
                cached.ExcludeEntityID == reflector.EntityID &&
                cached.ExcludeUUID == reflector.StableUUID &&
                cached.MeshCount == world.Meshes.size() &&
                cached.SkinCount == world.Skins.size() &&
                cached.DecalCount == world.Decals.size() &&
                cached.FastDigest == fastDigest) {
                bool assetsValid = true;
                for (size_t i = 0; i < world.Meshes.size(); ++i) {
                    if (world.Meshes[i].Material.RHIMaterialAsset.get() != cached.MaterialPtrs[i]) {
                        assetsValid = false;
                        break;
                    }
                }
                if (assetsValid) {
                    for (const auto& [path, expectedStat] : cached.AssetFileStats) {
                        const auto stat = FileSystem::StatFile(FileSystem::ResolveAssetPath(PathFromUtf8(path)));
                        if (stat.Exists != expectedStat.Exists ||
                            stat.IsRegularFile != expectedStat.IsRegularFile ||
                            stat.Size != expectedStat.Size ||
                            stat.LastWriteTicks != expectedStat.LastWriteTicks ||
                            stat.WriteRevision != expectedStat.WriteRevision) {
                            assetsValid = false;
                            break;
                        }
                    }
                }
                if (assetsValid) {
                    for (const auto& [key, expectedFp] : cached.CustomFingerprints) {
                        if (m_CustomProgramCache->ComputeFingerprint(key) != expectedFp) {
                            assetsValid = false;
                            break;
                        }
                    }
                }
                if (assetsValid) {
                    stamps.GeometryStamp = cached.GeometryStamp;
                    stamps.MaterialStamp = cached.MaterialStamp;
                    stamps.AssetStamp ^= cached.WorldAssetStamp;
                    stamps.AssetStamp *= kFNVPrime;
                    planarMeshCacheHit = true;
                }
            }
        }

        if (!planarMeshCacheHit) {
            const uint64_t assetBaseStamp = stamps.AssetStamp;
            uint64_t worldMeshAssetStamp = kFNVOffset;
            std::vector<std::string> trackedPaths;
            std::vector<CustomProgramKey> trackedCustomKeys;
            MixVal(stamps.GeometryStamp, world.Decals.size());
            for (const auto& mesh : world.Meshes) {
                if ((reflector.EntityID != 0 && mesh.EntityID == reflector.EntityID) ||
                    (reflector.StableUUID != UUID(0) && mesh.StableUUID == reflector.StableUUID)) {
                    continue;
                }
                const int builtinVal = mesh.BuiltinId ? static_cast<int>(*mesh.BuiltinId) : -1;
                MixVal(stamps.GeometryStamp,
                    mesh.EntityID,
                    static_cast<uint64_t>(mesh.StableUUID),
                    mesh.WorldTransform,
                    mesh.CastsShadows,
                    mesh.DecalReceiverMask,
                    mesh.MeshSourceUUID,
                    builtinVal);
                MixText(stamps.GeometryStamp, mesh.MeshURI);

                uint64_t surfaceGen = 0;
                const std::vector<std::string>* cachedTexPaths = nullptr;
                std::vector<std::string> localTexPaths;
                if (m_ActiveCaptureMemo && mesh.Material.RHIMaterialAsset && mesh.Material.ContentRevision == 0) {
                    const auto* rhiPtr = mesh.Material.RHIMaterialAsset.get();
                    if (const auto it = m_ActiveCaptureMemo->AuthoredMaterialCache.find(rhiPtr);
                        it != m_ActiveCaptureMemo->AuthoredMaterialCache.end()) {
                        surfaceGen = it->second.Generation;
                        cachedTexPaths = &it->second.TexturePaths;
                    } else {
                        const auto resolved = MaterialResolver::Resolve(mesh.Material);
                        CaptureMaterialSummary summary;
                        summary.Generation = resolved.Generation;
                        summary.TexturePaths.reserve(resolved.Textures.size());
                        for (const auto& b : resolved.Textures) summary.TexturePaths.push_back(b.Path);
                        auto [insIt, _] = m_ActiveCaptureMemo->AuthoredMaterialCache.emplace(rhiPtr, std::move(summary));
                        surfaceGen = insIt->second.Generation;
                        cachedTexPaths = &insIt->second.TexturePaths;
                    }
                } else {
                    const auto resolved = MaterialResolver::Resolve(mesh.Material);
                    surfaceGen = resolved.Generation;
                    localTexPaths.reserve(resolved.Textures.size());
                    for (const auto& b : resolved.Textures) localTexPaths.push_back(b.Path);
                    cachedTexPaths = &localTexPaths;
                }
                MixVal(stamps.MaterialStamp,
                    mesh.EntityID,
                    surfaceGen,
                    static_cast<uint64_t>(mesh.Material.MaterialUUID),
                    mesh.Material.AlbedoColor,
                    mesh.Material.SecondaryColor,
                    mesh.Material.TileScale,
                    mesh.Material.PatternMode,
                    mesh.Material.Roughness,
                    mesh.Material.Metallic,
                    mesh.Material.Emission,
                    mesh.Material.UVScale,
                    mesh.Material.UVOffset,
                    mesh.Material.AO,
                    mesh.Material.UseAlbedoMap,
                    mesh.Material.UseCustomShader,
                    mesh.Material.UseMaterialGraph);
                MixText(stamps.MaterialStamp, mesh.Material.MaterialPath);
                MixText(stamps.MaterialStamp, mesh.Material.CustomShaderPath);
                for (const auto& ov : mesh.Material.GraphOverrides) {
                    MixText(stamps.MaterialStamp, ov.Name);
                    MixVal(stamps.MaterialStamp, ov.Type, ov.Value);
                }

                for (const auto& texPath : *cachedTexPaths) {
                    MixText(stamps.MaterialStamp, texPath);
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, texPath));
                    if (!texPath.empty()) trackedPaths.push_back(texPath);
                }

                const auto view = mesh.NativeView ? mesh.NativeView : mesh.NativeMesh ? mesh.NativeMesh->CaptureView() : nullptr;
                const auto handle = view ? view->GetVertexHandle() : RHIResourceHandle{};
                MixVal(worldMeshAssetStamp, handle.Epoch, handle.Slot, handle.Generation);
                const auto indices = view ? view->GetIndexHandle() : RHIResourceHandle{};
                MixVal(worldMeshAssetStamp, indices.Epoch, indices.Slot, indices.Generation);

                MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, mesh.Material.CustomShaderPath));
                if (!mesh.Material.CustomShaderPath.empty()) trackedPaths.push_back(mesh.Material.CustomShaderPath);
                if (mesh.Material.UseMaterialGraph && !mesh.Material.MaterialPath.empty() &&
                    mesh.Material.MaterialPath != "__studio_private_preview__") {
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, mesh.Material.MaterialPath));
                    trackedPaths.push_back(mesh.Material.MaterialPath);
                    if (m_CustomProgramCache) {
                        const auto fp = m_CustomProgramCache->ComputeMaterialGraphFingerprint(
                            mesh.Material.MaterialPath, m_Device ? m_Device->GetBackend() : RHIType::None);
                        MixText(worldMeshAssetStamp, fp);
                    }
                }
                if (mesh.Material.UseCustomShader && !mesh.Material.CustomShaderPath.empty() && m_CustomProgramCache) {
                    CustomProgramKey key;
                    key.ShaderPath = PathToUtf8(FileSystem::ResolveAssetPath(PathFromUtf8(mesh.Material.CustomShaderPath)).lexically_normal());
                    key.Backend = m_Device ? m_Device->GetBackend() : RHIType::None;
                    std::string fp;
                    if (m_ActiveCaptureMemo) {
                        if (const auto fpIt = m_ActiveCaptureMemo->CustomFingerprints.find(key);
                            fpIt != m_ActiveCaptureMemo->CustomFingerprints.end()) {
                            fp = fpIt->second;
                        } else {
                            fp = m_CustomProgramCache->ComputeFingerprint(key);
                            m_ActiveCaptureMemo->CustomFingerprints.emplace(key, fp);
                        }
                    } else {
                        fp = m_CustomProgramCache->ComputeFingerprint(key);
                    }
                    MixText(worldMeshAssetStamp, fp);
                    trackedCustomKeys.push_back(key);
                }
                for (const auto& property : mesh.Material.CustomProperties) {
                    MixText(stamps.MaterialStamp, property.Desc.Name);
                    MixVal(stamps.MaterialStamp, property.FloatVal, property.Vec4Val, property.IntVal, property.BoolVal);
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, property.TexturePath));
                    if (!property.TexturePath.empty()) trackedPaths.push_back(property.TexturePath);
                }
            }

            for (const auto& skin : world.Skins) {
                if ((reflector.EntityID != 0 && skin.EntityID == reflector.EntityID) ||
                    (reflector.StableUUID != UUID(0) && skin.StableUUID == reflector.StableUUID)) {
                    continue;
                }
                MixSkinCaptureIdentity(stamps.GeometryStamp, stamps.MaterialStamp, skin);
            }
            for (const auto& decal : world.Decals) {
                if ((reflector.EntityID != 0 && decal.EntityID == reflector.EntityID) ||
                    (reflector.StableUUID != UUID(0) && decal.StableUUID == reflector.StableUUID)) {
                    continue;
                }
                MixDecalCaptureIdentity(
                    stamps.GeometryStamp, stamps.MaterialStamp, worldMeshAssetStamp,
                    decal, evalPathFileTimeHash, &evalCtx, trackedPaths);
            }

            stamps.AssetStamp = assetBaseStamp;
            stamps.AssetStamp ^= worldMeshAssetStamp;
            stamps.AssetStamp *= kFNVPrime;

            if (world.SceneInstanceID != 0 && m_PlanarViewCache && m_CustomProgramCache) {
                auto& cached = m_PlanarViewCache->WorldMeshStampCache;
                cached.Valid = true;
                cached.SceneInstanceID = world.SceneInstanceID;
                cached.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
                cached.SceneRevision = world.SceneRevision;
                cached.ViewSceneRevision = world.ViewSceneRevision;
                cached.DeviceEpoch = stamps.DeviceEpoch;
                cached.SourceGeneration = sourceGeneration;
                cached.ExcludeEntityID = reflector.EntityID;
                cached.ExcludeUUID = reflector.StableUUID;
                cached.MeshCount = world.Meshes.size();
                cached.SkinCount = world.Skins.size();
                cached.DecalCount = world.Decals.size();
                cached.FastDigest = fastDigest;
                cached.MaterialPtrs.resize(world.Meshes.size());
                for (size_t i = 0; i < world.Meshes.size(); ++i) cached.MaterialPtrs[i] = world.Meshes[i].Material.RHIMaterialAsset.get();
                std::sort(trackedPaths.begin(), trackedPaths.end());
                trackedPaths.erase(std::unique(trackedPaths.begin(), trackedPaths.end()), trackedPaths.end());
                cached.AssetFileStats.clear();
                cached.AssetFileStats.reserve(trackedPaths.size());
                for (const auto& p : trackedPaths) {
                    cached.AssetFileStats.emplace_back(p, FileSystem::StatFile(FileSystem::ResolveAssetPath(PathFromUtf8(p))));
                }
                cached.CustomFingerprints.clear();
                for (const auto& key : trackedCustomKeys) {
                    if (std::none_of(cached.CustomFingerprints.begin(), cached.CustomFingerprints.end(),
                            [&](const auto& item) { return item.first == key; })) {
                        cached.CustomFingerprints.emplace_back(key, m_CustomProgramCache->ComputeFingerprint(key));
                    }
                }
                cached.GeometryStamp = stamps.GeometryStamp;
                cached.MaterialStamp = stamps.MaterialStamp;
                cached.WorldAssetStamp = worldMeshAssetStamp;
            }
        }

        stamps.CombinedStamp = kFNVOffset;
        MixVal(stamps.CombinedStamp,
            stamps.PlaneStamp,
            stamps.CameraStamp,
            stamps.SceneRevision,
            stamps.SceneInstanceID,
            stamps.SceneLifetimeEpoch,
            stamps.GeometryStamp,
            stamps.MaterialStamp,
            stamps.LightingStamp,
            stamps.AssetStamp,
            stamps.SettingsStamp,
            stamps.DeviceEpoch,
            stamps.TargetWidth,
            stamps.TargetHeight);
        if (stamps.CombinedStamp == 0) {
            stamps.CombinedStamp = 1;
        }
        return stamps;
    }


} // namespace Kite::Passes
