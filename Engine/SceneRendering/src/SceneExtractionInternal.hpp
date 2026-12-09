#pragma once

#include <Kite/SceneExtraction.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/PersistentGrassBendMap.hpp>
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

    struct SceneExtractionMaterialCache {
        struct EntityEntry {
            MaterialHash128 Hash;
            bool FromMaterialComponent = false;
            RenderMaterialData Data;
        };
        std::unordered_map<uint32_t, EntityEntry> Entities;
        std::unordered_map<MaterialHash128, RenderMaterialData, MaterialHash128Hasher> SharedPool;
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

        bool HasInterpolatedRigAncestor(entt::entity e) const;
        glm::dvec3 ResolveWorldTranslationD(entt::entity e) const;
        glm::mat4 ResolveWorld(entt::entity e, int depth = 0) const;
        void ResolveMotion(entt::entity e, glm::mat4& outCurr, glm::mat4& outPrev, bool& outHasPrev, int depth = 0) const;
    };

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
