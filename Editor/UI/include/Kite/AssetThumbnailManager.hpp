#pragma once
#include <Kite/Types.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/GuiTextureLease.hpp>
#include <Kite/AssetSerializer.hpp>
#include <glm/glm.hpp>
#include <filesystem>
#include <future>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>
#include <memory>

namespace Kite {

    class ImGuiLayer;
    namespace RHI { class RHITexture; }

    struct AssetCachedMeta {
        std::string Name;
        size_t VertexCount = 0;
        size_t TriangleCount = 0;
        glm::vec3 BoundingSize{ 1.0f };
        glm::vec3 Center{ 0.0f };
        float MaxDimension = 1.0f;
        glm::vec4 ColorPrimary{ 0.85f, 0.88f, 0.92f, 1.0f };
        glm::vec4 ColorSecondary{ 0.65f, 0.70f, 0.76f, 1.0f };
        int PatternMode = 1;
        float TileScale = 8.0f;
        bool IsPackage = false;
        size_t SubPartCount = 1;
    };

    class AssetThumbnailManager {
    public:
        AssetThumbnailManager();
        ~AssetThumbnailManager();

        // Non-copyable
        AssetThumbnailManager(const AssetThumbnailManager&) = delete;
        AssetThumbnailManager& operator=(const AssetThumbnailManager&) = delete;

        void SetImGuiLayer(ImGuiLayer* layer);

        // Returns GPU Texture Descriptor / GL Texture ID (or 0 if pending/not available)
        uint64_t GetOrCreateThumbnail(const std::filesystem::path& path);

        // Retrieve native aspect ratio/dimensions of the loaded texture thumbnail
        glm::vec2 GetThumbnailDimensions(const std::filesystem::path& path) const;

        // Retrieve cached metadata (if already loaded/generated)
        const AssetCachedMeta* GetCachedMeta(const std::filesystem::path& path) const;

        // Clear caches now; retire GPU textures after the current UI submission.
        void Clear();

        // Invalidate and remove a specific thumbnail from cache so it re-renders
        void InvalidateThumbnail(const std::filesystem::path& path);
        static void Invalidate(const std::filesystem::path& path);
        static uint64_t GetPreview(const std::filesystem::path& path);

        // Update tick for queued thumbnail rendering (called each frame)
        void OnUpdate();
        size_t GetCachedCount() const { return m_ThumbnailCache.size(); }
        size_t GetPendingCount() const { return m_PendingQueue.size(); }

    private:
        struct PendingImageRequest {
            std::string CacheKey;
            std::filesystem::path AssetPath;
            std::filesystem::path ImagePath;
            uint64_t Generation = 0;
        };
        struct PendingImageJob {
            std::string CacheKey;
            std::filesystem::path AssetPath;
            uint64_t Generation = 0;
            std::future<ImageSourceData> Future;
        };

        void RetireTextures(std::vector<uint64_t> handles,
                            std::vector<std::shared_ptr<RHI::RHITexture>> textures);
        void PumpImageDecodeQueue();
        void DrainReadyImageJobs(size_t maxUploads);
        bool RenderThumbnail(const std::filesystem::path& path, uint64_t& outTexHandle, AssetCachedMeta& outMeta);
        uint64_t GetRevision(const std::filesystem::path& path) const;

    private:
        static AssetThumbnailManager* s_Instance;
        ImGuiLayer* m_ImGuiLayer = nullptr;
        GuiTextureRegistrar m_TextureRegistrar;
        GuiDeferredReleaser m_DeferredRelease;
        std::unordered_map<std::string, GuiTextureLease> m_GuiThumbnails;

        std::unordered_map<std::string, uint64_t> m_ThumbnailCache;
        std::unordered_map<std::string, glm::vec2> m_ThumbnailDimensions;
        std::unordered_map<std::string, std::shared_ptr<RHI::RHITexture>> m_RHIThumbnails;
        std::unordered_map<std::string, AssetCachedMeta> m_MetaCache;
        std::unordered_map<std::string, uint64_t> m_AssetRevisions;
        std::unordered_map<std::string, uint64_t> m_LastRevisionCheckFrame;
        std::unordered_map<std::string, std::vector<std::filesystem::path>> m_SourceDependencies;
        uint64_t m_FrameCounter = 0;
        uint64_t m_LastSourceGeneration = 0;
        static constexpr size_t MaxCacheEntries = 256;
        static constexpr size_t MaxConcurrentImageDecodes = 4;
        std::vector<std::filesystem::path> m_PendingQueue;
        std::unordered_set<std::string> m_PendingImageKeys;
        std::vector<PendingImageRequest> m_PendingImageQueue;
        std::vector<PendingImageJob> m_PendingImageJobs;
        uint64_t m_ImageJobGeneration = 0;

        const u32 m_ThumbnailResolution = 128;
        const size_t m_MaxGenerationsPerFrame = 6;
    };

}
