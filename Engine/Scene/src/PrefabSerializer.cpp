#include <Axle/PrefabSerializer.hpp>
#include "SceneCodecUserContext.hpp"

#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/CameraComponents.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/MaterialComponentCodec.hpp>
#include <Axle/MeshResourceResolver.hpp>
#include <Axle/Path.hpp>
#include <Axle/PhysicsComponents.hpp>
#include <Axle/ScenePhysicsBridge.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/UI/UIParser.hpp>
#include <Axle/UIComponents.hpp>
#include <Axle/VFXComponents.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace Axle {

    namespace {

        std::string_view PropertyKindToString(PropertyValueKind kind) {
            switch (kind) {
                case PropertyValueKind::Null:       return "null";
                case PropertyValueKind::Bool:       return "bool";
                case PropertyValueKind::Int64:      return "int64";
                case PropertyValueKind::UInt64:     return "uint64";
                case PropertyValueKind::Float:      return "float";
                case PropertyValueKind::Double:     return "double";
                case PropertyValueKind::String:     return "string";
                case PropertyValueKind::Vec2:       return "vec2";
                case PropertyValueKind::Vec3:       return "vec3";
                case PropertyValueKind::Vec4:       return "vec4";
                case PropertyValueKind::Quat:       return "quat";
                case PropertyValueKind::IVec3:      return "ivec3";
                case PropertyValueKind::StringList: return "stringList";
                default:                            return "null";
            }
        }

        PropertyValueKind StringToPropertyKind(std::string_view s) {
            if (s == "bool")       return PropertyValueKind::Bool;
            if (s == "int64")      return PropertyValueKind::Int64;
            if (s == "uint64")     return PropertyValueKind::UInt64;
            if (s == "float")      return PropertyValueKind::Float;
            if (s == "double")     return PropertyValueKind::Double;
            if (s == "string")     return PropertyValueKind::String;
            if (s == "vec2")       return PropertyValueKind::Vec2;
            if (s == "vec3")       return PropertyValueKind::Vec3;
            if (s == "vec4")       return PropertyValueKind::Vec4;
            if (s == "quat")       return PropertyValueKind::Quat;
            if (s == "ivec3")      return PropertyValueKind::IVec3;
            if (s == "stringList") return PropertyValueKind::StringList;
            return PropertyValueKind::Null;
        }

        void WritePropertyValueBlock(AssetBlock& propBlock, const std::string& path, const PropertyValue& val) {
            propBlock.SetString("path", path);
            propBlock.SetString("kind", std::string(PropertyKindToString(val.Kind)));
            switch (val.Kind) {
                case PropertyValueKind::Null:
                    propBlock.SetString("value", "");
                    break;
                case PropertyValueKind::Bool:
                    propBlock.SetBool("value", val.BoolVal);
                    break;
                case PropertyValueKind::Int64:
                    propBlock.SetInt64("value", val.IntVal);
                    break;
                case PropertyValueKind::UInt64:
                    propBlock.SetUInt64("value", val.UIntVal);
                    break;
                case PropertyValueKind::Float:
                    propBlock.SetFloat("value", val.AsFloat());
                    break;
                case PropertyValueKind::Double:
                    propBlock.SetDouble("value", val.DoubleVal);
                    break;
                case PropertyValueKind::String:
                    propBlock.SetString("value", val.StringVal);
                    break;
                case PropertyValueKind::Vec2:
                    propBlock.SetVec2("value", val.AsVec2());
                    break;
                case PropertyValueKind::Vec3:
                    propBlock.SetVec3("value", val.AsVec3());
                    break;
                case PropertyValueKind::Vec4:
                    propBlock.SetVec4("value", val.AsVec4());
                    break;
                case PropertyValueKind::Quat: {
                    const glm::quat q = val.AsQuat();
                    propBlock.SetVec4("value", glm::vec4(q.w, q.x, q.y, q.z));
                    break;
                }
                case PropertyValueKind::IVec3: {
                    const glm::ivec3 iv = val.AsIVec3();
                    propBlock.Properties.push_back({
                        "value",
                        "[" + std::to_string(iv.x) + ", " + std::to_string(iv.y) + ", " + std::to_string(iv.z) + "]",
                        {}
                    });
                    break;
                }
                case PropertyValueKind::StringList:
                    propBlock.SetStringArray("value", val.StringListVal);
                    break;
            }
        }

        bool TryParseStrictInt64(std::string_view raw, int64_t& out) {
            std::string trimmed = CodecYaml::Trim(raw);
            if (trimmed.empty()) return false;
            try {
                size_t idx = 0;
                long long parsed = std::stoll(trimmed, &idx, 10);
                if (idx != trimmed.size()) return false;
                out = static_cast<int64_t>(parsed);
                return true;
            } catch (...) {
                return false;
            }
        }

        bool TryParseStrictUInt64(std::string_view raw, uint64_t& out) {
            std::string trimmed = CodecYaml::Trim(raw);
            if (trimmed.empty() || trimmed.front() == '-') return false;
            try {
                size_t idx = 0;
                unsigned long long parsed = std::stoull(trimmed, &idx, 10);
                if (idx != trimmed.size()) return false;
                out = static_cast<uint64_t>(parsed);
                return true;
            } catch (...) {
                return false;
            }
        }

        bool TryParseStrictFloat(std::string_view raw, float& out) {
            std::string trimmed = CodecYaml::Trim(raw);
            if (trimmed.empty()) return false;
            try {
                size_t idx = 0;
                float parsed = std::stof(trimmed, &idx);
                if (idx != trimmed.size() || !std::isfinite(parsed)) return false;
                out = parsed;
                return true;
            } catch (...) {
                return false;
            }
        }

        bool TryParseStrictDouble(std::string_view raw, double& out) {
            std::string trimmed = CodecYaml::Trim(raw);
            if (trimmed.empty()) return false;
            try {
                size_t idx = 0;
                double parsed = std::stod(trimmed, &idx);
                if (idx != trimmed.size() || !std::isfinite(parsed)) return false;
                out = parsed;
                return true;
            } catch (...) {
                return false;
            }
        }

        bool ReadPropertyValueBlock(const AssetBlock& propBlock, std::string& outPath, PropertyValue& outVal) {
            outPath = propBlock.GetString("path", "");
            if (outPath.empty()) return false;
            const auto kind = StringToPropertyKind(propBlock.GetString("kind", "null"));
            const auto* prop = propBlock.GetProperty("value");
            switch (kind) {
                case PropertyValueKind::Null:
                    outVal = PropertyValue::Null();
                    break;
                case PropertyValueKind::Bool:
                    outVal = PropertyValue::FromBool(prop ? prop->AsBool(false) : false);
                    break;
                case PropertyValueKind::Int64: {
                    int64_t iv = 0;
                    if (!prop || !TryParseStrictInt64(prop->RawValue, iv)) return false;
                    outVal = PropertyValue::FromInt(iv);
                    break;
                }
                case PropertyValueKind::UInt64: {
                    uint64_t uv = 0;
                    if (!prop || !TryParseStrictUInt64(prop->RawValue, uv)) return false;
                    outVal = PropertyValue::FromUInt64(uv);
                    break;
                }
                case PropertyValueKind::Float: {
                    float fv = 0.0f;
                    if (!prop || !TryParseStrictFloat(prop->RawValue, fv)) return false;
                    outVal = PropertyValue::FromFloat(fv);
                    break;
                }
                case PropertyValueKind::Double: {
                    double dv = 0.0;
                    if (!prop || !TryParseStrictDouble(prop->RawValue, dv)) return false;
                    outVal = PropertyValue::FromDouble(dv);
                    break;
                }
                case PropertyValueKind::String:
                    outVal = PropertyValue::FromString(prop ? prop->AsString() : std::string{});
                    break;
                case PropertyValueKind::Vec2:
                    outVal = PropertyValue::FromVec2(prop ? prop->AsVec2() : glm::vec2(0.0f));
                    break;
                case PropertyValueKind::Vec3:
                    outVal = PropertyValue::FromVec3(prop ? prop->AsVec3() : glm::vec3(0.0f));
                    break;
                case PropertyValueKind::Vec4:
                    outVal = PropertyValue::FromVec4(prop ? prop->AsVec4() : glm::vec4(0.0f));
                    break;
                case PropertyValueKind::Quat: {
                    const glm::vec4 qv = prop ? prop->AsVec4(glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)) : glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                    outVal = PropertyValue::FromQuat(glm::quat(qv.x, qv.y, qv.z, qv.w));
                    break;
                }
                case PropertyValueKind::IVec3: {
                    glm::ivec3 iv(0);
                    if (prop) {
                        const glm::vec3 fv = prop->AsVec3(glm::vec3(0.0f));
                        iv = glm::ivec3(static_cast<int>(fv.x), static_cast<int>(fv.y), static_cast<int>(fv.z));
                        CodecYaml::ParseIVec3(prop->RawValue, iv);
                    }
                    outVal = PropertyValue::FromIVec3(iv);
                    break;
                }
                case PropertyValueKind::StringList:
                    outVal = PropertyValue::FromStringList(prop ? prop->AsStringArray() : std::vector<std::string>{});
                    break;
            }
            return true;
        }

        void SyncTagAndTransformToComponents(PrefabNode& node) {
            auto& tagTree = node.Components["TagComponent"];
            tagTree.ComponentName = "TagComponent";
            tagTree.Properties["Tag"] = PropertyValue::FromString(node.Tag);

            auto& trTree = node.Components["TransformComponent"];
            trTree.ComponentName = "TransformComponent";
            trTree.Properties["Translation"] = PropertyValue::FromVec3(node.Transform.Translation);
            trTree.Properties["Rotation"] = PropertyValue::FromQuat(node.Transform.Rotation);
            trTree.Properties["Scale"] = PropertyValue::FromVec3(node.Transform.Scale);
        }

        void SyncComponentsToTagAndTransform(PrefabNode& node) {
            if (const auto* p = node.FindProperty("TagComponent", "Tag")) {
                node.Tag = p->AsString();
            }
            if (const auto* t = node.FindProperty("TransformComponent", "Translation")) {
                node.Transform.Translation = t->AsVec3(node.Transform.Translation);
            }
            if (const auto* r = node.FindProperty("TransformComponent", "Rotation")) {
                node.Transform.Rotation = r->AsQuat(node.Transform.Rotation);
            }
            if (const auto* s = node.FindProperty("TransformComponent", "Scale")) {
                node.Transform.Scale = s->AsVec3(node.Transform.Scale);
            }
        }

        bool CollectHierarchy(Entity current, std::vector<Entity>& outEntities) {
            if (!current || std::find(outEntities.begin(), outEntities.end(), current) != outEntities.end()) return false;
            outEntities.push_back(current);

            if (current.HasComponent<HierarchyComponent>()) {
                const auto& hc = current.GetComponent<HierarchyComponent>();
                const auto& reg = current.GetScene()->GetRegistry();
                for (auto childHandle : hc.Children) {
                    if (childHandle != entt::null && reg.valid(childHandle)) {
                        Entity childEntity{ childHandle, current.GetScene() };
                        if (!childEntity.HasComponent<HierarchyComponent>() ||
                            childEntity.GetComponent<HierarchyComponent>().Parent != static_cast<entt::entity>(current)) {
                            continue;
                        }
                        if (!CollectHierarchy(childEntity, outEntities)) return false;
                    }
                }
            }
            return true;
        }

        bool ParseExtensionStreamSections(const std::string& encoded, std::vector<UnknownComponentSection>& outSections) {
            UnknownComponentSection current;
            const auto flush = [&]() -> bool {
                if (current.SectionName.empty()) return true;
                if (std::any_of(outSections.begin(), outSections.end(), [&](const auto& other) {
                    return other.SectionName == current.SectionName;
                })) {
                    return false;
                }
                outSections.push_back(std::move(current));
                current = {};
                return true;
            };
            std::istringstream input(encoded);
            std::string line;
            while (std::getline(input, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.starts_with("    ") && !line.starts_with("     ") && line.ends_with(':')) {
                    if (!flush()) return false;
                    current.SectionName = line.substr(4, line.size() - 5);
                } else if (!current.SectionName.empty()) {
                    current.Lines.push_back(line);
                }
            }
            return flush();
        }

        bool FlattenAndValidateNodes(PrefabNode& node,
                                     UUID expectedParentUUID,
                                     std::vector<PrefabNode>& outFlat,
                                     std::unordered_set<u64>& seenUUIDs,
                                     std::string* outError) {
            if (static_cast<u64>(node.NodeUUID) == 0) {
                node.NodeUUID = UUID();
            }
            if (!seenUUIDs.insert(static_cast<u64>(node.NodeUUID)).second) {
                if (outError) *outError = "Duplicate PrefabNode UUID in prefab document";
                return false;
            }
            node.ParentUUID = expectedParentUUID;
            SyncTagAndTransformToComponents(node);

            PrefabNode copy = node;
            copy.Children.clear();
            outFlat.push_back(std::move(copy));

            for (auto& child : node.Children) {
                if (!FlattenAndValidateNodes(child, node.NodeUUID, outFlat, seenUUIDs, outError)) {
                    return false;
                }
            }
            return true;
        }

        struct EntityRollbackGuard {
            Scene* TargetScene = nullptr;
            PhysicsScene* TargetPhysics = nullptr;
            std::vector<Entity> Created;
            bool Committed = false;

            ~EntityRollbackGuard() {
                if (Committed || !TargetScene) return;
                for (auto it = Created.rbegin(); it != Created.rend(); ++it) {
                    if (*it && TargetScene->GetRegistry().valid(static_cast<entt::entity>(*it))) {
                        TargetScene->DestroyEntity(*it, TargetPhysics);
                    }
                }
            }
        };

    } // namespace

    bool PrefabSerializer::IsPrefabFile(const std::filesystem::path& filepath) {
        if (!FileSystem::Exists(filepath)) return false;
        return AssetDSL::PeekAssetKindFromFile(PathToUtf8(filepath)) == AssetKind::Prefab;
    }

    bool PrefabSerializer::IsPrefabSource(std::string_view source) {
        return AssetDSL::PeekAssetKind(source) == AssetKind::Prefab;
    }

    PrefabDocument PrefabSerializer::CaptureFromEntity(Entity rootEntity,
                                                         PhysicsScene* physicsScene,
                                                         const SceneSerializerContext* context) {
        PrefabDocument doc;
        if (!rootEntity || !rootEntity.GetScene()) return doc;

        RegisterRuntimeComponentCodecs();

        std::vector<Entity> hierarchy;
        if (!CollectHierarchy(rootEntity, hierarchy) || hierarchy.empty()) return doc;

        std::unordered_set<u64> seenIDs;
        for (const auto& e : hierarchy) {
            if (!e.HasComponent<IDComponent>()) return doc;
            const u64 id = static_cast<u64>(e.GetUUID());
            if (id == 0 || !seenIDs.insert(id).second) return doc;
        }

        Scene* scene = rootEntity.GetScene();
        auto& registry = scene->GetRegistry();
        const auto codecs = ComponentCodecRegistry::Get().GetRegisteredCodecs();

        std::unordered_map<u64, PrefabNode> nodeMap;
        for (const auto& e : hierarchy) {
            const entt::entity handle = static_cast<entt::entity>(e);
            PrefabNode node;
            node.NodeUUID = e.GetUUID();
            node.Tag = e.HasComponent<TagComponent>() ? e.GetComponent<TagComponent>().Tag : "Entity";
            if (e.HasComponent<TransformComponent>()) {
                node.Transform = e.GetComponent<TransformComponent>();
            }
            if (e.HasComponent<HierarchyComponent>()) {
                const auto& hc = e.GetComponent<HierarchyComponent>();
                node.InheritTransform = hc.InheritTransform;
                node.InheritScale = hc.InheritScale;
                if (e != rootEntity && hc.Parent != entt::null && registry.valid(hc.Parent) && registry.all_of<IDComponent>(hc.Parent)) {
                    node.ParentUUID = registry.get<IDComponent>(hc.Parent).ID;
                }
            }

            std::string writeError;
            SceneCodecUserContext userCtx{ context, physicsScene, false, &writeError };
            ComponentWriteContext writeCtx{ registry, handle, &userCtx, true };
            for (const auto& reg : codecs) {
                if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) continue;
                const std::string_view compName = reg->Codec->GetComponentName();
                if (compName == "HierarchyComponent" || compName == "PrefabInstanceComponent") continue;
                if (!reg->Codec->HasComponent(registry, handle)) continue;

                ComponentPropertyTree tree;
                tree.ComponentName = std::string(compName);
                if (!reg->Codec->WritePropertyTree(writeCtx, tree)) return doc;
                node.Components.emplace(tree.ComponentName, std::move(tree));
            }
            SyncTagAndTransformToComponents(node);

            if (const auto* passive = scene->GetPassiveSections(e)) {
                node.PassiveSections = *passive;
            }
            std::ostringstream extStream;
            if (!scene->SerializeExtensions(e, extStream)) return doc;
            if (context && context->CustomEntitySerializer) {
                context->CustomEntitySerializer(e, extStream);
            }
            if (!ParseExtensionStreamSections(extStream.str(), node.PassiveSections)) return doc;

            nodeMap.emplace(static_cast<u64>(node.NodeUUID), std::move(node));
        }

        std::function<PrefabNode(Entity)> buildTree = [&](Entity current) -> PrefabNode {
            PrefabNode result = std::move(nodeMap.at(static_cast<u64>(current.GetUUID())));
            if (current.HasComponent<HierarchyComponent>()) {
                const auto& hc = current.GetComponent<HierarchyComponent>();
                for (auto childHandle : hc.Children) {
                    if (childHandle != entt::null && registry.valid(childHandle)) {
                        Entity childEnt{ childHandle, scene };
                        if (childEnt.HasComponent<HierarchyComponent>() &&
                            childEnt.GetComponent<HierarchyComponent>().Parent == static_cast<entt::entity>(current)) {
                            const u64 cid = static_cast<u64>(childEnt.GetUUID());
                            if (nodeMap.contains(cid)) {
                                result.Children.push_back(buildTree(childEnt));
                            }
                        }
                    }
                }
            }
            return result;
        };

        doc.SchemaVersion = 1;
        doc.Name = rootEntity.HasComponent<TagComponent>() ? rootEntity.GetComponent<TagComponent>().Tag : "New_Prefab";
        doc.RootNode = buildTree(rootEntity);
        doc.IsValid = true;
        return doc;
    }

    bool PrefabSerializer::Serialize(const std::filesystem::path& filepath,
                                     Entity rootEntity,
                                     PhysicsScene* physicsScene,
                                     const SceneSerializerContext* context,
                                     std::string* outError) {
        if (!rootEntity) {
            if (outError) *outError = "PrefabSerializer: rootEntity is invalid";
            AXLE_ERROR("PrefabSerializer: rootEntity is invalid");
            return false;
        }
        PrefabDocument doc = CaptureFromEntity(rootEntity, physicsScene, context);
        if (!doc.IsValid) {
            if (outError) *outError = "PrefabSerializer: Failed capturing entity hierarchy";
            AXLE_ERROR("PrefabSerializer: Failed capturing entity hierarchy");
            return false;
        }
        if (doc.Name.empty()) doc.Name = PathToUtf8(filepath.stem());
        doc.SourcePath = filepath;
        return SavePrefabDocument(filepath, doc, outError);
    }

    std::string PrefabSerializer::SerializeDocumentToString(const PrefabDocument& data,
                                                            std::string* outError) {
        PrefabDocument copy = data;
        if (copy.SchemaVersion == 0) copy.SchemaVersion = 1;
        if (copy.SchemaVersion != 1) {
            if (outError) *outError = "Unsupported Prefab schemaVersion: " + std::to_string(copy.SchemaVersion);
            return {};
        }

        std::vector<PrefabNode> flatNodes;
        std::unordered_set<u64> seenUUIDs;
        if (!FlattenAndValidateNodes(copy.RootNode, UUID(0), flatNodes, seenUUIDs, outError) || flatNodes.empty()) {
            return {};
        }

        AssetDocument doc;
        doc.Kind = AssetKind::Prefab;
        doc.Root = std::make_shared<AssetBlock>();
        doc.Root->Type = "Prefab";
        doc.Root->SetUInt("schemaVersion", copy.SchemaVersion);
        doc.Root->SetString("name", copy.Name.empty() ? "Prefab" : copy.Name);
        doc.Root->SetUInt64("rootNodeUUID", static_cast<u64>(copy.RootNode.NodeUUID));
        doc.Root->SetUInt64("basePrefabUUID", static_cast<u64>(copy.BasePrefabUUID));
        doc.Root->SetString("basePrefabRef", copy.BasePrefabRef);

        for (const auto& node : flatNodes) {
            auto nodeBlock = std::make_shared<AssetBlock>();
            nodeBlock->Type = "Node";
            nodeBlock->SetUInt64("nodeUUID", static_cast<u64>(node.NodeUUID));
            nodeBlock->SetUInt64("parentUUID", static_cast<u64>(node.ParentUUID));
            nodeBlock->SetString("tag", node.Tag);
            nodeBlock->SetBool("inheritTransform", node.InheritTransform);
            nodeBlock->SetBool("inheritScale", node.InheritScale);

            for (const auto& [compName, compTree] : node.Components) {
                if (compName == "HierarchyComponent" || compName == "PrefabInstanceComponent") continue;
                auto compBlock = std::make_shared<AssetBlock>();
                compBlock->Type = "Component";
                compBlock->SetString("type", compName);
                for (const auto& [propPath, propVal] : compTree.Properties) {
                    auto propBlock = std::make_shared<AssetBlock>();
                    propBlock->Type = "Property";
                    WritePropertyValueBlock(*propBlock, propPath, propVal);
                    compBlock->Children.push_back(std::move(propBlock));
                }
                nodeBlock->Children.push_back(std::move(compBlock));
            }

            for (const auto& sec : node.PassiveSections) {
                auto secBlock = std::make_shared<AssetBlock>();
                secBlock->Type = "PassiveSection";
                secBlock->SetString("sectionName", sec.SectionName);
                secBlock->SetStringArray("lines", sec.Lines);
                nodeBlock->Children.push_back(std::move(secBlock));
            }

            doc.Root->Children.push_back(std::move(nodeBlock));
        }

        return AssetDSL::SerializeDocument(doc);
    }

    bool PrefabSerializer::SavePrefabDocument(const std::filesystem::path& filepath,
                                              const PrefabDocument& data,
                                              std::string* outError) {
        const std::string text = SerializeDocumentToString(data, outError);
        if (text.empty()) return false;
        if (!FileSystem::WriteIdentifiedTextFile(filepath, text, outError)) {
            if (outError && outError->empty()) *outError = "Failed writing prefab file";
            return false;
        }
        AXLE_INFO("PrefabSerializer: Saved Prefab '{0}' to '{1}'", data.Name, PathToUtf8(filepath));
        return true;
    }

    PrefabDocument PrefabSerializer::LoadPrefabDocumentFromString(std::string_view source,
                                                                  const std::filesystem::path& sourcePath,
                                                                  std::string* outError) {
        PrefabDocument result;
        result.SourcePath = sourcePath;
        if (source.empty()) {
            if (outError) *outError = "Prefab source is empty";
            return result;
        }

        AssetDocument dsl;
        std::string parseError;
        if (!AssetDSL::ParseSource(source, dsl, &parseError) || !dsl.Root || dsl.Kind != AssetKind::Prefab) {
            if (outError) *outError = !parseError.empty() ? parseError : "Invalid Prefab asset document";
            return result;
        }

        const u32 schemaVersion = dsl.Root->GetUInt("schemaVersion", 0);
        if (schemaVersion != 1) {
            if (outError) *outError = "Unsupported Prefab schemaVersion";
            return result;
        }

        const UUID rootNodeUUID(dsl.Root->GetUInt64("rootNodeUUID", 0));
        if (static_cast<u64>(rootNodeUUID) == 0) {
            if (outError) *outError = "Prefab rootNodeUUID is missing or zero";
            return result;
        }

        result.SchemaVersion = schemaVersion;
        result.Name = dsl.Root->GetString("name", sourcePath.empty() ? "Prefab" : PathToUtf8(sourcePath.stem()));
        result.BasePrefabUUID = UUID(dsl.Root->GetUInt64("basePrefabUUID", 0));
        result.BasePrefabRef = dsl.Root->GetString("basePrefabRef", "");

        std::vector<u64> order;
        std::unordered_map<u64, PrefabNode> parsedNodes;
        for (const auto& child : dsl.Root->Children) {
            if (!child || child->Type != "Node") continue;

            const u64 nodeUUID = child->GetUInt64("nodeUUID", 0);
            if (nodeUUID == 0) {
                if (outError) *outError = "Prefab Node has zero nodeUUID";
                return result;
            }
            if (parsedNodes.contains(nodeUUID)) {
                if (outError) *outError = "Duplicate Prefab Node UUID: " + std::to_string(nodeUUID);
                return result;
            }

            PrefabNode node;
            node.NodeUUID = UUID(nodeUUID);
            node.ParentUUID = UUID(child->GetUInt64("parentUUID", 0));
            node.Tag = child->GetString("tag", "Entity");
            node.InheritTransform = child->GetBool("inheritTransform", true);
            node.InheritScale = child->GetBool("inheritScale", true);

            for (const auto& sub : child->Children) {
                if (!sub) continue;
                if (sub->Type == "Component") {
                    const std::string compType = sub->GetString("type", "");
                    if (compType.empty() || compType == "HierarchyComponent" || compType == "PrefabInstanceComponent") continue;
                    ComponentPropertyTree tree;
                    tree.ComponentName = compType;
                    for (const auto& propChild : sub->Children) {
                        if (!propChild || propChild->Type != "Property") continue;
                        std::string pPath;
                        PropertyValue pVal;
                        if (ReadPropertyValueBlock(*propChild, pPath, pVal)) {
                            tree.Properties[std::move(pPath)] = std::move(pVal);
                        }
                    }
                    node.Components.emplace(compType, std::move(tree));
                } else if (sub->Type == "PassiveSection") {
                    const std::string secName = sub->GetString("sectionName", "");
                    if (secName.empty()) continue;
                    const auto* linesProp = sub->GetProperty("lines");
                    UnknownComponentSection sec;
                    sec.SectionName = secName;
                    if (linesProp) sec.Lines = linesProp->AsStringArray();
                    node.PassiveSections.push_back(std::move(sec));
                }
            }

            SyncComponentsToTagAndTransform(node);
            SyncTagAndTransformToComponents(node);
            order.push_back(nodeUUID);
            parsedNodes.emplace(nodeUUID, std::move(node));
        }

        if (order.empty() || !parsedNodes.contains(static_cast<u64>(rootNodeUUID))) {
            if (outError) *outError = "Prefab is missing root node";
            return result;
        }
        if (static_cast<u64>(parsedNodes.at(static_cast<u64>(rootNodeUUID)).ParentUUID) != 0) {
            if (outError) *outError = "Prefab root node cannot declare a parent";
            return result;
        }

        std::unordered_map<u64, std::vector<u64>> childrenByParent;
        for (u64 id : order) {
            const u64 parent = static_cast<u64>(parsedNodes.at(id).ParentUUID);
            if (id == static_cast<u64>(rootNodeUUID)) continue;
            if (parent == 0 || parent == id || !parsedNodes.contains(parent)) {
                if (outError) *outError = "Prefab hierarchy contains invalid parentUUID link";
                return result;
            }
            childrenByParent[parent].push_back(id);
        }

        std::unordered_set<u64> visited;
        std::unordered_set<u64> visiting;
        std::function<bool(u64, PrefabNode&)> assembleTree = [&](u64 id, PrefabNode& outNode) -> bool {
            if (!visiting.insert(id).second || !visited.insert(id).second) {
                if (outError) *outError = "Cycle detected in Prefab node hierarchy";
                return false;
            }
            outNode = std::move(parsedNodes.at(id));
            const auto chIt = childrenByParent.find(id);
            if (chIt != childrenByParent.end()) {
                for (u64 childId : chIt->second) {
                    PrefabNode childNode;
                    if (!assembleTree(childId, childNode)) return false;
                    outNode.Children.push_back(std::move(childNode));
                }
            }
            visiting.erase(id);
            return true;
        };

        if (!assembleTree(static_cast<u64>(rootNodeUUID), result.RootNode)) {
            result = PrefabDocument{};
            result.SourcePath = sourcePath;
            return result;
        }
        if (visited.size() != order.size()) {
            if (outError) *outError = "Disconnected or cyclic nodes exist in Prefab document";
            result = PrefabDocument{};
            result.SourcePath = sourcePath;
            return result;
        }

        result.IsValid = true;
        return result;
    }

    PrefabDocument PrefabSerializer::LoadPrefabDocument(const std::filesystem::path& filepath,
                                                        std::string* outError) {
        PrefabDocument result;
        result.SourcePath = filepath;
        const std::string content = FileSystem::ReadTextFile(filepath);
        if (content.empty()) {
            if (outError) *outError = "Could not read Prefab file: " + PathToUtf8(filepath);
            return result;
        }
        result = LoadPrefabDocumentFromString(content, filepath, outError);
        if (result.IsValid) {
            uint64_t embeddedID = 0;
            FileSystem::ReadFileIdentity(filepath, embeddedID, nullptr);
            result.AssetUUID = UUID(embeddedID);
        }
        return result;
    }

    Entity PrefabSerializer::Deserialize(const std::filesystem::path& filepath,
                                         Scene* targetScene,
                                         PhysicsScene* physicsScene,
                                         const glm::vec3& spawnPosition,
                                         const SceneSerializerContext* context,
                                         std::string* outError) {
        if (!targetScene) return {};
        const PrefabDocument doc = LoadPrefabDocument(filepath, outError);
        if (!doc.IsValid) {
            AXLE_ERROR("PrefabSerializer: Failed to load prefab '{0}': {1}",
                PathToUtf8(filepath), outError ? *outError : "invalid prefab");
            return {};
        }
        return InstantiateDocument(doc, targetScene, physicsScene, spawnPosition, context, false, true, outError);
    }

    Entity PrefabSerializer::InstantiateDocument(const PrefabDocument& data,
                                                 Scene* targetScene,
                                                 PhysicsScene* physicsScene,
                                                 const glm::vec3& spawnPosition,
                                                 const SceneSerializerContext* context,
                                                 bool preserveAuthoredUUIDs,
                                                 bool stampPrefabInstance,
                                                 std::string* outError) {
        if (!data.IsValid || !targetScene || !targetScene->CanMutate()) {
            if (outError) *outError = "Invalid prefab document or immutable target scene";
            return {};
        }

        RegisterRuntimeComponentCodecs();

        std::vector<const PrefabNode*> flatNodes;
        std::unordered_set<u64> seenNodeIDs;
        std::function<bool(const PrefabNode&)> flatten = [&](const PrefabNode& node) -> bool {
            const u64 id = static_cast<u64>(node.NodeUUID);
            if (id == 0 || !seenNodeIDs.insert(id).second) {
                if (outError) *outError = "Prefab contains zero or duplicate NodeUUID";
                return false;
            }
            flatNodes.push_back(&node);
            for (const auto& child : node.Children) {
                if (!flatten(child)) return false;
            }
            return true;
        };
        if (!flatten(data.RootNode) || flatNodes.empty()) return {};

        SceneData::ExtensionTransaction transaction(*targetScene);
        EntityRollbackGuard rollback{ targetScene, physicsScene };

        std::unordered_map<u64, u64> oldToNewUUID;
        std::unordered_map<u64, Entity> oldToEntity;
        std::unordered_map<UUID, entt::entity> uuidHandleMap;

        // Pre-allocate all entities so internal EntityRef properties resolve regardless of hierarchy order.
        for (const PrefabNode* node : flatNodes) {
            const u64 oldID = static_cast<u64>(node->NodeUUID);
            u64 newUUID = preserveAuthoredUUIDs ? oldID : static_cast<u64>(UUID());
            if (!preserveAuthoredUUIDs) {
                while (newUUID == 0 || targetScene->GetEntityByUUID(UUID(newUUID)) || uuidHandleMap.contains(UUID(newUUID))) {
                    newUUID = static_cast<u64>(UUID());
                }
            } else if (targetScene->GetEntityByUUID(UUID(newUUID))) {
                if (outError) *outError = "Preserved Prefab UUID collides with existing entity in target scene";
                return {};
            }

            Entity entity = targetScene->CreateEntityWithUUID(UUID(newUUID), node->Tag.empty() ? "Entity" : node->Tag);
            if (!entity) return {};
            rollback.Created.push_back(entity);
            oldToNewUUID.emplace(oldID, newUUID);
            oldToEntity.emplace(oldID, entity);
            uuidHandleMap.emplace(UUID(oldID), static_cast<entt::entity>(entity));
        }

        std::string sourceAssetRef = PathToUtf8(data.SourcePath);
        if (!data.SourcePath.empty()) {
            std::string relRef;
            if (FileSystem::MakeAssetReference(data.SourcePath, relRef)) {
                sourceAssetRef = std::move(relRef);
            }
        }
        const UUID prefabSourceUUID = static_cast<u64>(data.AssetUUID) != 0 ? data.AssetUUID : data.RootNode.NodeUUID;

        auto& registry = targetScene->GetRegistry();
        SceneCodecUserContext userCtx{ context, physicsScene, false, nullptr };

        for (size_t i = 0; i < flatNodes.size(); ++i) {
            const PrefabNode* node = flatNodes[i];
            Entity entity = oldToEntity.at(static_cast<u64>(node->NodeUUID));
            const entt::entity entHandle = static_cast<entt::entity>(entity);

            ComponentReadContext readCtx{ registry, entHandle, &userCtx, true, &uuidHandleMap };
            for (const auto& [compName, compTree] : node->Components) {
                if (compName == "HierarchyComponent" || compName == "PrefabInstanceComponent") continue;
                ComponentPropertyTree resolvedTree = compTree;
                if (resolvedTree.ComponentName.empty()) resolvedTree.ComponentName = compName;
                if (!SceneComponentCodec::ReadComponentTree(readCtx, resolvedTree)) {
                    if (outError) *outError = "Failed deserializing component " + compName + " in Prefab";
                    return {};
                }
            }

            if (entity.HasComponent<TagComponent>() && !node->Components.contains("TagComponent")) {
                entity.GetComponent<TagComponent>().Tag = node->Tag;
            }
            if (!node->Components.contains("TransformComponent")) {
                auto& tc = entity.HasComponent<TransformComponent>()
                    ? entity.GetComponent<TransformComponent>()
                    : entity.AddComponent<TransformComponent>();
                tc = node->Transform;
            }
            if (i == 0) {
                entity.GetComponent<TransformComponent>().Translation += spawnPosition;
            }

            if (stampPrefabInstance) {
                entity.AddOrReplaceComponent<PrefabInstanceComponent>(
                    sourceAssetRef,
                    prefabSourceUUID,
                    node->NodeUUID,
                    (i == 0));
            }

            // Clear runtime caches & bind script slots cleanly.
            if (entity.HasComponent<VFXComponent>()) {
                entity.GetComponent<VFXComponent>().ClearRuntimeState();
            }
            if (entity.HasComponent<CharacterVFXComponent>()) {
                entity.GetComponent<CharacterVFXComponent>().ClearRuntimeState();
            }
            if (entity.HasComponent<CameraFollowComponent>()) {
                entity.GetComponent<CameraFollowComponent>().HasFocusState = false;
            }
            if (entity.HasComponent<ScriptStackComponent>()) {
                auto& stack = entity.GetComponent<ScriptStackComponent>();
                for (auto& slot : stack.Slots) {
                    slot.Bind(slot.ScriptName, false);
                    if (context && context->ScriptBinder && !slot.ScriptName.empty()) {
                        context->ScriptBinder(entity, slot.ScriptName);
                    }
                }
            }
            if (entity.HasComponent<MeshInstance3D>()) {
                ResolveMeshResources(entity.GetComponent<MeshInstance3D>(), context);
            }
            if (entity.HasComponent<MaterialComponent>()) {
                auto& mat = entity.GetComponent<MaterialComponent>();
                if (mat.MaterialAsset) mat.SyncToAsset();
            }
            if (entity.HasComponent<SkeletalMeshComponent>() || entity.HasComponent<AnimatorComponent>()) {
                ResolveAnimationBinding(
                    registry.try_get<SkeletalMeshComponent>(entHandle),
                    registry.try_get<AnimatorComponent>(entHandle),
                    PathToUtf8(data.SourcePath));
            }
            if (entity.HasComponent<UICanvasComponent>()) {
                auto& uic = entity.GetComponent<UICanvasComponent>();
                std::filesystem::path resolved;
                if (static_cast<uint64_t>(uic.AssetHandle) != 0) {
                    const auto byHandle = AssetManager::GetAssetPath(uic.AssetHandle);
                    if (!byHandle.empty() && FileSystem::Exists(byHandle)) {
                        resolved = byHandle;
                        std::string relRef;
                        if (FileSystem::MakeAssetReference(byHandle, relRef)) uic.AssetPath = std::move(relRef);
                    } else if (!uic.AssetPath.empty()) {
                        const auto candidate = FileSystem::ResolveAssetPath(PathFromUtf8(uic.AssetPath));
                        if (FileSystem::Exists(candidate)) {
                            uint64_t embeddedID = 0;
                            FileSystem::ReadFileIdentity(candidate, embeddedID, nullptr);
                            if (embeddedID == 0 || embeddedID == static_cast<uint64_t>(uic.AssetHandle)) resolved = candidate;
                        }
                    }
                } else if (!uic.AssetPath.empty()) {
                    const auto candidate = FileSystem::ResolveAssetPath(PathFromUtf8(uic.AssetPath));
                    if (FileSystem::Exists(candidate)) resolved = candidate;
                }
                if (!resolved.empty()) {
                    UIDocumentDef def;
                    UIValidationDiagnostic diag;
                    if (UIParser::ParseFileDefinition(resolved, def, &diag)) {
                        if (static_cast<uint64_t>(uic.AssetHandle) == 0) {
                            uint64_t id = def.FileIdentityUUID;
                            if (id == 0) id = static_cast<uint64_t>(AssetManager::GetAssetUUID(resolved));
                            if (id != 0) uic.AssetHandle = UUID(id);
                        }
                        auto sharedDef = std::make_shared<const UIDocumentDef>(std::move(def));
                        uic.Definition = sharedDef;
                        uic.Instance = std::make_shared<UIInstance>(sharedDef);
                        uic.Document = UIDocument::FromDefinition(sharedDef);
                        if (uic.Document) {
                            uic.Document->SetFilePath(PathToUtf8(resolved));
                            uic.Document->SetDirty(false);
                        }
                    }
                }
            }

            // Restore passive / plugin extension sections.
            for (const auto& sec : node->PassiveSections) {
                bool handled = false;
                if (context && context->CustomSectionDeserializer) {
                    handled = context->CustomSectionDeserializer(entity, sec.SectionName, sec.Lines);
                }
                if (!handled) {
                    targetScene->StorePassiveSection(entity, sec.SectionName, sec.Lines);
                }
            }
        }

        // Copy / re-index plugin extensions with UUID remapping across all spawned entities.
        for (const auto& [oldUUID, ent] : oldToEntity) {
            (void)oldUUID;
            if (!targetScene->CanCopyExtensions(ent) || !targetScene->CopyExtensions(ent, ent, oldToNewUUID)) {
                if (outError) *outError = "Plugin extension copy failed during Prefab instantiation";
                return {};
            }
        }

        // Rebuild HierarchyComponent parent-child pointers.
        for (size_t i = 0; i < flatNodes.size(); ++i) {
            const PrefabNode* node = flatNodes[i];
            Entity entity = oldToEntity.at(static_cast<u64>(node->NodeUUID));
            auto& hc = entity.HasComponent<HierarchyComponent>()
                ? entity.GetComponent<HierarchyComponent>()
                : entity.AddComponent<HierarchyComponent>();
            hc.InheritTransform = node->InheritTransform;
            hc.InheritScale = node->InheritScale;
            hc.Children.clear();

            if (i > 0 && static_cast<u64>(node->ParentUUID) != 0) {
                const auto pIt = oldToEntity.find(static_cast<u64>(node->ParentUUID));
                hc.Parent = (pIt != oldToEntity.end()) ? static_cast<entt::entity>(pIt->second) : entt::null;
            } else {
                hc.Parent = entt::null;
            }

            for (const auto& child : node->Children) {
                const auto cIt = oldToEntity.find(static_cast<u64>(child.NodeUUID));
                if (cIt != oldToEntity.end()) {
                    hc.Children.push_back(static_cast<entt::entity>(cIt->second));
                }
            }
        }

        targetScene->PropagateEntityState();
        targetScene->UpdateWorldTransforms();

        // Restore authored child ordering on HierarchyComponent after UpdateWorldTransforms().
        for (const PrefabNode* node : flatNodes) {
            Entity entity = oldToEntity.at(static_cast<u64>(node->NodeUUID));
            if (!entity.HasComponent<HierarchyComponent>()) continue;
            auto& hc = entity.GetComponent<HierarchyComponent>();
            hc.Children.clear();
            hc.Children.reserve(node->Children.size());
            for (const auto& child : node->Children) {
                const auto cIt = oldToEntity.find(static_cast<u64>(child.NodeUUID));
                if (cIt != oldToEntity.end()) {
                    hc.Children.push_back(static_cast<entt::entity>(cIt->second));
                }
            }
        }

        if (physicsScene) {
            for (const PrefabNode* node : flatNodes) {
                Entity entity = oldToEntity.at(static_cast<u64>(node->NodeUUID));
                ScenePhysicsBridge::CreateBodyForEntity(*targetScene, static_cast<entt::entity>(entity), physicsScene);
            }
        }

        Entity rootEntity = oldToEntity.at(static_cast<u64>(data.RootNode.NodeUUID));
        if (!transaction.Commit()) {
            targetScene->StopAfterExtensionFailure();
            if (outError) *outError = "Scene extension commit failed during Prefab instantiation";
            return {};
        }
        rollback.Committed = true;

        AXLE_INFO("PrefabSerializer: Instantiated Prefab '{0}' ({1} entities) into scene at ({2:.2f}, {3:.2f}, {4:.2f})",
            data.RootNode.Tag, flatNodes.size(), spawnPosition.x, spawnPosition.y, spawnPosition.z);
        return rootEntity;
    }

    bool PrefabSerializer::CreateEmptyPrefab(const std::filesystem::path& filepath,
                                             const std::string& name,
                                             std::string* outError) {
        Scene tempScene;
        RegisterRuntimeComponentCodecs();
        Entity root = tempScene.CreateEntity(name.empty() ? "New_Prefab" : name);
        auto& mesh = root.AddComponent<MeshInstance3D>();
        mesh.AssetPath = "builtin://cube";
        mesh.PatternMode = 1;
        mesh.TileScale = 4.0f;
        mesh.Color1 = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f);
        mesh.Color2 = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f);
        auto& col = root.AddComponent<CollisionShape3D>();
        col.ShapeType = CollisionShapeType::Box;
        col.HalfExtent = glm::vec3(0.5f);
        col.Friction = 0.5f;
        auto& rb = root.AddComponent<RigidBody3D>();
        rb.MotionType = BodyMotionType::Dynamic;
        rb.IsDynamic = true;
        rb.Mass = 1.0f;
        return Serialize(filepath, root, nullptr, nullptr, outError);
    }

} // namespace Axle
