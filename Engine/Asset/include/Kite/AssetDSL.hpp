#pragma once
#include <Kite/Export.hpp>

#include <Kite/Types.hpp>
#include <Kite/Path.hpp>
#include <Kite/BlockText.hpp>
#include <glm/glm.hpp>
#include <string>
#include <string_view>
#include <vector>
#include <memory>
#include <filesystem>

namespace Kite {

    enum class AssetKind : uint32_t {
        Unknown = 0,
        Material,
        Canvas,
        ParticleEmitter,
        Mesh,
        Texture,
        Terrain,
        PhysicsMaterial,
        PhysicsRagdoll,
        Skeleton,
        SkeletalMesh,
        AnimationClip,
        AnimatorController,
        AnimationRetargetProfile,
        Prefab,
        NavMesh,
        FoliageSpecies,
        MaterialInstance,
        MaterialFunction,
        MaterialParameterCollection,
        PoseSearchDatabase,
        VectorField,
        MaterialLayer,
        MaterialLayerBlend
    };

    using AssetSourceLocation = TextSourceLocation;

    struct AssetProperty {
        std::string Key;
        std::string RawValue;
        AssetSourceLocation Source;

        KITE_API std::string AsString() const;
        KITE_API float AsFloat(float defaultVal = 0.0f) const;
        KITE_API double AsDouble(double defaultVal = 0.0) const;
        KITE_API int32_t AsInt(int32_t defaultVal = 0) const;
        KITE_API int64_t AsInt64(int64_t defaultVal = 0) const;
        KITE_API uint32_t AsUInt(uint32_t defaultVal = 0) const;
        KITE_API uint64_t AsUInt64(uint64_t defaultVal = 0) const;
        KITE_API bool AsBool(bool defaultVal = false) const;
        KITE_API glm::vec2 AsVec2(const glm::vec2& defaultVal = glm::vec2(0.0f)) const;
        KITE_API glm::vec3 AsVec3(const glm::vec3& defaultVal = glm::vec3(0.0f)) const;
        KITE_API glm::vec4 AsVec4(const glm::vec4& defaultVal = glm::vec4(0.0f)) const;
        KITE_API std::vector<float> AsFloatArray() const;
        KITE_API std::vector<std::string> AsStringArray() const;
        KITE_API std::vector<glm::vec3> AsVec3Array() const;
        KITE_API std::vector<glm::ivec3> AsIVec3Array() const;
    };

    struct AssetBlock {
        std::string Type;
        std::vector<AssetProperty> Properties;
        std::vector<std::shared_ptr<AssetBlock>> Children;
        AssetSourceLocation Source;

        KITE_API bool HasProperty(const std::string& key) const;
        KITE_API const AssetProperty* GetProperty(const std::string& key) const;

        KITE_API std::string GetString(const std::string& key, const std::string& defaultVal = "") const;
        KITE_API float GetFloat(const std::string& key, float defaultVal = 0.0f) const;
        KITE_API double GetDouble(const std::string& key, double defaultVal = 0.0) const;
        KITE_API int32_t GetInt(const std::string& key, int32_t defaultVal = 0) const;
        KITE_API int64_t GetInt64(const std::string& key, int64_t defaultVal = 0) const;
        KITE_API uint32_t GetUInt(const std::string& key, uint32_t defaultVal = 0) const;
        KITE_API uint64_t GetUInt64(const std::string& key, uint64_t defaultVal = 0) const;
        KITE_API bool GetBool(const std::string& key, bool defaultVal = false) const;
        KITE_API glm::vec2 GetVec2(const std::string& key, const glm::vec2& defaultVal = glm::vec2(0.0f)) const;
        KITE_API glm::vec3 GetVec3(const std::string& key, const glm::vec3& defaultVal = glm::vec3(0.0f)) const;
        KITE_API glm::vec4 GetVec4(const std::string& key, const glm::vec4& defaultVal = glm::vec4(0.0f)) const;

        KITE_API void SetString(const std::string& key, const std::string& val);
        KITE_API void SetFloat(const std::string& key, float val);
        KITE_API void SetDouble(const std::string& key, double val);
        KITE_API void SetInt(const std::string& key, int32_t val);
        KITE_API void SetInt64(const std::string& key, int64_t val);
        KITE_API void SetUInt(const std::string& key, uint32_t val);
        KITE_API void SetUInt64(const std::string& key, uint64_t val);
        KITE_API void SetBool(const std::string& key, bool val);
        KITE_API void SetVec2(const std::string& key, const glm::vec2& val);
        KITE_API void SetVec3(const std::string& key, const glm::vec3& val);
        KITE_API void SetVec4(const std::string& key, const glm::vec4& val);
        KITE_API void SetHexColor(const std::string& key, const glm::vec4& color, bool includeAlpha = true);
        KITE_API void SetFloatArray(const std::string& key, const std::vector<float>& values);
        KITE_API void SetStringArray(const std::string& key, const std::vector<std::string>& values);
    };

    struct AssetDocument {
        AssetKind Kind = AssetKind::Unknown;
        std::shared_ptr<AssetBlock> Root = nullptr;

        bool IsValid() const { return Root != nullptr && Kind != AssetKind::Unknown; }
    };

    class AssetDSL {
    public:
        KITE_API static AssetKind StringToAssetKind(std::string_view str);
        KITE_API static std::string_view AssetKindToString(AssetKind kind);

        // Fast peek utility to identify asset type for Content Browser icons with zero full-parse cost
        KITE_API static AssetKind PeekAssetKind(std::string_view source);
        KITE_API static AssetKind PeekAssetKindFromFile(const std::string& filepath);
        static AssetKind PeekAssetKindFromFile(const std::filesystem::path& filepath) { return PeekAssetKindFromFile(PathToUtf8(filepath)); }

        // Parsing
        KITE_API static bool ParseSource(std::string_view source, AssetDocument& outDoc, std::string* outError = nullptr,
                                AssetSourceLocation* outLocation = nullptr);
        KITE_API static bool ParseFile(const std::string& filepath, AssetDocument& outDoc, std::string* outError = nullptr);
        static bool ParseFile(const std::filesystem::path& filepath, AssetDocument& outDoc, std::string* outError = nullptr) { return ParseFile(PathToUtf8(filepath), outDoc, outError); }

        // Serializing
        KITE_API static std::string SerializeDocument(const AssetDocument& doc);
        KITE_API static std::string SerializeBlock(const AssetBlock& block, int indentLevel = 0);
        KITE_API static bool SaveFile(const std::string& filepath, const AssetDocument& doc, std::string* outError = nullptr);
        static bool SaveFile(const std::filesystem::path& filepath, const AssetDocument& doc, std::string* outError = nullptr) { return SaveFile(PathToUtf8(filepath), doc, outError); }

        // Utilities
        KITE_API static std::string StripComments(std::string_view source);
        KITE_API static std::string QuoteString(std::string_view value);
        KITE_API static glm::vec4 ParseHexColor(std::string_view hex);
        KITE_API static std::string FormatHexColor(const glm::vec4& color, bool includeAlpha = true);

    };

} // namespace Kite

