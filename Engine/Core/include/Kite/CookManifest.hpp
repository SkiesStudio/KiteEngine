#pragma once
#include <Kite/Export.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct CookManifestEntry {
        std::string AuthoredRef;
        std::string UsageTag;
        std::string DerivedPath;
        std::string PixelFormat;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t MipCount = 0;
        uint64_t SourceRevision = 0;
    };

    struct CookPhysicsShapeManifestEntry {
        std::string AuthoredMeshRef;
        std::string ShapeKindTag; // "Mesh" or "ConvexHull"
        std::string DerivedPath;  // e.g. "derived/phys/<hash16>.kitephys"
        uint32_t JoltVersion = 0;
        uint32_t JoltFeatures = 0;
        uint32_t TriangleOrVertexCount = 0;
        uint64_t SourceRevision = 0;
    };

    // Maps (NormalizedAuthoredRef, UsageTag) -> derived/tex/<hash16>.kitetex and
    // (NormalizedAuthoredMeshRef, ShapeKindTag) -> derived/phys/<hash16>.kitephys.
    class CookManifest {
    public:
        static constexpr const char* CanonicalPackagePath = "derived/cook_manifest.txt";

        KITE_API static std::string NormalizeRef(std::string_view ref);
        KITE_API static std::string NormalizePathRelativeToAssets(const std::filesystem::path& path);

        KITE_API void Clear();
        KITE_API void AddTexture(CookManifestEntry entry);
        KITE_API void AddPhysicsShape(CookPhysicsShapeManifestEntry entry);

        KITE_API const CookManifestEntry* FindTexture(std::string_view authoredRef, std::string_view usageTag) const;
        KITE_API std::vector<const CookManifestEntry*> FindTexturesForRef(std::string_view authoredRef) const;
        KITE_API std::vector<CookManifestEntry> GetSortedEntries() const;

        KITE_API const CookPhysicsShapeManifestEntry* FindPhysicsShape(std::string_view authoredMeshRef,
                                                              std::string_view shapeKindTag) const;
        KITE_API std::vector<CookPhysicsShapeManifestEntry> GetSortedPhysicsEntries() const;

        bool IsEmpty() const { return m_Textures.empty() && m_PhysicsShapes.empty(); }
        size_t Size() const { return m_Textures.size() + m_PhysicsShapes.size(); }

        KITE_API void Serialize(std::string& outText) const;
        KITE_API static bool Deserialize(std::string_view text, CookManifest& outManifest, std::string* outError = nullptr);

        KITE_API static std::shared_ptr<const CookManifest> GetMounted();

    private:
        struct Key {
            std::string AuthoredRef;
            std::string UsageTag;
            auto operator<=>(const Key&) const = default;
        };
        std::map<Key, CookManifestEntry> m_Textures;
        std::map<Key, CookPhysicsShapeManifestEntry> m_PhysicsShapes;
    };

} // namespace Kite
