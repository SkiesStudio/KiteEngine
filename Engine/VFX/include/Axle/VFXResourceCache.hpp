#pragma once

#include <Axle/ParticleEffectDefinition.hpp>
#include <Axle/ParticleEffectSerializer.hpp>
#include <Axle/UUID.hpp>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Axle {

    struct VFXAssetRecord {
        UUID AssetUUID = 0;
        std::string CanonicalPath;
        uint64_t SemanticHash = 0;
        uint32_t Generation = 1;
        ParticleEffectDefinition Definition;
        std::vector<VFXAssetDependency> Dependencies;
    };

    class VFXResourceCache {
    public:
        VFXResourceCache() = default;
        ~VFXResourceCache() = default;

        VFXResourceCache(const VFXResourceCache&) = delete;
        VFXResourceCache& operator=(const VFXResourceCache&) = delete;

        // Acquires an immutable flyweight VFXAssetRecord via VFS/disk. Returns nullptr on failure (no inline fallback).
        std::shared_ptr<const VFXAssetRecord> Acquire(UUID assetUUID,
                                                      const std::string& assetPath,
                                                      std::vector<VFXDiagnostic>* outDiagnostics = nullptr);

        // Reloads an asset; replaces with Generation+1 if valid, or retains previous valid generation on error.
        std::shared_ptr<const VFXAssetRecord> Reload(UUID assetUUID,
                                                     const std::string& assetPath,
                                                     std::vector<VFXDiagnostic>* outDiagnostics = nullptr);

        void Invalidate(UUID assetUUID, const std::string& assetPath = "");
        void Clear();

        static VFXResourceCache& GetShared();

        uint64_t GetCacheHits() const { return m_CacheHits; }
        uint64_t GetCacheMisses() const { return m_CacheMisses; }
        uint64_t GetLoadFailures() const { return m_LoadFailures; }
        size_t GetEntryCount() const;

    private:
        std::string BuildKey(UUID assetUUID, const std::string& assetPath) const;
        std::string ResolveLoadPath(UUID assetUUID, const std::string& assetPath) const;
        bool LoadRecordFromDiskOrVFS(UUID requestedUUID,
                                     const std::string& requestedPath,
                                     uint32_t generation,
                                     std::shared_ptr<VFXAssetRecord>& outRecord,
                                     std::vector<VFXDiagnostic>* outDiagnostics) const;

        mutable std::mutex m_Mutex;
        std::unordered_map<std::string, std::shared_ptr<const VFXAssetRecord>> m_Entries;
        std::unordered_map<uint64_t, std::string> m_UuidToKey;
        uint64_t m_CacheHits = 0;
        uint64_t m_CacheMisses = 0;
        uint64_t m_LoadFailures = 0;
    };

} // namespace Axle
