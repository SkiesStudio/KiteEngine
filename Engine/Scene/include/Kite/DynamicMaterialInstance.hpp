#pragma once
#include <Kite/Entity.hpp>
#include <Kite/Export.hpp>

#include <glm/glm.hpp>
#include <cstdint>
#include <string_view>

namespace Kite {

    /**
     * @brief Lightweight per-entity runtime handle for O(1) material parameter mutation without shader recompiles.
     * Supports both MaterialGraph/MaterialInstance assets and flat BaseMaterial3D MaterialComponents.
     */
    class DynamicMaterialInstance {
    public:
        DynamicMaterialInstance() = default;

        KITE_API static DynamicMaterialInstance Create(Entity entity, uint32_t slot = 0u);

        KITE_API bool IsValid() const;
        uint32_t GetSlot() const { return m_Slot; }
        Entity GetEntity() const { return m_Entity; }

        KITE_API bool SetScalar(std::string_view name, float value);
        KITE_API bool SetVector(std::string_view name, const glm::vec4& value);
        KITE_API bool SetTexture(std::string_view name, std::string_view vfsPath);
        KITE_API bool ResetOverrides();

    private:
        Entity m_Entity;
        uint32_t m_Slot = 0u;
    };

} // namespace Kite
