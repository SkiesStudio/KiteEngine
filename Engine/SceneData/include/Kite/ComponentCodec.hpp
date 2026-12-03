#pragma once
#include <Kite/Export.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <entt/entt.hpp>
#include <functional>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite {

    struct ComponentCopyContext {
        entt::registry& DstRegistry;
        entt::entity DstEntity;
        const entt::registry& SrcRegistry;
        entt::entity SrcEntity;
        const std::unordered_map<UUID, entt::entity>& UUIDMap;
    };

    class IComponentCodec {
    public:
        virtual ~IComponentCodec() = default;
        virtual std::string_view GetComponentName() const = 0;
        virtual bool HasComponent(const entt::registry& registry, entt::entity entity) const = 0;
        virtual void CopyComponent(const ComponentCopyContext& ctx) const = 0;

        virtual bool SupportsPropertyTree() const { return false; }
        virtual bool WritePropertyTree(const ComponentWriteContext&, ComponentPropertyTree&) const { return false; }
        virtual bool ReadPropertyTree(const ComponentReadContext&, const ComponentPropertyTree&) const { return false; }
        virtual void RemoveComponent(entt::registry&, entt::entity) const {}
        virtual std::vector<std::string_view> GetLegacySectionAliases() const { return {}; }
        virtual bool WriteYamlSection(const ComponentWriteContext&, const ComponentPropertyTree&, std::ostream&) const { return false; }
        virtual bool ReadYamlLines(const std::vector<std::string>&, ComponentPropertyTree&) const { return false; }
    };

    template<typename T, typename CopyFn>
    class FunctionalComponentCodec : public IComponentCodec {
    public:
        FunctionalComponentCodec(std::string_view name, CopyFn copyFn)
            : m_Name(name), m_CopyFn(std::move(copyFn)) {}

        std::string_view GetComponentName() const override { return m_Name; }

        bool HasComponent(const entt::registry& registry, entt::entity entity) const override {
            return registry.all_of<T>(entity);
        }

        void CopyComponent(const ComponentCopyContext& ctx) const override {
            m_CopyFn(ctx);
        }

    private:
        std::string m_Name;
        CopyFn m_CopyFn;
    };

    struct PropertyCodecCallbacks {
        std::string Name;
        std::vector<std::string_view> LegacyAliases;
        std::function<bool(const entt::registry&, entt::entity)> HasFn;
        std::function<void(const ComponentCopyContext&)> CopyFn;
        std::function<void(entt::registry&, entt::entity)> RemoveFn;
        std::function<bool(const ComponentWriteContext&, ComponentPropertyTree&)> WriteTreeFn;
        std::function<bool(const ComponentReadContext&, const ComponentPropertyTree&)> ReadTreeFn;
        std::function<bool(const ComponentWriteContext&, const ComponentPropertyTree&, std::ostream&)> WriteYamlFn;
        std::function<bool(const std::vector<std::string>&, ComponentPropertyTree&)> ReadYamlFn;
    };

    class PropertyComponentCodec final : public IComponentCodec {
    public:
        explicit PropertyComponentCodec(PropertyCodecCallbacks callbacks)
            : m_Callbacks(std::move(callbacks)) {}

        std::string_view GetComponentName() const override { return m_Callbacks.Name; }

        bool HasComponent(const entt::registry& registry, entt::entity entity) const override {
            return m_Callbacks.HasFn ? m_Callbacks.HasFn(registry, entity) : false;
        }

        void CopyComponent(const ComponentCopyContext& ctx) const override {
            if (m_Callbacks.CopyFn) m_Callbacks.CopyFn(ctx);
        }

        bool SupportsPropertyTree() const override {
            return static_cast<bool>(m_Callbacks.WriteTreeFn) && static_cast<bool>(m_Callbacks.ReadTreeFn);
        }

        bool WritePropertyTree(const ComponentWriteContext& ctx, ComponentPropertyTree& outTree) const override {
            return m_Callbacks.WriteTreeFn ? m_Callbacks.WriteTreeFn(ctx, outTree) : false;
        }

        bool ReadPropertyTree(const ComponentReadContext& ctx, const ComponentPropertyTree& tree) const override {
            return m_Callbacks.ReadTreeFn ? m_Callbacks.ReadTreeFn(ctx, tree) : false;
        }

        void RemoveComponent(entt::registry& registry, entt::entity entity) const override {
            if (m_Callbacks.RemoveFn) m_Callbacks.RemoveFn(registry, entity);
        }

        std::vector<std::string_view> GetLegacySectionAliases() const override {
            return m_Callbacks.LegacyAliases;
        }

        bool WriteYamlSection(const ComponentWriteContext& ctx, const ComponentPropertyTree& tree, std::ostream& out) const override {
            return m_Callbacks.WriteYamlFn ? m_Callbacks.WriteYamlFn(ctx, tree, out) : false;
        }

        bool ReadYamlLines(const std::vector<std::string>& lines, ComponentPropertyTree& outTree) const override {
            return m_Callbacks.ReadYamlFn ? m_Callbacks.ReadYamlFn(lines, outTree) : false;
        }

    private:
        PropertyCodecCallbacks m_Callbacks;
    };

    class ComponentCodecRegistry {
    public:
        using Owner = std::uint64_t;

        KITE_API static ComponentCodecRegistry& Get();

        Owner BeginOwner() { const auto owner = m_NextOwner++; m_ActiveOwners.insert(owner); return owner; }
        KITE_API bool RegisterCodec(std::unique_ptr<IComponentCodec> codec);
        KITE_API bool RegisterCodec(Owner owner, std::unique_ptr<IComponentCodec> codec,
                           std::shared_ptr<void> moduleLease = {});
        KITE_API void UnregisterOwner(Owner owner) noexcept;

        struct Registration {
            Owner OwnerId;
            // Destroy the codec before releasing its executable code.
            std::shared_ptr<void> ModuleLease;
            std::unique_ptr<IComponentCodec> Codec;
            Registration(Owner owner, std::shared_ptr<void> lease, std::unique_ptr<IComponentCodec> codec)
                : OwnerId(owner), ModuleLease(std::move(lease)), Codec(std::move(codec)) {}
            Registration(Registration&&) noexcept = default;
            Registration& operator=(Registration&& other) noexcept {
                if (this != &other) {
                    Codec.reset();
                    ModuleLease = std::move(other.ModuleLease);
                    Codec = std::move(other.Codec);
                    OwnerId = other.OwnerId;
                }
                return *this;
            }
        };

        KITE_API void CopyAllComponents(const ComponentCopyContext& ctx) const;
        KITE_API bool HasCodec(std::string_view componentName) const;
        KITE_API std::shared_ptr<Registration> FindCodec(std::string_view nameOrAlias) const;
        KITE_API std::vector<std::shared_ptr<Registration>> GetRegisteredCodecs() const;
        std::size_t Size() const noexcept { return m_Codecs.size(); }

    private:
        KITE_API ComponentCodecRegistry();
        KITE_API ~ComponentCodecRegistry();
        KITE_API void RegisterBuiltinCodecs();

        std::uint64_t m_NextOwner = 1;
        std::vector<std::shared_ptr<Registration>> m_Codecs;
        std::unordered_set<Owner> m_ActiveOwners;
        bool m_ShuttingDown = false;
    };

    void RegisterRuntimeComponentCodecs();

}
