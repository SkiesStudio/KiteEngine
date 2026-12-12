#include <Kite/ComponentCodec.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/PropertyReflection.hpp>
#include <Kite/ReflectedComponentCodec.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace Kite {

    namespace {

        template<typename T>
        PropertyCodecCallbacks MakeSimpleCallbacks(std::string name) {
            PropertyCodecCallbacks cb;
            cb.Name = std::move(name);
            cb.HasFn = [](const entt::registry& registry, entt::entity entity) {
                return registry.all_of<T>(entity);
            };
            cb.CopyFn = [](const ComponentCopyContext& ctx) {
                ctx.DstRegistry.emplace_or_replace<T>(ctx.DstEntity, ctx.SrcRegistry.get<T>(ctx.SrcEntity));
            };
            cb.RemoveFn = [](entt::registry& registry, entt::entity entity) {
                registry.remove<T>(entity);
            };
            return cb;
        }

        template<typename T>
        T& EnsureComp(entt::registry& registry, entt::entity entity) {
            if (registry.all_of<T>(entity)) return registry.get<T>(entity);
            return registry.emplace<T>(entity);
        }

        void RemapCopiedEntityRefProperty(std::string_view compName,
                                          std::string_view propPath,
                                          PropertyValue& val,
                                          const ComponentCopyContext& ctx) {
            if (!ReflectionRegistry::Get().IsEntityRefProperty(compName, propPath) ||
                val.Kind != PropertyValueKind::UInt64) {
                return;
            }
            const u64 oldId = val.AsUInt64(0);
            if (oldId == 0) return;
            const auto it = ctx.UUIDMap.find(UUID(oldId));
            if (it != ctx.UUIDMap.end() &&
                ctx.DstRegistry.valid(it->second) &&
                ctx.DstRegistry.all_of<IDComponent>(it->second)) {
                val = PropertyValue::FromUInt64(static_cast<u64>(ctx.DstRegistry.get<IDComponent>(it->second).ID));
            }
        }

    } // namespace

    ComponentCodecRegistry& ComponentCodecRegistry::Get() {
        static ComponentCodecRegistry instance;
        return instance;
    }

    ComponentCodecRegistry::ComponentCodecRegistry() {
        RegisterBuiltinCodecs();
    }

    ComponentCodecRegistry::~ComponentCodecRegistry() {
        m_ShuttingDown = true;
        m_ActiveOwners.clear();
        while (!m_Codecs.empty()) {
            auto detached = std::move(m_Codecs.back());
            m_Codecs.pop_back();
            detached.reset();
        }
    }

    bool ComponentCodecRegistry::RegisterCodec(std::unique_ptr<IComponentCodec> codec) {
        return RegisterCodec(0, std::move(codec));
    }

    bool ComponentCodecRegistry::RegisterCodec(Owner owner, std::unique_ptr<IComponentCodec> codec,
                                               std::shared_ptr<void> moduleLease) {
        Registration registration(owner, std::move(moduleLease), std::move(codec));
        const auto active = [&] { return !m_ShuttingDown && (owner == 0 || m_ActiveOwners.contains(owner)); };
        if (!registration.Codec || !active()) return false;
        const std::string name(registration.Codec->GetComponentName());
        if (!active() || name.empty() || HasCodec(name) || !active()) return false;
        m_Codecs.push_back(std::make_shared<Registration>(std::move(registration)));
        return true;
    }

    void ComponentCodecRegistry::UnregisterOwner(Owner owner) noexcept {
        if (owner == 0) return;
        m_ActiveOwners.erase(owner);
        for (;;) {
            auto it = std::find_if(m_Codecs.begin(), m_Codecs.end(),
                                   [owner](const auto& entry) { return entry->OwnerId == owner; });
            if (it == m_Codecs.end()) break;
            auto detached = std::move(*it);
            m_Codecs.erase(it);
            // No vector mutation or iterator remains active across DLL code.
            // Destructors may unregister another owner or add a live owner.
            detached.reset();
        }
    }

    void ComponentCodecRegistry::CopyAllComponents(const ComponentCopyContext& ctx) const {
        const auto snapshot = m_Codecs;
        for (const auto& registration : snapshot) {
            const auto& codec = registration->Codec;
            const auto active = [&] {
                return !m_ShuttingDown && (registration->OwnerId == 0 || m_ActiveOwners.contains(registration->OwnerId));
            };
            if (codec && active() && codec->HasComponent(ctx.SrcRegistry, ctx.SrcEntity) && active()) {
                codec->CopyComponent(ctx);
            }
        }
    }

    bool ComponentCodecRegistry::HasCodec(std::string_view componentName) const {
        const auto snapshot = m_Codecs;
        for (const auto& registration : snapshot) {
            const auto& codec = registration->Codec;
            const auto active = [&] {
                return !m_ShuttingDown && (registration->OwnerId == 0 || m_ActiveOwners.contains(registration->OwnerId));
            };
            if (codec && active() && codec->GetComponentName() == componentName && active()) return true;
        }
        return false;
    }

    std::shared_ptr<ComponentCodecRegistry::Registration> ComponentCodecRegistry::FindCodec(std::string_view nameOrAlias) const {
        if (nameOrAlias.empty()) return nullptr;
        const auto snapshot = m_Codecs;
        for (const auto& registration : snapshot) {
            const auto& codec = registration->Codec;
            const auto active = [&] {
                return !m_ShuttingDown && (registration->OwnerId == 0 || m_ActiveOwners.contains(registration->OwnerId));
            };
            if (!codec || !active()) continue;
            if (codec->GetComponentName() == nameOrAlias) return registration;
            for (const auto alias : codec->GetLegacySectionAliases()) {
                if (alias == nameOrAlias) return registration;
            }
        }
        return nullptr;
    }

    std::vector<std::shared_ptr<ComponentCodecRegistry::Registration>> ComponentCodecRegistry::GetRegisteredCodecs() const {
        std::vector<std::shared_ptr<Registration>> result;
        const auto snapshot = m_Codecs;
        result.reserve(snapshot.size());
        for (const auto& registration : snapshot) {
            const auto active = [&] {
                return !m_ShuttingDown && (registration->OwnerId == 0 || m_ActiveOwners.contains(registration->OwnerId));
            };
            if (registration && registration->Codec && active()) {
                result.push_back(registration);
            }
        }
        return result;
    }

    void ComponentCodecRegistry::RegisterBuiltinCodecs() {
        // 1. TagComponent (Tier 1 Pure Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "TagComponent";
            desc.DisplayName = "Tag";
            desc.Category = "Core";
            desc.Tier = ReflectionTier::PureReflected;
            desc.CanRemove = false;
            desc.CanReset = false;
            desc.CanAddInInspector = false;
            desc.Properties = {
                MakeProperty<TagComponent, &TagComponent::Tag>("Tag", PropertyType::String)
            };
            RegisterReflectedCodec<TagComponent>(*this, std::move(desc));
        }

        // 2. EntityStateComponent (Tier 1 Pure Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "EntityStateComponent";
            desc.DisplayName = "Entity State";
            desc.Category = "Core";
            desc.Tier = ReflectionTier::PureReflected;
            desc.CanRemove = false;
            desc.CanAddInInspector = false;
            desc.Properties = {
                MakeProperty<EntityStateComponent, &EntityStateComponent::EnabledSelf>("EnabledSelf", PropertyType::Bool),
                MakeProperty<EntityStateComponent, &EntityStateComponent::VisibleSelf>("VisibleSelf", PropertyType::Bool),
                MakeProperty<EntityStateComponent, &EntityStateComponent::HiddenInGame>("HiddenInGame", PropertyType::Bool),
                MakeProperty<EntityStateComponent, &EntityStateComponent::EditorOnly>("EditorOnly", PropertyType::Bool)
            };
            RegisterReflectedCodec<EntityStateComponent>(*this, std::move(desc));
        }

        // 2b. SimulationPolicyComponent (Tier 2 Reflected with strict YAML validation & EnTT patch)
        {
            const PropertyFlags strictFlags = kDefaultPropertyFlags | PropertyFlags::StrictYaml;
            std::vector<std::string> tierNames;
            tierNames.reserve(SimulationTierOverrideNames.size());
            for (const char* name : SimulationTierOverrideNames) {
                tierNames.emplace_back(name);
            }

            TypeDescriptor desc;
            desc.TypeName = "SimulationPolicyComponent";
            desc.DisplayName = "Simulation Policy";
            desc.Category = "Simulation";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<SimulationPolicyComponent, &SimulationPolicyComponent::OptIn>("OptIn", PropertyType::Bool, strictFlags),
                MakeProperty<SimulationPolicyComponent, &SimulationPolicyComponent::PinnedFullRate>("PinnedFullRate", PropertyType::Bool, strictFlags),
                MakeProperty<SimulationPolicyComponent, &SimulationPolicyComponent::AllowThrottle>("AllowThrottle", PropertyType::Bool, strictFlags),
                MakeProperty<SimulationPolicyComponent, &SimulationPolicyComponent::AllowDormancy>("AllowDormancy", PropertyType::Bool, strictFlags),
                MakeProperty<SimulationPolicyComponent, &SimulationPolicyComponent::AllowPhysicsDetachment>("AllowPhysicsDetachment", PropertyType::Bool, strictFlags),
                MakeProperty<SimulationPolicyComponent, &SimulationPolicyComponent::InterestPoint>("InterestPoint", PropertyType::Bool, strictFlags),
                MakeProperty<SimulationPolicyComponent, &SimulationPolicyComponent::TierOverride>("TierOverride", PropertyType::Enum, strictFlags)
                    .WithEnumNames(std::move(tierNames)),
                MakeProperty<SimulationPolicyComponent, &SimulationPolicyComponent::MaxDeferralTicks>("MaxDeferralTicks", PropertyType::UInt32, strictFlags),
                MakeProperty<SimulationPolicyComponent, &SimulationPolicyComponent::Priority>("Priority", PropertyType::Int32, strictFlags)
            };
            desc.PostReadFn = [](const ComponentReadContext& ctx, void*) {
                ctx.Registry.patch<SimulationPolicyComponent>(ctx.Entity);
            };
            RegisterReflectedCodec<SimulationPolicyComponent>(*this, std::move(desc));
        }

        // 3. LayerComponent (Tier 2 Reflected with 0..31 clamping)
        {
            TypeDescriptor desc;
            desc.TypeName = "LayerComponent";
            desc.DisplayName = "Layer";
            desc.Category = "Core";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<LayerComponent, &LayerComponent::Layer>("Layer", PropertyType::UInt32)
                    .WithRange(0.0f, static_cast<float>(LayerComponent::MaxLayerIndex), 1.0f)
            };
            desc.PostDeserializeClampFn = [](void* component) {
                auto& lc = *static_cast<LayerComponent*>(component);
                lc.Layer = LayerComponent::ClampLayer(lc.Layer);
            };
            RegisterReflectedCodec<LayerComponent>(*this, std::move(desc));
        }

        // 4. GameplayTagComponent (Tier 2 Reflected with deduplicated AddTag & empty-list YAML omission)
        {
            TypeDescriptor desc;
            desc.TypeName = "GameplayTagComponent";
            desc.DisplayName = "Gameplay Tags";
            desc.Category = "Gameplay";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<GameplayTagComponent, &GameplayTagComponent::Tags>("Tags", PropertyType::StringList)
            };
            desc.PostReadFn = [](const ComponentReadContext&, void* component) {
                auto& gtc = *static_cast<GameplayTagComponent*>(component);
                std::vector<std::string> raw = std::move(gtc.Tags);
                gtc.Tags.clear();
                for (const auto& tag : raw) {
                    gtc.AddTag(tag);
                }
            };

            ReflectedCodecOverrides overrides;
            overrides.CustomWriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                const auto it = tree.Properties.find("Tags");
                if (it == tree.Properties.end() || it->second.AsStringList().empty()) {
                    return true;
                }
                out << "    GameplayTagComponent:\n      Tags:\n";
                for (const auto& tag : it->second.AsStringList()) {
                    out << "        - " << tag << "\n";
                }
                return true;
            };
            RegisterReflectedCodec<GameplayTagComponent>(*this, std::move(desc), std::move(overrides));
        }

        // 5. PlayerControllerComponent (Tier 1 Pure Reflected with EntityRef PossessedPawnUUID)
        {
            TypeDescriptor desc;
            desc.TypeName = "PlayerControllerComponent";
            desc.DisplayName = "Player Controller";
            desc.Category = "Gameplay";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<PlayerControllerComponent, &PlayerControllerComponent::PossessedPawnUUID>(
                    "PossessedPawnUUID", PropertyType::EntityUUID, kDefaultPropertyFlags | PropertyFlags::EntityRef),
                MakeProperty<PlayerControllerComponent, &PlayerControllerComponent::AutoPossessOnStart>(
                    "AutoPossessOnStart", PropertyType::Bool),
                MakeProperty<PlayerControllerComponent, &PlayerControllerComponent::PlayerIndex>(
                    "PlayerIndex", PropertyType::UInt32).WithRange(0.0f, 3.0f, 1.0f),
                MakeProperty<PlayerControllerComponent, &PlayerControllerComponent::LookSensitivity>(
                    "LookSensitivity", PropertyType::Float).WithRange(0.01f, 5.0f, 0.01f),
                MakeProperty<PlayerControllerComponent, &PlayerControllerComponent::MinPitchDeg>(
                    "MinPitchDeg", PropertyType::Float, kDefaultPropertyFlags | PropertyFlags::AngleDegrees)
                    .WithRange(-89.9f, 0.0f, 1.0f),
                MakeProperty<PlayerControllerComponent, &PlayerControllerComponent::MaxPitchDeg>(
                    "MaxPitchDeg", PropertyType::Float, kDefaultPropertyFlags | PropertyFlags::AngleDegrees)
                    .WithRange(0.0f, 89.9f, 1.0f),
                MakeProperty<PlayerControllerComponent, &PlayerControllerComponent::ConsumeInput>(
                    "ConsumeInput", PropertyType::Bool)
            };
            RegisterReflectedCodec<PlayerControllerComponent>(*this, std::move(desc));
        }

        // 6. PrefabInstanceComponent (Tier 3 CustomCodec)
        {
            TypeDescriptor desc;
            desc.TypeName = "PrefabInstanceComponent";
            desc.DisplayName = "Prefab Instance";
            desc.Category = "Core";
            desc.Tier = ReflectionTier::CustomCodec;
            desc.CanRemove = false;
            desc.CanReset = false;
            desc.CanAddInInspector = false;
            desc.CustomInspectorId = "PrefabInstanceComponent";
            BindComponentOps<PrefabInstanceComponent>(desc);
            ReflectionRegistry::Get().RegisterType(std::move(desc));

            auto cb = MakeSimpleCallbacks<PrefabInstanceComponent>("PrefabInstanceComponent");
            cb.CopyFn = [](const ComponentCopyContext& ctx) {
                const auto& src = ctx.SrcRegistry.get<PrefabInstanceComponent>(ctx.SrcEntity);
                PrefabInstanceComponent dst = src;
                if (src.IsRoot && !src.NodeEntityUUIDMap.empty() && !ctx.UUIDMap.empty()) {
                    dst.NodeEntityUUIDMap.clear();
                    for (const auto& [nodeID, oldSceneID] : src.NodeEntityUUIDMap) {
                        const auto it = ctx.UUIDMap.find(oldSceneID);
                        if (it != ctx.UUIDMap.end() &&
                            ctx.DstRegistry.valid(it->second) &&
                            ctx.DstRegistry.all_of<IDComponent>(it->second)) {
                            dst.NodeEntityUUIDMap.emplace(nodeID, ctx.DstRegistry.get<IDComponent>(it->second).ID);
                        }
                    }
                    for (auto& po : dst.PropertyOverrides) {
                        RemapCopiedEntityRefProperty(po.ComponentName, po.PropertyPath, po.Value, ctx);
                    }
                    for (auto& co : dst.ComponentOverrides) {
                        for (auto& [propPath, propVal] : co.InitialValues.Properties) {
                            RemapCopiedEntityRefProperty(co.ComponentName, propPath, propVal, ctx);
                        }
                    }
                }
                ctx.DstRegistry.emplace_or_replace<PrefabInstanceComponent>(ctx.DstEntity, std::move(dst));
            };
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& pic = ctx.Registry.get<PrefabInstanceComponent>(ctx.Entity);
                out.Properties["SourceAssetPath"] = PropertyValue::FromString(pic.SourceAssetPath);
                out.Properties["SourceUUID"] = PropertyValue::FromUInt64(static_cast<u64>(pic.SourceUUID));
                out.Properties["InstanceNodeUUID"] = PropertyValue::FromUInt64(static_cast<u64>(pic.InstanceNodeUUID));
                out.Properties["IsRoot"] = PropertyValue::FromBool(pic.IsRoot);
                out.Properties["IsDeltaInstance"] = PropertyValue::FromBool(pic.IsDeltaInstance);

                for (const auto& [nodeID, entID] : pic.NodeEntityUUIDMap) {
                    out.Properties["NodeEntityUUIDMap." + std::to_string(static_cast<u64>(nodeID))] =
                        PropertyValue::FromUInt64(static_cast<u64>(entID));
                }

                if (!pic.RemovedNodeUUIDs.empty()) {
                    std::vector<std::string> removed;
                    removed.reserve(pic.RemovedNodeUUIDs.size());
                    for (const UUID id : pic.RemovedNodeUUIDs) {
                        removed.push_back(std::to_string(static_cast<u64>(id)));
                    }
                    out.Properties["RemovedNodeUUIDs"] = PropertyValue::FromStringList(std::move(removed));
                }

                for (size_t i = 0; i < pic.ComponentOverrides.size(); ++i) {
                    const auto& co = pic.ComponentOverrides[i];
                    const std::string prefix = "ComponentOverrides[" + std::to_string(i) + "].";
                    out.Properties[prefix + "TargetNodeUUID"] = PropertyValue::FromUInt64(static_cast<u64>(co.TargetNodeUUID));
                    out.Properties[prefix + "ComponentName"] = PropertyValue::FromString(co.ComponentName);
                    out.Properties[prefix + "Added"] = PropertyValue::FromBool(co.Added);
                    for (const auto& [pPath, pVal] : co.InitialValues.Properties) {
                        out.Properties[prefix + "Prop." + pPath] = pVal;
                    }
                }

                for (size_t i = 0; i < pic.PropertyOverrides.size(); ++i) {
                    const auto& po = pic.PropertyOverrides[i];
                    const std::string prefix = "PropertyOverrides[" + std::to_string(i) + "].";
                    out.Properties[prefix + "TargetNodeUUID"] = PropertyValue::FromUInt64(static_cast<u64>(po.TargetNodeUUID));
                    out.Properties[prefix + "ComponentName"] = PropertyValue::FromString(po.ComponentName);
                    out.Properties[prefix + "PropertyPath"] = PropertyValue::FromString(po.PropertyPath);
                    out.Properties[prefix + "Remove"] = PropertyValue::FromBool(po.Remove);
                    out.Properties[prefix + "Value"] = po.Value;
                }

                for (size_t i = 0; i < pic.UnresolvedOverrides.size(); ++i) {
                    const auto& uo = pic.UnresolvedOverrides[i];
                    const std::string prefix = "UnresolvedOverrides[" + std::to_string(i) + "].";
                    out.Properties[prefix + "TargetNodeUUID"] = PropertyValue::FromUInt64(static_cast<u64>(uo.TargetNodeUUID));
                    out.Properties[prefix + "ComponentName"] = PropertyValue::FromString(uo.ComponentName);
                    out.Properties[prefix + "PropertyPath"] = PropertyValue::FromString(uo.PropertyPath);
                    out.Properties[prefix + "Remove"] = PropertyValue::FromBool(uo.Remove);
                    out.Properties[prefix + "Value"] = uo.Value;
                    out.Properties[prefix + "Reason"] = PropertyValue::FromString(uo.Reason);
                }
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& pic = EnsureComp<PrefabInstanceComponent>(ctx.Registry, ctx.Entity);
                pic.NodeEntityUUIDMap.clear();
                pic.RemovedNodeUUIDs.clear();
                pic.ComponentOverrides.clear();
                pic.PropertyOverrides.clear();
                pic.UnresolvedOverrides.clear();

                if (const auto it = tree.Properties.find("SourceAssetPath"); it != tree.Properties.end()) pic.SourceAssetPath = it->second.AsString();
                if (const auto it = tree.Properties.find("SourceUUID"); it != tree.Properties.end()) pic.SourceUUID = UUID(it->second.AsUInt64(0));
                if (const auto it = tree.Properties.find("InstanceNodeUUID"); it != tree.Properties.end()) pic.InstanceNodeUUID = UUID(it->second.AsUInt64(0));
                if (const auto it = tree.Properties.find("IsRoot"); it != tree.Properties.end()) pic.IsRoot = it->second.AsBool(pic.IsRoot);
                if (const auto it = tree.Properties.find("IsDeltaInstance"); it != tree.Properties.end()) pic.IsDeltaInstance = it->second.AsBool(false);

                for (const auto& [k, v] : tree.Properties) {
                    if (k.starts_with("NodeEntityUUIDMap.")) {
                        try {
                            const u64 nodeID = std::stoull(k.substr(18));
                            if (nodeID != 0) pic.NodeEntityUUIDMap[UUID(nodeID)] = UUID(v.AsUInt64(0));
                        } catch (...) {}
                    }
                }

                if (const auto it = tree.Properties.find("RemovedNodeUUIDs"); it != tree.Properties.end()) {
                    for (const auto& s : it->second.AsStringList()) {
                        try {
                            const u64 id = std::stoull(s);
                            if (id != 0) pic.RemovedNodeUUIDs.push_back(UUID(id));
                        } catch (...) {}
                    }
                }

                for (size_t i = 0; ; ++i) {
                    const std::string prefix = "ComponentOverrides[" + std::to_string(i) + "].";
                    const auto compIt = tree.Properties.find(prefix + "ComponentName");
                    if (compIt == tree.Properties.end()) break;
                    PrefabComponentOverride co;
                    co.ComponentName = compIt->second.AsString();
                    if (const auto it = tree.Properties.find(prefix + "TargetNodeUUID"); it != tree.Properties.end()) co.TargetNodeUUID = UUID(it->second.AsUInt64(0));
                    if (const auto it = tree.Properties.find(prefix + "Added"); it != tree.Properties.end()) co.Added = it->second.AsBool(true);
                    co.InitialValues.ComponentName = co.ComponentName;
                    const std::string propPrefix = prefix + "Prop.";
                    for (const auto& [k, v] : tree.Properties) {
                        if (k.starts_with(propPrefix)) {
                            co.InitialValues.Properties[k.substr(propPrefix.size())] = v;
                        }
                    }
                    pic.ComponentOverrides.push_back(std::move(co));
                }

                for (size_t i = 0; ; ++i) {
                    const std::string prefix = "PropertyOverrides[" + std::to_string(i) + "].";
                    const auto pathIt = tree.Properties.find(prefix + "PropertyPath");
                    if (pathIt == tree.Properties.end()) break;
                    PrefabPropertyOverride po;
                    po.PropertyPath = pathIt->second.AsString();
                    if (const auto it = tree.Properties.find(prefix + "TargetNodeUUID"); it != tree.Properties.end()) po.TargetNodeUUID = UUID(it->second.AsUInt64(0));
                    if (const auto it = tree.Properties.find(prefix + "ComponentName"); it != tree.Properties.end()) po.ComponentName = it->second.AsString();
                    if (const auto it = tree.Properties.find(prefix + "Remove"); it != tree.Properties.end()) po.Remove = it->second.AsBool(false);
                    if (const auto it = tree.Properties.find(prefix + "Value"); it != tree.Properties.end()) po.Value = it->second;
                    pic.PropertyOverrides.push_back(std::move(po));
                }

                for (size_t i = 0; ; ++i) {
                    const std::string prefix = "UnresolvedOverrides[" + std::to_string(i) + "].";
                    const auto compIt = tree.Properties.find(prefix + "ComponentName");
                    if (compIt == tree.Properties.end()) break;
                    PrefabUnresolvedOverride uo;
                    uo.ComponentName = compIt->second.AsString();
                    if (const auto it = tree.Properties.find(prefix + "TargetNodeUUID"); it != tree.Properties.end()) uo.TargetNodeUUID = UUID(it->second.AsUInt64(0));
                    if (const auto it = tree.Properties.find(prefix + "PropertyPath"); it != tree.Properties.end()) uo.PropertyPath = it->second.AsString();
                    if (const auto it = tree.Properties.find(prefix + "Remove"); it != tree.Properties.end()) uo.Remove = it->second.AsBool(false);
                    if (const auto it = tree.Properties.find(prefix + "Value"); it != tree.Properties.end()) uo.Value = it->second;
                    if (const auto it = tree.Properties.find(prefix + "Reason"); it != tree.Properties.end()) uo.Reason = it->second.AsString();
                    pic.UnresolvedOverrides.push_back(std::move(uo));
                }
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                auto getS = [&](std::string_view k) {
                    const auto it = tree.Properties.find(std::string(k));
                    return it != tree.Properties.end() ? it->second.AsString() : std::string{};
                };
                auto getU = [&](std::string_view k) {
                    const auto it = tree.Properties.find(std::string(k));
                    return it != tree.Properties.end() ? it->second.AsUInt64(0) : 0ull;
                };
                auto getB = [&](std::string_view k, bool fallback) {
                    const auto it = tree.Properties.find(std::string(k));
                    return it != tree.Properties.end() ? it->second.AsBool(fallback) : fallback;
                };
                const bool isRoot = getB("IsRoot", false);
                const bool isDelta = getB("IsDeltaInstance", false);
                out << "    PrefabInstanceComponent:\n";
                out << "      SourceAssetPath: " << getS("SourceAssetPath") << "\n";
                out << "      SourceUUID: " << getU("SourceUUID") << "\n";
                out << "      InstanceNodeUUID: " << getU("InstanceNodeUUID") << "\n";
                out << "      IsRoot: " << (isRoot ? "true" : "false") << "\n";

                const bool hasNodeMap = std::any_of(tree.Properties.begin(), tree.Properties.end(),
                    [](const auto& kv) { return kv.first.starts_with("NodeEntityUUIDMap."); });
                const bool hasRemoved = tree.Properties.contains("RemovedNodeUUIDs");
                const bool hasCompOv = tree.Properties.contains("ComponentOverrides[0].ComponentName");
                const bool hasPropOv = tree.Properties.contains("PropertyOverrides[0].PropertyPath");
                const bool hasUnresOv = tree.Properties.contains("UnresolvedOverrides[0].ComponentName");

                if (!isDelta && !hasNodeMap && !hasRemoved && !hasCompOv && !hasPropOv && !hasUnresOv) {
                    return true;
                }

                out << "      IsDeltaInstance: " << (isDelta ? "true" : "false") << "\n";

                if (hasNodeMap) {
                    out << "      NodeEntityUUIDMap:\n";
                    for (const auto& [k, v] : tree.Properties) {
                        if (!k.starts_with("NodeEntityUUIDMap.")) continue;
                        out << "        - Node: " << k.substr(18) << "\n";
                        out << "          Entity: " << v.AsUInt64(0) << "\n";
                    }
                }

                if (hasRemoved) {
                    const auto& list = tree.Properties.at("RemovedNodeUUIDs").AsStringList();
                    if (!list.empty()) {
                        out << "      RemovedNodeUUIDs:\n";
                        for (const auto& item : list) {
                            out << "        - " << item << "\n";
                        }
                    }
                }

                if (hasCompOv) {
                    out << "      ComponentOverrides:\n";
                    for (size_t i = 0; ; ++i) {
                        const std::string prefix = "ComponentOverrides[" + std::to_string(i) + "].";
                        const auto compIt = tree.Properties.find(prefix + "ComponentName");
                        if (compIt == tree.Properties.end()) break;
                        out << "        - TargetNodeUUID: " << getU(prefix + "TargetNodeUUID") << "\n";
                        out << "          Component: " << CodecYaml::EscapeQuotedString(compIt->second.AsString()) << "\n";
                        out << "          Added: " << (getB(prefix + "Added", true) ? "true" : "false") << "\n";
                        const std::string propPrefix = prefix + "Prop.";
                        bool anyProp = false;
                        for (const auto& [k, _] : tree.Properties) {
                            if (k.starts_with(propPrefix)) {
                                anyProp = true;
                                break;
                            }
                        }
                        if (anyProp) {
                            out << "          Properties:\n";
                            for (const auto& [k, v] : tree.Properties) {
                                if (!k.starts_with(propPrefix)) continue;
                                out << "            - Path: " << CodecYaml::EscapeQuotedString(k.substr(propPrefix.size())) << "\n";
                                out << "              Kind: " << CodecYaml::PropertyKindToString(v.Kind) << "\n";
                                out << "              Value: " << CodecYaml::FormatPropertyValue(v) << "\n";
                            }
                        }
                    }
                }

                if (hasPropOv) {
                    out << "      PropertyOverrides:\n";
                    for (size_t i = 0; ; ++i) {
                        const std::string prefix = "PropertyOverrides[" + std::to_string(i) + "].";
                        const auto pathIt = tree.Properties.find(prefix + "PropertyPath");
                        if (pathIt == tree.Properties.end()) break;
                        const auto valIt = tree.Properties.find(prefix + "Value");
                        const PropertyValue val = (valIt != tree.Properties.end()) ? valIt->second : PropertyValue::Null();
                        out << "        - TargetNodeUUID: " << getU(prefix + "TargetNodeUUID") << "\n";
                        out << "          Component: " << CodecYaml::EscapeQuotedString(getS(prefix + "ComponentName")) << "\n";
                        out << "          Path: " << CodecYaml::EscapeQuotedString(pathIt->second.AsString()) << "\n";
                        out << "          Kind: " << CodecYaml::PropertyKindToString(val.Kind) << "\n";
                        out << "          Value: " << CodecYaml::FormatPropertyValue(val) << "\n";
                        out << "          Remove: " << (getB(prefix + "Remove", false) ? "true" : "false") << "\n";
                    }
                }

                if (hasUnresOv) {
                    out << "      UnresolvedOverrides:\n";
                    for (size_t i = 0; ; ++i) {
                        const std::string prefix = "UnresolvedOverrides[" + std::to_string(i) + "].";
                        const auto compIt = tree.Properties.find(prefix + "ComponentName");
                        if (compIt == tree.Properties.end()) break;
                        const auto valIt = tree.Properties.find(prefix + "Value");
                        const PropertyValue val = (valIt != tree.Properties.end()) ? valIt->second : PropertyValue::Null();
                        out << "        - TargetNodeUUID: " << getU(prefix + "TargetNodeUUID") << "\n";
                        out << "          Component: " << CodecYaml::EscapeQuotedString(compIt->second.AsString()) << "\n";
                        out << "          Path: " << CodecYaml::EscapeQuotedString(getS(prefix + "PropertyPath")) << "\n";
                        out << "          Kind: " << CodecYaml::PropertyKindToString(val.Kind) << "\n";
                        out << "          Value: " << CodecYaml::FormatPropertyValue(val) << "\n";
                        out << "          Remove: " << (getB(prefix + "Remove", false) ? "true" : "false") << "\n";
                        out << "          Reason: " << CodecYaml::EscapeQuotedString(getS(prefix + "Reason")) << "\n";
                    }
                }
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "PrefabInstanceComponent";
                enum class Section {
                    Top,
                    NodeMap,
                    RemovedNodes,
                    ComponentOverrides,
                    ComponentOverrideProps,
                    PropertyOverrides,
                    UnresolvedOverrides
                };
                Section sec = Section::Top;
                std::vector<std::string> removedNodes;

                std::string curNodeKey;
                int compOvIdx = -1;
                std::string curCompPropPath;
                PropertyValueKind curCompPropKind = PropertyValueKind::Null;

                int propOvIdx = -1;
                PropertyValueKind curPropOvKind = PropertyValueKind::Null;
                std::string curPropOvRawVal;
                bool hasCurPropOvVal = false;

                int unresOvIdx = -1;
                PropertyValueKind curUnresKind = PropertyValueKind::Null;
                std::string curUnresRawVal;
                bool hasCurUnresVal = false;

                auto flushPropOvVal = [&]() {
                    if (propOvIdx >= 0 && hasCurPropOvVal) {
                        PropertyValue parsed;
                        if (CodecYaml::ParsePropertyValue(curPropOvKind, curPropOvRawVal, parsed)) {
                            out.Properties["PropertyOverrides[" + std::to_string(propOvIdx) + "].Value"] = std::move(parsed);
                        }
                    }
                    curPropOvKind = PropertyValueKind::Null;
                    curPropOvRawVal.clear();
                    hasCurPropOvVal = false;
                };
                auto flushUnresVal = [&]() {
                    if (unresOvIdx >= 0 && hasCurUnresVal) {
                        PropertyValue parsed;
                        if (CodecYaml::ParsePropertyValue(curUnresKind, curUnresRawVal, parsed)) {
                            out.Properties["UnresolvedOverrides[" + std::to_string(unresOvIdx) + "].Value"] = std::move(parsed);
                        }
                    }
                    curUnresKind = PropertyValueKind::Null;
                    curUnresRawVal.clear();
                    hasCurUnresVal = false;
                };
                std::string curCompPropRawVal;
                bool hasCurCompPropVal = false;
                auto flushCompPropVal = [&]() {
                    if (compOvIdx >= 0 && !curCompPropPath.empty() && hasCurCompPropVal) {
                        PropertyValue parsed;
                        if (CodecYaml::ParsePropertyValue(curCompPropKind, curCompPropRawVal, parsed)) {
                            out.Properties["ComponentOverrides[" + std::to_string(compOvIdx) + "].Prop." + curCompPropPath] = std::move(parsed);
                        }
                    }
                    curCompPropPath.clear();
                    curCompPropKind = PropertyValueKind::Null;
                    curCompPropRawVal.clear();
                    hasCurCompPropVal = false;
                };

                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty()) continue;

                    const size_t indent = line.find_first_not_of(" \t");
                    if (indent <= 6 && !trimmed.starts_with("- ")) {
                        flushPropOvVal();
                        flushUnresVal();
                        flushCompPropVal();
                        if (trimmed == "NodeEntityUUIDMap:") { sec = Section::NodeMap; curNodeKey.clear(); continue; }
                        if (trimmed == "RemovedNodeUUIDs:") { sec = Section::RemovedNodes; continue; }
                        if (trimmed == "ComponentOverrides:") { sec = Section::ComponentOverrides; continue; }
                        if (trimmed == "PropertyOverrides:") { sec = Section::PropertyOverrides; continue; }
                        if (trimmed == "UnresolvedOverrides:") { sec = Section::UnresolvedOverrides; continue; }
                        sec = Section::Top;
                    }

                    if (sec == Section::RemovedNodes && trimmed.starts_with("- ")) {
                        const std::string idStr = CodecYaml::Trim(std::string_view(trimmed).substr(2));
                        if (!idStr.empty()) removedNodes.push_back(idStr);
                        continue;
                    }

                    const bool isListItem = trimmed.starts_with("- ");
                    std::string cleanLine = isListItem ? CodecYaml::Trim(std::string_view(trimmed).substr(2)) : trimmed;

                    if (sec == Section::ComponentOverrides || sec == Section::ComponentOverrideProps) {
                        if (indent <= 8 && isListItem) {
                            flushCompPropVal();
                            sec = Section::ComponentOverrides;
                            ++compOvIdx;
                        } else if (trimmed == "Properties:") {
                            flushCompPropVal();
                            sec = Section::ComponentOverrideProps;
                            continue;
                        }
                    } else if (sec == Section::PropertyOverrides && isListItem) {
                        flushPropOvVal();
                        ++propOvIdx;
                    } else if (sec == Section::UnresolvedOverrides && isListItem) {
                        flushUnresVal();
                        ++unresOvIdx;
                    } else if (sec == Section::NodeMap && isListItem) {
                        curNodeKey.clear();
                    }

                    std::string k, v;
                    std::string_view rawAfterColon;
                    if (!CodecYaml::TrySplitKeyValue(cleanLine, k, v, &rawAfterColon)) continue;

                    try {
                        bool b = false;
                        switch (sec) {
                            case Section::Top:
                                if (k == "SourceAssetPath") out.Properties[k] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(rawAfterColon));
                                else if (k == "SourceUUID" || k == "InstanceNodeUUID") out.Properties[k] = PropertyValue::FromUInt64(std::stoull(v));
                                else if ((k == "IsRoot" || k == "IsDeltaInstance") && CodecYaml::ParseBool(v, b)) out.Properties[k] = PropertyValue::FromBool(b);
                                break;
                            case Section::NodeMap:
                                if (k == "Node") curNodeKey = v;
                                else if (k == "Entity" && !curNodeKey.empty()) {
                                    out.Properties["NodeEntityUUIDMap." + curNodeKey] = PropertyValue::FromUInt64(std::stoull(v));
                                }
                                break;
                            case Section::ComponentOverrides:
                                if (compOvIdx >= 0) {
                                    const std::string p = "ComponentOverrides[" + std::to_string(compOvIdx) + "].";
                                    if (k == "TargetNodeUUID") out.Properties[p + "TargetNodeUUID"] = PropertyValue::FromUInt64(std::stoull(v));
                                    else if (k == "Component") out.Properties[p + "ComponentName"] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(rawAfterColon));
                                    else if (k == "Added" && CodecYaml::ParseBool(v, b)) out.Properties[p + "Added"] = PropertyValue::FromBool(b);
                                }
                                break;
                            case Section::ComponentOverrideProps:
                                if (compOvIdx >= 0) {
                                    if (isListItem) flushCompPropVal();
                                    if (k == "Path") curCompPropPath = CodecYaml::UnescapeQuotedString(rawAfterColon);
                                    else if (k == "Kind") curCompPropKind = CodecYaml::StringToPropertyKind(v);
                                    else if (k == "Value") {
                                        curCompPropRawVal = std::string(rawAfterColon);
                                        hasCurCompPropVal = true;
                                    }
                                }
                                break;
                            case Section::PropertyOverrides:
                                if (propOvIdx >= 0) {
                                    const std::string p = "PropertyOverrides[" + std::to_string(propOvIdx) + "].";
                                    if (k == "TargetNodeUUID") out.Properties[p + "TargetNodeUUID"] = PropertyValue::FromUInt64(std::stoull(v));
                                    else if (k == "Component") out.Properties[p + "ComponentName"] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(rawAfterColon));
                                    else if (k == "Path") out.Properties[p + "PropertyPath"] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(rawAfterColon));
                                    else if (k == "Kind") curPropOvKind = CodecYaml::StringToPropertyKind(v);
                                    else if (k == "Value") { curPropOvRawVal = std::string(rawAfterColon); hasCurPropOvVal = true; }
                                    else if (k == "Remove" && CodecYaml::ParseBool(v, b)) out.Properties[p + "Remove"] = PropertyValue::FromBool(b);
                                }
                                break;
                            case Section::UnresolvedOverrides:
                                if (unresOvIdx >= 0) {
                                    const std::string p = "UnresolvedOverrides[" + std::to_string(unresOvIdx) + "].";
                                    if (k == "TargetNodeUUID") out.Properties[p + "TargetNodeUUID"] = PropertyValue::FromUInt64(std::stoull(v));
                                    else if (k == "Component") out.Properties[p + "ComponentName"] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(rawAfterColon));
                                    else if (k == "Path") out.Properties[p + "PropertyPath"] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(rawAfterColon));
                                    else if (k == "Kind") curUnresKind = CodecYaml::StringToPropertyKind(v);
                                    else if (k == "Value") { curUnresRawVal = std::string(rawAfterColon); hasCurUnresVal = true; }
                                    else if (k == "Remove" && CodecYaml::ParseBool(v, b)) out.Properties[p + "Remove"] = PropertyValue::FromBool(b);
                                    else if (k == "Reason") out.Properties[p + "Reason"] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(rawAfterColon));
                                }
                                break;
                            case Section::RemovedNodes:
                                break;
                        }
                    } catch (...) {}
                }
                flushCompPropVal();
                flushPropOvVal();
                flushUnresVal();
                if (!removedNodes.empty()) {
                    out.Properties["RemovedNodeUUIDs"] = PropertyValue::FromStringList(std::move(removedNodes));
                }
                return true;
            };
            RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 7. TransformComponent (Tier 2 Reflected with EnTT patch)
        {
            TypeDescriptor desc;
            desc.TypeName = "TransformComponent";
            desc.DisplayName = "Transform";
            desc.Category = "Core";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.CanRemove = false;
            desc.CanAddInInspector = false;
            const PropertyFlags kHiddenLwcFlags =
                PropertyFlags::Serialized | PropertyFlags::PrefabOverridable | PropertyFlags::HiddenInInspector;
            desc.Properties = {
                MakeProperty<TransformComponent, &TransformComponent::Translation>("Translation", PropertyType::Vec3),
                MakeProperty<TransformComponent, &TransformComponent::Rotation>("Rotation", PropertyType::Quat),
                MakeProperty<TransformComponent, &TransformComponent::Scale>("Scale", PropertyType::Vec3),
                MakeProperty<TransformComponent, &TransformComponent::UseDoubleTranslation>("UseDoubleTranslation", PropertyType::Bool, kHiddenLwcFlags),
                MakeSubProperty<TransformComponent, &TransformComponent::TranslationD, &glm::dvec3::x>("TranslationDX", PropertyType::Double, kHiddenLwcFlags),
                MakeSubProperty<TransformComponent, &TransformComponent::TranslationD, &glm::dvec3::y>("TranslationDY", PropertyType::Double, kHiddenLwcFlags),
                MakeSubProperty<TransformComponent, &TransformComponent::TranslationD, &glm::dvec3::z>("TranslationDZ", PropertyType::Double, kHiddenLwcFlags)
            };
            desc.PostReadFn = [](const ComponentReadContext& ctx, void*) {
                if (auto* tc = ctx.Registry.try_get<TransformComponent>(ctx.Entity)) {
                    if (tc->UseDoubleTranslation) {
                        tc->Translation = glm::vec3(tc->TranslationD);
                    } else {
                        tc->TranslationD = glm::dvec3(tc->Translation);
                    }
                    tc->WorldTranslationD = tc->TranslationD;
                }
                ctx.Registry.patch<TransformComponent>(ctx.Entity);
            };
            RegisterReflectedCodec<TransformComponent>(*this, std::move(desc));
        }

        // 8. HierarchyComponent (Tier 3 CustomCodec)
        {
            TypeDescriptor desc;
            desc.TypeName = "HierarchyComponent";
            desc.DisplayName = "Hierarchy";
            desc.Category = "Core";
            desc.Tier = ReflectionTier::CustomCodec;
            desc.CanRemove = false;
            desc.CanReset = false;
            desc.CanAddInInspector = false;
            desc.CustomInspectorId = "HierarchyComponent";
            BindComponentOps<HierarchyComponent>(desc);
            ReflectionRegistry::Get().RegisterType(std::move(desc));

            PropertyCodecCallbacks cb;
            cb.Name = "HierarchyComponent";
            cb.HasFn = [](const entt::registry& registry, entt::entity entity) {
                return registry.all_of<HierarchyComponent>(entity);
            };
            cb.CopyFn = [](const ComponentCopyContext&) {};
            cb.RemoveFn = [](entt::registry& registry, entt::entity entity) {
                registry.remove<HierarchyComponent>(entity);
            };
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& hc = ctx.Registry.get<HierarchyComponent>(ctx.Entity);
                u64 parentUUID = 0;
                if (hc.Parent != entt::null && ctx.Registry.valid(hc.Parent) && ctx.Registry.all_of<IDComponent>(hc.Parent)) {
                    parentUUID = ctx.Registry.get<IDComponent>(hc.Parent).ID;
                }
                out.Properties["ParentUUID"] = PropertyValue::FromUInt64(parentUUID);
                out.Properties["InheritTransform"] = PropertyValue::FromBool(hc.InheritTransform);
                out.Properties["InheritScale"] = PropertyValue::FromBool(hc.InheritScale);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& hc = EnsureComp<HierarchyComponent>(ctx.Registry, ctx.Entity);
                if (const auto it = tree.Properties.find("InheritTransform"); it != tree.Properties.end()) {
                    hc.InheritTransform = it->second.AsBool(hc.InheritTransform);
                }
                if (const auto it = tree.Properties.find("InheritScale"); it != tree.Properties.end()) {
                    hc.InheritScale = it->second.AsBool(hc.InheritScale);
                }
                if (ctx.EntityUUIDMap) {
                    const auto it = tree.Properties.find("ParentUUID");
                    const u64 parentId = it != tree.Properties.end() ? it->second.AsUInt64(0) : 0ull;
                    entt::entity desiredParent = entt::null;
                    if (parentId != 0) {
                        const auto found = ctx.EntityUUIDMap->find(UUID(parentId));
                        if (found != ctx.EntityUUIDMap->end() && ctx.Registry.valid(found->second)) {
                            desiredParent = found->second;
                        }
                    }
                    if (hc.Parent != desiredParent) {
                        if (hc.Parent != entt::null && ctx.Registry.valid(hc.Parent) && ctx.Registry.all_of<HierarchyComponent>(hc.Parent)) {
                            auto& oldSiblings = ctx.Registry.get<HierarchyComponent>(hc.Parent).Children;
                            oldSiblings.erase(std::remove(oldSiblings.begin(), oldSiblings.end(), ctx.Entity), oldSiblings.end());
                        }
                        hc.Parent = desiredParent;
                        if (desiredParent != entt::null) {
                            auto& parentHc = EnsureComp<HierarchyComponent>(ctx.Registry, desiredParent);
                            if (std::find(parentHc.Children.begin(), parentHc.Children.end(), ctx.Entity) == parentHc.Children.end()) {
                                parentHc.Children.push_back(ctx.Entity);
                            }
                        }
                    }
                }
                ctx.Registry.patch<HierarchyComponent>(ctx.Entity);
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                const auto pIt = tree.Properties.find("ParentUUID");
                const auto tIt = tree.Properties.find("InheritTransform");
                const auto sIt = tree.Properties.find("InheritScale");
                const u64 parentUUID = pIt != tree.Properties.end() ? pIt->second.AsUInt64(0) : 0ull;
                const bool inheritTransform = tIt != tree.Properties.end() ? tIt->second.AsBool(true) : true;
                const bool inheritScale = sIt != tree.Properties.end() ? sIt->second.AsBool(true) : true;
                out << "    HierarchyComponent:\n";
                out << "      Parent: " << parentUUID << "\n";
                out << "      InheritTransform: " << (inheritTransform ? "true" : "false") << "\n";
                out << "      InheritScale: " << (inheritScale ? "true" : "false") << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "HierarchyComponent";
                for (const auto& line : lines) {
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                    bool b = false;
                    if (k == "Parent" || k == "ParentUUID") {
                        try { out.Properties["ParentUUID"] = PropertyValue::FromUInt64(std::stoull(v)); } catch (...) {}
                    } else if ((k == "InheritTransform" || k == "InheritScale") && CodecYaml::ParseBool(v, b)) {
                        out.Properties[k] = PropertyValue::FromBool(b);
                    }
                }
                return true;
            };
            RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 8B. WorldStreamingSourceComponent (M43-A0.2 PureReflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "WorldStreamingSourceComponent";
            desc.DisplayName = "World Streaming Source";
            desc.Category = "World";
            desc.Tier = ReflectionTier::PureReflected;
            desc.CanRemove = true;
            desc.CanAddInInspector = true;
            desc.Properties = {
                MakeProperty<WorldStreamingSourceComponent, &WorldStreamingSourceComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<WorldStreamingSourceComponent, &WorldStreamingSourceComponent::RadiusScale>(
                    "RadiusScale", PropertyType::Float, kDefaultPropertyFlags | PropertyFlags::StrictYaml),
                MakeProperty<WorldStreamingSourceComponent, &WorldStreamingSourceComponent::Priority>("Priority", PropertyType::Int32),
                MakeProperty<WorldStreamingSourceComponent, &WorldStreamingSourceComponent::FollowMainCamera>("FollowMainCamera", PropertyType::Bool)
            };
            ReflectedCodecOverrides overrides;
            overrides.CustomReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& tree) {
                const auto* type = ReflectionRegistry::Get().FindType("WorldStreamingSourceComponent");
                if (!type || !ReflectedCodecDetail::ReadYamlLinesToDescriptor(*type, lines, tree)) return false;
                const auto radius = tree.Properties.find("RadiusScale");
                return radius == tree.Properties.end() || radius->second.AsFloat(0.0f) > 0.0f;
            };
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& tree) {
                const auto* type = ReflectionRegistry::Get().FindType("WorldStreamingSourceComponent");
                const auto* source = ctx.Registry.try_get<WorldStreamingSourceComponent>(ctx.Entity);
                return type && source && std::isfinite(source->RadiusScale) && source->RadiusScale > 0.0f &&
                       ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*type, source, tree);
            };
            RegisterReflectedCodec<WorldStreamingSourceComponent>(*this, std::move(desc), std::move(overrides));
        }

        // Transient & Passive Level 0 components (CopyComponent only; SupportsPropertyTree() == false)
        RegisterCodec(std::make_unique<FunctionalComponentCodec<PawnControlInputComponent, void(*)(const ComponentCopyContext&)>>(
            "PawnControlInputComponent", [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<PawnControlInputComponent>(ctx.SrcEntity);
                copy.ResetTransient();
                ctx.DstRegistry.emplace_or_replace<PawnControlInputComponent>(ctx.DstEntity, copy);
            }));
        RegisterCodec(std::make_unique<FunctionalComponentCodec<PassiveExtensionComponent, void(*)(const ComponentCopyContext&)>>(
            "PassiveExtensionComponent", [](const ComponentCopyContext& ctx) {
                ctx.DstRegistry.emplace_or_replace<PassiveExtensionComponent>(
                    ctx.DstEntity, ctx.SrcRegistry.get<PassiveExtensionComponent>(ctx.SrcEntity));
            }));
    }

} // namespace Kite
