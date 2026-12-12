#include <Kite/MaterialParameterCollection.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/UUID.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <unordered_set>

namespace Kite {
namespace {

    bool SetDiag(std::string* outError, std::string msg) {
        if (outError) {
            *outError = std::move(msg);
        }
        return false;
    }

    std::string FormatFloat(float v) {
        std::ostringstream ss;
        ss.imbue(std::locale::classic());
        ss << std::setprecision(7) << v;
        std::string s = ss.str();
        if (s == "-0") {
            s = "0";
        }
        return s;
    }

    bool IsFiniteVec4(const glm::vec4& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
    }

    std::string StripOptionalFileIdentity(std::string_view source) {
        if (source.rfind("# KiteFileIdentity:", 0) == 0) {
            const auto nl = source.find('\n');
            if (nl == std::string_view::npos) {
                return {};
            }
            return std::string(source.substr(nl + 1));
        }
        return std::string(source);
    }

    uint64_t ReadOptionalFileIdentity(std::string_view source) {
        if (source.rfind("# KiteFileIdentity:", 0) != 0) {
            return 0ull;
        }
        const auto nl = source.find('\n');
        const std::string_view line = (nl == std::string_view::npos) ? source : source.substr(0, nl);
        std::string copy(line.substr(std::string_view("# KiteFileIdentity:").size()));
        std::istringstream iss(copy);
        uint32_t ver = 0u;
        uint64_t id = 0ull;
        if (iss >> ver >> id) {
            return id;
        }
        return 0ull;
    }

    bool ValidateDocument(const MaterialParameterCollectionDocument& doc, std::string* outError) {
        if (doc.SlotIndex >= kMaxMaterialCollectionSlots) {
            return SetDiag(outError, "MaterialParameterCollection slotIndex must be < 4");
        }
        if (doc.Scalars.size() > kMaxMaterialCollectionScalars) {
            return SetDiag(outError, "MaterialParameterCollection supports at most 32 scalar parameters");
        }
        if (doc.Vectors.size() > kMaxMaterialCollectionVectors) {
            return SetDiag(outError, "MaterialParameterCollection supports at most 32 vector parameters");
        }
        std::unordered_set<std::string> scalarNames;
        for (const auto& s : doc.Scalars) {
            if (s.Name.empty()) {
                return SetDiag(outError, "MaterialParameterCollection scalar parameter name must not be empty");
            }
            if (!std::isfinite(s.DefaultValue)) {
                return SetDiag(outError, "MaterialParameterCollection scalar '" + s.Name + "' must be finite");
            }
            if (!scalarNames.insert(s.Name).second) {
                return SetDiag(outError, "Duplicate scalar parameter '" + s.Name + "' in MaterialParameterCollection");
            }
        }
        std::unordered_set<std::string> vectorNames;
        for (const auto& v : doc.Vectors) {
            if (v.Name.empty()) {
                return SetDiag(outError, "MaterialParameterCollection vector parameter name must not be empty");
            }
            if (!IsFiniteVec4(v.DefaultValue)) {
                return SetDiag(outError, "MaterialParameterCollection vector '" + v.Name + "' must be finite");
            }
            if (!vectorNames.insert(v.Name).second) {
                return SetDiag(outError, "Duplicate vector parameter '" + v.Name + "' in MaterialParameterCollection");
            }
        }
        return true;
    }

} // namespace

    std::optional<uint32_t> MaterialParameterCollectionDocument::FindScalarIndex(std::string_view paramName) const {
        for (uint32_t i = 0u; i < static_cast<uint32_t>(Scalars.size()) && i < kMaxMaterialCollectionScalars; ++i) {
            if (Scalars[i].Name == paramName) {
                return i;
            }
        }
        return std::nullopt;
    }

    std::optional<uint32_t> MaterialParameterCollectionDocument::FindVectorIndex(std::string_view paramName) const {
        for (uint32_t i = 0u; i < static_cast<uint32_t>(Vectors.size()) && i < kMaxMaterialCollectionVectors; ++i) {
            if (Vectors[i].Name == paramName) {
                return i;
            }
        }
        return std::nullopt;
    }

    MaterialCollectionGPUSlot MaterialParameterCollectionDocument::PackDefaults() const {
        MaterialCollectionGPUSlot slot{};
        const uint32_t scalarCount = std::min<uint32_t>(static_cast<uint32_t>(Scalars.size()), kMaxMaterialCollectionScalars);
        for (uint32_t i = 0u; i < scalarCount; ++i) {
            const uint32_t vecIdx = i / 4u;
            const uint32_t compIdx = i % 4u;
            slot.Scalars[vecIdx][static_cast<glm::length_t>(compIdx)] = Scalars[i].DefaultValue;
        }
        const uint32_t vectorCount = std::min<uint32_t>(static_cast<uint32_t>(Vectors.size()), kMaxMaterialCollectionVectors);
        for (uint32_t i = 0u; i < vectorCount; ++i) {
            slot.Vectors[i] = Vectors[i].DefaultValue;
        }
        return slot;
    }

    MaterialParameterCollectionDocument MaterialParameterCollectionCodec::Create(std::string name, uint32_t slotIndex) {
        MaterialParameterCollectionDocument doc{};
        doc.Identity = static_cast<uint64_t>(UUID());
        doc.Name = name.empty() ? "NewMaterialParameterCollection" : std::move(name);
        doc.SlotIndex = std::min(slotIndex, kMaxMaterialCollectionSlots - 1u);
        return doc;
    }

    std::string MaterialParameterCollectionCodec::Serialize(const MaterialParameterCollectionDocument& doc) {
        const uint64_t id = (doc.Identity != 0ull) ? doc.Identity : static_cast<uint64_t>(UUID());
        const uint32_t clampedSlot = std::min(doc.SlotIndex, kMaxMaterialCollectionSlots - 1u);
        std::ostringstream ss;
        ss.imbue(std::locale::classic());
        ss << "# KiteFileIdentity: 1 " << id << "\n"
           << "MaterialParameterCollection {\n"
           << "  name: " << AssetDSL::QuoteString(doc.Name.empty() ? "NewMaterialParameterCollection" : doc.Name) << "\n"
           << "  slotIndex: " << clampedSlot << "\n";
        const size_t scalarCount = std::min<size_t>(doc.Scalars.size(), kMaxMaterialCollectionScalars);
        for (size_t i = 0u; i < scalarCount; ++i) {
            ss << "  Scalar {\n"
               << "    name: " << AssetDSL::QuoteString(doc.Scalars[i].Name) << "\n"
               << "    value: " << FormatFloat(doc.Scalars[i].DefaultValue) << "\n"
               << "  }\n";
        }
        const size_t vectorCount = std::min<size_t>(doc.Vectors.size(), kMaxMaterialCollectionVectors);
        for (size_t i = 0u; i < vectorCount; ++i) {
            const glm::vec4& v = doc.Vectors[i].DefaultValue;
            ss << "  Vector {\n"
               << "    name: " << AssetDSL::QuoteString(doc.Vectors[i].Name) << "\n"
               << "    value: [" << FormatFloat(v.x) << ", " << FormatFloat(v.y) << ", "
               << FormatFloat(v.z) << ", " << FormatFloat(v.w) << "]\n"
               << "  }\n";
        }
        ss << "}\n";
        return ss.str();
    }

    bool MaterialParameterCollectionCodec::Parse(std::string_view source,
                                                 MaterialParameterCollectionDocument& outDoc,
                                                 std::string* outError) {
        AssetDocument dslDoc{};
        std::string dslErr;
        if (!AssetDSL::ParseSource(StripOptionalFileIdentity(source), dslDoc, &dslErr) || !dslDoc.Root) {
            return SetDiag(outError, dslErr.empty() ? "Failed to parse MaterialParameterCollection DSL" : dslErr);
        }
        if (dslDoc.Kind != AssetKind::MaterialParameterCollection) {
            return SetDiag(outError, "Expected MaterialParameterCollection root asset block");
        }

        MaterialParameterCollectionDocument parsed{};
        parsed.Identity = ReadOptionalFileIdentity(source);
        parsed.Name = dslDoc.Root->GetString("name", "NewMaterialParameterCollection");
        parsed.SlotIndex = dslDoc.Root->GetUInt("slotIndex", 0u);

        for (const auto& child : dslDoc.Root->Children) {
            if (!child) continue;
            if (child->Type == "Scalar") {
                MaterialCollectionScalarParam s{};
                s.Name = child->GetString("name");
                s.DefaultValue = child->GetFloat("value", 0.0f);
                parsed.Scalars.push_back(std::move(s));
            } else if (child->Type == "Vector") {
                MaterialCollectionVectorParam v{};
                v.Name = child->GetString("name");
                v.DefaultValue = child->GetVec4("value", glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
                parsed.Vectors.push_back(std::move(v));
            }
        }

        if (!ValidateDocument(parsed, outError)) {
            return false;
        }
        outDoc = std::move(parsed);
        return true;
    }

    bool MaterialParameterCollectionCodec::Load(const std::filesystem::path& filepath,
                                                MaterialParameterCollectionDocument& outDoc,
                                                std::string* outError) {
        const std::string text = FileSystem::ReadTextFile(filepath);
        if (text.empty()) {
            return SetDiag(outError, "Unable to read MaterialParameterCollection file: " + PathToUtf8(filepath));
        }
        return Parse(text, outDoc, outError);
    }

    bool MaterialParameterCollectionCodec::Save(const std::filesystem::path& filepath,
                                                const MaterialParameterCollectionDocument& doc,
                                                std::string* outError) {
        if (!ValidateDocument(doc, outError)) {
            return false;
        }
        MaterialParameterCollectionDocument stamped = doc;
        if (stamped.Identity == 0ull) {
            stamped.Identity = static_cast<uint64_t>(UUID());
        }
        return FileSystem::WriteIdentifiedTextFile(filepath, Serialize(stamped), outError);
    }

    // -------------------------------------------------------------------------
    // MaterialParameterCollectionRegistry
    // -------------------------------------------------------------------------

    MaterialParameterCollectionRegistry& MaterialParameterCollectionRegistry::Get() {
        static MaterialParameterCollectionRegistry instance;
        return instance;
    }

    std::string MaterialParameterCollectionRegistry::NormalizeCollectionKey(std::string_view rawPath) const {
        std::string s(rawPath);
        std::replace(s.begin(), s.end(), '\\', '/');
        while (s.size() >= 2u && s[0] == '.' && s[1] == '/') {
            s.erase(0, 2u);
        }
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return s;
    }

    bool MaterialParameterCollectionRegistry::RegisterOrLoad(std::string_view vfsPath,
                                                             uint32_t* outSlot,
                                                             std::string* outError) {
        std::string key = NormalizeCollectionKey(vfsPath);
        if (key.empty()) {
            return SetDiag(outError, "Collection path is empty");
        }
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            if (auto it = m_CollectionsByKey.find(key); it != m_CollectionsByKey.end()) {
                if (outSlot) *outSlot = it->second.SlotIndex;
                return true;
            }
        }
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(std::string(vfsPath)));
        MaterialParameterCollectionDocument doc{};
        if (!MaterialParameterCollectionCodec::Load(resolved, doc, outError)) {
            return false;
        }
        if (outSlot) {
            *outSlot = doc.SlotIndex;
        }
        return RegisterDocument(vfsPath, doc, outError);
    }

    bool MaterialParameterCollectionRegistry::RegisterDocument(std::string_view canonicalKey,
                                                               const MaterialParameterCollectionDocument& doc,
                                                               std::string* outError) {
        if (!ValidateDocument(doc, outError)) {
            return false;
        }
        const std::string key = NormalizeCollectionKey(canonicalKey);
        if (key.empty()) {
            return SetDiag(outError, "Collection key is empty");
        }
        RegisteredCollection entry{};
        entry.CanonicalKey = key;
        entry.SlotIndex = doc.SlotIndex;
        for (uint32_t i = 0u; i < static_cast<uint32_t>(doc.Scalars.size()); ++i) {
            entry.ScalarIndices.emplace(doc.Scalars[i].Name, i);
        }
        for (uint32_t i = 0u; i < static_cast<uint32_t>(doc.Vectors.size()); ++i) {
            entry.VectorIndices.emplace(doc.Vectors[i].Name, i);
        }
        const MaterialCollectionGPUSlot packed = doc.PackDefaults();

        std::lock_guard<std::mutex> lock(m_Mutex);
        m_DefaultSlots[doc.SlotIndex] = packed;
        m_LiveSlots[doc.SlotIndex] = packed;
        m_SlotHasCollection[doc.SlotIndex] = true;
        m_CollectionsByKey[key] = std::move(entry);
        ++m_Revision;
        return true;
    }

    bool MaterialParameterCollectionRegistry::EnsureLoadedLocked(std::string_view collectionPath,
                                                                 RegisteredCollection const*& outEntry) {
        const std::string key = NormalizeCollectionKey(collectionPath);
        if (key.empty()) {
            return false;
        }
        if (auto it = m_CollectionsByKey.find(key); it != m_CollectionsByKey.end()) {
            outEntry = &it->second;
            return true;
        }
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(std::string(collectionPath)));
        MaterialParameterCollectionDocument doc{};
        if (!MaterialParameterCollectionCodec::Load(resolved, doc, nullptr)) {
            return false;
        }
        RegisteredCollection entry{};
        entry.CanonicalKey = key;
        entry.SlotIndex = doc.SlotIndex;
        for (uint32_t i = 0u; i < static_cast<uint32_t>(doc.Scalars.size()); ++i) {
            entry.ScalarIndices.emplace(doc.Scalars[i].Name, i);
        }
        for (uint32_t i = 0u; i < static_cast<uint32_t>(doc.Vectors.size()); ++i) {
            entry.VectorIndices.emplace(doc.Vectors[i].Name, i);
        }
        const MaterialCollectionGPUSlot packed = doc.PackDefaults();
        m_DefaultSlots[doc.SlotIndex] = packed;
        m_LiveSlots[doc.SlotIndex] = packed;
        m_SlotHasCollection[doc.SlotIndex] = true;
        auto [insertedIt, _] = m_CollectionsByKey.emplace(key, std::move(entry));
        ++m_Revision;
        outEntry = &insertedIt->second;
        return true;
    }

    bool MaterialParameterCollectionRegistry::ResolveParameter(std::string_view collectionPath,
                                                               std::string_view paramName,
                                                               bool expectVector,
                                                               uint32_t& outSlotIndex,
                                                               uint32_t& outParamIndex) {
        std::lock_guard<std::mutex> lock(m_Mutex);
        RegisteredCollection const* entry = nullptr;
        if (!EnsureLoadedLocked(collectionPath, entry) || !entry) {
            return false;
        }
        const std::string nameKey(paramName);
        if (expectVector) {
            const auto it = entry->VectorIndices.find(nameKey);
            if (it == entry->VectorIndices.end()) return false;
            outSlotIndex = entry->SlotIndex;
            outParamIndex = it->second;
            return true;
        }
        const auto it = entry->ScalarIndices.find(nameKey);
        if (it == entry->ScalarIndices.end()) return false;
        outSlotIndex = entry->SlotIndex;
        outParamIndex = it->second;
        return true;
    }

    bool MaterialParameterCollectionRegistry::SetScalar(std::string_view collectionPath,
                                                        std::string_view paramName,
                                                        float value) {
        if (!std::isfinite(value)) return false;
        std::lock_guard<std::mutex> lock(m_Mutex);
        RegisteredCollection const* entry = nullptr;
        if (!EnsureLoadedLocked(collectionPath, entry) || !entry) {
            return false;
        }
        const auto it = entry->ScalarIndices.find(std::string(paramName));
        if (it == entry->ScalarIndices.end() || it->second >= kMaxMaterialCollectionScalars) {
            return false;
        }
        const uint32_t vecIdx = it->second / 4u;
        const uint32_t compIdx = it->second % 4u;
        m_LiveSlots[entry->SlotIndex].Scalars[vecIdx][static_cast<glm::length_t>(compIdx)] = value;
        ++m_Revision;
        return true;
    }

    bool MaterialParameterCollectionRegistry::SetVector(std::string_view collectionPath,
                                                        std::string_view paramName,
                                                        const glm::vec4& value) {
        if (!IsFiniteVec4(value)) return false;
        std::lock_guard<std::mutex> lock(m_Mutex);
        RegisteredCollection const* entry = nullptr;
        if (!EnsureLoadedLocked(collectionPath, entry) || !entry) {
            return false;
        }
        const auto it = entry->VectorIndices.find(std::string(paramName));
        if (it == entry->VectorIndices.end() || it->second >= kMaxMaterialCollectionVectors) {
            return false;
        }
        m_LiveSlots[entry->SlotIndex].Vectors[it->second] = value;
        ++m_Revision;
        return true;
    }

    std::optional<float> MaterialParameterCollectionRegistry::GetScalar(std::string_view collectionPath,
                                                                        std::string_view paramName) const {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_CollectionsByKey.find(NormalizeCollectionKey(collectionPath));
        if (it == m_CollectionsByKey.end()) return std::nullopt;
        const auto pIt = it->second.ScalarIndices.find(std::string(paramName));
        if (pIt == it->second.ScalarIndices.end() || pIt->second >= kMaxMaterialCollectionScalars) return std::nullopt;
        const uint32_t vecIdx = pIt->second / 4u;
        const uint32_t compIdx = pIt->second % 4u;
        return m_LiveSlots[it->second.SlotIndex].Scalars[vecIdx][static_cast<glm::length_t>(compIdx)];
    }

    std::optional<glm::vec4> MaterialParameterCollectionRegistry::GetVector(std::string_view collectionPath,
                                                                            std::string_view paramName) const {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_CollectionsByKey.find(NormalizeCollectionKey(collectionPath));
        if (it == m_CollectionsByKey.end()) return std::nullopt;
        const auto pIt = it->second.VectorIndices.find(std::string(paramName));
        if (pIt == it->second.VectorIndices.end() || pIt->second >= kMaxMaterialCollectionVectors) return std::nullopt;
        return m_LiveSlots[it->second.SlotIndex].Vectors[pIt->second];
    }

    void MaterialParameterCollectionRegistry::CopyGPUData(
        std::array<MaterialCollectionGPUSlot, kMaxMaterialCollectionSlots>& outSlots) const {
        std::lock_guard<std::mutex> lock(m_Mutex);
        outSlots = m_LiveSlots;
    }

    uint64_t MaterialParameterCollectionRegistry::GetRevision() const {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Revision;
    }

    void MaterialParameterCollectionRegistry::ResetOverridesToDefaults() {
        std::lock_guard<std::mutex> lock(m_Mutex);
        for (uint32_t i = 0u; i < kMaxMaterialCollectionSlots; ++i) {
            if (m_SlotHasCollection[i]) {
                m_LiveSlots[i] = m_DefaultSlots[i];
            }
        }
        ++m_Revision;
    }

    void MaterialParameterCollectionRegistry::Clear() {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_LiveSlots.fill({});
        m_DefaultSlots.fill({});
        m_SlotHasCollection.fill(false);
        m_CollectionsByKey.clear();
        ++m_Revision;
    }

} // namespace Kite
