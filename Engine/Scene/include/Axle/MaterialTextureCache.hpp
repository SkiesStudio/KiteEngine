#pragma once
#include <Axle/RHI/RHITexture.hpp>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Axle {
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

        std::shared_ptr<RHI::RHITexture> Get(const std::string& path, bool color, std::string* diagnostic = nullptr);
        void SetActiveTargetId(std::string targetId) { m_ActiveTargetId = std::move(targetId); }
        const std::string& GetActiveTargetId() const { return m_ActiveTargetId; }
        void Clear() {
            m_Entries.clear();
            m_WarnedSelfSampleTargets.clear();
        }
    private:
        struct Entry {
            std::filesystem::file_time_type Modified{};
            std::shared_ptr<RHI::RHITexture> Texture;
        };
        std::unordered_map<std::string, Entry> m_Entries;
        std::string m_ActiveTargetId;
        std::unordered_set<std::string> m_WarnedSelfSampleTargets;
    };
}
