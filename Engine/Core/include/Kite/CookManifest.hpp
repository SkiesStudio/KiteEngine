#pragma once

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

    // Maps (NormalizedAuthoredRef, UsageTag) -> derived/tex/<hash16>.kitetex so identical
    // source images referenced with different color spaces or profiles never collide.
    class CookManifest {
    public:
        static constexpr const char* CanonicalPackagePath = "derived/cook_manifest.txt";

        static std::string NormalizeRef(std::string_view ref);
        static std::string NormalizePathRelativeToAssets(const std::filesystem::path& path);

        void Clear();
        void AddTexture(CookManifestEntry entry);

        const CookManifestEntry* FindTexture(std::string_view authoredRef, std::string_view usageTag) const;
        std::vector<const CookManifestEntry*> FindTexturesForRef(std::string_view authoredRef) const;
        std::vector<CookManifestEntry> GetSortedEntries() const;
        bool IsEmpty() const { return m_Textures.empty(); }
        size_t Size() const { return m_Textures.size(); }

        void Serialize(std::string& outText) const;
        static bool Deserialize(std::string_view text, CookManifest& outManifest, std::string* outError = nullptr);

        static std::shared_ptr<const CookManifest> GetMounted();

    private:
        struct Key {
            std::string AuthoredRef;
            std::string UsageTag;
            auto operator<=>(const Key&) const = default;
        };
        std::map<Key, CookManifestEntry> m_Textures;
    };

} // namespace Kite
