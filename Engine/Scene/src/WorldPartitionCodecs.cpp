#include "WorldPartitionCodecs.hpp"

#include <Kite/Components.hpp>
#include <Kite/ReflectedComponentCodec.hpp>
#include <Kite/WorldPartitionComponents.hpp>

#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

namespace Kite {
namespace {
    constexpr auto Strict = kDefaultPropertyFlags | PropertyFlags::StrictYaml;

    template<typename T>
    PropertyMeta LayerProperty() {
        return MakeProperty<T, &T::WorldPartitionLayer>("WorldPartitionLayer", PropertyType::UInt32, Strict)
            .WithRange(0, 255, 1);
    }

    bool ValidLayer(const entt::registry& registry, uint32_t id) {
        if (id < WorldPartitionDocument::BuiltinNames.size()) return true;
        const auto* doc = registry.ctx().find<WorldPartitionDocument>();
        return doc && doc->HasLayer(id);
    }

    bool Valid(const entt::registry& registry, const MeshInstance3D& mesh) {
        return ValidLayer(registry, mesh.WorldPartitionLayer) &&
               std::isfinite(mesh.MaxDrawDistance) && mesh.MaxDrawDistance >= 0.0f &&
               std::isfinite(mesh.MinScreenSizePx) && mesh.HLODParticipation <= HLODParticipationMode::ProxyOnly;
    }

    bool Valid(const entt::registry& registry, const WorldPartitionGroupComponent& group) {
        return ValidLayer(registry, group.WorldPartitionLayer) && group.SavePolicy <= WorldSavePolicy::Persistent;
    }

    bool Valid(const entt::registry&, const HLODProxyComponent& proxy) {
        if (!proxy.SourceGroup || !proxy.SourceHash || proxy.ProxyAsset.empty() || proxy.Tier < 0) return false;
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(proxy.LocalOrigin[i]) || !std::isfinite(proxy.BoundsMin[i]) ||
                !std::isfinite(proxy.BoundsMax[i]) || proxy.BoundsMin[i] > proxy.BoundsMax[i]) return false;
        }
        return true;
    }

    template<typename T>
    void RegisterChecked(ComponentCodecRegistry& codecs, TypeDescriptor desc) {
        ReflectedCodecOverrides overrides;
        overrides.CustomWriteTreeFn = [name = desc.TypeName](const ComponentWriteContext& ctx, ComponentPropertyTree& tree) {
            const auto* type = ReflectionRegistry::Get().FindType(name);
            if (!type || !ctx.Registry.valid(ctx.Entity)) return false;
            const auto* value = ctx.Registry.try_get<T>(ctx.Entity);
            return value && Valid(ctx.Registry, *value) &&
                   ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*type, value, tree);
        };
        overrides.CustomReadTreeFn = [name = desc.TypeName](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
            const auto* type = ReflectionRegistry::Get().FindType(name);
            if (!type || !ctx.Registry.valid(ctx.Entity)) return false;
            // Check the full-width value before reflection narrows a UInt64 property.
            const auto layer = tree.Properties.find("WorldPartitionLayer");
            if (layer != tree.Properties.end() && layer->second.AsUInt64(UINT64_MAX) > 255) return false;
            const auto* current = ctx.Registry.try_get<T>(ctx.Entity);
            T value = current ? *current : T{};
            if (!ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*type, ctx, &value, tree) ||
                !Valid(ctx.Registry, value)) return false;
            ctx.Registry.emplace_or_replace<T>(ctx.Entity, std::move(value));
            return true;
        };
        if constexpr (std::is_same_v<T, HLODProxyComponent>) {
            // Preserve sub-millimeter proxy origins even on a distant LWC tile.
            overrides.CustomWriteYamlFn = [name = desc.TypeName](const ComponentWriteContext&,
                    const ComponentPropertyTree& tree, std::ostream& out) {
                const auto* type = ReflectionRegistry::Get().FindType(name);
                if (!type) return false;
                std::ostringstream section;
                section.imbue(std::locale::classic());
                section << std::setprecision(std::numeric_limits<double>::max_digits10);
                if (!ReflectedCodecDetail::WriteYamlSectionFromDescriptor(*type, tree, nullptr, section)) return false;
                out << section.str();
                return out.good();
            };
        }
        RegisterReflectedCodec<T>(codecs, std::move(desc), std::move(overrides));
    }
}

    void RegisterWorldPartitionCodecs(ComponentCodecRegistry& codecs, TypeDescriptor mesh) {
        mesh.Properties.push_back(MakeProperty<MeshInstance3D, &MeshInstance3D::MaxDrawDistance>(
            "MaxDrawDistance", PropertyType::Float, Strict).WithRange(0, std::numeric_limits<float>::max(), 1));
        mesh.Properties.push_back(MakeProperty<MeshInstance3D, &MeshInstance3D::MinScreenSizePx>(
            "MinScreenSizePx", PropertyType::Float, Strict));
        mesh.Properties.push_back(MakeProperty<MeshInstance3D, &MeshInstance3D::HLODParticipation>(
            "HLODParticipation", PropertyType::Enum, Strict).WithEnumNames({ "Include", "Exclude", "ProxyOnly" }));
        mesh.Properties.push_back(LayerProperty<MeshInstance3D>());
        RegisterChecked<MeshInstance3D>(codecs, std::move(mesh));

        using Group = WorldPartitionGroupComponent;
        TypeDescriptor group;
        group.TypeName = "WorldPartitionGroupComponent";
        group.DisplayName = "World Partition Group";
        group.Category = "World";
        group.Properties = {
            LayerProperty<Group>(),
            MakeProperty<Group, &Group::SavePolicy>("SavePolicy", PropertyType::Enum, Strict)
                .WithEnumNames({ "ResetOnUnload", "Persistent" })
        };
        RegisterChecked<Group>(codecs, std::move(group));

        using Proxy = HLODProxyComponent;
        TypeDescriptor proxy;
        proxy.TypeName = "HLODProxyComponent";
        proxy.DisplayName = "Static HLOD Proxy";
        proxy.Category = "World";
        proxy.CanAddInInspector = false;
        proxy.CanReset = false;
        proxy.Properties = {
            MakeProperty<Proxy, &Proxy::SourceGroup>("SourceGroup", PropertyType::UInt64, Strict),
            MakeSubProperty<Proxy, &Proxy::Tile, &WorldTileCoord::X>("TileX", PropertyType::Int32, Strict),
            MakeSubProperty<Proxy, &Proxy::Tile, &WorldTileCoord::Z>("TileZ", PropertyType::Int32, Strict),
            MakeProperty<Proxy, &Proxy::Tier>("Tier", PropertyType::Int32, Strict),
            MakeSubProperty<Proxy, &Proxy::LocalOrigin, &glm::dvec3::x>("OriginX", PropertyType::Double, Strict),
            MakeSubProperty<Proxy, &Proxy::LocalOrigin, &glm::dvec3::y>("OriginY", PropertyType::Double, Strict),
            MakeSubProperty<Proxy, &Proxy::LocalOrigin, &glm::dvec3::z>("OriginZ", PropertyType::Double, Strict),
            MakeProperty<Proxy, &Proxy::BoundsMin>("BoundsMin", PropertyType::Vec3, Strict),
            MakeProperty<Proxy, &Proxy::BoundsMax>("BoundsMax", PropertyType::Vec3, Strict),
            MakeProperty<Proxy, &Proxy::ProxyAsset>("ProxyAsset", PropertyType::String, Strict | PropertyFlags::AssetRef)
                .WithAssetKind("Mesh"),
            MakeProperty<Proxy, &Proxy::SourceHash>("SourceHash", PropertyType::UInt64, Strict)
        };
        RegisterChecked<Proxy>(codecs, std::move(proxy));
    }
}
