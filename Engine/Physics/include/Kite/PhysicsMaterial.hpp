#pragma once
#include <Kite/Export.hpp>

#include <Kite/FileSystem.hpp>
#include <Kite/PhysicsHandles.hpp>
#include <Kite/Types.hpp>

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Kite {

    struct PhysicsMaterial {
        std::string Name = "PhysicsMaterial";
        float Friction = 0.5f;
        float Restitution = 0.0f; // Bounciness
        float Density = 1000.0f;
        std::string SurfaceTag = "Default";
        PhysicsCombineMode FrictionCombine = PhysicsCombineMode::Average;
        PhysicsCombineMode RestitutionCombine = PhysicsCombineMode::Max;

        // Required precedence: Max > Multiply > Min > Average.
        static constexpr uint8_t CombineModePriority(PhysicsCombineMode mode) noexcept {
            switch (mode) {
                case PhysicsCombineMode::Max:      return 3;
                case PhysicsCombineMode::Multiply: return 2;
                case PhysicsCombineMode::Min:      return 1;
                case PhysicsCombineMode::Average:
                default:                           return 0;
            }
        }

        static constexpr PhysicsCombineMode ResolveCombineMode(PhysicsCombineMode a, PhysicsCombineMode b) noexcept {
            return (CombineModePriority(a) >= CombineModePriority(b)) ? a : b;
        }

        KITE_API static float CombineValues(float a, float b, PhysicsCombineMode modeA, PhysicsCombineMode modeB) noexcept;
        KITE_API static const char* CombineModeToString(PhysicsCombineMode mode) noexcept;
        KITE_API static bool CombineModeFromString(std::string_view text, PhysicsCombineMode& outMode) noexcept;

        KITE_API static std::string Serialize(const PhysicsMaterial& mat);
        KITE_API static bool Deserialize(std::string_view source, PhysicsMaterial& outMat);
        KITE_API static bool Save(const std::filesystem::path& path, const PhysicsMaterial& mat);
        KITE_API static bool Load(const std::filesystem::path& path, PhysicsMaterial& outMat);
    };

    /**
     * @brief Thread-safe registry mapping physics material surface tags to deterministic 32-bit FNV-1a IDs.
     *
     * Empty strings and case-insensitive "Default" map canonically to ID 0.
     */
    class SurfaceTagRegistry {
    public:
        KITE_API static SurfaceTagRegistry& Get();

        KITE_API static std::string NormalizeTag(std::string_view tag);
        KITE_API static uint32_t ComputeTagId(std::string_view tag);

        KITE_API uint32_t Register(std::string_view tag);
        uint32_t GetOrRegister(std::string_view tag) { return Register(tag); }
        KITE_API uint32_t Find(std::string_view tag) const;
        KITE_API std::string Resolve(uint32_t tagId) const;
        KITE_API bool Contains(std::string_view tag) const;
        KITE_API bool Contains(uint32_t tagId) const;
        KITE_API std::vector<std::pair<uint32_t, std::string>> GetAllRegisteredTags() const;
        KITE_API void Clear();

    private:
        SurfaceTagRegistry() = default;

        mutable std::mutex m_Mutex;
        std::unordered_map<uint32_t, std::string> m_IdToTag;
        std::unordered_map<std::string, uint32_t> m_NormalizedTagToId;
    };

} // namespace Kite
