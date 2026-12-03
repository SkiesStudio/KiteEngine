#pragma once

#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/PropertyReflection.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>

#include <array>
#include <functional>
#include <string>
#include <string_view>

namespace Kite {

    class PhysicsScene;
    class SceneHierarchyPanel;

    struct InspectorDrawContext {
        Scene* ScenePtr = nullptr;
        PhysicsScene* PhysicsPtr = nullptr;
        Entity SelectedEntity{};
        SceneHierarchyPanel* Panel = nullptr;

        /// Single per-entity-per-frame cached live prefab delta (never recomputed per property).
        const PrefabInstanceComponent* CachedLiveDelta = nullptr;
        UUID SelectedNodeUUID{ 0 };

        const std::array<std::string, 32>* LayerNames = nullptr;
        bool HasActiveRenderSettings = false;
        const SceneRenderSettings* ActiveRenderSettings = nullptr;
        std::string_view SearchFilter;

        std::function<void(const std::string& label, const std::string& coalesceKey, Entity target)> BeginTransaction;
        std::function<void(bool allowCoalesce)> CommitTransaction;
        std::function<void()> CancelTransaction;
    };

    struct CustomInspectorEntry {
        std::function<void(const InspectorDrawContext& ctx)> DrawCardFn;
        std::function<void(const InspectorDrawContext& ctx, void* compPtr)> PostReflectedDrawFn;
        std::function<void(const InspectorDrawContext& ctx, void* compPtr)> OnEditedFn;
        std::function<void(const InspectorDrawContext& ctx, void* compPtr)> OnRemovedFn;
        std::function<void(const InspectorDrawContext& ctx, void* compPtr)> OnResetFn;
    };

    class ComponentInspectorRegistry {
    public:
        static ComponentInspectorRegistry& Get();

        void Register(std::string_view typeName, CustomInspectorEntry entry);
        const CustomInspectorEntry* Find(std::string_view typeName) const;
        void EnsureBuiltinInspectorsRegistered();

    private:
        ComponentInspectorRegistry() = default;
    };

    class ReflectedPropertyDrawer {
    public:
        static bool IsPropertyOverridden(const InspectorDrawContext& ctx,
                                         std::string_view componentName,
                                         std::string_view propertyPath);

        static bool DrawProperties(const InspectorDrawContext& ctx,
                                   const TypeDescriptor& desc,
                                   void* componentPtr);

        static bool DrawComponentCard(
            const InspectorDrawContext& ctx,
            const TypeDescriptor& desc,
            const CustomInspectorEntry* customEntry = nullptr);
    };

} // namespace Kite
