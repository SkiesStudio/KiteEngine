#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/AssetMetadata.hpp>
#include <Kite/BuiltinMesh.hpp>
#include <filesystem>
#include <unordered_map>
#include <vector>
#include <mutex>
#include <memory>
#include <string>

namespace Kite {

    class AssetManager {
    public:
        KITE_API static void Init(const std::filesystem::path& assetDirectory);
        KITE_API static void Shutdown();

        // Rebuilds a read-only in-memory index from embedded native IDs and raw paths.
        KITE_API static void Sync(const std::filesystem::path& directory = {});

        // Explicitly identifies a newly authored native document; raw resources retain path identity.
        KITE_API static AssetMetadata GetOrCreateMetadata(const std::filesystem::path& assetPath);

        // Fast Lookups
        KITE_API static UUID GetAssetUUID(const std::filesystem::path& assetPath);
        KITE_API static std::filesystem::path GetAssetPath(UUID uuid); // Returns absolute/resolved path
        KITE_API static std::filesystem::path GetRelativeAssetPath(UUID uuid);
        KITE_API static AssetType GetAssetType(UUID uuid);
        KITE_API static AssetType GetAssetType(const std::filesystem::path& assetPath);

        KITE_API static const AssetMetadata* GetMetadata(UUID uuid);
        KITE_API static const AssetMetadata* GetMetadata(const std::filesystem::path& assetPath);

        KITE_API static bool HasAsset(UUID uuid);
        KITE_API static bool HasAsset(const std::filesystem::path& assetPath);

        // Builtin asset primitives
        KITE_API static bool IsBuiltin(const std::filesystem::path& assetPath);
        KITE_API static bool IsBuiltin(UUID uuid);

        // Reference tracking & diagnostics
        KITE_API static void TrackReferencedAsset(UUID uuid, const std::filesystem::path& expectedPath = {});
        KITE_API static bool IsAssetReferenced(UUID uuid);
        KITE_API static std::vector<AssetDiagnostic> GetDiagnostics();
        KITE_API static void ClearDiagnostics();
        KITE_API static bool HasDiagnostics();
        KITE_API static bool HasDiagnosticErrors();
        KITE_API static void ReportDiagnostic(AssetDiagnostic::Level severity, const std::string& message, const std::filesystem::path& path = {}, UUID uuid = 0);

        // Explicit validation/reindex of an externally moved native file
        KITE_API static bool RelinkAsset(UUID uuid, const std::filesystem::path& newPath, std::string* outError = nullptr);

        // Explicit Relocation versus Copy
        // Relocation (move/rename) preserves the existing UUID and updates the in-memory discovery index
        KITE_API static bool RelocateAsset(const std::filesystem::path& oldPath, const std::filesystem::path& newPath, std::string* outError = nullptr);

        // Copy duplicates the asset and allocates a brand-new distinct UUID embedded in the copied native file (raw copies remain path-addressed)
        KITE_API static bool CopyAsset(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, std::string* outError = nullptr);

        // File lifecycle events
        KITE_API static void OnAssetRenamed(const std::filesystem::path& oldPath, const std::filesystem::path& newPath);
        KITE_API static void OnAssetDeleted(const std::filesystem::path& assetPath);

        // In-memory discovery queries
        KITE_API static size_t GetAssetCount();
        KITE_API static const std::filesystem::path& GetAssetDirectory();
        KITE_API static void SetAssetDirectory(const std::filesystem::path& dir);
        KITE_API static std::filesystem::path GetReferencePath(const std::filesystem::path& assetPath);
        KITE_API static bool RelinkPathReferences(const std::filesystem::path& oldPath, const std::filesystem::path& newPath, std::string* error = nullptr);

    private:
        KITE_API static std::string NormalizePathKey(const std::filesystem::path& path);
        KITE_API static AssetMetadata GetBuiltinMetadata(const std::filesystem::path& assetPath);
        KITE_API static AssetMetadata GetBuiltinMetadata(UUID uuid);

    private:
        static std::filesystem::path s_AssetDirectory;
        static std::unordered_map<UUID, AssetMetadata> s_Assets;
        static std::unordered_map<std::string, UUID> s_PathToUUID;
        static std::unordered_map<std::string, AssetMetadata> s_MetadataByPath;
        static std::unordered_map<UUID, std::filesystem::path> s_ReferencedAssets;
        static std::vector<AssetDiagnostic> s_Diagnostics;

        static std::recursive_mutex s_AssetMutex;
        static bool s_Initialized;
    };

}
