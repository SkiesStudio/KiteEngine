#pragma once
#include <Kite/ComponentCodec.hpp>
#include <Kite/Export.hpp>
#include <Kite/PropertyReflection.hpp>

#include <functional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct ReflectedCodecOverrides {
        std::function<bool(const ComponentWriteContext&, ComponentPropertyTree&)> CustomWriteTreeFn;
        std::function<bool(const ComponentReadContext&, const ComponentPropertyTree&)> CustomReadTreeFn;
        std::function<bool(const ComponentWriteContext&, const ComponentPropertyTree&, std::ostream&)> CustomWriteYamlFn;
        std::function<bool(const std::vector<std::string>&, ComponentPropertyTree&)> CustomReadYamlFn;
        std::function<void(const ComponentCopyContext&)> CustomCopyFn;
    };

    namespace ReflectedCodecDetail {

        KITE_API bool WritePropertyTreeFromDescriptor(const TypeDescriptor& desc,
                                                      const void* component,
                                                      ComponentPropertyTree& outTree);

        KITE_API bool ReadPropertyTreeToDescriptor(const TypeDescriptor& desc,
                                                   const ComponentReadContext& ctx,
                                                   void* component,
                                                   const ComponentPropertyTree& tree);

        KITE_API void RemapEntityRefsInComponent(const TypeDescriptor& desc,
                                                 const ComponentCopyContext& ctx,
                                                 void* dstComponent);

        KITE_API bool WriteYamlSectionFromDescriptor(const TypeDescriptor& desc,
                                                     const ComponentPropertyTree& tree,
                                                     const void* defaultComponent,
                                                     std::ostream& out);

        KITE_API bool ReadYamlLinesToDescriptor(const TypeDescriptor& desc,
                                                const std::vector<std::string>& lines,
                                                ComponentPropertyTree& outTree);

        KITE_API std::vector<std::string_view> GetLegacySectionAliasesForType(std::string_view typeName);

    } // namespace ReflectedCodecDetail

    template<typename T>
    class ReflectedComponentCodec final : public IComponentCodec {
    public:
        explicit ReflectedComponentCodec(std::string typeName, ReflectedCodecOverrides overrides = {})
            : m_TypeName(std::move(typeName)), m_Overrides(std::move(overrides)) {}

        std::string_view GetComponentName() const override {
            return m_TypeName;
        }

        bool HasComponent(const entt::registry& registry, entt::entity entity) const override {
            return registry.valid(entity) && registry.all_of<T>(entity);
        }

        void CopyComponent(const ComponentCopyContext& ctx) const override {
            if (m_Overrides.CustomCopyFn) {
                m_Overrides.CustomCopyFn(ctx);
                return;
            }
            T copy = ctx.SrcRegistry.get<T>(ctx.SrcEntity);
            if (const TypeDescriptor* desc = ReflectionRegistry::Get().FindType(m_TypeName)) {
                ReflectedCodecDetail::RemapEntityRefsInComponent(*desc, ctx, &copy);
                if (desc->PostCopyFn) {
                    desc->PostCopyFn(ctx, &copy);
                }
            }
            ctx.DstRegistry.emplace_or_replace<T>(ctx.DstEntity, std::move(copy));
        }

        bool SupportsPropertyTree() const override {
            return true;
        }

        bool WritePropertyTree(const ComponentWriteContext& ctx, ComponentPropertyTree& outTree) const override {
            if (m_Overrides.CustomWriteTreeFn) {
                return m_Overrides.CustomWriteTreeFn(ctx, outTree);
            }
            const TypeDescriptor* desc = ReflectionRegistry::Get().FindType(m_TypeName);
            if (!desc || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<T>(ctx.Entity)) {
                return false;
            }
            const T& comp = ctx.Registry.get<T>(ctx.Entity);
            return ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*desc, &comp, outTree);
        }

        bool ReadPropertyTree(const ComponentReadContext& ctx, const ComponentPropertyTree& tree) const override {
            if (m_Overrides.CustomReadTreeFn) {
                return m_Overrides.CustomReadTreeFn(ctx, tree);
            }
            const TypeDescriptor* desc = ReflectionRegistry::Get().FindType(m_TypeName);
            if (!desc || !ctx.Registry.valid(ctx.Entity)) {
                return false;
            }
            T& comp = ctx.Registry.all_of<T>(ctx.Entity)
                ? ctx.Registry.get<T>(ctx.Entity)
                : ctx.Registry.emplace<T>(ctx.Entity);
            return ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*desc, ctx, &comp, tree);
        }

        void RemoveComponent(entt::registry& registry, entt::entity entity) const override {
            if (registry.valid(entity)) {
                registry.remove<T>(entity);
            }
        }

        std::vector<std::string_view> GetLegacySectionAliases() const override {
            return ReflectedCodecDetail::GetLegacySectionAliasesForType(m_TypeName);
        }

        bool WriteYamlSection(const ComponentWriteContext& ctx,
                              const ComponentPropertyTree& tree,
                              std::ostream& out) const override {
            if (m_Overrides.CustomWriteYamlFn) {
                return m_Overrides.CustomWriteYamlFn(ctx, tree, out);
            }
            const TypeDescriptor* desc = ReflectionRegistry::Get().FindType(m_TypeName);
            if (!desc) {
                return false;
            }
            const T defaultComp{};
            return ReflectedCodecDetail::WriteYamlSectionFromDescriptor(*desc, tree, &defaultComp, out);
        }

        bool ReadYamlLines(const std::vector<std::string>& lines, ComponentPropertyTree& outTree) const override {
            if (m_Overrides.CustomReadYamlFn) {
                return m_Overrides.CustomReadYamlFn(lines, outTree);
            }
            const TypeDescriptor* desc = ReflectionRegistry::Get().FindType(m_TypeName);
            if (!desc) {
                return false;
            }
            return ReflectedCodecDetail::ReadYamlLinesToDescriptor(*desc, lines, outTree);
        }

    private:
        std::string m_TypeName;
        ReflectedCodecOverrides m_Overrides;
    };

    template<typename T>
    bool RegisterReflectedCodec(ComponentCodecRegistry& codecs,
                                TypeDescriptor descriptor,
                                ReflectedCodecOverrides overrides = {}) {
        BindComponentOps<T>(descriptor);
        const std::string typeName = descriptor.TypeName;
        ReflectionRegistry::Get().RegisterType(std::move(descriptor));
        if (codecs.HasCodec(typeName)) {
            return true;
        }
        return codecs.RegisterCodec(std::make_unique<ReflectedComponentCodec<T>>(typeName, std::move(overrides)));
    }

} // namespace Kite
