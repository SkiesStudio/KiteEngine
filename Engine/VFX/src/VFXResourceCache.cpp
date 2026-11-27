#include <Axle/VFXResourceCache.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Path.hpp>
#include <Axle/VFXAssetCodec.hpp>
#include <algorithm>
#include <cctype>
#include <filesystem>

namespace Axle {

    namespace {
        std::string NormalizePathKeyString(const std::string& p) {
            if (p.empty()) return {};
            std::string norm = PathToUtf8(PathFromUtf8(p).lexically_normal());
            std::replace(norm.begin(), norm.end(), '\\', '/');
#ifdef _WIN32
            std::transform(norm.begin(), norm.end(), norm.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
#endif
            return norm;
        }
    } // namespace

    VFXResourceCache& VFXResourceCache::GetShared() {
        static VFXResourceCache instance;
        return instance;
    }

    size_t VFXResourceCache::GetEntryCount() const {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Entries.size();
    }

    std::string VFXResourceCache::ResolveLoadPath(UUID assetUUID, const std::string& assetPath) const {
        if (static_cast<uint64_t>(assetUUID) != 0) {
            const std::filesystem::path tracked = AssetManager::GetAssetPath(assetUUID);
            if (!tracked.empty()) {
                return PathToUtf8(tracked);
            }
        }
        if (assetPath.empty()) {
            return {};
        }
        const std::filesystem::path raw = PathFromUtf8(assetPath);
        if (FileSystem::Exists(raw)) {
            return assetPath;
        }
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(raw);
        if (FileSystem::Exists(resolved)) {
            return PathToUtf8(resolved);
        }
        return assetPath;
    }

    std::string VFXResourceCache::BuildKey(UUID assetUUID, const std::string& assetPath) const {
        if (static_cast<uint64_t>(assetUUID) != 0) {
            return "uuid:" + std::to_string(static_cast<uint64_t>(assetUUID));
        }
        return "path:" + NormalizePathKeyString(assetPath);
    }

    bool VFXResourceCache::LoadRecordFromDiskOrVFS(UUID requestedUUID,
                                                   const std::string& requestedPath,
                                                   uint32_t generation,
                                                   std::shared_ptr<VFXAssetRecord>& outRecord,
                                                   std::vector<VFXDiagnostic>* outDiagnostics) const {
        const std::string resolvedPath = ResolveLoadPath(requestedUUID, requestedPath);
        if (resolvedPath.empty()) {
            if (outDiagnostics) {
                outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "MISSING_ASSET_PATH", "",
                                           "VFX asset reference has neither a tracked UUID nor a valid path"});
            }
            return false;
        }

        ParticleEffectDefinition def;
        uint64_t loadedUUID = 0;
        std::vector<VFXDiagnostic> localDiags;
        if (!VFXAssetCodec::LoadFromFile(resolvedPath, def, &loadedUUID, &localDiags, /*requireIdentity=*/false)) {
            if (outDiagnostics) {
                outDiagnostics->insert(outDiagnostics->end(), localDiags.begin(), localDiags.end());
            }
            return false;
        }

        if (static_cast<uint64_t>(requestedUUID) != 0 && loadedUUID != 0 &&
            loadedUUID != static_cast<uint64_t>(requestedUUID)) {
            if (outDiagnostics) {
                outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "IDENTITY_MISMATCH", "",
                                           "Loaded VFX asset UUID does not match referenced UUID"});
            }
            return false;
        }

        auto rec = std::make_shared<VFXAssetRecord>();
        rec->AssetUUID = (loadedUUID != 0) ? UUID(loadedUUID) : requestedUUID;
        rec->CanonicalPath = !requestedPath.empty() ? requestedPath : resolvedPath;
        rec->SemanticHash = def.ComputeSemanticHash();
        rec->Generation = generation;
        rec->Definition = std::move(def);
        rec->Dependencies = VFXAssetCodec::EnumerateVFXDependencies(rec->Definition);
        outRecord = std::move(rec);
        return true;
    }

    std::shared_ptr<const VFXAssetRecord> VFXResourceCache::Acquire(UUID assetUUID,
                                                                    const std::string& assetPath,
                                                                    std::vector<VFXDiagnostic>* outDiagnostics) {
        std::lock_guard<std::mutex> lock(m_Mutex);

        std::string key;
        if (static_cast<uint64_t>(assetUUID) != 0) {
            auto itU = m_UuidToKey.find(static_cast<uint64_t>(assetUUID));
            if (itU != m_UuidToKey.end()) {
                key = itU->second;
            }
        }
        if (key.empty()) {
            key = BuildKey(assetUUID, assetPath);
        }

        if (auto it = m_Entries.find(key); it != m_Entries.end() && it->second) {
            ++m_CacheHits;
            return it->second;
        }

        if (static_cast<uint64_t>(assetUUID) != 0 && !assetPath.empty()) {
            const std::string pathKey = BuildKey(0, assetPath);
            if (auto it = m_Entries.find(pathKey); it != m_Entries.end() && it->second &&
                static_cast<uint64_t>(it->second->AssetUUID) == static_cast<uint64_t>(assetUUID)) {
                ++m_CacheHits;
                return it->second;
            }
        }

        ++m_CacheMisses;
        std::shared_ptr<VFXAssetRecord> loaded;
        if (!LoadRecordFromDiskOrVFS(assetUUID, assetPath, 1, loaded, outDiagnostics)) {
            ++m_LoadFailures;
            return nullptr;
        }

        const std::string storeKey = BuildKey(loaded->AssetUUID, loaded->CanonicalPath);
        m_Entries[storeKey] = loaded;
        if (!loaded->CanonicalPath.empty()) {
            m_Entries[BuildKey(0, loaded->CanonicalPath)] = loaded;
        }
        if (static_cast<uint64_t>(loaded->AssetUUID) != 0) {
            m_UuidToKey[static_cast<uint64_t>(loaded->AssetUUID)] = storeKey;
        }
        return loaded;
    }

    std::shared_ptr<const VFXAssetRecord> VFXResourceCache::Reload(UUID assetUUID,
                                                                   const std::string& assetPath,
                                                                   std::vector<VFXDiagnostic>* outDiagnostics) {
        std::lock_guard<std::mutex> lock(m_Mutex);

        std::shared_ptr<const VFXAssetRecord> existing;
        const std::string primaryKey = BuildKey(assetUUID, assetPath);
        if (auto it = m_Entries.find(primaryKey); it != m_Entries.end()) {
            existing = it->second;
        } else if (!assetPath.empty()) {
            if (auto itP = m_Entries.find(BuildKey(0, assetPath)); itP != m_Entries.end()) {
                existing = itP->second;
            }
        }

        const uint32_t nextGen = existing ? (existing->Generation + 1) : 1;
        std::shared_ptr<VFXAssetRecord> reloaded;
        if (!LoadRecordFromDiskOrVFS(assetUUID, assetPath, nextGen, reloaded, outDiagnostics)) {
            ++m_LoadFailures;
            return existing; // Retain last valid generation on failure
        }

        const std::string storeKey = BuildKey(reloaded->AssetUUID, reloaded->CanonicalPath);
        m_Entries[storeKey] = reloaded;
        if (!reloaded->CanonicalPath.empty()) {
            m_Entries[BuildKey(0, reloaded->CanonicalPath)] = reloaded;
        }
        if (static_cast<uint64_t>(reloaded->AssetUUID) != 0) {
            m_UuidToKey[static_cast<uint64_t>(reloaded->AssetUUID)] = storeKey;
        }
        return reloaded;
    }

    void VFXResourceCache::Invalidate(UUID assetUUID, const std::string& assetPath) {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (static_cast<uint64_t>(assetUUID) != 0) {
            auto itU = m_UuidToKey.find(static_cast<uint64_t>(assetUUID));
            if (itU != m_UuidToKey.end()) {
                m_Entries.erase(itU->second);
                m_UuidToKey.erase(itU);
            }
            m_Entries.erase(BuildKey(assetUUID, ""));
        }
        if (!assetPath.empty()) {
            m_Entries.erase(BuildKey(0, assetPath));
        }
    }

    void VFXResourceCache::Clear() {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Entries.clear();
        m_UuidToKey.clear();
    }

} // namespace Axle
