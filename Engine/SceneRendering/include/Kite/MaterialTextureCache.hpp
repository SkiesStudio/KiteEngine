#pragma once
#include <Kite/Export.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Kite {
    // Owned by the renderer, so textures are released before the RHI device.
    // Color maps use sRGB views; normal/ORM/roughness/metallic/AO maps stay linear.
    class MaterialTextureCache {
    public:
        class ScopedActiveTarget {
        public:
            ScopedActiveTarget(MaterialTextureCache& cache, std::string targetId)
                : m_Cache(&cache), m_Previous(cache.GetActiveTargetId()) {
                m_Cache->SetActiveTargetId(std::move(targetId));
            }
            ~ScopedActiveTarget() {
                if (m_Cache) m_Cache->SetActiveTargetId(std::move(m_Previous));
            }
            ScopedActiveTarget(const ScopedActiveTarget&) = delete;
            ScopedActiveTarget& operator=(const ScopedActiveTarget&) = delete;
        private:
            MaterialTextureCache* m_Cache = nullptr;
            std::string m_Previous;
        };

        KITE_API void BeginFrame() noexcept;
        KITE_API std::shared_ptr<RHI::RHITexture> Get(const std::string& path, bool color, std::string* diagnostic = nullptr);
        void SetActiveTargetId(std::string targetId) { m_ActiveTargetId = std::move(targetId); }
        const std::string& GetActiveTargetId() const { return m_ActiveTargetId; }
        KITE_API void Clear();

        uint64_t GetFastPathHits() const noexcept { return m_FastPathHits; }
        uint64_t GetDecodeMisses() const noexcept { return m_DecodeMisses; }
        KITE_API void ResetStats() noexcept;

    private:
        struct LookupKey {
            std::string_view Path;
            bool Color = false;
        };
        struct StoredKey {
            std::string Path;
            bool Color = false;
        };
        struct KeyHash {
            using is_transparent = void;
            size_t operator()(const LookupKey& k) const noexcept {
                const size_t h = std::hash<std::string_view>{}(k.Path);
                return h ^ (k.Color ? 0x9e3779b97f4a7c15ull : 0x517cc1b727220a95ull);
            }
            size_t operator()(const StoredKey& k) const noexcept {
                return (*this)(LookupKey{ k.Path, k.Color });
            }
        };
        struct KeyEqual {
            using is_transparent = void;
            bool operator()(const StoredKey& a, const StoredKey& b) const noexcept {
                return a.Color == b.Color && a.Path == b.Path;
            }
            bool operator()(const StoredKey& a, const LookupKey& b) const noexcept {
                return a.Color == b.Color && a.Path == b.Path;
            }
            bool operator()(const LookupKey& a, const StoredKey& b) const noexcept {
                return a.Color == b.Color && a.Path == b.Path;
            }
        };

        struct Entry {
            uint64_t SourceGeneration = 0ull;
            uint64_t ContentRevision = 0ull;
            uint64_t DeviceEpoch = 0ull;
            uint64_t LastCheckedFrame = 0ull;
            std::filesystem::path ResolvedPath;
            std::filesystem::path SourcePath;
            FileSystem::FileStatResult ResolvedStat{};
            FileSystem::FileStatResult SourceStat{};
            std::shared_ptr<RHI::RHITexture> Texture;
            std::string LastDiagnostic;
        };
        std::unordered_map<StoredKey, Entry, KeyHash, KeyEqual> m_Entries;
        std::string m_ActiveTargetId;
        std::unordered_set<std::string> m_WarnedSelfSampleTargets;
        uint64_t m_FrameCounter = 0ull;
        uint64_t m_FastPathHits = 0ull;
        uint64_t m_DecodeMisses = 0ull;
    };
}
