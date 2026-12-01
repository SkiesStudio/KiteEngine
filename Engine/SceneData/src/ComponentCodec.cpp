#include <Kite/ComponentCodec.hpp>
#include <Kite/DataComponents.hpp>

#include <algorithm>
#include <charconv>
#include <limits>
#include <stdexcept>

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

        constexpr std::pair<const char*, bool SimulationPolicyComponent::*> SimulationPolicyFlags[]{
            {"OptIn", &SimulationPolicyComponent::OptIn},
            {"PinnedFullRate", &SimulationPolicyComponent::PinnedFullRate},
            {"AllowThrottle", &SimulationPolicyComponent::AllowThrottle},
            {"AllowDormancy", &SimulationPolicyComponent::AllowDormancy},
            {"AllowPhysicsDetachment", &SimulationPolicyComponent::AllowPhysicsDetachment},
            {"InterestPoint", &SimulationPolicyComponent::InterestPoint}
        };

        const char* GetSimulationTierOverrideName(SimulationTierOverride tier) {
            const auto index = static_cast<size_t>(tier);
            return index < SimulationTierOverrideNames.size()
                ? SimulationTierOverrideNames[index] : SimulationTierOverrideNames[0];
        }

        void ReadSimulationPolicyTree(const ComponentPropertyTree& tree, SimulationPolicyComponent& policy) {
            for (const auto& [name, field] : SimulationPolicyFlags) {
                if (const auto it = tree.Properties.find(name); it != tree.Properties.end()) {
                    policy.*field = it->second.AsBool(policy.*field);
                }
            }
            if (const auto it = tree.Properties.find("TierOverride"); it != tree.Properties.end()) {
                const auto name = it->second.AsString();
                const auto tier = std::find(SimulationTierOverrideNames.begin(), SimulationTierOverrideNames.end(), name);
                if (tier != SimulationTierOverrideNames.end()) {
                    policy.TierOverride = static_cast<SimulationTierOverride>(tier - SimulationTierOverrideNames.begin());
                }
            }
            if (const auto it = tree.Properties.find("MaxDeferralTicks"); it != tree.Properties.end()) {
                policy.MaxDeferralTicks = static_cast<uint32_t>(std::min<uint64_t>(
                    it->second.AsUInt64(policy.MaxDeferralTicks), std::numeric_limits<uint32_t>::max()));
            }
            if (const auto it = tree.Properties.find("Priority"); it != tree.Properties.end()) {
                policy.Priority = static_cast<int32_t>(std::clamp<int64_t>(it->second.AsInt(policy.Priority),
                    std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()));
            }
        }

        bool IsEntityRefPropertyPath(std::string_view compName, std::string_view propPath) {
            if (compName == "PlayerControllerComponent" && propPath == "PossessedPawnUUID") return true;
            if (compName == "CameraFollowComponent" && (propPath == "FollowTarget" || propPath == "LookAtTarget")) return true;
            if (compName == "BoneSocketComponent" && propPath == "TargetEntityUUID") return true;
            if (compName == "UICanvasComponent" && propPath == "DataSourceEntityID") return true;
            if (compName == "ScriptStackComponent" && propPath.starts_with("Slots[")) {
                const size_t pos = propPath.find("].EntityFields.");
                if (pos != std::string_view::npos) return true;
            }
            return false;
        }

        void RemapCopiedEntityRefProperty(std::string_view compName,
                                          std::string_view propPath,
                                          PropertyValue& val,
                                          const ComponentCopyContext& ctx) {
            if (!IsEntityRefPropertyPath(compName, propPath) || val.Kind != PropertyValueKind::UInt64) return;
            const u64 oldId = val.AsUInt64(0);
            if (oldId == 0) return;
            const auto it = ctx.UUIDMap.find(UUID(oldId));
            if (it != ctx.UUIDMap.end() && ctx.DstRegistry.valid(it->second) && ctx.DstRegistry.all_of<IDComponent>(it->second)) {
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
            auto it = std::find_if(m_Codecs.begin(), m_Codecs.end(), [owner](const auto& entry) { return entry->OwnerId == owner; });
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
            const auto active = [&] { return !m_ShuttingDown && (registration->OwnerId == 0 || m_ActiveOwners.contains(registration->OwnerId)); };
            if (codec && active() && codec->HasComponent(ctx.SrcRegistry, ctx.SrcEntity) && active()) codec->CopyComponent(ctx);
        }
    }

    bool ComponentCodecRegistry::HasCodec(std::string_view componentName) const {
        const auto snapshot = m_Codecs;
        for (const auto& registration : snapshot) {
            const auto& codec = registration->Codec;
            const auto active = [&] { return !m_ShuttingDown && (registration->OwnerId == 0 || m_ActiveOwners.contains(registration->OwnerId)); };
            if (codec && active() && codec->GetComponentName() == componentName && active()) return true;
        }
        return false;
    }

    std::shared_ptr<ComponentCodecRegistry::Registration> ComponentCodecRegistry::FindCodec(std::string_view nameOrAlias) const {
        if (nameOrAlias.empty()) return nullptr;
        const auto snapshot = m_Codecs;
        for (const auto& registration : snapshot) {
            const auto& codec = registration->Codec;
            const auto active = [&] { return !m_ShuttingDown && (registration->OwnerId == 0 || m_ActiveOwners.contains(registration->OwnerId)); };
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
            const auto active = [&] { return !m_ShuttingDown && (registration->OwnerId == 0 || m_ActiveOwners.contains(registration->OwnerId)); };
            if (registration && registration->Codec && active()) {
                result.push_back(registration);
            }
        }
        return result;
    }

    void ComponentCodecRegistry::RegisterBuiltinCodecs() {
        // 1. TagComponent
        {
            auto cb = MakeSimpleCallbacks<TagComponent>("TagComponent");
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& tc = ctx.Registry.get<TagComponent>(ctx.Entity);
                out.Properties["Tag"] = PropertyValue::FromString(tc.Tag);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& tc = EnsureComp<TagComponent>(ctx.Registry, ctx.Entity);
                if (const auto it = tree.Properties.find("Tag"); it != tree.Properties.end()) {
                    tc.Tag = it->second.AsString();
                }
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                const auto it = tree.Properties.find("Tag");
                const std::string tag = it != tree.Properties.end() ? it->second.AsString() : "";
                out << "    TagComponent:\n      Tag: " << tag << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "TagComponent";
                for (const auto& line : lines) {
                    std::string k, v;
                    if (CodecYaml::TrySplitKeyValue(line, k, v) && k == "Tag") {
                        out.Properties["Tag"] = PropertyValue::FromString(v);
                    }
                }
                return true;
            };
            RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 2. EntityStateComponent
        {
            auto cb = MakeSimpleCallbacks<EntityStateComponent>("EntityStateComponent");
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& s = ctx.Registry.get<EntityStateComponent>(ctx.Entity);
                out.Properties["EnabledSelf"] = PropertyValue::FromBool(s.EnabledSelf);
                out.Properties["VisibleSelf"] = PropertyValue::FromBool(s.VisibleSelf);
                out.Properties["HiddenInGame"] = PropertyValue::FromBool(s.HiddenInGame);
                out.Properties["EditorOnly"] = PropertyValue::FromBool(s.EditorOnly);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& s = EnsureComp<EntityStateComponent>(ctx.Registry, ctx.Entity);
                if (const auto it = tree.Properties.find("EnabledSelf"); it != tree.Properties.end()) s.EnabledSelf = it->second.AsBool(s.EnabledSelf);
                if (const auto it = tree.Properties.find("VisibleSelf"); it != tree.Properties.end()) s.VisibleSelf = it->second.AsBool(s.VisibleSelf);
                if (const auto it = tree.Properties.find("HiddenInGame"); it != tree.Properties.end()) s.HiddenInGame = it->second.AsBool(s.HiddenInGame);
                if (const auto it = tree.Properties.find("EditorOnly"); it != tree.Properties.end()) s.EditorOnly = it->second.AsBool(s.EditorOnly);
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                auto flag = [&](std::string_view key, bool def) {
                    const auto it = tree.Properties.find(std::string(key));
                    return (it != tree.Properties.end() ? it->second.AsBool(def) : def) ? "true" : "false";
                };
                out << "    EntityStateComponent:\n";
                out << "      EnabledSelf: " << flag("EnabledSelf", true) << "\n";
                out << "      VisibleSelf: " << flag("VisibleSelf", true) << "\n";
                out << "      HiddenInGame: " << flag("HiddenInGame", false) << "\n";
                out << "      EditorOnly: " << flag("EditorOnly", false) << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "EntityStateComponent";
                for (const auto& line : lines) {
                    std::string k, v;
                    bool b = false;
                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                    if ((k == "EnabledSelf" || k == "VisibleSelf" || k == "HiddenInGame" || k == "EditorOnly") &&
                        CodecYaml::ParseBool(v, b)) {
                        out.Properties[k] = PropertyValue::FromBool(b);
                    }
                }
                return true;
            };
            RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        {
            auto cb = MakeSimpleCallbacks<SimulationPolicyComponent>("SimulationPolicyComponent");
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& policy = ctx.Registry.get<SimulationPolicyComponent>(ctx.Entity);
                for (const auto& [name, field] : SimulationPolicyFlags) {
                    out.Properties[name] = PropertyValue::FromBool(policy.*field);
                }
                out.Properties["TierOverride"] = PropertyValue::FromString(GetSimulationTierOverrideName(policy.TierOverride));
                out.Properties["MaxDeferralTicks"] = PropertyValue::FromUInt64(policy.MaxDeferralTicks);
                out.Properties["Priority"] = PropertyValue::FromInt(policy.Priority);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& policy = EnsureComp<SimulationPolicyComponent>(ctx.Registry, ctx.Entity);
                ReadSimulationPolicyTree(tree, policy);
                ctx.Registry.patch<SimulationPolicyComponent>(ctx.Entity);
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                SimulationPolicyComponent policy;
                ReadSimulationPolicyTree(tree, policy);
                out << "    SimulationPolicyComponent:\n";
                for (const auto& [name, field] : SimulationPolicyFlags) {
                    out << "      " << name << ": " << (policy.*field ? "true" : "false") << "\n";
                }
                out << "      TierOverride: " << GetSimulationTierOverrideName(policy.TierOverride) << "\n"
                    << "      MaxDeferralTicks: " << policy.MaxDeferralTicks << "\n"
                    << "      Priority: " << policy.Priority << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "SimulationPolicyComponent";
                for (const auto& line : lines) {
                    std::string key, value;
                    if (!CodecYaml::TrySplitKeyValue(line, key, value)) continue;
                    if (key == "TierOverride") {
                        if (std::find(SimulationTierOverrideNames.begin(), SimulationTierOverrideNames.end(), value) ==
                            SimulationTierOverrideNames.end()) return false;
                        out.Properties[key] = PropertyValue::FromString(value);
                    } else if (key == "MaxDeferralTicks") {
                        uint32_t ticks = 0;
                        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), ticks);
                        if (error != std::errc{} || end != value.data() + value.size()) return false;
                        out.Properties[key] = PropertyValue::FromUInt64(ticks);
                    } else if (key == "Priority") {
                        int32_t priority = 0;
                        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), priority);
                        if (error != std::errc{} || end != value.data() + value.size()) return false;
                        out.Properties[key] = PropertyValue::FromInt(priority);
                    } else {
                        for (const auto& [name, field] : SimulationPolicyFlags) {
                            if (key != name) continue;
                            bool flag = false;
                            if (!CodecYaml::ParseBool(value, flag)) return false;
                            out.Properties[key] = PropertyValue::FromBool(flag);
                            break;
                        }
                    }
                }
                return true;
            };
            RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 3. LayerComponent
        {
            auto cb = MakeSimpleCallbacks<LayerComponent>("LayerComponent");
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& lc = ctx.Registry.get<LayerComponent>(ctx.Entity);
                out.Properties["Layer"] = PropertyValue::FromUInt64(LayerComponent::ClampLayer(lc.Layer));
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& lc = EnsureComp<LayerComponent>(ctx.Registry, ctx.Entity);
                if (const auto it = tree.Properties.find("Layer"); it != tree.Properties.end()) {
                    const uint64_t val = it->second.AsUInt64(0);
                    lc.Layer = LayerComponent::ClampLayer(val > LayerComponent::MaxLayerIndex ? LayerComponent::MaxLayerIndex : static_cast<u32>(val));
                }
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                const auto it = tree.Properties.find("Layer");
                const u32 layer = it != tree.Properties.end()
                    ? LayerComponent::ClampLayer(static_cast<u32>(it->second.AsUInt64(0)))
                    : 0u;
                out << "    LayerComponent:\n      Layer: " << layer << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "LayerComponent";
                for (const auto& line : lines) {
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                    if (k == "Layer") {
                        try {
                            const int parsed = std::stoi(v);
                            out.Properties["Layer"] = PropertyValue::FromUInt64(
                                LayerComponent::ClampLayer(parsed < 0 ? 0u : static_cast<u32>(parsed)));
                        } catch (...) {}
                    }
                }
                return true;
            };
            RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 4. GameplayTagComponent
        {
            auto cb = MakeSimpleCallbacks<GameplayTagComponent>("GameplayTagComponent");
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& gtc = ctx.Registry.get<GameplayTagComponent>(ctx.Entity);
                out.Properties["Tags"] = PropertyValue::FromStringList(gtc.Tags);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& gtc = EnsureComp<GameplayTagComponent>(ctx.Registry, ctx.Entity);
                if (const auto it = tree.Properties.find("Tags"); it != tree.Properties.end()) {
                    gtc.Tags.clear();
                    for (const auto& tag : it->second.AsStringList()) {
                        gtc.AddTag(tag);
                    }
                }
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                const auto it = tree.Properties.find("Tags");
                if (it == tree.Properties.end() || it->second.AsStringList().empty()) return true;
                out << "    GameplayTagComponent:\n      Tags:\n";
                for (const auto& tag : it->second.AsStringList()) {
                    out << "        - " << tag << "\n";
                }
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "GameplayTagComponent";
                std::vector<std::string> tags;
                for (const auto& line : lines) {
                    const std::string t = CodecYaml::Trim(line);
                    if (t.rfind("- ", 0) == 0) {
                        const std::string val = CodecYaml::Trim(t.substr(2));
                        if (!val.empty()) tags.push_back(val);
                    }
                }
                out.Properties["Tags"] = PropertyValue::FromStringList(std::move(tags));
                return true;
            };
            RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 5. PlayerControllerComponent
        {
            auto cb = MakeSimpleCallbacks<PlayerControllerComponent>("PlayerControllerComponent");
            cb.CopyFn = [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<PlayerControllerComponent>(ctx.SrcEntity);
                if (static_cast<u64>(copy.PossessedPawnUUID) != 0) {
                    const auto it = ctx.UUIDMap.find(copy.PossessedPawnUUID);
                    if (it != ctx.UUIDMap.end() &&
                        ctx.DstRegistry.valid(it->second) &&
                        ctx.DstRegistry.all_of<IDComponent>(it->second)) {
                        copy.PossessedPawnUUID = ctx.DstRegistry.get<IDComponent>(it->second).ID;
                    }
                }
                ctx.DstRegistry.emplace_or_replace<PlayerControllerComponent>(ctx.DstEntity, copy);
            };
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& pcc = ctx.Registry.get<PlayerControllerComponent>(ctx.Entity);
                out.Properties["PossessedPawnUUID"] = PropertyValue::FromUInt64(static_cast<u64>(pcc.PossessedPawnUUID));
                out.Properties["AutoPossessOnStart"] = PropertyValue::FromBool(pcc.AutoPossessOnStart);
                out.Properties["PlayerIndex"] = PropertyValue::FromUInt64(static_cast<u32>(pcc.PlayerIndex));
                out.Properties["LookSensitivity"] = PropertyValue::FromFloat(pcc.LookSensitivity);
                out.Properties["MinPitchDeg"] = PropertyValue::FromFloat(pcc.MinPitchDeg);
                out.Properties["MaxPitchDeg"] = PropertyValue::FromFloat(pcc.MaxPitchDeg);
                out.Properties["ConsumeInput"] = PropertyValue::FromBool(pcc.ConsumeInput);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& pcc = EnsureComp<PlayerControllerComponent>(ctx.Registry, ctx.Entity);
                if (const auto it = tree.Properties.find("PossessedPawnUUID"); it != tree.Properties.end()) {
                    UUID pawnUUID(it->second.AsUInt64(0));
                    if (ctx.EntityUUIDMap && static_cast<u64>(pawnUUID) != 0) {
                        const auto mapped = ctx.EntityUUIDMap->find(pawnUUID);
                        if (mapped != ctx.EntityUUIDMap->end() &&
                            ctx.Registry.valid(mapped->second) &&
                            ctx.Registry.all_of<IDComponent>(mapped->second)) {
                            pawnUUID = ctx.Registry.get<IDComponent>(mapped->second).ID;
                        }
                    }
                    pcc.PossessedPawnUUID = pawnUUID;
                }
                if (const auto it = tree.Properties.find("AutoPossessOnStart"); it != tree.Properties.end()) pcc.AutoPossessOnStart = it->second.AsBool(pcc.AutoPossessOnStart);
                if (const auto it = tree.Properties.find("PlayerIndex"); it != tree.Properties.end()) pcc.PlayerIndex = static_cast<u8>(it->second.AsUInt64(pcc.PlayerIndex));
                if (const auto it = tree.Properties.find("LookSensitivity"); it != tree.Properties.end()) pcc.LookSensitivity = it->second.AsFloat(pcc.LookSensitivity);
                if (const auto it = tree.Properties.find("MinPitchDeg"); it != tree.Properties.end()) pcc.MinPitchDeg = it->second.AsFloat(pcc.MinPitchDeg);
                if (const auto it = tree.Properties.find("MaxPitchDeg"); it != tree.Properties.end()) pcc.MaxPitchDeg = it->second.AsFloat(pcc.MaxPitchDeg);
                if (const auto it = tree.Properties.find("ConsumeInput"); it != tree.Properties.end()) pcc.ConsumeInput = it->second.AsBool(pcc.ConsumeInput);
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                auto getU = [&](std::string_view k) {
                    const auto it = tree.Properties.find(std::string(k));
                    return it != tree.Properties.end() ? it->second.AsUInt64(0) : 0ull;
                };
                auto getB = [&](std::string_view k, bool def) {
                    const auto it = tree.Properties.find(std::string(k));
                    return (it != tree.Properties.end() ? it->second.AsBool(def) : def) ? "true" : "false";
                };
                auto getF = [&](std::string_view k, float def) {
                    const auto it = tree.Properties.find(std::string(k));
                    return it != tree.Properties.end() ? it->second.AsFloat(def) : def;
                };
                out << "    PlayerControllerComponent:\n";
                out << "      PossessedPawnUUID: " << getU("PossessedPawnUUID") << "\n";
                out << "      AutoPossessOnStart: " << getB("AutoPossessOnStart", true) << "\n";
                out << "      PlayerIndex: " << getU("PlayerIndex") << "\n";
                out << "      LookSensitivity: " << getF("LookSensitivity", 0.15f) << "\n";
                out << "      MinPitchDeg: " << getF("MinPitchDeg", -85.0f) << "\n";
                out << "      MaxPitchDeg: " << getF("MaxPitchDeg", 85.0f) << "\n";
                out << "      ConsumeInput: " << getB("ConsumeInput", true) << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "PlayerControllerComponent";
                for (const auto& line : lines) {
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                    try {
                        bool b = false;
                        if (k == "PossessedPawnUUID") out.Properties[k] = PropertyValue::FromUInt64(std::stoull(v));
                        else if (k == "AutoPossessOnStart" && CodecYaml::ParseBool(v, b)) out.Properties[k] = PropertyValue::FromBool(b);
                        else if (k == "PlayerIndex") out.Properties[k] = PropertyValue::FromUInt64(static_cast<u8>(std::stoi(v)));
                        else if (k == "LookSensitivity" || k == "MinPitchDeg" || k == "MaxPitchDeg") out.Properties[k] = PropertyValue::FromFloat(std::stof(v));
                        else if (k == "ConsumeInput" && CodecYaml::ParseBool(v, b)) out.Properties[k] = PropertyValue::FromBool(b);
                    } catch (...) {}
                }
                return true;
            };
            RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 6. PrefabInstanceComponent
        {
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

        // 7. TransformComponent
        {
            auto cb = MakeSimpleCallbacks<TransformComponent>("TransformComponent");
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& tc = ctx.Registry.get<TransformComponent>(ctx.Entity);
                out.Properties["Translation"] = PropertyValue::FromVec3(tc.Translation);
                out.Properties["Rotation"] = PropertyValue::FromQuat(tc.Rotation);
                out.Properties["Scale"] = PropertyValue::FromVec3(tc.Scale);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& tc = EnsureComp<TransformComponent>(ctx.Registry, ctx.Entity);
                if (const auto it = tree.Properties.find("Translation"); it != tree.Properties.end()) tc.Translation = it->second.AsVec3(tc.Translation);
                if (const auto it = tree.Properties.find("Rotation"); it != tree.Properties.end()) tc.Rotation = it->second.AsQuat(tc.Rotation);
                if (const auto it = tree.Properties.find("Scale"); it != tree.Properties.end()) tc.Scale = it->second.AsVec3(tc.Scale);
                ctx.Registry.patch<TransformComponent>(ctx.Entity);
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                out << "    TransformComponent:\n";
                const auto tIt = tree.Properties.find("Translation");
                const auto rIt = tree.Properties.find("Rotation");
                const auto sIt = tree.Properties.find("Scale");
                CodecYaml::WriteVec3(out, "Translation", tIt != tree.Properties.end() ? tIt->second.AsVec3() : glm::vec3(0.0f));
                CodecYaml::WriteQuat(out, "Rotation", rIt != tree.Properties.end() ? rIt->second.AsQuat() : glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
                CodecYaml::WriteVec3(out, "Scale", sIt != tree.Properties.end() ? sIt->second.AsVec3(glm::vec3(1.0f)) : glm::vec3(1.0f));
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "TransformComponent";
                for (const auto& line : lines) {
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                    glm::vec3 vec3{ 0.0f };
                    glm::quat quat{ 1.0f, 0.0f, 0.0f, 0.0f };
                    if (k == "Translation" && CodecYaml::ParseVec3(v, vec3)) out.Properties[k] = PropertyValue::FromVec3(vec3);
                    else if (k == "Rotation" && CodecYaml::ParseQuat(v, quat)) out.Properties[k] = PropertyValue::FromQuat(quat);
                    else if (k == "Scale" && CodecYaml::ParseVec3(v, vec3)) out.Properties[k] = PropertyValue::FromVec3(vec3);
                }
                return true;
            };
            RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 8. HierarchyComponent (CopyComponent intentionally leaves Parent/Children to SceneData::Copy / Scene::Copy remapping)
        {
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

        // Transient & Passive Level 0 components (CopyComponent only; SupportsPropertyTree() == false)
        RegisterCodec(std::make_unique<FunctionalComponentCodec<PawnControlInputComponent, void(*)(const ComponentCopyContext&)>>(
            "PawnControlInputComponent", [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<PawnControlInputComponent>(ctx.SrcEntity);
                copy.ResetTransient();
                ctx.DstRegistry.emplace_or_replace<PawnControlInputComponent>(ctx.DstEntity, copy);
            }));
        RegisterCodec(std::make_unique<FunctionalComponentCodec<PassiveExtensionComponent, void(*)(const ComponentCopyContext&)>>(
            "PassiveExtensionComponent", [](const ComponentCopyContext& ctx) {
                ctx.DstRegistry.emplace_or_replace<PassiveExtensionComponent>(ctx.DstEntity, ctx.SrcRegistry.get<PassiveExtensionComponent>(ctx.SrcEntity));
            }));
    }

} // namespace Kite
