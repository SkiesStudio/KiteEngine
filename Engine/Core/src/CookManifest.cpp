#include <Kite/CookManifest.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <mutex>
#include <sstream>

namespace Kite {

    std::string CookManifest::NormalizeRef(std::string_view ref) {
        std::string out(ref);
        for (char& ch : out) {
            if (ch == '\\') ch = '/';
        }
        while (out.rfind("./", 0) == 0) out.erase(0, 2);
        while (!out.empty() && out.front() == '/') out.erase(0, 1);

        // Collapse redundant slashes and simple "./" segments
        std::string collapsed;
        collapsed.reserve(out.size());
        char prev = 0;
        for (char ch : out) {
            if (ch == '/' && prev == '/') continue;
            collapsed.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
            prev = ch;
        }
        while (collapsed.rfind("./", 0) == 0) collapsed.erase(0, 2);
        if (collapsed.rfind("assets/", 0) == 0) {
            collapsed.erase(0, 7);
        }
        return collapsed;
    }

    std::string CookManifest::NormalizePathRelativeToAssets(const std::filesystem::path& path) {
        if (path.empty()) return {};
        if (!path.is_absolute()) {
            return NormalizeRef(PathToUtf8(path.lexically_normal()));
        }
        const auto& assetRoot = FileSystem::GetAssetDirectory();
        if (!assetRoot.empty()) {
            std::error_code ec;
            auto rel = path.lexically_normal().lexically_relative(assetRoot.lexically_normal());
            if (!rel.empty() && !rel.is_absolute() && *rel.begin() != "..") {
                return NormalizeRef(PathToUtf8(rel));
            }
            const auto canonPath = std::filesystem::weakly_canonical(path, ec);
            const auto canonRoot = std::filesystem::weakly_canonical(assetRoot, ec);
            if (!ec) {
                rel = canonPath.lexically_relative(canonRoot);
                if (!rel.empty() && !rel.is_absolute() && *rel.begin() != "..") {
                    return NormalizeRef(PathToUtf8(rel));
                }
            }
        }
        return NormalizeRef(PathToUtf8(path.lexically_normal()));
    }

    void CookManifest::Clear() {
        m_Textures.clear();
        m_PhysicsShapes.clear();
    }

    void CookManifest::AddTexture(CookManifestEntry entry) {
        entry.AuthoredRef = NormalizeRef(entry.AuthoredRef);
        for (char& ch : entry.DerivedPath) {
            if (ch == '\\') ch = '/';
        }
        Key key{ entry.AuthoredRef, entry.UsageTag };
        m_Textures[std::move(key)] = std::move(entry);
    }

    const CookManifestEntry* CookManifest::FindTexture(std::string_view authoredRef, std::string_view usageTag) const {
        const std::string norm = NormalizeRef(authoredRef);
        const auto it = m_Textures.find(Key{ norm, std::string(usageTag) });
        return it != m_Textures.end() ? &it->second : nullptr;
    }

    std::vector<const CookManifestEntry*> CookManifest::FindTexturesForRef(std::string_view authoredRef) const {
        const std::string norm = NormalizeRef(authoredRef);
        std::vector<const CookManifestEntry*> out;
        auto it = m_Textures.lower_bound(Key{ norm, std::string{} });
        for (; it != m_Textures.end() && it->first.AuthoredRef == norm; ++it) {
            out.push_back(&it->second);
        }
        return out;
    }

    std::vector<CookManifestEntry> CookManifest::GetSortedEntries() const {
        std::vector<CookManifestEntry> entries;
        entries.reserve(m_Textures.size());
        for (const auto& [k, v] : m_Textures) {
            entries.push_back(v);
        }
        return entries;
    }

    void CookManifest::AddPhysicsShape(CookPhysicsShapeManifestEntry entry) {
        entry.AuthoredMeshRef = NormalizeRef(entry.AuthoredMeshRef);
        Key k{ entry.AuthoredMeshRef, entry.ShapeKindTag };
        m_PhysicsShapes.insert_or_assign(std::move(k), std::move(entry));
    }

    const CookPhysicsShapeManifestEntry* CookManifest::FindPhysicsShape(std::string_view authoredMeshRef,
                                                                        std::string_view shapeKindTag) const {
        const Key k{ NormalizeRef(authoredMeshRef), std::string(shapeKindTag) };
        const auto it = m_PhysicsShapes.find(k);
        return (it != m_PhysicsShapes.end()) ? &it->second : nullptr;
    }

    std::vector<CookPhysicsShapeManifestEntry> CookManifest::GetSortedPhysicsEntries() const {
        std::vector<CookPhysicsShapeManifestEntry> entries;
        entries.reserve(m_PhysicsShapes.size());
        for (const auto& [k, v] : m_PhysicsShapes) {
            (void)k;
            entries.push_back(v);
        }
        return entries;
    }

    void CookManifest::Serialize(std::string& outText) const {
        std::ostringstream oss;
        oss << "KITE_COOK_MANIFEST 1\n";
        for (const auto& [k, entry] : m_Textures) {
            (void)k;
            oss << entry.AuthoredRef << '\t'
                << entry.UsageTag << '\t'
                << entry.DerivedPath << '\t'
                << entry.PixelFormat << '\t'
                << entry.Width << '\t'
                << entry.Height << '\t'
                << entry.MipCount << '\t'
                << entry.SourceRevision << '\n';
        }
        for (const auto& [k, phys] : m_PhysicsShapes) {
            (void)k;
            oss << "PHYS\t"
                << phys.AuthoredMeshRef << '\t'
                << phys.ShapeKindTag << '\t'
                << phys.DerivedPath << '\t'
                << phys.JoltVersion << '\t'
                << phys.JoltFeatures << '\t'
                << phys.TriangleOrVertexCount << '\t'
                << phys.SourceRevision << '\n';
        }
        outText = oss.str();
    }

    bool CookManifest::Deserialize(std::string_view text, CookManifest& outManifest, std::string* outError) {
        CookManifest candidate;
        size_t pos = 0;
        bool sawHeader = false;
        while (pos < text.size()) {
            size_t eol = text.find('\n', pos);
            if (eol == std::string_view::npos) eol = text.size();
            std::string_view line = text.substr(pos, eol - pos);
            pos = eol + 1;
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (line.empty()) continue;

            if (!sawHeader) {
                if (line != "KITE_COOK_MANIFEST 1") {
                    if (outError) *outError = "Invalid CookManifest header";
                    return false;
                }
                sawHeader = true;
                continue;
            }

            std::string_view fields[8];
            size_t fieldIdx = 0;
            size_t start = 0;
            while (fieldIdx < 8) {
                const size_t tab = line.find('\t', start);
                if (tab == std::string_view::npos) {
                    fields[fieldIdx++] = line.substr(start);
                    break;
                }
                fields[fieldIdx++] = line.substr(start, tab - start);
                start = tab + 1;
            }
            if (fieldIdx != 8 || fields[0].empty() || fields[1].empty() || fields[2].empty()) {
                if (outError) *outError = "Malformed CookManifest entry line";
                return false;
            }

            auto parseU32 = [](std::string_view s, uint32_t& v) {
                const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
                return ec == std::errc{} && ptr == s.data() + s.size();
            };
            auto parseU64 = [](std::string_view s, uint64_t& v) {
                const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
                return ec == std::errc{} && ptr == s.data() + s.size();
            };

            if (fields[0] == "PHYS") {
                if (fields[3].empty()) {
                    if (outError) *outError = "Malformed CookManifest PHYS entry line";
                    return false;
                }
                CookPhysicsShapeManifestEntry phys;
                phys.AuthoredMeshRef = std::string(fields[1]);
                phys.ShapeKindTag = std::string(fields[2]);
                phys.DerivedPath = std::string(fields[3]);
                if (!parseU32(fields[4], phys.JoltVersion) ||
                    !parseU32(fields[5], phys.JoltFeatures) ||
                    !parseU32(fields[6], phys.TriangleOrVertexCount) ||
                    !parseU64(fields[7], phys.SourceRevision)) {
                    if (outError) *outError = "Invalid numeric field in CookManifest PHYS entry";
                    return false;
                }
                candidate.AddPhysicsShape(std::move(phys));
                continue;
            }

            CookManifestEntry entry;
            entry.AuthoredRef = std::string(fields[0]);
            entry.UsageTag = std::string(fields[1]);
            entry.DerivedPath = std::string(fields[2]);
            entry.PixelFormat = std::string(fields[3]);
            if (!parseU32(fields[4], entry.Width) ||
                !parseU32(fields[5], entry.Height) ||
                !parseU32(fields[6], entry.MipCount) ||
                !parseU64(fields[7], entry.SourceRevision)) {
                if (outError) *outError = "Invalid numeric field in CookManifest";
                return false;
            }
            candidate.AddTexture(std::move(entry));
        }

        if (!sawHeader) {
            if (outError) *outError = "Empty CookManifest missing header";
            return false;
        }
        outManifest = std::move(candidate);
        return true;
    }

    std::shared_ptr<const CookManifest> CookManifest::GetMounted() {
        static std::mutex mutex;
        static uint64_t cachedGeneration = 0;
        static std::shared_ptr<const CookManifest> cachedManifest;

        const uint64_t gen = FileSystem::GetSourceGeneration();
        std::lock_guard<std::mutex> lock(mutex);
        if (cachedGeneration == gen) {
            return cachedManifest;
        }

        cachedGeneration = gen;
        cachedManifest.reset();

        const Package* pkg = FileSystem::GetMountedPackage();
        if (!pkg || !pkg->IsOpen()) {
            return nullptr;
        }
        const PackageEntry* entry = pkg->GetEntry(CanonicalPackagePath);
        if (!entry) {
            return nullptr;
        }
        const std::vector<uint8_t> bytes = pkg->ReadEntry(*entry);
        if (bytes.empty()) {
            return nullptr;
        }
        auto parsed = std::make_shared<CookManifest>();
        const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (!Deserialize(text, *parsed)) {
            return nullptr;
        }
        cachedManifest = std::move(parsed);
        return cachedManifest;
    }

} // namespace Kite
