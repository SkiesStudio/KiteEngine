#pragma once

#include <Kite/Export.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {

    inline constexpr uint32_t kMaxMaterialCollectionSlots = 4u;
    inline constexpr uint32_t kMaxMaterialCollectionScalars = 32u;
    inline constexpr uint32_t kMaxMaterialCollectionVectors = 32u;
    inline constexpr uint32_t kMaterialCollectionSlotBytes = 640u;
    inline constexpr uint32_t kMaterialCollectionTotalBytes = 2560u;

    struct alignas(16) MaterialCollectionGPUSlot {
        std::array<glm::vec4, 8> Scalars{};
        std::array<glm::vec4, 32> Vectors{};
    };
    static_assert(sizeof(MaterialCollectionGPUSlot) == kMaterialCollectionSlotBytes,
                  "MaterialCollectionGPUSlot must match 640-byte GPU layout");

    struct MaterialCollectionScalarParam {
        std::string Name;
        float DefaultValue = 0.0f;

        bool operator==(const MaterialCollectionScalarParam&) const = default;
    };

    struct MaterialCollectionVectorParam {
        std::string Name;
        glm::vec4 DefaultValue{ 0.0f, 0.0f, 0.0f, 1.0f };

        bool operator==(const MaterialCollectionVectorParam&) const = default;
    };

    struct MaterialParameterCollectionDocument {
        uint64_t Identity = 0ull;
        std::string Name = "NewMaterialParameterCollection";
        uint32_t SlotIndex = 0u;
        std::vector<MaterialCollectionScalarParam> Scalars;
        std::vector<MaterialCollectionVectorParam> Vectors;

        KITE_API std::optional<uint32_t> FindScalarIndex(std::string_view paramName) const;
        KITE_API std::optional<uint32_t> FindVectorIndex(std::string_view paramName) const;
        KITE_API MaterialCollectionGPUSlot PackDefaults() const;

        bool operator==(const MaterialParameterCollectionDocument&) const = default;
    };

    class MaterialParameterCollectionCodec {
    public:
        KITE_API static MaterialParameterCollectionDocument Create(std::string name, uint32_t slotIndex = 0u);

        KITE_API static std::string Serialize(const MaterialParameterCollectionDocument& doc);

        KITE_API static bool Parse(std::string_view source,
                                   MaterialParameterCollectionDocument& outDoc,
                                   std::string* outError = nullptr);

        KITE_API static bool Load(const std::filesystem::path& filepath,
                                  MaterialParameterCollectionDocument& outDoc,
                                  std::string* outError = nullptr);

        KITE_API static bool Save(const std::filesystem::path& filepath,
                                  const MaterialParameterCollectionDocument& doc,
                                  std::string* outError = nullptr);
    };

    class MaterialParameterCollectionRegistry {
    public:
        KITE_API static MaterialParameterCollectionRegistry& Get();

        KITE_API bool RegisterOrLoad(std::string_view vfsPath,
                                     uint32_t* outSlot = nullptr,
                                     std::string* outError = nullptr);

        KITE_API bool RegisterDocument(std::string_view canonicalKey,
                                       const MaterialParameterCollectionDocument& doc,
                                       std::string* outError = nullptr);

        KITE_API bool ResolveParameter(std::string_view collectionPath,
                                       std::string_view paramName,
                                       bool expectVector,
                                       uint32_t& outSlotIndex,
                                       uint32_t& outParamIndex);

        KITE_API bool SetScalar(std::string_view collectionPath, std::string_view paramName, float value);
        KITE_API bool SetVector(std::string_view collectionPath, std::string_view paramName, const glm::vec4& value);

        KITE_API std::optional<float> GetScalar(std::string_view collectionPath, std::string_view paramName) const;
        KITE_API std::optional<glm::vec4> GetVector(std::string_view collectionPath, std::string_view paramName) const;

        KITE_API void CopyGPUData(std::array<MaterialCollectionGPUSlot, kMaxMaterialCollectionSlots>& outSlots) const;
        KITE_API uint64_t GetRevision() const;

        KITE_API void ResetOverridesToDefaults();
        KITE_API void Clear();

    private:
        struct RegisteredCollection {
            std::string CanonicalKey;
            uint32_t SlotIndex = 0u;
            std::unordered_map<std::string, uint32_t> ScalarIndices;
            std::unordered_map<std::string, uint32_t> VectorIndices;
        };

        std::string NormalizeCollectionKey(std::string_view rawPath) const;
        bool EnsureLoadedLocked(std::string_view collectionPath, RegisteredCollection const*& outEntry);

        mutable std::mutex m_Mutex;
        std::array<MaterialCollectionGPUSlot, kMaxMaterialCollectionSlots> m_LiveSlots{};
        std::array<MaterialCollectionGPUSlot, kMaxMaterialCollectionSlots> m_DefaultSlots{};
        std::array<bool, kMaxMaterialCollectionSlots> m_SlotHasCollection{};
        std::unordered_map<std::string, RegisteredCollection> m_CollectionsByKey;
        uint64_t m_Revision = 1ull;
    };

} // namespace Kite
