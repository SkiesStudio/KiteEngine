#include "SceneCodecUserContext.hpp"
#include <Axle/Path.hpp>
#include <cwctype>
#include <map>
#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/PrefabComposer.hpp>
#include <Axle/ComponentCodec.hpp>
#include <Axle/SceneComponentCodec.hpp>
#include <Axle/Components.hpp>
#include <Axle/PhysicsComponents.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/CameraComponents.hpp>
#include <Axle/AudioComponents.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/UIComponents.hpp>
#include <Axle/VFXComponents.hpp>
#include <Axle/Entity.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/RHIMeshRegistry.hpp>
#include <Axle/UI/UIParser.hpp>

#include <sstream>
#include <iomanip>
#include <algorithm>
#include <unordered_map>

namespace Axle {

    SceneSerializer::SceneSerializer(Scene* scene, PhysicsScene* physicsScene)
        : m_Scene(scene), m_PhysicsScene(physicsScene) {
    }

    SceneSerializer::SceneSerializer(SceneData* scene, PhysicsScene* physicsScene)
        : m_Scene(scene), m_PhysicsScene(physicsScene) {
    }

    bool SceneSerializer::Serialize(const std::filesystem::path& filepath) {
        std::string error;
        if (!SaveCanvasDocuments(error)) { AXLE_ERROR("SceneSerializer: {0}", error); return false; }
        const auto serialized = SerializeToString();
        return !serialized.empty() && FileSystem::WriteIdentifiedTextFile(filepath, serialized);
    }

    std::filesystem::path SceneSerializer::CanvasDocumentPath(Entity entity) {
        const auto& canvas = entity.GetComponent<UICanvasComponent>();
        if (canvas.Document && !canvas.Document->GetFilePath().empty())
            return FileSystem::ResolveAssetPath(PathFromUtf8(canvas.Document->GetFilePath()));
        if (static_cast<uint64_t>(canvas.AssetHandle) != 0) {
            const auto tracked = AssetManager::GetAssetPath(canvas.AssetHandle);
            if (!tracked.empty()) return tracked;
        }
        if (!canvas.AssetPath.empty()) return FileSystem::ResolveAssetPath(PathFromUtf8(canvas.AssetPath));
        return FileSystem::GetAssetDirectory() / "ui" / (std::to_string(static_cast<std::uint64_t>(entity.GetUUID())) + ".axleasset");
    }

    bool SceneSerializer::SaveCanvasDocuments(std::string& error) {
        if (!m_Scene) return false;
        try {
            struct Pending { Entity EntityValue; std::shared_ptr<UIDocument> Document; std::filesystem::path Path; std::string Reference; bool Write; };
            std::vector<Pending> pending;
            std::map<std::wstring, std::size_t> targets;
            for (auto id : m_Scene->GetRegistry().view<UICanvasComponent>()) {
                Entity entity{id, m_Scene}; const auto& canvas = entity.GetComponent<UICanvasComponent>();
                if (!canvas.Document) continue;
                auto path = CanvasDocumentPath(entity); std::string reference;
                if (!FileSystem::MakeAssetReference(path, reference)) { error = "UI document must be inside the active asset root"; return false; }
                auto key = std::filesystem::weakly_canonical(path).wstring();
#ifdef _WIN32
                std::transform(key.begin(), key.end(), key.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
#endif
                const bool write = canvas.Document->IsDirty() || !std::filesystem::exists(path);
                const auto found = targets.find(key);
                if (found != targets.end()) {
                    const auto& previous = pending[found->second];
                    if (previous.Document != canvas.Document && previous.Write && write) { error = "Two edited UI documents target the same file"; return false; }
                    if (write && !previous.Write) found->second = pending.size();
                } else targets.emplace(std::move(key), pending.size());
                pending.push_back({entity, canvas.Document, std::move(path), std::move(reference), write});
            }
            for (auto& item : pending) {
                if (item.Write && !item.Document->SaveToFile(PathToUtf8(item.Path))) { error = "Could not save UI document: " + PathToUtf8(item.Path); return false; }
                auto& comp = item.EntityValue.GetComponent<UICanvasComponent>();
                comp.AssetPath = item.Reference;
                uint64_t savedID = item.Document->GetFileIdentityUUID();
                if (savedID == 0) savedID = static_cast<uint64_t>(AssetManager::GetAssetUUID(item.Path));
                if (savedID != 0) comp.AssetHandle = UUID(savedID);
                comp.Definition = std::make_shared<const UIDocumentDef>(item.Document->ToDefinition());
                comp.Instance = std::make_shared<UIInstance>(comp.Definition);
                comp.Instance->SetDefaultFont(item.Document->GetDefaultFont());
            }
            return true;
        } catch (const std::exception& exception) { error = exception.what(); return false; }
    }

    std::string SceneSerializer::SerializeToString() {
        if (!m_Scene) return "";
        RegisterRuntimeComponentCodecs();

        std::stringstream ss;
        ss << std::fixed << std::setprecision(6);

        ss << "# Axle Scene Definition File\n";
        ss << "Scene: Untitled\n";
        ss << "Entities:\n";

        auto& registry = m_Scene->GetRegistry();

        // Capturing a document for dirty checks must not mutate authored state.
        auto tagView = registry.view<TagComponent>();
        for (auto entityID : tagView) {
            Entity entity{ entityID, m_Scene };
            if (!entity.HasComponent<IDComponent>()) {
                return {};
            }
        }

        const auto codecs = ComponentCodecRegistry::Get().GetRegisteredCodecs();
        std::string writeError;
        SceneCodecUserContext userCtx{ &m_Context, m_PhysicsScene, false, &writeError };

        std::unordered_map<entt::entity, PrefabInstanceComponent> deltaRootMap;
        std::unordered_set<entt::entity> omittedPrefabMembers;
        for (auto rootID : registry.view<IDComponent, PrefabInstanceComponent>()) {
            const auto& pic = registry.get<PrefabInstanceComponent>(rootID);
            if (!pic.IsRoot || !pic.IsDeltaInstance) continue;
            Entity rootEnt{ rootID, m_Scene };
            PrefabInstanceComponent computedDelta;
            if (PrefabComposer::ComputeInstanceDelta(rootEnt, computedDelta, m_PhysicsScene, &m_Context, nullptr)) {
                deltaRootMap.emplace(rootID, std::move(computedDelta));
                std::vector<Entity> members;
                PrefabComposer::CollectPrefabInstanceMembers(rootEnt, members);
                for (Entity m : members) {
                    if (m != rootEnt) {
                        omittedPrefabMembers.insert(static_cast<entt::entity>(m));
                    }
                }
            }
        }

        const auto picCodecReg = ComponentCodecRegistry::Get().FindCodec("PrefabInstanceComponent");

        auto idView = registry.view<IDComponent>();
        for (auto entityID : idView) {
            if (omittedPrefabMembers.contains(entityID)) continue;
            Entity entity{ entityID, m_Scene };
            u64 uuid = entity.GetComponent<IDComponent>().ID;

            ss << "  - Entity: " << uuid << "\n";

            ComponentWriteContext writeCtx{ registry, entityID, &userCtx, true };
            const auto deltaIt = deltaRootMap.find(entityID);
            if (deltaIt != deltaRootMap.end()) {
                for (const std::string_view compName : { std::string_view("TagComponent"), std::string_view("TransformComponent"), std::string_view("HierarchyComponent") }) {
                    const auto reg = ComponentCodecRegistry::Get().FindCodec(compName);
                    if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) continue;
                    if (!reg->Codec->HasComponent(registry, entityID)) continue;
                    ComponentPropertyTree tree;
                    tree.ComponentName = std::string(compName);
                    if (!reg->Codec->WritePropertyTree(writeCtx, tree)) return "";
                    if (!reg->Codec->WriteYamlSection(writeCtx, tree, ss)) return "";
                }
                if (picCodecReg && picCodecReg->Codec && picCodecReg->Codec->SupportsPropertyTree()) {
                    entt::registry scratchReg;
                    const entt::entity scratchEnt = scratchReg.create();
                    scratchReg.emplace<PrefabInstanceComponent>(scratchEnt, deltaIt->second);
                    ComponentWriteContext scratchCtx{ scratchReg, scratchEnt, &userCtx, false };
                    ComponentPropertyTree picTree;
                    picTree.ComponentName = "PrefabInstanceComponent";
                    if (!picCodecReg->Codec->WritePropertyTree(scratchCtx, picTree)) return "";
                    if (!picCodecReg->Codec->WriteYamlSection(scratchCtx, picTree, ss)) return "";
                }
            } else {
                for (const auto& reg : codecs) {
                    if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) continue;
                    if (!reg->Codec->HasComponent(registry, entityID)) continue;
                    ComponentPropertyTree tree;
                    tree.ComponentName = std::string(reg->Codec->GetComponentName());
                    if (!reg->Codec->WritePropertyTree(writeCtx, tree)) return "";
                    if (!reg->Codec->WriteYamlSection(writeCtx, tree, ss)) return "";
                }
            }

            // Custom Entity Serializer Hook (for plugins e.g. SplineComponent, TerrainComponent)
            if (!m_Scene->SerializeExtensions(entity, ss)) return {};
            if (m_Context.CustomEntitySerializer) {
                m_Context.CustomEntitySerializer(entity, ss);
            }

            // Passive Extension Storage (unknown/plugin component sections preserved)
            if (entity.HasComponent<PassiveExtensionComponent>()) {
                const auto& pec = entity.GetComponent<PassiveExtensionComponent>();
                for (const auto& section : pec.Sections) {
                    ss << "    " << section.SectionName << ":\n";
                    for (const auto& l : section.Lines) {
                        ss << l << "\n";
                    }
                }
            }
        }

        return ss.str();
    }

    bool SceneSerializer::Deserialize(const std::filesystem::path& filepath) {
        std::string content = FileSystem::ReadTextFile(filepath);
        if (content.empty()) {
            AXLE_ERROR("SceneSerializer: Could not read scene file: '{0}'", PathToUtf8(filepath));
            return false;
        }

        m_ResourceOwnerPath = PathToUtf8(filepath);
        bool success = DeserializeFromString(content);
        m_ResourceOwnerPath.clear();
        if (success) {
            AXLE_INFO("SceneSerializer: Successfully loaded scene from '{0}'", PathToUtf8(filepath));
        }
        return success;
    }

    bool SceneSerializer::DeserializeFromString(const std::string& data) {
        if (!m_Scene) return false;
        RegisterRuntimeComponentCodecs();

        m_Scene->Clear();

        std::istringstream stream(data);
        std::string line;

        struct PendingHierarchy {
            Entity ChildEntity;
            u64 ParentUUID = 0;
            bool InheritTransform = true;
            bool InheritScale = true;
        };
        std::vector<PendingHierarchy> pendingHierarchy;

        Entity currentEntity{};
        std::string currentSectionName;
        std::vector<std::string> currentSectionLines;
        bool inVfxInlineBlock = false;

        auto& registry = m_Scene->GetRegistry();
        auto& codecRegistry = ComponentCodecRegistry::Get();

        auto hasLegacyInlineShapeLines = [](const std::vector<std::string>& lines) {
            for (const auto& l : lines) {
                const std::string t = CodecYaml::Trim(l);
                if (t.rfind("ShapeType:", 0) == 0 || t.rfind("HalfExtent:", 0) == 0 ||
                    t.rfind("Radius:", 0) == 0 || t.rfind("HalfHeight:", 0) == 0 ||
                    t.rfind("Friction:", 0) == 0 || t.rfind("Restitution:", 0) == 0) {
                    return true;
                }
            }
            return false;
        };

        auto flushSection = [&]() -> bool {
            if (!currentEntity || currentSectionName.empty()) {
                currentSectionLines.clear();
                currentSectionName.clear();
                inVfxInlineBlock = false;
                return true;
            }

            if (const auto reg = codecRegistry.FindCodec(currentSectionName);
                reg && reg->Codec && reg->Codec->SupportsPropertyTree()) {
                const std::string_view canonical = reg->Codec->GetComponentName();
                ComponentPropertyTree tree;
                if (!reg->Codec->ReadYamlLines(currentSectionLines, tree)) {
                    currentSectionLines.clear();
                    currentSectionName.clear();
                    inVfxInlineBlock = false;
                    return false;
                }

                if (canonical == "HierarchyComponent") {
                    const auto pIt = tree.Properties.find("ParentUUID");
                    const auto tIt = tree.Properties.find("InheritTransform");
                    const auto sIt = tree.Properties.find("InheritScale");
                    const u64 parentUUID = (pIt != tree.Properties.end()) ? pIt->second.AsUInt64(0) : 0ull;
                    const bool inheritT = (tIt != tree.Properties.end()) ? tIt->second.AsBool(true) : true;
                    const bool inheritS = (sIt != tree.Properties.end()) ? sIt->second.AsBool(true) : true;
                    auto& hc = currentEntity.HasComponent<HierarchyComponent>()
                        ? currentEntity.GetComponent<HierarchyComponent>()
                        : currentEntity.AddComponent<HierarchyComponent>();
                    hc.InheritTransform = inheritT;
                    hc.InheritScale = inheritS;
                    if (parentUUID != 0) {
                        pendingHierarchy.push_back({ currentEntity, parentUUID, inheritT, inheritS });
                    }
                } else {
                    SceneCodecUserContext userCtx{ &m_Context, m_PhysicsScene, false, nullptr };
                    ComponentReadContext readCtx{ registry, static_cast<entt::entity>(currentEntity), &userCtx, true, nullptr };
                    if (!reg->Codec->ReadPropertyTree(readCtx, tree)) {
                        currentSectionLines.clear();
                        currentSectionName.clear();
                        inVfxInlineBlock = false;
                        return false;
                    }

                    if (canonical == "RigidBody3D" && hasLegacyInlineShapeLines(currentSectionLines)) {
                        if (const auto shapeReg = codecRegistry.FindCodec("CollisionShape3D");
                            shapeReg && shapeReg->Codec && shapeReg->Codec->SupportsPropertyTree()) {
                            ComponentPropertyTree shapeTree;
                            if (shapeReg->Codec->ReadYamlLines(currentSectionLines, shapeTree) && !shapeTree.Properties.empty()) {
                                shapeReg->Codec->ReadPropertyTree(readCtx, shapeTree);
                            }
                        }
                    }

                    if (canonical == "ScriptStackComponent" && currentEntity.HasComponent<ScriptStackComponent>()) {
                        auto& stack = currentEntity.GetComponent<ScriptStackComponent>();
                        for (auto& slot : stack.Slots) {
                            slot.Bind(slot.ScriptName, false);
                            if (m_Context.ScriptBinder && !slot.ScriptName.empty()) {
                                m_Context.ScriptBinder(currentEntity, slot.ScriptName);
                            }
                        }
                    }
                }
            } else {
                bool handled = false;
                if (m_Context.CustomSectionDeserializer) {
                    handled = m_Context.CustomSectionDeserializer(currentEntity, currentSectionName, currentSectionLines);
                }
                if (!handled) {
                    m_Scene->StorePassiveSection(currentEntity, currentSectionName, currentSectionLines);
                }
            }

            currentSectionLines.clear();
            currentSectionName.clear();
            inVfxInlineBlock = false;
            return true;
        };

        while (std::getline(stream, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::string trimmed = CodecYaml::Trim(line);

            if (currentSectionName == "VFXComponent" && inVfxInlineBlock) {
                currentSectionLines.push_back(line);
                if (trimmed == "InlineEffectEnd:") {
                    inVfxInlineBlock = false;
                }
                continue;
            }

            if (trimmed.empty() || trimmed[0] == '#') continue;
            const size_t indent = line.find_first_not_of(" \t");

            if (indent <= 2 && trimmed.rfind("- Entity:", 0) == 0) {
                if (!flushSection()) return false;

        // Pass 2: Expand delta-backed PrefabInstance roots before resolving Resource/EntityRef/Hierarchy links.
        std::vector<std::pair<Entity, std::vector<Entity>>> authoredPrefabOrders;
        {
            std::vector<Entity> deltaRoots;
            for (auto entityID : m_Scene->GetRegistry().view<IDComponent, PrefabInstanceComponent>()) {
                const auto& pic = m_Scene->GetRegistry().get<PrefabInstanceComponent>(entityID);
                if (pic.IsRoot && pic.IsDeltaInstance) {
                    deltaRoots.emplace_back(entityID, m_Scene);
                }
            }
            std::sort(deltaRoots.begin(), deltaRoots.end(), [](Entity a, Entity b) {
                return static_cast<u64>(a.GetUUID()) < static_cast<u64>(b.GetUUID());
            });
            for (Entity rootEnt : deltaRoots) {
                std::string expandError;
                if (!PrefabComposer::ExpandScenePrefabInstance(
                        rootEnt,
                        m_Scene,
                        m_PhysicsScene,
                        &m_Context,
                        PathFromUtf8(m_ResourceOwnerPath),
                        false,
                        &authoredPrefabOrders,
                        &expandError)) {
                    AXLE_ERROR("SceneSerializer: Failed expanding prefab instance: {0}", expandError);
                    m_Scene->Clear();
                    return false;
                }
            }
        }
                u64 uuid = 0;
                try {
                    uuid = std::stoull(CodecYaml::Trim(trimmed.substr(9)));
                } catch (...) {
                    uuid = UUID();
                }
                currentEntity = m_Scene->CreateEntityWithUUID(uuid, "Entity");
            } else if (!currentEntity) {
                continue;
            } else if (indent <= 4 && trimmed.back() == ':' && trimmed.find(' ') == std::string::npos) {
                if (!flushSection()) return false;

        // Pass 2: Expand delta-backed PrefabInstance roots before resolving Resource/EntityRef/Hierarchy links.
        std::vector<std::pair<Entity, std::vector<Entity>>> authoredPrefabOrders;
        {
            std::vector<Entity> deltaRoots;
            for (auto entityID : m_Scene->GetRegistry().view<IDComponent, PrefabInstanceComponent>()) {
                const auto& pic = m_Scene->GetRegistry().get<PrefabInstanceComponent>(entityID);
                if (pic.IsRoot && pic.IsDeltaInstance) {
                    deltaRoots.emplace_back(entityID, m_Scene);
                }
            }
            std::sort(deltaRoots.begin(), deltaRoots.end(), [](Entity a, Entity b) {
                return static_cast<u64>(a.GetUUID()) < static_cast<u64>(b.GetUUID());
            });
            for (Entity rootEnt : deltaRoots) {
                std::string expandError;
                if (!PrefabComposer::ExpandScenePrefabInstance(
                        rootEnt,
                        m_Scene,
                        m_PhysicsScene,
                        &m_Context,
                        PathFromUtf8(m_ResourceOwnerPath),
                        false,
                        &authoredPrefabOrders,
                        &expandError)) {
                    AXLE_ERROR("SceneSerializer: Failed expanding prefab instance: {0}", expandError);
                    m_Scene->Clear();
                    return false;
                }
            }
        }
                currentSectionName = trimmed.substr(0, trimmed.length() - 1);
            } else if (!currentSectionName.empty()) {
                if (currentSectionName == "VFXComponent" && trimmed == "InlineEffectBegin:") {
                    inVfxInlineBlock = true;
                }
                currentSectionLines.push_back(line);
            }
        }

        if (!flushSection()) return false;

        // Pass 2: Expand delta-backed PrefabInstance roots before resolving Resource/EntityRef/Hierarchy links.
        std::vector<std::pair<Entity, std::vector<Entity>>> authoredPrefabOrders;
        {
            std::vector<Entity> deltaRoots;
            for (auto entityID : m_Scene->GetRegistry().view<IDComponent, PrefabInstanceComponent>()) {
                const auto& pic = m_Scene->GetRegistry().get<PrefabInstanceComponent>(entityID);
                if (pic.IsRoot && pic.IsDeltaInstance) {
                    deltaRoots.emplace_back(entityID, m_Scene);
                }
            }
            std::sort(deltaRoots.begin(), deltaRoots.end(), [](Entity a, Entity b) {
                return static_cast<u64>(a.GetUUID()) < static_cast<u64>(b.GetUUID());
            });
            for (Entity rootEnt : deltaRoots) {
                std::string expandError;
                if (!PrefabComposer::ExpandScenePrefabInstance(
                        rootEnt,
                        m_Scene,
                        m_PhysicsScene,
                        &m_Context,
                        PathFromUtf8(m_ResourceOwnerPath),
                        false,
                        &authoredPrefabOrders,
                        &expandError)) {
                    AXLE_ERROR("SceneSerializer: Failed expanding prefab instance: {0}", expandError);
                    m_Scene->Clear();
                    return false;
                }
            }
        }

        // Resolve canvas resources through FileSystem (VFS safe) + AF-01 UUID handles.
        for (auto entityID : m_Scene->GetRegistry().view<UICanvasComponent>()) {
            auto& uic = m_Scene->GetRegistry().get<UICanvasComponent>(entityID);
            std::filesystem::path resolved;
            if (static_cast<uint64_t>(uic.AssetHandle) != 0) {
                const auto byHandle = AssetManager::GetAssetPath(uic.AssetHandle);
                if (!byHandle.empty() && FileSystem::Exists(byHandle)) {
                    resolved = byHandle;
                    std::string relRef;
                    if (FileSystem::MakeAssetReference(byHandle, relRef)) {
                        uic.AssetPath = std::move(relRef);
                    }
                } else if (!uic.AssetPath.empty()) {
                    const auto candidate = FileSystem::ResolveAssetPath(PathFromUtf8(uic.AssetPath));
                    if (FileSystem::Exists(candidate)) {
                        uint64_t embeddedID = 0;
                        FileSystem::ReadFileIdentity(candidate, embeddedID, nullptr);
                        if (embeddedID == 0 || embeddedID == static_cast<uint64_t>(uic.AssetHandle)) {
                            resolved = candidate;
                        }
                    }
                }
            } else if (!uic.AssetPath.empty()) {
                const auto candidate = FileSystem::ResolveAssetPath(PathFromUtf8(uic.AssetPath));
                if (FileSystem::Exists(candidate)) {
                    resolved = candidate;
                }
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
                    if (static_cast<uint64_t>(uic.AssetHandle) != 0) {
                        AssetManager::TrackReferencedAsset(uic.AssetHandle, PathFromUtf8(uic.AssetPath));
                    }
                }
            } else if (static_cast<uint64_t>(uic.AssetHandle) != 0) {
                AssetManager::TrackReferencedAsset(uic.AssetHandle, PathFromUtf8(uic.AssetPath));
            }
        }

        // An unresolved identity stays unresolved; names cannot recover it.
        auto meshView = m_Scene->GetRegistry().view<MeshInstance3D>();
        for (auto entityID : meshView) ResolveMeshResources(meshView.get<MeshInstance3D>(entityID), &m_Context);

        // Resolve animator-only entities too; all resource reads go through FileSystem/VFS.
        auto& animationRegistry = m_Scene->GetRegistry();
        for (auto entityID : animationRegistry.view<SkeletalMeshComponent>()) {
            ResolveAnimationBinding(&animationRegistry.get<SkeletalMeshComponent>(entityID),
                animationRegistry.try_get<AnimatorComponent>(entityID), m_ResourceOwnerPath);
        }
        for (auto entityID : animationRegistry.view<AnimatorComponent>(entt::exclude<SkeletalMeshComponent>)) {
            ResolveAnimationBinding(nullptr, &animationRegistry.get<AnimatorComponent>(entityID), m_ResourceOwnerPath);
        }

        // Recreate Physics Bodies in PhysicsScene if active
        if (m_PhysicsScene) {
            auto rbView = m_Scene->GetRegistry().view<RigidBody3D, TransformComponent>();
            for (auto entityID : rbView) {
                auto& rb = rbView.get<RigidBody3D>(entityID);
                auto& tc = rbView.get<TransformComponent>(entityID);

                if (m_Scene->GetRegistry().all_of<CharacterControllerComponent>(entityID)) {
                    continue; // Skip static body creation; handled by CharacterController
                }

                // Retrieve or initialize CollisionShape3D
                CollisionShapeType shapeType = CollisionShapeType::Box;
                glm::vec3 halfExtent = glm::max(tc.Scale * 0.5f, glm::vec3(0.01f));
                float radius = glm::max(tc.Scale.x * 0.5f, 0.01f);
                float halfHeight = glm::max(tc.Scale.y * 0.5f, 0.01f);
                float friction = 0.5f;
                float restitution = 0.0f;
                glm::vec3 offset(0.0f);

                if (m_Scene->GetRegistry().all_of<CollisionShape3D>(entityID)) {
                    auto& cs = m_Scene->GetRegistry().get<CollisionShape3D>(entityID);
                    shapeType = cs.ShapeType;
                    halfExtent = cs.HalfExtent;
                    radius = cs.Radius;
                    halfHeight = cs.HalfHeight;
                    friction = cs.Friction;
                    restitution = cs.Restitution;
                    offset = cs.Offset;
                } else {
                    if (m_Scene->GetRegistry().all_of<MeshInstance3D>(entityID)) {
                        auto& mc = m_Scene->GetRegistry().get<MeshInstance3D>(entityID);
                        std::string aPath = mc.AssetPath;
                        if (aPath.empty() && mc.VAO) {
                            if (m_Context.CubeMesh && mc.VAO == m_Context.CubeMesh) aPath = "builtin://cube";
                            else if (m_Context.SphereMesh && mc.VAO == m_Context.SphereMesh) aPath = "builtin://sphere";
                            else if (m_Context.CylinderMesh && mc.VAO == m_Context.CylinderMesh) aPath = "builtin://cylinder";
                            else if (m_Context.ConeMesh && mc.VAO == m_Context.ConeMesh) aPath = "builtin://cone";
                            else if (m_Context.PlaneMesh && mc.VAO == m_Context.PlaneMesh) aPath = "builtin://plane";
                        }
                        if (aPath == "builtin://plane") shapeType = CollisionShapeType::Plane;
                        else if (aPath == "builtin://sphere") shapeType = CollisionShapeType::Sphere;
                        else if (aPath == "builtin://cylinder") shapeType = CollisionShapeType::Cylinder;
                        else if (aPath == "builtin://cone") shapeType = CollisionShapeType::Cone;
                        else shapeType = CollisionShapeType::Box;
                    }
                    m_Scene->GetRegistry().emplace<CollisionShape3D>(entityID, shapeType, halfExtent, friction, restitution);
                }

                BodyID bodyID;
                glm::vec3 spawnPos = tc.Translation + tc.Rotation * offset;
                bool isDynamic = (rb.MotionType == BodyMotionType::Dynamic);
                switch (shapeType) {
                    case CollisionShapeType::Plane:
                        bodyID = m_PhysicsScene->CreatePlane(spawnPos, glm::vec3(0, 1, 0), tc.Scale.x * 0.5f, friction, restitution);
                        break;
                    case CollisionShapeType::Sphere:
                        bodyID = m_PhysicsScene->CreateSphere(spawnPos, radius, isDynamic, friction, restitution, rb.Mass);
                        break;
                    case CollisionShapeType::Cylinder:
                        bodyID = m_PhysicsScene->CreateCylinder(spawnPos, halfHeight, radius, isDynamic, friction, restitution, rb.Mass);
                        break;
                    case CollisionShapeType::Cone:
                        bodyID = m_PhysicsScene->CreateCone(spawnPos, halfHeight, radius, isDynamic, friction, restitution, rb.Mass);
                        break;
                    case CollisionShapeType::Box:
                    default:
                        bodyID = m_PhysicsScene->CreateBox(spawnPos, halfExtent, isDynamic, friction, restitution, rb.Mass);
                        break;
                }

                if (!bodyID.IsInvalid()) {
                    m_PhysicsScene->SetBodyPositionAndRotation(bodyID, spawnPos, tc.Rotation);
                    rb.RuntimeBodyID = bodyID;
                }
            }

            m_PhysicsScene->OptimizeBroadPhase();
        }

        // Resolve Hierarchies
        std::unordered_map<u64, Entity> entityMap;
        auto idView = m_Scene->GetRegistry().view<IDComponent>();
        for (auto entityID : idView) {
            entityMap[idView.get<IDComponent>(entityID).ID] = Entity{ entityID, m_Scene };
        }

        for (const auto& item : pendingHierarchy) {
            if (item.ParentUUID != 0 && entityMap.find(item.ParentUUID) != entityMap.end()) {
                Entity parentEntity = entityMap[item.ParentUUID];
                Entity childEntity = item.ChildEntity;
                auto& childHc = childEntity.HasComponent<HierarchyComponent>()
                    ? childEntity.GetComponent<HierarchyComponent>()
                    : childEntity.AddComponent<HierarchyComponent>();
                childHc.Parent = static_cast<entt::entity>(parentEntity);
                childHc.InheritTransform = item.InheritTransform;
                childHc.InheritScale = item.InheritScale;

                if (!parentEntity.HasComponent<HierarchyComponent>()) {
                    parentEntity.AddComponent<HierarchyComponent>();
                }
                auto& siblings = parentEntity.GetComponent<HierarchyComponent>().Children;
                if (std::find(siblings.begin(), siblings.end(), static_cast<entt::entity>(childEntity)) == siblings.end()) {
                    siblings.push_back(static_cast<entt::entity>(childEntity));
                }
            }
        }

        // Inline values saved with a shared resource represent the scene's latest
        // edits; apply them once before renderers synchronize from that resource.
        auto materialView = m_Scene->GetRegistry().view<MaterialComponent>();
        for (auto entity : materialView) {
            auto& material = materialView.get<MaterialComponent>(entity);
            if (material.MaterialAsset) material.SyncToAsset();
        }

        m_Scene->PropagateEntityState();
        m_Scene->UpdateWorldTransforms();

        // Restore authored prefab sibling ordering while preserving any scene-added children.
        auto& regAfter = m_Scene->GetRegistry();
        for (const auto& [parentEnt, authoredList] : authoredPrefabOrders) {
            const entt::entity parentHandle = static_cast<entt::entity>(parentEnt);
            if (!parentEnt || !regAfter.valid(parentHandle) || !regAfter.all_of<HierarchyComponent>(parentHandle)) continue;
            auto& hc = regAfter.get<HierarchyComponent>(parentHandle);
            std::vector<entt::entity> ordered;
            ordered.reserve(hc.Children.size());
            std::unordered_set<entt::entity> seen;
            for (Entity ch : authoredList) {
                const entt::entity h = static_cast<entt::entity>(ch);
                if (h != entt::null && regAfter.valid(h) && regAfter.all_of<HierarchyComponent>(h) &&
                    regAfter.get<HierarchyComponent>(h).Parent == parentHandle && seen.insert(h).second) {
                    ordered.push_back(h);
                }
            }
            for (const entt::entity h : hc.Children) {
                if (h != entt::null && regAfter.valid(h) && seen.insert(h).second) {
                    ordered.push_back(h);
                }
            }
            hc.Children = std::move(ordered);
        }
        return true;
    }

}
