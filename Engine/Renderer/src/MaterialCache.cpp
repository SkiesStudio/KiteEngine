#include <Kite/MaterialCache.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <mutex>
#include <unordered_map>
#include <algorithm>

namespace Kite {

    static std::recursive_mutex s_CacheMutex;
    static MaterialCache::UUIDPathResolver s_UUIDPathResolver;
    static MaterialCache::PathUUIDResolver s_PathUUIDResolver;

    void MaterialCache::SetUUIDPathResolver(UUIDPathResolver resolver) {
        std::lock_guard lock(s_CacheMutex);
        s_UUIDPathResolver = std::move(resolver);
    }

    void MaterialCache::SetPathUUIDResolver(PathUUIDResolver resolver) {
        std::lock_guard lock(s_CacheMutex);
        s_PathUUIDResolver = std::move(resolver);
    }

    static std::unordered_map<std::string, std::shared_ptr<Material>> s_MaterialCacheByPath;
    static std::unordered_map<UUID, std::shared_ptr<Material>> s_MaterialCacheByUUID;

    static std::unordered_map<std::string, std::shared_ptr<RHI::RHIMaterial>> s_RHIMaterialCacheByPath;
    static std::unordered_map<UUID, std::shared_ptr<RHI::RHIMaterial>> s_RHIMaterialCacheByUUID;

    static std::string NormalizePathKey(const std::filesystem::path& path) {
        return path.lexically_normal().generic_string();
    }

    static std::filesystem::path ResolvePath(const std::filesystem::path& path) {
        if (FileSystem::Exists(path)) return path;
        auto resolved = FileSystem::ResolveAssetPath(path);
        if (FileSystem::Exists(resolved)) return resolved;
        return path;
    }

    std::shared_ptr<const Material> MaterialCache::FindLoadedMaterial(const std::filesystem::path& path) {
        if(path.empty())return nullptr;
        std::lock_guard lock(s_CacheMutex);
        const auto resolved=ResolvePath(path);
        if(!FileSystem::Exists(resolved))return nullptr;
        for(const auto& key:{NormalizePathKey(path),NormalizePathKey(resolved)}) {
            const auto found=s_MaterialCacheByPath.find(key);
            if(found==s_MaterialCacheByPath.end()||!found->second)continue;
            const auto& material=found->second;
            const auto authoredPath=FileSystem::ResolveAssetPath(material->GetFilePath());
            if(NormalizePathKey(std::filesystem::absolute(authoredPath))!=NormalizePathKey(std::filesystem::absolute(resolved)))continue;
            uint64_t identity=0;
            if(!FileSystem::ReadFileIdentity(resolved,identity)||!identity||identity!=uint64_t(material->GetHandle()))continue;
            return material;
        }
        return nullptr;
    }

    std::shared_ptr<Material> MaterialCache::GetMaterial(const std::filesystem::path& path) {
        if (path.empty()) return nullptr;
        std::lock_guard lock(s_CacheMutex);

        UUID identity = 0;
        if (s_PathUUIDResolver) {
            identity = s_PathUUIDResolver(path);
            if (identity == 0) {
                std::string key = NormalizePathKey(path);
                s_MaterialCacheByPath.erase(key);
                return nullptr;
            }
        }

        auto resolved = ResolvePath(path);
        if (!FileSystem::Exists(resolved)) {
            KITE_WARN("MaterialCache::GetMaterial: file not found: {0}", resolved.string());
            return nullptr;
        }

        if (identity == 0) {
            uint64_t id = 0;
            if (FileSystem::ReadFileIdentity(resolved, id)) {
                identity = UUID(id);
            }
        }

        std::string key = NormalizePathKey(path);
        auto it = s_MaterialCacheByPath.find(key);
        if (it != s_MaterialCacheByPath.end()) {
            if (it->second && (identity == 0 || it->second->GetHandle() == identity)) {
                return it->second;
            }
            s_MaterialCacheByPath.erase(it);
        }

        if (identity != 0) {
            auto cached = s_MaterialCacheByUUID.find(identity);
            if (cached != s_MaterialCacheByUUID.end()) {
                cached->second->SetFilePath(resolved);
                s_MaterialCacheByPath[key] = cached->second;
                return cached->second;
            }
        }

        auto mat = std::make_shared<Material>();
        if (mat->Load(resolved)) {
            if (identity != 0) mat->SetHandle(identity);

            s_MaterialCacheByPath[key] = mat;
            std::string resolvedKey = NormalizePathKey(resolved);
            if (resolvedKey != key) s_MaterialCacheByPath[resolvedKey] = mat;

            if (mat->GetHandle() != 0) {
                s_MaterialCacheByUUID[mat->GetHandle()] = mat;
            }
            return mat;
        }
        return nullptr;
    }

    std::shared_ptr<Material> MaterialCache::GetMaterial(UUID uuid) {
        if (uuid == 0) return nullptr;
        std::lock_guard lock(s_CacheMutex);

        if (s_UUIDPathResolver && s_UUIDPathResolver(uuid).empty()) {
            s_MaterialCacheByUUID.erase(uuid);
            return nullptr;
        }

        auto it = s_MaterialCacheByUUID.find(uuid);
        if (it != s_MaterialCacheByUUID.end()) return it->second;

        if (s_UUIDPathResolver) {
            auto path = s_UUIDPathResolver(uuid);
            if (!path.empty()) return GetMaterial(path);
        }
        return nullptr;
    }

    void MaterialCache::ReloadMaterial(UUID uuid) {
        if (uuid == 0) return;
        std::lock_guard lock(s_CacheMutex);

        auto it = s_MaterialCacheByUUID.find(uuid);
        if (it != s_MaterialCacheByUUID.end() && it->second) {
            ReloadMaterial(it->second->GetFilePath());
        }
    }

    void MaterialCache::ReloadMaterial(const std::filesystem::path& path) {
        if (path.empty()) return;
        std::lock_guard lock(s_CacheMutex);

        auto resolved = ResolvePath(path);
        if (!FileSystem::Exists(resolved)) return;

        uint64_t id = 0;
        FileSystem::ReadFileIdentity(resolved, id);
        UUID uuid = UUID(id);

        std::string key = NormalizePathKey(path);
        std::string resolvedKey = NormalizePathKey(resolved);

        std::shared_ptr<Material> material;
        if (auto it = s_MaterialCacheByPath.find(key); it != s_MaterialCacheByPath.end()) material = it->second;
        if (!material) {
            if (auto it = s_MaterialCacheByPath.find(resolvedKey); it != s_MaterialCacheByPath.end()) material = it->second;
        }
        if (!material && uuid != 0) {
            if (auto it = s_MaterialCacheByUUID.find(uuid); it != s_MaterialCacheByUUID.end()) material = it->second;
        }

        if (material) {
            auto replacement = std::make_shared<Material>(*material);
            if (replacement->Load(resolved)) {
                if (uuid != 0) replacement->SetHandle(uuid);
                *material = std::move(*replacement);
            }
        }

        std::shared_ptr<RHI::RHIMaterial> rhiMat;
        if (auto it = s_RHIMaterialCacheByPath.find(key); it != s_RHIMaterialCacheByPath.end()) rhiMat = it->second;
        if (!rhiMat) {
            if (auto it = s_RHIMaterialCacheByPath.find(resolvedKey); it != s_RHIMaterialCacheByPath.end()) rhiMat = it->second;
        }
        if (!rhiMat && uuid != 0) {
            if (auto it = s_RHIMaterialCacheByUUID.find(uuid); it != s_RHIMaterialCacheByUUID.end()) rhiMat = it->second;
        }

        if (rhiMat) {
            rhiMat->Load(resolved);
        }
    }

    void MaterialCache::ClearMaterialCache() {
        std::lock_guard lock(s_CacheMutex);
        s_MaterialCacheByPath.clear();
        s_MaterialCacheByUUID.clear();
    }

    std::shared_ptr<RHI::RHIMaterial> MaterialCache::GetRHIMaterial(const std::filesystem::path& path) {
        if (path.empty()) return nullptr;
        std::lock_guard lock(s_CacheMutex);

        UUID identity = 0;
        if (s_PathUUIDResolver) {
            identity = s_PathUUIDResolver(path);
            if (identity == 0) {
                std::string key = NormalizePathKey(path);
                s_RHIMaterialCacheByPath.erase(key);
                return nullptr;
            }
        }

        auto resolved = ResolvePath(path);
        if (!FileSystem::Exists(resolved)) {
            KITE_WARN("MaterialCache::GetRHIMaterial: file not found: {0}", resolved.string());
            return nullptr;
        }

        if (identity == 0) {
            uint64_t id = 0;
            if (FileSystem::ReadFileIdentity(resolved, id)) {
                identity = UUID(id);
            }
        }

        std::string key = NormalizePathKey(path);
        if (identity != 0) {
            auto cached = s_RHIMaterialCacheByUUID.find(identity);
            if (cached != s_RHIMaterialCacheByUUID.end()) {
                s_RHIMaterialCacheByPath[key] = cached->second;
                return cached->second;
            }
        }

        auto it = s_RHIMaterialCacheByPath.find(key);
        if (it != s_RHIMaterialCacheByPath.end()) {
            s_RHIMaterialCacheByPath.erase(it);
        }

        auto rhiMat = std::make_shared<RHI::RHIMaterial>();
        if (rhiMat->Load(resolved)) {
            s_RHIMaterialCacheByPath[key] = rhiMat;
            std::string resolvedKey = NormalizePathKey(resolved);
            if (resolvedKey != key) s_RHIMaterialCacheByPath[resolvedKey] = rhiMat;

            if (identity != 0) {
                s_RHIMaterialCacheByUUID[identity] = rhiMat;
            }
            return rhiMat;
        }
        return nullptr;
    }

    std::shared_ptr<RHI::RHIMaterial> MaterialCache::GetRHIMaterial(UUID uuid) {
        if (uuid == 0) return nullptr;
        std::lock_guard lock(s_CacheMutex);

        if (s_UUIDPathResolver && s_UUIDPathResolver(uuid).empty()) {
            s_RHIMaterialCacheByUUID.erase(uuid);
            return nullptr;
        }

        auto it = s_RHIMaterialCacheByUUID.find(uuid);
        if (it != s_RHIMaterialCacheByUUID.end()) return it->second;

        if (s_UUIDPathResolver) {
            auto path = s_UUIDPathResolver(uuid);
            if (!path.empty()) return GetRHIMaterial(path);
        }
        return nullptr;
    }

    void MaterialCache::ClearRHIMaterialCache() {
        std::lock_guard lock(s_CacheMutex);
        s_RHIMaterialCacheByPath.clear();
        s_RHIMaterialCacheByUUID.clear();
    }

    void MaterialCache::ClearAll() {
        ClearMaterialCache();
        ClearRHIMaterialCache();
    }

}

