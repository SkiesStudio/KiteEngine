#pragma once

#include <Kite/SceneExtraction.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/PersistentGrassBendMap.hpp>
#include <Kite/ProceduralVirtualGeometryRegistry.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <entt/entity/registry.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite::Detail::SceneExtract {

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

    struct EntityExtractSlot {
        uint32_t Version = UINT32_MAX;
        uint64_t TransformEpoch = UINT64_MAX;
        uint64_t SceneTransformRevision = UINT64_MAX;
        uintptr_t NativeMeshPtr = 0;
        uintptr_t SourceMeshPtr = 0;
        uint64_t AssetPathHash = 0;
        uint32_t AssetPathLen = 0;
        glm::vec3 LocalMin{ 0.0f };
        glm::vec3 LocalMax{ 0.0f };
        bool HasValidLocalBounds = false;
        glm::mat4 RawWorldMatrix{ 1.0f };
        glm::dvec3 WorldTranslationD{ 0.0 };
        glm::dvec3 CachedViewOriginD{ 0.0 };
        double CachedMargin = -1.0;
        glm::vec3 CachedBoundsMin{ 0.0f };
        glm::vec3 CachedBoundsMax{ 0.0f };
        bool HasCachedSpatialBounds = false;
        bool Valid = false;
    };

    struct SceneExtractionMaterialCache {
        struct EntityEntry {
            MaterialHash128 Hash;
            bool FromMaterialComponent = false;
            RenderMaterialData Data;
        };
        std::unordered_map<uint32_t, EntityEntry> Entities;
        std::unordered_map<MaterialHash128, RenderMaterialData, MaterialHash128Hasher> SharedPool;
        std::vector<EntityExtractSlot> EntityExtractSlots;
    };

    MaterialHash128 ComputeEffectiveMaterialHash(const MaterialComponent& comp, const MeshInstance3D& mc);
    MaterialHash128 ComputeMeshRHIMaterialHash(const MeshInstance3D& mc);
    std::shared_ptr<SceneExtractionMaterialCache> AcquireSceneExtractionMaterialCache(const Scene& scene);
    RenderMaterialData BuildMaterialSnapshotUncached(const MaterialComponent& srcComp, const MeshInstance3D& mc);
    void ApplyLoadedMaterialToSkinSnapshot(const Material& loaded, RenderMaterialData& out);
    bool ApplyGraphMaterialToSkinSnapshot(const std::filesystem::path& resolvedPath, RenderMaterialData& out);
    RenderMaterialData BuildSkinSubmeshMaterialSnapshot(const SkeletalMeshComponent& meshComp, const std::string& matRef);

    void ResolveBatchMaterialAndHeader(RenderVFXEmitterBatch& batch,
                                       VFXEmitterHeader& header,
                                       const ParticleEmitterConfig& config,
                                       const EmitterResources& resources);
    std::shared_ptr<RHI::RHISkinnedMesh> AcquireRHISkinnedMesh(const std::shared_ptr<const SkeletalMesh>& mesh,
                                                               uint32_t lodIndex = 0u);
    void PackPaletteFromMatrices(const std::vector<glm::mat4>& matrices,
                                 std::vector<RenderPackedBoneMatrix3x4>& outPalette);
    void TransformLocalAABBToWorld(const glm::vec3& localMin,
                                   const glm::vec3& localMax,
                                   const glm::mat4& worldTransform,
                                   glm::vec3& outWorldMin,
                                   glm::vec3& outWorldMax);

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
        uint64_t AppliedUpdateSeq = 0;
        uint64_t ByteSize = 0;
        uint64_t LastUsedTick = 0;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t ArrayLayers = 1;
        ExtensionProceduralTextureFormat Format = ExtensionProceduralTextureFormat::RGBA8_UNORM;
        bool SRGB = false;
        std::shared_ptr<RHI::RHITexture> MutableTexture;
        std::shared_ptr<const RHI::RHITexture> Texture;
    };
    struct ProceduralGPUCacheState {
        std::mutex Mutex;
        uint64_t DeviceEpoch = 0;
        uint64_t Tick = 0;
        std::unordered_map<ProceduralMeshCacheKey, CachedProceduralMesh, ProceduralMeshCacheKeyHasher> Meshes;
        std::unordered_map<ProceduralTextureCacheKey, CachedProceduralTexture, ProceduralTextureCacheKeyHasher> Textures;
    };
    ProceduralGPUCacheState& GetProceduralGPUCache();
    void CopyProceduralVerticesToRHI(const std::vector<ExtensionProceduralVertex>& src,
                                     std::vector<RHI::RHIVertex3D>& dst);
    std::shared_ptr<const RHI::RHITexture> BuildProceduralRHITexture(const ExtensionProceduralTexture& desc,
                                                                     uint64_t& outBytes);
    using ResolvedProceduralTextureMap = std::unordered_map<
        ProceduralTextureCacheKey,
        std::pair<std::shared_ptr<const RHI::RHITexture>, uint64_t>,
        ProceduralTextureCacheKeyHasher>;

    struct PendingProceduralMaterialBinding {
        uint32_t MaterialIndex = UINT32_MAX;
        std::string SlotName;
        uint64_t OwnerId = 0;
        uint64_t TextureId = 0;
    };

    struct PendingProceduralMeshJob {
        ProceduralMeshCacheKey CacheKey{};
        uint64_t OwnerId = 0;
        uint64_t ProxyId = 0;
        uint64_t ContentRevision = 0;
        uint32_t MeshIndex = UINT32_MAX;
        bool IsWaterProxy = false;
        std::shared_ptr<void> CodeLease;
        std::shared_ptr<const std::vector<ExtensionProceduralVertex>> Vertices;
        std::shared_ptr<const std::vector<uint32_t>> Indices;
        std::string DebugName;
    };

    struct PendingInstancedBatchMeshJob {
        uint32_t BatchIndex = UINT32_MAX;
        ProceduralMeshCacheKey CacheKey{};
        uint64_t ContentRevision = 0;
        std::shared_ptr<void> CodeLease;
        std::shared_ptr<const std::vector<ExtensionProceduralVertex>> Vertices;
        std::shared_ptr<const std::vector<uint32_t>> Indices;
        std::string DebugName;
    };

    struct PendingTerrainClipmapTexBindings {
        uint32_t ClipmapIndex = UINT32_MAX;
        uint64_t OwnerId = 0;
        uint64_t HeightmapAtlasTexId = 0;
        uint64_t Splat0AtlasTexId = 0;
        uint64_t Splat1AtlasTexId = 0;
        uint64_t HoleMaskTexId = 0;
        uint64_t AlbedoArrayTexId = 0;
        uint64_t NormalArrayTexId = 0;
        uint64_t ORMArrayTexId = 0;
    };

    struct PendingProceduralExtractionPayload {
        uint64_t DeviceEpoch = 0;
        uint64_t CacheTick = 0;
        std::vector<ExtensionProceduralTexture> Textures;
        std::vector<PendingProceduralMaterialBinding> MaterialTextureBindings;
        std::vector<PendingProceduralMeshJob> MeshJobs;
        std::vector<PendingInstancedBatchMeshJob> InstancedBatchMeshJobs;
        std::vector<PendingTerrainClipmapTexBindings> ClipmapTextureBindings;
        std::vector<ExtensionVirtualGeometryTile> VGTiles;
        glm::dvec3 VGOriginD{ 0.0 };
        bool HasPendingSplatPool = false;
        bool HasPendingGrassBendUpload = false;
    };

    void SyncCachedProceduralTextureLocked(ProceduralGPUCacheState& gpuCache,
                                           const ExtensionProceduralTexture& pt,
                                           uint64_t cacheTick,
                                           uint64_t& inOutStagingBytes,
                                           std::shared_ptr<const RHI::RHITexture>& outTex);
    bool SyncCachedProceduralMeshLocked(ProceduralGPUCacheState& gpuCache,
                                        const ProceduralMeshCacheKey& key,
                                        uint64_t contentRevision,
                                        const std::vector<ExtensionProceduralVertex>& vertices,
                                        const std::vector<uint32_t>& indices,
                                        const std::string& debugName,
                                        uint64_t cacheTick,
                                        std::vector<RHI::RHIVertex3D>& scratchVertices,
                                        std::shared_ptr<RHI::RHIMesh>& outMesh,
                                        std::shared_ptr<const RHI::RHIMeshView>& outView);
    void ResolveProceduralMaterialRecord(
        const std::string& materialPath,
        const std::vector<ExtensionProceduralScalarOverride>& scalarOverrides,
        const std::vector<ExtensionProceduralTextureBinding>& textureBindings,
        uint64_t contentRevision,
        const ResolvedProceduralTextureMap& resolvedProcTextures,
        RenderMaterialRecord& matRec);
    void EmitResolvedVirtualGeometryTiles(
        const std::vector<ResolvedVirtualGeometryTileOutput>& resolvedTiles,
        const glm::dvec3& originD,
        const std::shared_ptr<const RHI::RHITexture>& poolSplat0,
        const std::shared_ptr<const RHI::RHITexture>& poolSplat1,
        const std::shared_ptr<const RHI::RHITexture>& poolIndir,
        uint64_t poolRev,
        const ResolvedProceduralTextureMap& resolvedProcTextures,
        RenderWorld& world);
    void UpdateTerrainClipmapVRAMGauge(const RenderWorld& world);
    void UpdateProceduralGeometryVRAMGauge(const ProceduralGPUCacheState& gpuCache);
    bool ResolvePendingProceduralResources(RenderWorld& world);
    uint32_t GetProceduralPluginGeometryDomainId();
    uint32_t GetFoliageInstancesDomainId();

    struct PersistentGrassBendState {
        std::mutex Mutex;
        PersistentGrassBendMap Map;
        float LastSceneTime = -1.0f;
        bool Initialized = false;
    };
    PersistentGrassBendState& GetPersistentGrassBendState();

    bool PassesCullingMask(const entt::registry& registry, entt::entity entity, uint32_t cullingMask);

    struct PresentationMotionResolver {
        const Scene* ScenePtr = nullptr;
        const entt::registry* Registry = nullptr;
        float PresentationAlpha = 1.0f;
        glm::dvec3 ViewOriginD{ 0.0 };
        bool ApplyOrigin = false;
        bool HasAnyRigOrSocket = true;
        bool HasTransformHistory = true;

        bool HasInterpolatedRigAncestor(entt::entity e) const;
        glm::dvec3 ResolveWorldTranslationD(entt::entity e) const;
        glm::mat4 ResolveWorld(entt::entity e, int depth = 0) const;
        void ResolveMotion(entt::entity e, glm::mat4& outCurr, glm::mat4& outPrev, bool& outHasPrev, int depth = 0) const;
    };

    const EntityExtractSlot* AcquireOrUpdateStaticEntityExtractSlot(
        const Scene& scene,
        const entt::registry& registry,
        entt::entity e,
        const TransformComponent& tc,
        const MeshInstance3D& mc,
        bool transformsUpToDate,
        SceneExtractionMaterialCache& cache);

    std::optional<RenderDDGIProbeGrid> ExtractDDGIProbeGridWithOrigin(const Scene& scene, const glm::dvec3& viewOriginD);

    void ExtractProceduralAndFoliage(const Scene& scene,
                                     const SceneExtractionOptions& options,
                                     bool isGameplayView,
                                     bool hasFrustumCullMatrix,
                                     const glm::mat4& cameraFrustumVPZO,
                                     const PresentationMotionResolver& motionResolver,
                                     RenderWorld& world);

    void ExtractSkeletalAndVFX(const Scene& scene,
                               const SceneExtractionOptions& options,
                               bool isGameplayView,
                               float presentationAlpha,
                               const PresentationMotionResolver& motionResolver,
                               RenderWorld& world);

    void ExtractDebugOverlayLines(const Scene& scene,
                                  const SceneExtractionOptions& options,
                                  RenderWorld& world);

    void ExtractDirectionalLights(const Scene& scene,
                                  bool isGameplayView,
                                  const PresentationMotionResolver& motionResolver,
                                  RenderWorld& world);

    void ExtractSkybox(const Scene& scene,
                       bool isGameplayView,
                       RenderWorld& world);

} // namespace Kite::Detail::SceneExtract
