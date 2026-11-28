#include <Axle/ComponentCodec.hpp>
#include <Axle/DataComponents.hpp>

#include <algorithm>
#include <stdexcept>

namespace Axle {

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
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& pic = ctx.Registry.get<PrefabInstanceComponent>(ctx.Entity);
                out.Properties["SourceAssetPath"] = PropertyValue::FromString(pic.SourceAssetPath);
                out.Properties["SourceUUID"] = PropertyValue::FromUInt64(static_cast<u64>(pic.SourceUUID));
                out.Properties["InstanceNodeUUID"] = PropertyValue::FromUInt64(static_cast<u64>(pic.InstanceNodeUUID));
                out.Properties["IsRoot"] = PropertyValue::FromBool(pic.IsRoot);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& pic = EnsureComp<PrefabInstanceComponent>(ctx.Registry, ctx.Entity);
                if (const auto it = tree.Properties.find("SourceAssetPath"); it != tree.Properties.end()) pic.SourceAssetPath = it->second.AsString();
                if (const auto it = tree.Properties.find("SourceUUID"); it != tree.Properties.end()) pic.SourceUUID = UUID(it->second.AsUInt64(0));
                if (const auto it = tree.Properties.find("InstanceNodeUUID"); it != tree.Properties.end()) pic.InstanceNodeUUID = UUID(it->second.AsUInt64(0));
                if (const auto it = tree.Properties.find("IsRoot"); it != tree.Properties.end()) pic.IsRoot = it->second.AsBool(pic.IsRoot);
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
                const auto itR = tree.Properties.find("IsRoot");
                const bool isRoot = itR != tree.Properties.end() ? itR->second.AsBool(false) : false;
                out << "    PrefabInstanceComponent:\n";
                out << "      SourceAssetPath: " << getS("SourceAssetPath") << "\n";
                out << "      SourceUUID: " << getU("SourceUUID") << "\n";
                out << "      InstanceNodeUUID: " << getU("InstanceNodeUUID") << "\n";
                out << "      IsRoot: " << (isRoot ? "true" : "false") << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "PrefabInstanceComponent";
                for (const auto& line : lines) {
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                    try {
                        bool b = false;
                        if (k == "SourceAssetPath") out.Properties[k] = PropertyValue::FromString(v);
                        else if (k == "SourceUUID" || k == "InstanceNodeUUID") out.Properties[k] = PropertyValue::FromUInt64(std::stoull(v));
                        else if (k == "IsRoot" && CodecYaml::ParseBool(v, b)) out.Properties[k] = PropertyValue::FromBool(b);
                    } catch (...) {}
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

} // namespace Axle
