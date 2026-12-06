#include <Kite/NavigationGeometryAdapter.hpp>

#include <Kite/AssetDSL.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/BuiltinMesh.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/SplineCooker.hpp>
#include <Kite/TerrainCooker.hpp>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite {

    namespace {

        enum class ColliderKind : uint8_t {
            Box = 0,
            Plane = 1,
            Sphere = 2,
            Capsule = 3,
            Cylinder = 4,
            Cone = 5,
            ConvexHull = 6,
            Mesh = 7
        };

        ColliderKind ParseColliderKind(std::string_view s) {
            if (s == "Plane") return ColliderKind::Plane;
            if (s == "Sphere") return ColliderKind::Sphere;
            if (s == "Capsule") return ColliderKind::Capsule;
            if (s == "Cylinder") return ColliderKind::Cylinder;
            if (s == "Cone") return ColliderKind::Cone;
            if (s == "ConvexHull") return ColliderKind::ConvexHull;
            if (s == "Mesh") return ColliderKind::Mesh;
            return ColliderKind::Box;
        }

        std::string TrimStr(std::string_view sv) {
            while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
            while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
            return std::string(sv);
        }

        bool ParseBoolStr(std::string_view raw, bool& out) {
            const std::string t = TrimStr(raw);
            if (t == "true" || t == "1") { out = true; return true; }
            if (t == "false" || t == "0") { out = false; return true; }
            return false;
        }

        bool ParseBracketFloats(std::string_view raw, float* outVals, size_t expectedCount) {
            std::string s = TrimStr(raw);
            if (s.size() < 2 || s.front() != '[' || s.back() != ']') return false;
            s = s.substr(1, s.size() - 2);
            size_t count = 0;
            size_t start = 0;
            while (start <= s.size() && count < expectedCount) {
                const size_t comma = s.find(',', start);
                const std::string tok = TrimStr(std::string_view(s).substr(
                    start, comma == std::string::npos ? std::string::npos : comma - start));
                if (tok.empty()) return false;
                try {
                    outVals[count++] = std::stof(tok);
                } catch (...) {
                    return false;
                }
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            return count == expectedCount && start <= s.size();
        }

        bool ParseVec3Str(std::string_view raw, glm::vec3& out) {
            float v[3]{};
            if (!ParseBracketFloats(raw, v, 3)) return false;
            out = glm::vec3{ v[0], v[1], v[2] };
            return true;
        }

        bool ParseQuatStr(std::string_view raw, glm::quat& out) {
            float v[4]{};
            if (!ParseBracketFloats(raw, v, 4)) return false;
            out = glm::quat(v[0], v[1], v[2], v[3]);
            return true;
        }

        bool ParseIVec3Str(std::string_view raw, glm::ivec3& out) {
            float v[3]{};
            if (!ParseBracketFloats(raw, v, 3)) return false;
            out = glm::ivec3{ static_cast<int>(v[0]), static_cast<int>(v[1]), static_cast<int>(v[2]) };
            return true;
        }

        std::string UnquoteValue(std::string_view sv) {
            std::string trimmed = TrimStr(sv);
            if (trimmed.size() >= 2 &&
                ((trimmed.front() == '"' && trimmed.back() == '"') ||
                 (trimmed.front() == '\'' && trimmed.back() == '\''))) {
                return trimmed.substr(1, trimmed.size() - 2);
            }
            return trimmed;
        }

        PropertyValue ParseGenericYamlScalar(std::string_view rawVal) {
            const std::string v = UnquoteValue(rawVal);
            bool b = false;
            if (v == "true" || v == "false") {
                if (ParseBoolStr(v, b)) {
                    return PropertyValue::FromBool(b);
                }
            }
            glm::vec3 v3{ 0.0f };
            if (ParseVec3Str(v, v3)) {
                return PropertyValue::FromVec3(v3);
            }
            glm::quat q{ 1.0f, 0.0f, 0.0f, 0.0f };
            if (ParseQuatStr(v, q)) {
                return PropertyValue::FromQuat(q);
            }
            return PropertyValue::FromString(v);
        }

        bool TryAsBool(const PropertyValue& val, bool defVal) {
            if (val.Kind == PropertyValueKind::Bool) return val.BoolVal;
            if (val.Kind == PropertyValueKind::Int64) return val.IntVal != 0;
            if (val.Kind == PropertyValueKind::UInt64) return val.UIntVal != 0ull;
            if (val.Kind == PropertyValueKind::String) {
                bool b = defVal;
                if (ParseBoolStr(val.StringVal, b)) return b;
            }
            return defVal;
        }

        int64_t TryAsInt64(const PropertyValue& val, int64_t defVal) {
            if (val.Kind == PropertyValueKind::Int64) return val.IntVal;
            if (val.Kind == PropertyValueKind::UInt64) return static_cast<int64_t>(val.UIntVal);
            if (val.Kind == PropertyValueKind::Float) return static_cast<int64_t>(val.DoubleVal);
            if (val.Kind == PropertyValueKind::Double) return static_cast<int64_t>(val.DoubleVal);
            if (val.Kind == PropertyValueKind::String) {
                try { return std::stoll(val.StringVal); } catch (...) {}
            }
            return defVal;
        }

        uint64_t TryAsUInt64(const PropertyValue& val, uint64_t defVal) {
            if (val.Kind == PropertyValueKind::UInt64) return val.UIntVal;
            if (val.Kind == PropertyValueKind::Int64) return val.IntVal >= 0 ? static_cast<uint64_t>(val.IntVal) : defVal;
            if (val.Kind == PropertyValueKind::Float || val.Kind == PropertyValueKind::Double) {
                return val.DoubleVal >= 0.0 ? static_cast<uint64_t>(val.DoubleVal) : defVal;
            }
            if (val.Kind == PropertyValueKind::String) {
                try { return std::stoull(val.StringVal); } catch (...) {}
            }
            return defVal;
        }

        float TryAsFloat(const PropertyValue& val, float defVal) {
            if (val.Kind == PropertyValueKind::Float || val.Kind == PropertyValueKind::Double) {
                return static_cast<float>(val.DoubleVal);
            }
            if (val.Kind == PropertyValueKind::Int64) return static_cast<float>(val.IntVal);
            if (val.Kind == PropertyValueKind::UInt64) return static_cast<float>(val.UIntVal);
            if (val.Kind == PropertyValueKind::String) {
                try { return std::stof(val.StringVal); } catch (...) {}
            }
            return defVal;
        }

        glm::vec3 TryAsVec3(const PropertyValue& val, const glm::vec3& defVal) {
            if (val.Kind == PropertyValueKind::Vec3) return val.AsVec3(defVal);
            if (val.Kind == PropertyValueKind::String) {
                glm::vec3 out = defVal;
                if (ParseVec3Str(val.StringVal, out)) return out;
            }
            return defVal;
        }

        glm::quat TryAsQuat(const PropertyValue& val, const glm::quat& defVal) {
            if (val.Kind == PropertyValueKind::Quat) return val.AsQuat(defVal);
            if (val.Kind == PropertyValueKind::String) {
                glm::quat out = defVal;
                if (ParseQuatStr(val.StringVal, out)) return out;
            }
            return defVal;
        }

        PropertyValue ParseAssetPropertyBlock(const AssetBlock& block) {
            std::string pType = block.GetString("kind", "");
            if (pType.empty()) pType = block.GetString("type", "string");

            if (pType == "null") return PropertyValue::Null();
            if (pType == "bool") return PropertyValue::FromBool(block.GetBool("value", false));
            if (pType == "int64") return PropertyValue::FromInt(block.GetInt64("value", 0));
            if (pType == "uint64") return PropertyValue::FromUInt64(block.GetUInt64("value", 0));
            if (pType == "float") return PropertyValue::FromFloat(block.GetFloat("value", 0.0f));
            if (pType == "double") {
                const auto* prop = block.GetProperty("value");
                double dv = 0.0;
                if (prop) {
                    try { dv = std::stod(prop->RawValue); } catch (...) { dv = prop->AsFloat(0.0f); }
                }
                return PropertyValue::FromDouble(dv);
            }
            if (pType == "vec2") {
                const auto* prop = block.GetProperty("value");
                return PropertyValue::FromVec2(prop ? prop->AsVec2() : glm::vec2(0.0f));
            }
            if (pType == "vec3") {
                const auto* prop = block.GetProperty("value");
                return PropertyValue::FromVec3(prop ? prop->AsVec3() : glm::vec3(0.0f));
            }
            if (pType == "vec4") {
                const auto* prop = block.GetProperty("value");
                return PropertyValue::FromVec4(prop ? prop->AsVec4() : glm::vec4(0.0f));
            }
            if (pType == "quat") {
                const auto* prop = block.GetProperty("value");
                const glm::vec4 qv = prop ? prop->AsVec4(glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)) : glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                return PropertyValue::FromQuat(glm::quat(qv.x, qv.y, qv.z, qv.w));
            }
            if (pType == "ivec3") {
                const auto* prop = block.GetProperty("value");
                glm::ivec3 iv(0);
                if (prop) ParseIVec3Str(prop->RawValue, iv);
                return PropertyValue::FromIVec3(iv);
            }
            if (pType == "stringList") {
                const auto* prop = block.GetProperty("value");
                return PropertyValue::FromStringList(prop ? prop->AsStringArray() : std::vector<std::string>{});
            }
            return PropertyValue::FromString(block.GetString("value", ""));
        }

        ComponentPropertyTree ParsePassiveYamlSection(std::string_view sectionName,
                                                      const std::vector<std::string>& lines) {
            ComponentPropertyTree tree;
            tree.ComponentName = std::string(sectionName);

            for (const auto& line : lines) {
                const std::string trimmed = TrimStr(line);
                if (trimmed.empty()) continue;
                std::string k, v;
                if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) continue;

                // Map flattened Tier-2/Tier-3 YAML keys to canonical PropertyPath keys
                if (sectionName == "NavMeshVolumeComponent") {
                    if (k.rfind("AgentProfile_", 0) == 0) {
                        const size_t us = k.find('_', 13);
                        if (us != std::string::npos) {
                            const std::string idx = k.substr(13, us - 13);
                            const std::string rem = k.substr(us + 1);
                            tree.Properties["AgentProfiles[" + idx + "]." + rem] = ParseGenericYamlScalar(v);
                            continue;
                        }
                    } else if (k.rfind("AreaCost_", 0) == 0) {
                        const std::string idx = k.substr(9);
                        tree.Properties["AreaCosts[" + idx + "]"] = ParseGenericYamlScalar(v);
                        continue;
                    } else if (k.rfind("SurfaceRule_", 0) == 0) {
                        const size_t us = k.find('_', 12);
                        if (us != std::string::npos) {
                            const std::string idx = k.substr(12, us - 12);
                            const std::string rem = k.substr(us + 1);
                            tree.Properties["SurfaceRules[" + idx + "]." + rem] = ParseGenericYamlScalar(v);
                            continue;
                        }
                    }
                } else if (sectionName == "CompoundCollider3D") {
                    if (k.rfind("SubShape_", 0) == 0) {
                        const size_t us = k.find('_', 9);
                        if (us != std::string::npos) {
                            const std::string idx = k.substr(9, us - 9);
                            const std::string rem = k.substr(us + 1);
                            tree.Properties["SubShapes[" + idx + "]." + rem] = ParseGenericYamlScalar(v);
                            continue;
                        }
                    }
                }

                tree.Properties[k] = ParseGenericYamlScalar(v);
            }

            return tree;
        }

        // -----------------------------------------------------------------
        // Delta Prefab Composition (mirrors PrefabComposer & CookGraphBuilder)
        // -----------------------------------------------------------------

        struct RawPrefabNode {
            UUID NodeUUID{ 0 };
            UUID ParentUUID{ 0 };
            UUID NestedPrefabUUID{ 0 };
            std::string NestedPrefabRef;
            bool InheritTransform = true;
            bool InheritScale = true;
            glm::vec3 Translation{ 0.0f };
            glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
            glm::vec3 Scale{ 1.0f };
            std::unordered_map<std::string, ComponentPropertyTree> Components;
            std::vector<UUID> ChildOrder;
        };

        struct RawPrefabDoc {
            bool Valid = false;
            UUID BasePrefabUUID{ 0 };
            std::string BasePrefabRef;
            UUID RootNodeUUID{ 0 };
            std::vector<RawPrefabNode> Nodes;
            std::vector<RawPrefabNode> AddedNodes;
            std::vector<UUID> RemovedNodeUUIDs;
            std::vector<PrefabComponentOverride> ComponentOverrides;
            std::vector<PrefabPropertyOverride> PropertyOverrides;
        };

        std::filesystem::path ResolveAssetReferenceFrom(const std::filesystem::path& ownerFile,
                                                        const std::string& refPath) {
            if (refPath.empty()) return {};
            const std::filesystem::path ref = PathFromUtf8(refPath);
            if (ref.is_absolute() && FileSystem::Exists(ref)) {
                return ref;
            }
            if (!ownerFile.empty()) {
                std::filesystem::path probe = ownerFile.parent_path();
                for (int up = 0; up < 5 && !probe.empty(); ++up) {
                    const std::filesystem::path cand = probe / ref;
                    if (FileSystem::Exists(cand)) {
                        return cand;
                    }
                    const std::filesystem::path parent = probe.parent_path();
                    if (parent == probe) break;
                    probe = parent;
                }
            }
            const std::filesystem::path vfsResolved = FileSystem::ResolveAssetPath(ref);
            if (FileSystem::Exists(vfsResolved)) {
                return vfsResolved;
            }
            return {};
        }

        RawPrefabNode ParsePrefabNodeBlock(const AssetBlock& block) {
            RawPrefabNode node;
            node.NodeUUID = UUID(block.GetUInt64("nodeUUID", 0));
            node.ParentUUID = UUID(block.GetUInt64("parentUUID", 0));
            node.NestedPrefabUUID = UUID(block.GetUInt64("nestedPrefabUUID", 0));
            node.NestedPrefabRef = block.GetString("nestedPrefabRef", "");
            node.InheritTransform = block.GetBool("inheritTransform", true);
            node.InheritScale = block.GetBool("inheritScale", true);

            for (const auto& child : block.Children) {
                if (!child) continue;
                if (child->Type == "Transform") {
                    if (const auto* t = child->GetProperty("translation")) node.Translation = t->AsVec3(node.Translation);
                    if (const auto* r = child->GetProperty("rotation")) {
                        const glm::vec4 qv = r->AsVec4(glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
                        node.Rotation = glm::quat(qv.x, qv.y, qv.z, qv.w);
                    }
                    if (const auto* s = child->GetProperty("scale")) node.Scale = s->AsVec3(node.Scale);
                } else if (child->Type == "Component") {
                    std::string compName = child->GetString("type", "");
                    if (compName.empty()) compName = child->GetString("name", "");
                    if (compName.empty()) continue;
                    ComponentPropertyTree tree;
                    tree.ComponentName = compName;
                    for (const auto& propBlock : child->Children) {
                        if (!propBlock || propBlock->Type != "Property") continue;
                        const std::string pPath = propBlock->GetString("path");
                        if (pPath.empty()) continue;
                        tree.Properties[pPath] = ParseAssetPropertyBlock(*propBlock);
                    }
                    if (compName == "TransformComponent") {
                        if (const auto it = tree.Properties.find("Translation"); it != tree.Properties.end()) {
                            node.Translation = TryAsVec3(it->second, node.Translation);
                        }
                        if (const auto it = tree.Properties.find("Rotation"); it != tree.Properties.end()) {
                            node.Rotation = TryAsQuat(it->second, node.Rotation);
                        }
                        if (const auto it = tree.Properties.find("Scale"); it != tree.Properties.end()) {
                            node.Scale = TryAsVec3(it->second, node.Scale);
                        }
                    }
                    node.Components[compName] = std::move(tree);
                }
            }
            return node;
        }

        RawPrefabDoc ParsePrefabFile(const std::filesystem::path& absPath) {
            RawPrefabDoc doc;
            const std::string text = FileSystem::ReadTextFile(absPath);
            if (text.empty()) return doc;
            AssetDocument dsl;
            if (!AssetDSL::ParseSource(text, dsl) || !dsl.Root || dsl.Kind != AssetKind::Prefab) {
                return doc;
            }
            doc.BasePrefabUUID = UUID(dsl.Root->GetUInt64("basePrefabUUID", 0));
            doc.BasePrefabRef = dsl.Root->GetString("basePrefabRef", "");
            doc.RootNodeUUID = UUID(dsl.Root->GetUInt64("rootNodeUUID", 0));

            for (const auto& child : dsl.Root->Children) {
                if (!child) continue;
                if (child->Type == "Node") {
                    doc.Nodes.push_back(ParsePrefabNodeBlock(*child));
                } else if (child->Type == "AddedNode") {
                    doc.AddedNodes.push_back(ParsePrefabNodeBlock(*child));
                } else if (child->Type == "RemovedNode") {
                    const UUID id(child->GetUInt64("nodeUUID", 0));
                    if (static_cast<u64>(id) != 0) doc.RemovedNodeUUIDs.push_back(id);
                } else if (child->Type == "ComponentOverride") {
                    PrefabComponentOverride co;
                    co.TargetNodeUUID = UUID(child->GetUInt64("targetNodeUUID", 0));
                    co.ComponentName = child->GetString("component", "");
                    co.Added = (child->GetString("action", "add") != "remove");
                    co.InitialValues.ComponentName = co.ComponentName;
                    for (const auto& propBlock : child->Children) {
                        if (!propBlock || propBlock->Type != "Property") continue;
                        const std::string pPath = propBlock->GetString("path");
                        if (!pPath.empty()) {
                            co.InitialValues.Properties[pPath] = ParseAssetPropertyBlock(*propBlock);
                        }
                    }
                    doc.ComponentOverrides.push_back(std::move(co));
                } else if (child->Type == "PropertyOverride") {
                    PrefabPropertyOverride po;
                    po.TargetNodeUUID = UUID(child->GetUInt64("targetNodeUUID", 0));
                    po.ComponentName = child->GetString("component", "");
                    po.PropertyPath = child->GetString("path", "");
                    po.Remove = child->GetBool("remove", false);
                    if (!po.Remove) {
                        po.Value = ParseAssetPropertyBlock(*child);
                    }
                    doc.PropertyOverrides.push_back(std::move(po));
                }
            }
            doc.Valid = true;
            return doc;
        }

        bool ComposePrefabFromPath(const std::filesystem::path& absPath,
                                   std::vector<std::string>& activeStack,
                                   std::unordered_map<uint64_t, RawPrefabNode>& outNodes,
                                   UUID& outRootNodeUUID) {
            const std::string normKey = PathToUtf8(absPath.lexically_normal());
            if (std::find(activeStack.begin(), activeStack.end(), normKey) != activeStack.end() ||
                activeStack.size() >= 16u) {
                return false;
            }
            activeStack.push_back(normKey);
            struct PopGuard {
                std::vector<std::string>& S;
                ~PopGuard() { S.pop_back(); }
            } guard{ activeStack };

            const RawPrefabDoc doc = ParsePrefabFile(absPath);
            if (!doc.Valid) {
                return false;
            }

            if (static_cast<u64>(doc.BasePrefabUUID) != 0 || !doc.BasePrefabRef.empty()) {
                const std::filesystem::path basePath = ResolveAssetReferenceFrom(absPath, doc.BasePrefabRef);
                if (basePath.empty() || !ComposePrefabFromPath(basePath, activeStack, outNodes, outRootNodeUUID)) {
                    return false;
                }
            } else {
                outRootNodeUUID = doc.RootNodeUUID;
            }

            for (const auto& n : doc.Nodes) {
                if (static_cast<u64>(n.NodeUUID) != 0) {
                    outNodes[static_cast<u64>(n.NodeUUID)] = n;
                }
            }
            for (const auto& an : doc.AddedNodes) {
                if (static_cast<u64>(an.NodeUUID) != 0) {
                    outNodes[static_cast<u64>(an.NodeUUID)] = an;
                }
            }
            for (const UUID rem : doc.RemovedNodeUUIDs) {
                outNodes.erase(static_cast<u64>(rem));
            }

            // Expand nested prefab mounts
            std::vector<uint64_t> mountIds;
            for (const auto& [nid, n] : outNodes) {
                if (static_cast<u64>(n.NestedPrefabUUID) != 0 || !n.NestedPrefabRef.empty()) {
                    mountIds.push_back(nid);
                }
            }
            for (const uint64_t mountId : mountIds) {
                const RawPrefabNode mountCopy = outNodes.at(mountId);
                const std::filesystem::path childPath = ResolveAssetReferenceFrom(absPath, mountCopy.NestedPrefabRef);
                if (childPath.empty()) continue;

                std::unordered_map<uint64_t, RawPrefabNode> nestedNodes;
                UUID nestedRoot{ 0 };
                if (ComposePrefabFromPath(childPath, activeStack, nestedNodes, nestedRoot)) {
                    for (const auto& [childKey, childNode] : nestedNodes) {
                        if (childKey == static_cast<uint64_t>(nestedRoot)) {
                            auto& target = outNodes[mountId];
                            for (const auto& [cName, cTree] : childNode.Components) {
                                if (!target.Components.contains(cName)) {
                                    target.Components[cName] = cTree;
                                }
                            }
                        } else {
                            RawPrefabNode mounted = childNode;
                            mounted.NodeUUID = CombinePrefabNodeUUID(UUID(mountId), UUID(childKey));
                            mounted.ParentUUID = (childNode.ParentUUID == nestedRoot || static_cast<u64>(childNode.ParentUUID) == 0)
                                ? UUID(mountId)
                                : CombinePrefabNodeUUID(UUID(mountId), childNode.ParentUUID);
                            outNodes[static_cast<uint64_t>(mounted.NodeUUID)] = std::move(mounted);
                        }
                    }
                }
            }

            auto applyOverrideProp = [](RawPrefabNode& node, const PrefabPropertyOverride& po) {
                auto compIt = node.Components.find(po.ComponentName);
                if (compIt == node.Components.end()) return;
                if (po.Remove) {
                    compIt->second.Properties.erase(po.PropertyPath);
                } else {
                    compIt->second.Properties[po.PropertyPath] = po.Value;
                    if (po.ComponentName == "TransformComponent") {
                        if (po.PropertyPath == "Translation") node.Translation = TryAsVec3(po.Value, node.Translation);
                        else if (po.PropertyPath == "Rotation") node.Rotation = TryAsQuat(po.Value, node.Rotation);
                        else if (po.PropertyPath == "Scale") node.Scale = TryAsVec3(po.Value, node.Scale);
                    }
                }
            };

            for (const auto& co : doc.ComponentOverrides) {
                auto it = outNodes.find(static_cast<uint64_t>(co.TargetNodeUUID));
                if (it == outNodes.end()) continue;
                if (co.Added) {
                    it->second.Components[co.ComponentName] = co.InitialValues;
                } else {
                    it->second.Components.erase(co.ComponentName);
                }
            }
            for (const auto& po : doc.PropertyOverrides) {
                auto it = outNodes.find(static_cast<uint64_t>(po.TargetNodeUUID));
                if (it != outNodes.end()) {
                    applyOverrideProp(it->second, po);
                }
            }

            return true;
        }

        // -----------------------------------------------------------------
        // Geometry & Navigation Entity Snapshot
        // -----------------------------------------------------------------

        struct NavColliderShapeData {
            ColliderKind ShapeType = ColliderKind::Box;
            glm::vec3 HalfExtent{ 0.5f };
            float Radius = 0.5f;
            float HalfHeight = 0.5f;
            uint8_t CapsuleAxis = 1;
            glm::vec3 Offset{ 0.0f };
            glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
            std::string SurfaceTag = "Default";
            std::string PhysicsMaterialPath;
            bool IsTrigger = false;
        };

        struct NavVolumeConfig {
            uint64_t EntityUUID = 0;
            glm::mat4 WorldTransform{ 1.0f };
            glm::vec3 HalfExtents{ 25.0f, 10.0f, 25.0f };
            int32_t Priority = 0;
            bool EnableDynamicObstacles = true;
            uint32_t GeometrySourceMask = 0x7u;
            uint32_t MaxTileRebuildsPerTick = 4;
            std::string BakedAssetPath;
            uint64_t BakedAssetUUID = 0;
            std::vector<Navigation::NavAgentProfile> AgentProfiles = { Navigation::NavAgentProfile{} };
            std::array<float, static_cast<size_t>(Navigation::NavAreaId::MaxAreas)> AreaCosts = []() {
                std::array<float, static_cast<size_t>(Navigation::NavAreaId::MaxAreas)> c{};
                c.fill(1.0f);
                c[0] = 0.0f;
                return c;
            }();
            std::vector<Navigation::SurfaceAreaRule> SurfaceRules;
        };

        struct ExtractedEntitySnapshot {
            uint64_t UUID = 0;
            glm::mat4 WorldTransform{ 1.0f };
            bool IncludedInBake = true;
            bool HasDynamicOrKinematicBody = false;
            std::string MeshAssetPath;
            bool HasMesh = false;
            bool HasSingleCollider = false;
            NavColliderShapeData SingleCollider;
            std::vector<NavColliderShapeData> CompoundSubShapes;
            bool HasNavModifier = false;
            uint32_t ModShape = 0;
            glm::vec3 ModHalfExtents{ 2.0f, 1.0f, 2.0f };
            float ModRadius = 2.0f;
            float ModHeight = 2.0f;
            uint32_t ModAreaId = static_cast<uint32_t>(Navigation::NavAreaId::Mud);
            int32_t ModPriority = 0;
            uint32_t ModAgentTypeMask = 0xFFFFFFFFu;
            bool HasNavLink = false;
            glm::vec3 LinkStartOffset{ 0.0f, 0.0f, -1.5f };
            glm::vec3 LinkEndOffset{ 0.0f, 0.0f, 1.5f };
            float LinkRadius = 0.6f;
            bool LinkBidirectional = true;
            uint32_t LinkAreaId = static_cast<uint32_t>(Navigation::NavAreaId::Jump);
            uint32_t LinkUserId = 0;
            uint32_t LinkAgentTypeMask = 0xFFFFFFFFu;
            bool HasNavAgent = false;
            uint32_t AgentTypeId = 0;
            bool HasNavVolume = false;
            NavVolumeConfig NavVolume;
            bool HasTerrainV2 = false;
            std::string TerrainDataPath;
            bool HasSplineV2 = false;
            ParsedPassiveSpline SplineData;
            bool HasJunctionV1 = false;
            ParsedPassiveJunction JunctionData;
        };

        bool IsSectionStaticDynamicBody(const ComponentPropertyTree& rbTree) {
            if (const auto it = rbTree.Properties.find("MotionType"); it != rbTree.Properties.end()) {
                const std::string& mt = it->second.StringVal;
                if (mt == "Static") return false;
                if (mt == "Dynamic" || mt == "Kinematic") return true;
                if (it->second.Kind == PropertyValueKind::UInt64 || it->second.Kind == PropertyValueKind::Int64) {
                    return TryAsUInt64(it->second, 0ull) != 0ull;
                }
            }
            if (const auto it = rbTree.Properties.find("IsDynamic"); it != rbTree.Properties.end()) {
                return TryAsBool(it->second, false);
            }
            return true;
        }

        NavColliderShapeData ParseColliderTree(const ComponentPropertyTree& tree, const std::string& prefix) {
            NavColliderShapeData s;
            if (const auto it = tree.Properties.find(prefix + "ShapeType"); it != tree.Properties.end()) {
                s.ShapeType = ParseColliderKind(it->second.StringVal);
            }
            if (const auto it = tree.Properties.find(prefix + "HalfExtent"); it != tree.Properties.end()) {
                s.HalfExtent = TryAsVec3(it->second, s.HalfExtent);
            }
            if (const auto it = tree.Properties.find(prefix + "Radius"); it != tree.Properties.end()) {
                s.Radius = TryAsFloat(it->second, s.Radius);
            }
            if (const auto it = tree.Properties.find(prefix + "HalfHeight"); it != tree.Properties.end()) {
                s.HalfHeight = TryAsFloat(it->second, s.HalfHeight);
            }
            if (const auto it = tree.Properties.find(prefix + "CapsuleAxis"); it != tree.Properties.end()) {
                s.CapsuleAxis = static_cast<uint8_t>(std::min<uint64_t>(TryAsUInt64(it->second, 1ull), 2ull));
            }
            if (const auto it = tree.Properties.find(prefix + "Offset"); it != tree.Properties.end()) {
                s.Offset = TryAsVec3(it->second, s.Offset);
            }
            if (const auto it = tree.Properties.find(prefix + "Rotation"); it != tree.Properties.end()) {
                s.Rotation = TryAsQuat(it->second, s.Rotation);
            }
            if (const auto it = tree.Properties.find(prefix + "SurfaceTag"); it != tree.Properties.end()) {
                s.SurfaceTag = it->second.StringVal;
            }
            if (const auto it = tree.Properties.find(prefix + "PhysicsMaterialPath"); it != tree.Properties.end()) {
                s.PhysicsMaterialPath = it->second.StringVal;
            }
            if (const auto it = tree.Properties.find(prefix + "IsTrigger"); it != tree.Properties.end()) {
                s.IsTrigger = TryAsBool(it->second, false);
            }
            return s;
        }

        void PopulateSnapshotFromComponents(uint64_t entityUuid,
                                            const glm::mat4& worldTransform,
                                            const std::unordered_map<std::string, ComponentPropertyTree>& comps,
                                            ExtractedEntitySnapshot& outSnap) {
            outSnap.UUID = entityUuid;
            outSnap.WorldTransform = worldTransform;

            if (const auto it = comps.find("RigidBody3D"); it != comps.end()) {
                outSnap.HasDynamicOrKinematicBody = IsSectionStaticDynamicBody(it->second);
            }

            const auto meshIt = comps.find("MeshInstance3D");
            const auto legacyMeshIt = comps.find("MeshComponent");
            if (meshIt != comps.end()) {
                outSnap.HasMesh = true;
                if (const auto p = meshIt->second.Properties.find("AssetPath"); p != meshIt->second.Properties.end()) {
                    outSnap.MeshAssetPath = p->second.StringVal;
                }
            } else if (legacyMeshIt != comps.end()) {
                outSnap.HasMesh = true;
                if (const auto p = legacyMeshIt->second.Properties.find("AssetPath"); p != legacyMeshIt->second.Properties.end()) {
                    outSnap.MeshAssetPath = p->second.StringVal;
                }
            }

            if (const auto it = comps.find("CollisionShape3D"); it != comps.end()) {
                outSnap.HasSingleCollider = true;
                outSnap.SingleCollider = ParseColliderTree(it->second, "");
            }

            if (const auto it = comps.find("CompoundCollider3D"); it != comps.end()) {
                const auto& props = it->second.Properties;
                size_t count = 0;
                if (const auto cntIt = props.find("SubShapeCount"); cntIt != props.end()) {
                    count = static_cast<size_t>(std::min<uint64_t>(TryAsUInt64(cntIt->second, 0ull), 256ull));
                }
                for (const auto& [k, _] : props) {
                    if (k.rfind("SubShapes[", 0) == 0) {
                        const size_t close = k.find("].", 10);
                        if (close != std::string::npos) {
                            try {
                                const size_t idx = std::stoul(k.substr(10, close - 10));
                                if (idx < 256u) count = std::max(count, idx + 1);
                            } catch (...) {}
                        }
                    }
                }
                outSnap.CompoundSubShapes.reserve(count);
                for (size_t i = 0; i < count; ++i) {
                    outSnap.CompoundSubShapes.push_back(
                        ParseColliderTree(it->second, "SubShapes[" + std::to_string(i) + "]."));
                }
            }

            if (const auto it = comps.find("NavModifierVolumeComponent"); it != comps.end()) {
                outSnap.HasNavModifier = true;
                const auto& p = it->second.Properties;
                if (const auto v = p.find("Shape"); v != p.end()) outSnap.ModShape = static_cast<uint32_t>(TryAsUInt64(v->second, outSnap.ModShape));
                if (const auto v = p.find("HalfExtents"); v != p.end()) outSnap.ModHalfExtents = TryAsVec3(v->second, outSnap.ModHalfExtents);
                if (const auto v = p.find("Radius"); v != p.end()) outSnap.ModRadius = TryAsFloat(v->second, outSnap.ModRadius);
                if (const auto v = p.find("Height"); v != p.end()) outSnap.ModHeight = TryAsFloat(v->second, outSnap.ModHeight);
                if (const auto v = p.find("AreaId"); v != p.end()) outSnap.ModAreaId = static_cast<uint32_t>(TryAsUInt64(v->second, outSnap.ModAreaId));
                if (const auto v = p.find("Priority"); v != p.end()) outSnap.ModPriority = static_cast<int32_t>(TryAsInt64(v->second, outSnap.ModPriority));
                if (const auto v = p.find("AgentTypeMask"); v != p.end()) outSnap.ModAgentTypeMask = static_cast<uint32_t>(TryAsUInt64(v->second, outSnap.ModAgentTypeMask));
            }

            if (const auto it = comps.find("NavLinkComponent"); it != comps.end()) {
                outSnap.HasNavLink = true;
                const auto& p = it->second.Properties;
                if (const auto v = p.find("StartOffset"); v != p.end()) outSnap.LinkStartOffset = TryAsVec3(v->second, outSnap.LinkStartOffset);
                if (const auto v = p.find("EndOffset"); v != p.end()) outSnap.LinkEndOffset = TryAsVec3(v->second, outSnap.LinkEndOffset);
                if (const auto v = p.find("Radius"); v != p.end()) outSnap.LinkRadius = TryAsFloat(v->second, outSnap.LinkRadius);
                if (const auto v = p.find("Bidirectional"); v != p.end()) outSnap.LinkBidirectional = TryAsBool(v->second, outSnap.LinkBidirectional);
                if (const auto v = p.find("AreaId"); v != p.end()) outSnap.LinkAreaId = static_cast<uint32_t>(TryAsUInt64(v->second, outSnap.LinkAreaId));
                if (const auto v = p.find("UserId"); v != p.end()) outSnap.LinkUserId = static_cast<uint32_t>(TryAsUInt64(v->second, outSnap.LinkUserId));
                if (const auto v = p.find("AgentTypeMask"); v != p.end()) outSnap.LinkAgentTypeMask = static_cast<uint32_t>(TryAsUInt64(v->second, outSnap.LinkAgentTypeMask));
            }

            if (const auto it = comps.find("NavAgentComponent"); it != comps.end()) {
                outSnap.HasNavAgent = true;
                const auto& p = it->second.Properties;
                if (const auto v = p.find("AgentTypeId"); v != p.end()) {
                    outSnap.AgentTypeId = static_cast<uint32_t>(TryAsUInt64(v->second, 0ull));
                }
            }

            if (const auto it = comps.find("NavMeshVolumeComponent"); it != comps.end()) {
                outSnap.HasNavVolume = true;
                auto& vol = outSnap.NavVolume;
                vol.EntityUUID = entityUuid;
                vol.WorldTransform = worldTransform;
                const auto& props = it->second.Properties;

                if (const auto v = props.find("HalfExtents"); v != props.end()) vol.HalfExtents = glm::max(TryAsVec3(v->second, vol.HalfExtents), glm::vec3{0.5f});
                if (const auto v = props.find("Priority"); v != props.end()) vol.Priority = static_cast<int32_t>(TryAsInt64(v->second, vol.Priority));
                if (const auto v = props.find("EnableDynamicObstacles"); v != props.end()) vol.EnableDynamicObstacles = TryAsBool(v->second, vol.EnableDynamicObstacles);
                if (const auto v = props.find("GeometrySourceMask"); v != props.end()) vol.GeometrySourceMask = static_cast<uint32_t>(TryAsUInt64(v->second, vol.GeometrySourceMask));
                if (const auto v = props.find("BakedAssetPath"); v != props.end()) vol.BakedAssetPath = v->second.StringVal;
                if (const auto v = props.find("BakedAssetUUID"); v != props.end()) vol.BakedAssetUUID = TryAsUInt64(v->second, 0ull);
                if (const auto v = props.find("MaxTileRebuildsPerTick"); v != props.end()) {
                    vol.MaxTileRebuildsPerTick = std::clamp(static_cast<uint32_t>(TryAsUInt64(v->second, 4ull)), 1u, 64u);
                }

                if (const auto cntIt = props.find("AgentProfileCount"); cntIt != props.end()) {
                    const size_t cnt = static_cast<size_t>(std::min<uint64_t>(TryAsUInt64(cntIt->second, 1ull), 32ull));
                    vol.AgentProfiles.assign(std::max<size_t>(1u, cnt), Navigation::NavAgentProfile{});
                }

                std::vector<std::pair<std::string, uint32_t>> rawRules;
                if (const auto cntIt = props.find("SurfaceRuleCount"); cntIt != props.end()) {
                    rawRules.resize(static_cast<size_t>(std::min<uint64_t>(TryAsUInt64(cntIt->second, 0ull), 256ull)),
                                    std::make_pair(std::string("Default"), 1u));
                }

                for (const auto& [k, val] : props) {
                    if (k.rfind("AgentProfiles[", 0) == 0) {
                        const size_t close = k.find("].", 14);
                        if (close == std::string::npos) continue;
                        size_t idx = 0;
                        try { idx = std::stoul(k.substr(14, close - 14)); } catch (...) { continue; }
                        if (idx >= 32u) continue;
                        if (idx >= vol.AgentProfiles.size()) vol.AgentProfiles.resize(idx + 1);
                        auto& p = vol.AgentProfiles[idx];
                        const std::string_view rem = std::string_view(k).substr(close + 2);
                        if (rem == "AgentTypeId") p.AgentTypeId = static_cast<uint32_t>(TryAsUInt64(val, p.AgentTypeId));
                        else if (rem == "Name") p.Name = val.StringVal;
                        else if (rem == "Radius") p.Radius = TryAsFloat(val, p.Radius);
                        else if (rem == "Height") p.Height = TryAsFloat(val, p.Height);
                        else if (rem == "MaxClimb") p.MaxClimb = TryAsFloat(val, p.MaxClimb);
                        else if (rem == "MaxSlopeDeg") p.MaxSlopeDeg = TryAsFloat(val, p.MaxSlopeDeg);
                        else if (rem == "CellSize") p.CellSize = TryAsFloat(val, p.CellSize);
                        else if (rem == "CellHeight") p.CellHeight = TryAsFloat(val, p.CellHeight);
                        else if (rem == "TileSizeVoxels") p.TileSizeVoxels = static_cast<int32_t>(TryAsInt64(val, p.TileSizeVoxels));
                        else if (rem == "MaxTiles") p.MaxTiles = static_cast<uint32_t>(TryAsUInt64(val, p.MaxTiles));
                        else if (rem == "MaxPolysPerTile") p.MaxPolysPerTile = static_cast<uint32_t>(TryAsUInt64(val, p.MaxPolysPerTile));
                        else if (rem == "MaxAgents") p.MaxAgents = static_cast<uint32_t>(TryAsUInt64(val, p.MaxAgents));
                        else if (rem == "MaxLayersPerTile") p.MaxLayersPerTile = static_cast<uint32_t>(TryAsUInt64(val, p.MaxLayersPerTile));
                        else if (rem == "MaxObstacles") p.MaxObstacles = static_cast<uint32_t>(TryAsUInt64(val, p.MaxObstacles));
                        else if (rem == "MaxSimplificationError") p.MaxSimplificationError = TryAsFloat(val, p.MaxSimplificationError);
                        else if (rem == "MinRegionArea") p.MinRegionArea = static_cast<int32_t>(TryAsInt64(val, p.MinRegionArea));
                        else if (rem == "MergeRegionArea") p.MergeRegionArea = static_cast<int32_t>(TryAsInt64(val, p.MergeRegionArea));
                        else if (rem == "DetailSampleDist") p.DetailSampleDist = TryAsFloat(val, p.DetailSampleDist);
                        else if (rem == "DetailSampleMaxError") p.DetailSampleMaxError = TryAsFloat(val, p.DetailSampleMaxError);
                    } else if (k.rfind("AreaCosts[", 0) == 0 && k.back() == ']') {
                        size_t idx = 0;
                        try { idx = std::stoul(k.substr(10, k.size() - 11)); } catch (...) { continue; }
                        if (idx < vol.AreaCosts.size()) {
                            vol.AreaCosts[idx] = TryAsFloat(val, vol.AreaCosts[idx]);
                        }
                    } else if (k.rfind("SurfaceRules[", 0) == 0) {
                        const size_t close = k.find("].", 13);
                        if (close == std::string::npos) continue;
                        size_t idx = 0;
                        try { idx = std::stoul(k.substr(13, close - 13)); } catch (...) { continue; }
                        if (idx >= 256u) continue;
                        if (idx >= rawRules.size()) rawRules.resize(idx + 1, std::make_pair(std::string("Default"), 1u));
                        const std::string_view rem = std::string_view(k).substr(close + 2);
                        if (rem == "SurfaceTag") rawRules[idx].first = val.StringVal;
                        else if (rem == "AreaId") rawRules[idx].second = static_cast<uint32_t>(TryAsUInt64(val, 1ull));
                    }
                }

                vol.SurfaceRules.reserve(rawRules.size());
                for (const auto& [tag, areaId] : rawRules) {
                    Navigation::SurfaceAreaRule rule;
                    rule.SurfaceTagId = Navigation::ComputeNavSurfaceTagId(tag);
                    rule.AreaId = static_cast<Navigation::NavAreaId>(
                        areaId < 64u ? areaId : static_cast<uint32_t>(Navigation::NavAreaId::Walkable));
                    vol.SurfaceRules.push_back(rule);
                }
            }

            if (const auto it = comps.find(std::string(kTerrainPluginPassiveSection)); it != comps.end()) {
                if (const auto p = it->second.Properties.find("Payload"); p != it->second.Properties.end()) {
                    std::string decoded;
                    ParsedPassiveTerrainV2 parsed{};
                    if (TerrainCooker::HexDecode(p->second.StringVal, decoded) &&
                        TerrainCooker::ParsePassiveTerrainV2Payload(decoded, parsed) &&
                        !parsed.IsLegacyV1 && !parsed.DataPath.empty()) {
                        outSnap.HasTerrainV2 = true;
                        outSnap.TerrainDataPath = std::move(parsed.DataPath);
                    }
                }
            }

            if (const auto it = comps.find(std::string(kSplinePluginPassiveSection)); it != comps.end()) {
                if (const auto p = it->second.Properties.find("Payload"); p != it->second.Properties.end()) {
                    std::string decoded;
                    ParsedPassiveSpline parsed{};
                    if (TerrainCooker::HexDecode(p->second.StringVal, decoded) &&
                        SplineCooker::ParsePassiveSplinePayload(decoded, parsed) &&
                        parsed.ExportNavRoad) {
                        outSnap.HasSplineV2 = true;
                        outSnap.SplineData = std::move(parsed);
                    }
                }
            }

            if (const auto it = comps.find(std::string(kSplineJunctionPassiveSection)); it != comps.end()) {
                if (const auto p = it->second.Properties.find("Payload"); p != it->second.Properties.end()) {
                    std::string decoded;
                    ParsedPassiveJunction parsedJ{};
                    if (TerrainCooker::HexDecode(p->second.StringVal, decoded) &&
                        SplineCooker::ParsePassiveJunctionPayload(decoded, parsedJ) &&
                        parsedJ.ExportNavRoad) {
                        outSnap.HasJunctionV1 = true;
                        outSnap.JunctionData = std::move(parsedJ);
                    }
                }
            }
        }

        float ExtractYawFromWorldMatrix(const glm::mat4& world) noexcept {
            glm::vec3 col0{ world[0][0], world[0][1], world[0][2] };
            const float len = glm::length(col0);
            if (len > 1e-5f) {
                col0 /= len;
            } else {
                col0 = glm::vec3{ 1.0f, 0.0f, 0.0f };
            }
            return std::atan2(-col0.z, col0.x);
        }

        glm::vec3 ExtractScaleFromWorldMatrix(const glm::mat4& world) noexcept {
            return glm::vec3{
                glm::length(glm::vec3{ world[0][0], world[0][1], world[0][2] }),
                glm::length(glm::vec3{ world[1][0], world[1][1], world[1][2] }),
                glm::length(glm::vec3{ world[2][0], world[2][1], world[2][2] })
            };
        }

        void ComputeVolumeBoundsFromWorld(const glm::mat4& world,
                                          const glm::vec3& halfExtents,
                                          glm::vec3& outMin,
                                          glm::vec3& outMax) {
            const glm::vec3 he = glm::abs(halfExtents);
            glm::vec3 bmin{ std::numeric_limits<float>::max() };
            glm::vec3 bmax{ std::numeric_limits<float>::lowest() };
            for (int ix = 0; ix < 2; ++ix) {
                for (int iy = 0; iy < 2; ++iy) {
                    for (int iz = 0; iz < 2; ++iz) {
                        const glm::vec3 local{
                            ix ? +he.x : -he.x,
                            iy ? +he.y : -he.y,
                            iz ? +he.z : -he.z
                        };
                        const glm::vec4 wp = world * glm::vec4(local, 1.0f);
                        const glm::vec3 p{ wp.x, wp.y, wp.z };
                        bmin = glm::min(bmin, p);
                        bmax = glm::max(bmax, p);
                    }
                }
            }
            outMin = bmin;
            outMax = bmax;
        }

        uint32_t ResolveColliderSurfaceTagId(const std::string& surfaceTag,
                                             const std::string& physicsMaterialPath,
                                             std::unordered_map<std::string, uint32_t>& matCache) {
            if (!surfaceTag.empty() && surfaceTag != "Default" && surfaceTag != "default") {
                return Navigation::ComputeNavSurfaceTagId(surfaceTag);
            }
            if (!physicsMaterialPath.empty()) {
                if (const auto it = matCache.find(physicsMaterialPath); it != matCache.end()) {
                    return it->second;
                }
                uint32_t tagId = 0u;
                const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(physicsMaterialPath));
                KitePhysicsMaterialAsset mat{};
                if (FileSystem::Exists(resolved) && AssetSerializer::LoadPhysicsMaterial(resolved, mat)) {
                    tagId = Navigation::ComputeNavSurfaceTagId(mat.SurfaceTag);
                }
                matCache.emplace(physicsMaterialPath, tagId);
                return tagId;
            }
            return 0u;
        }

        bool TryLoadMeshDataForNav(const std::filesystem::path& resolvedPath,
                                   std::vector<glm::vec3>& outVerts,
                                   std::vector<uint32_t>& outIndices) {
            outVerts.clear();
            outIndices.clear();
            if (!FileSystem::Exists(resolvedPath)) {
                return false;
            }

            KiteMeshSource singleMesh;
            const std::string ext = PathToUtf8(resolvedPath.extension());
            if (ext == ".kitebin") {
                if (AssetSerializer::LoadFromKiteBinary(resolvedPath, singleMesh) &&
                    !singleMesh.Vertices.empty() && !singleMesh.Indices.empty()) {
                    outVerts = std::move(singleMesh.Vertices);
                    outIndices = std::move(singleMesh.Indices);
                    return true;
                }
            }

            const KiteLoadedPackage pkg = AssetSerializer::LoadPackage(resolvedPath);
            if (pkg.Success && !pkg.Parts.empty()) {
                uint32_t baseVertex = 0;
                for (const auto& part : pkg.Parts) {
                    const auto& mesh = part.LoadedMesh.SourceData;
                    if (!part.LoadedMesh.Success || mesh.Vertices.empty() || mesh.Indices.empty()) {
                        continue;
                    }
                    const glm::mat4 localXf =
                        glm::translate(glm::mat4(1.0f), part.LocalTranslation) *
                        glm::mat4_cast(part.LocalRotation) *
                        glm::scale(glm::mat4(1.0f), part.LocalScale);
                    for (const auto& v : mesh.Vertices) {
                        const glm::vec4 tv = localXf * glm::vec4(v, 1.0f);
                        outVerts.emplace_back(tv.x, tv.y, tv.z);
                    }
                    for (const uint32_t idx : mesh.Indices) {
                        outIndices.push_back(baseVertex + idx);
                    }
                    baseVertex += static_cast<uint32_t>(mesh.Vertices.size());
                }
                if (!outVerts.empty() && !outIndices.empty()) {
                    return true;
                }
            }

            const KiteLoadedMesh loaded = AssetSerializer::LoadMesh(resolvedPath);
            if (loaded.Success && !loaded.SourceData.Vertices.empty() && !loaded.SourceData.Indices.empty()) {
                outVerts = loaded.SourceData.Vertices;
                outIndices = loaded.SourceData.Indices;
                return true;
            }
            return false;
        }

        void AppendColliderShape(Navigation::NavGeometryBuilder& builder,
                                 const NavColliderShapeData& shape,
                                 const glm::mat4& entityWorld,
                                 uint32_t surfaceTagId,
                                 const std::string& optionalMeshPath,
                                 std::unordered_map<std::string, std::pair<std::vector<glm::vec3>, std::vector<uint32_t>>>& meshCache) {
            const glm::mat4 shapeWorld =
                entityWorld *
                glm::translate(glm::mat4(1.0f), shape.Offset) *
                glm::mat4_cast(shape.Rotation);

            switch (shape.ShapeType) {
                case ColliderKind::Box:
                    builder.AppendBox(shape.HalfExtent, shapeWorld, surfaceTagId);
                    break;
                case ColliderKind::Sphere:
                    builder.AppendSphere(shape.Radius, 12u, 16u, shapeWorld, surfaceTagId);
                    break;
                case ColliderKind::Capsule: {
                    glm::mat4 axisWorld = shapeWorld;
                    if (shape.CapsuleAxis == 0) {
                        axisWorld = axisWorld * glm::rotate(glm::mat4(1.0f), glm::half_pi<float>(), glm::vec3{0.0f, 0.0f, 1.0f});
                    } else if (shape.CapsuleAxis == 2) {
                        axisWorld = axisWorld * glm::rotate(glm::mat4(1.0f), glm::half_pi<float>(), glm::vec3{1.0f, 0.0f, 0.0f});
                    }
                    builder.AppendCapsule(shape.Radius, shape.HalfHeight, 16u, axisWorld, surfaceTagId);
                    break;
                }
                case ColliderKind::Cylinder:
                    builder.AppendCylinder(shape.Radius, shape.HalfHeight * 2.0f, 16u, shapeWorld, surfaceTagId);
                    break;
                case ColliderKind::Cone:
                    builder.AppendCone(shape.Radius, shape.HalfHeight * 2.0f, 16u, shapeWorld, surfaceTagId);
                    break;
                case ColliderKind::Plane:
                    builder.AppendPlane(shape.HalfExtent.x * 2.0f, shape.HalfExtent.z * 2.0f, shapeWorld, surfaceTagId);
                    break;
                case ColliderKind::ConvexHull:
                case ColliderKind::Mesh: {
                    if (!optionalMeshPath.empty()) {
                        if (const auto builtin = ParseBuiltinMesh(optionalMeshPath)) {
                            builder.AppendBuiltinMesh(*builtin, shapeWorld, surfaceTagId);
                        } else {
                            auto it = meshCache.find(optionalMeshPath);
                            if (it == meshCache.end()) {
                                std::vector<glm::vec3> verts;
                                std::vector<uint32_t> indices;
                                TryLoadMeshDataForNav(
                                    FileSystem::ResolveAssetPath(PathFromUtf8(optionalMeshPath)),
                                    verts, indices);
                                it = meshCache.emplace(optionalMeshPath, std::make_pair(std::move(verts), std::move(indices))).first;
                            }
                            if (!it->second.first.empty() && !it->second.second.empty()) {
                                builder.AppendTriangleSoup(it->second.first, it->second.second, shapeWorld, surfaceTagId);
                            }
                        }
                    }
                    break;
                }
                default:
                    break;
            }
        }

    } // namespace

    bool NavigationGeometryAdapter::ExtractFromSceneString(std::string_view sceneText,
                                                           const std::filesystem::path& sceneFilePath,
                                                           ExtractedSceneNavigation& outResult,
                                                           std::string* outError) {
        outResult = {};
        if (sceneText.empty()) {
            if (outError) *outError = "Scene text is empty";
            return false;
        }

        SceneData sceneData;
        sceneData.SetPassiveOnlyDocument(true);
        if (!SceneDataDocument::Deserialize(std::string(sceneText), sceneData)) {
            if (outError) *outError = "SceneDataDocument failed deserializing scene";
            return false;
        }

        auto& reg = sceneData.GetRegistry();
        const auto picCodecReg = ComponentCodecRegistry::Get().FindCodec("PrefabInstanceComponent");

        struct SceneEntityParsed {
            entt::entity Handle = entt::null;
            uint64_t UUID = 0;
            bool EditorOnly = false;
            bool EnabledSelf = true;
            bool HasDeltaPrefab = false;
            PrefabInstanceComponent DeltaPic;
            std::unordered_map<std::string, ComponentPropertyTree> Components;
        };

        std::unordered_map<entt::entity, SceneEntityParsed> parsedByHandle;
        std::vector<entt::entity> orderedHandles;
        for (auto ent : reg.view<IDComponent>()) {
            orderedHandles.push_back(ent);
        }
        std::sort(orderedHandles.begin(), orderedHandles.end(),
            [&](entt::entity a, entt::entity b) {
                return static_cast<uint64_t>(reg.get<IDComponent>(a).ID) <
                       static_cast<uint64_t>(reg.get<IDComponent>(b).ID);
            });

        for (const entt::entity ent : orderedHandles) {
            SceneEntityParsed sep;
            sep.Handle = ent;
            sep.UUID = static_cast<uint64_t>(reg.get<IDComponent>(ent).ID);

            if (const auto* passive = sceneData.GetPassiveSections(Entity{ ent, &sceneData })) {
                for (const auto& sec : *passive) {
                    if (sec.SectionName == "kite.terrain/Terrain" ||
                        sec.SectionName == "TerrainComponent" ||
                        sec.SectionName == kTerrainPluginPassiveSection) {
                        outResult.HasTerrainPluginComponents = true;
                    }
                    if (sec.SectionName == "PrefabInstanceComponent" && picCodecReg && picCodecReg->Codec) {
                        ComponentPropertyTree picTree;
                        if (picCodecReg->Codec->ReadYamlLines(sec.Lines, picTree)) {
                            ComponentReadContext readCtx{ reg, ent, nullptr, false, nullptr };
                            if (picCodecReg->Codec->ReadPropertyTree(readCtx, picTree)) {
                                if (const auto* pic = reg.try_get<PrefabInstanceComponent>(ent);
                                    pic && pic->IsRoot && pic->IsDeltaInstance) {
                                    sep.HasDeltaPrefab = true;
                                    sep.DeltaPic = *pic;
                                }
                            }
                        }
                        continue;
                    }

                    ComponentPropertyTree tree = ParsePassiveYamlSection(sec.SectionName, sec.Lines);
                    if (sec.SectionName == "EntityStateComponent") {
                        if (const auto it = tree.Properties.find("EditorOnly"); it != tree.Properties.end()) {
                            sep.EditorOnly = TryAsBool(it->second, false);
                        }
                        if (const auto it = tree.Properties.find("EnabledSelf"); it != tree.Properties.end()) {
                            sep.EnabledSelf = TryAsBool(it->second, true);
                        }
                    }
                    sep.Components[sec.SectionName] = std::move(tree);
                }
            }

            parsedByHandle.emplace(ent, std::move(sep));
        }

        auto isDirectEntityIncluded = [&](entt::entity ent) -> bool {
            entt::entity cur = ent;
            for (int depth = 0; depth < 128 && cur != entt::null && reg.valid(cur); ++depth) {
                const auto pIt = parsedByHandle.find(cur);
                if (pIt != parsedByHandle.end()) {
                    if (pIt->second.EditorOnly || !pIt->second.EnabledSelf) {
                        return false;
                    }
                }
                const auto* hc = reg.try_get<HierarchyComponent>(cur);
                if (!hc) break;
                cur = hc->Parent;
            }
            return true;
        };

        std::vector<ExtractedEntitySnapshot> snapshots;
        snapshots.reserve(orderedHandles.size());

        for (const entt::entity ent : orderedHandles) {
            const auto& sep = parsedByHandle.at(ent);
            const glm::mat4 rootWorld = sceneData.GetWorldTransform(ent);
            const bool rootAncestorIncluded = [&]() {
                const auto* hc = reg.try_get<HierarchyComponent>(ent);
                return (!hc || hc->Parent == entt::null) ? true : isDirectEntityIncluded(hc->Parent);
            }();

            if (!sep.HasDeltaPrefab) {
                ExtractedEntitySnapshot snap;
                snap.IncludedInBake = isDirectEntityIncluded(ent);
                PopulateSnapshotFromComponents(sep.UUID, rootWorld, sep.Components, snap);
                snapshots.push_back(std::move(snap));
                continue;
            }

            // Expand delta-backed PrefabInstanceComponent
            const std::filesystem::path prefabPath = ResolveAssetReferenceFrom(sceneFilePath, sep.DeltaPic.SourceAssetPath);
            std::unordered_map<uint64_t, RawPrefabNode> composedNodes;
            UUID composedRootNodeUUID{ 0 };
            std::vector<std::string> stack;
            if (prefabPath.empty() || !ComposePrefabFromPath(prefabPath, stack, composedNodes, composedRootNodeUUID)) {
                ExtractedEntitySnapshot fallbackSnap;
                fallbackSnap.IncludedInBake = isDirectEntityIncluded(ent);
                PopulateSnapshotFromComponents(sep.UUID, rootWorld, sep.Components, fallbackSnap);
                snapshots.push_back(std::move(fallbackSnap));
                continue;
            }

            for (const UUID rem : sep.DeltaPic.RemovedNodeUUIDs) {
                if (rem != composedRootNodeUUID) {
                    composedNodes.erase(static_cast<uint64_t>(rem));
                }
            }

            for (const auto& co : sep.DeltaPic.ComponentOverrides) {
                auto nIt = composedNodes.find(static_cast<uint64_t>(co.TargetNodeUUID));
                if (nIt == composedNodes.end()) continue;
                if (co.Added) {
                    nIt->second.Components[co.ComponentName] = co.InitialValues;
                } else {
                    nIt->second.Components.erase(co.ComponentName);
                }
            }

            for (const auto& po : sep.DeltaPic.PropertyOverrides) {
                auto nIt = composedNodes.find(static_cast<uint64_t>(po.TargetNodeUUID));
                if (nIt == composedNodes.end()) continue;
                auto cIt = nIt->second.Components.find(po.ComponentName);
                if (cIt == nIt->second.Components.end()) continue;
                if (po.Remove) {
                    cIt->second.Properties.erase(po.PropertyPath);
                } else {
                    cIt->second.Properties[po.PropertyPath] = po.Value;
                    if (po.ComponentName == "TransformComponent") {
                        if (po.PropertyPath == "Translation") nIt->second.Translation = TryAsVec3(po.Value, nIt->second.Translation);
                        else if (po.PropertyPath == "Rotation") nIt->second.Rotation = TryAsQuat(po.Value, nIt->second.Rotation);
                        else if (po.PropertyPath == "Scale") nIt->second.Scale = TryAsVec3(po.Value, nIt->second.Scale);
                    }
                }
            }

            for (const auto& [_, node] : composedNodes) {
                if (node.Components.contains("kite.terrain/Terrain") ||
                    node.Components.contains("TerrainComponent") ||
                    node.Components.contains(std::string(kTerrainPluginPassiveSection))) {
                    outResult.HasTerrainPluginComponents = true;
                }
            }

            // Determine root node entry (NodeUUID or fallback to InstanceNodeUUID)
            const uint64_t rootNodeId = (static_cast<u64>(composedRootNodeUUID) != 0 &&
                                         composedNodes.contains(static_cast<u64>(composedRootNodeUUID)))
                ? static_cast<u64>(composedRootNodeUUID)
                : static_cast<u64>(sep.DeltaPic.InstanceNodeUUID);

            auto isNodeSelfIncluded = [](const RawPrefabNode& n) -> bool {
                const auto it = n.Components.find("EntityStateComponent");
                if (it == n.Components.end()) return true;
                if (const auto eIt = it->second.Properties.find("EditorOnly"); eIt != it->second.Properties.end()) {
                    if (TryAsBool(eIt->second, false)) return false;
                }
                if (const auto enIt = it->second.Properties.find("EnabledSelf"); enIt != it->second.Properties.end()) {
                    if (!TryAsBool(enIt->second, true)) return false;
                }
                return true;
            };

            std::unordered_map<uint64_t, glm::mat4> worldByNodeId;
            std::unordered_map<uint64_t, bool> includedByNodeId;
            if (const auto rootIt = composedNodes.find(rootNodeId); rootIt != composedNodes.end()) {
                worldByNodeId[rootNodeId] = rootWorld;
                includedByNodeId[rootNodeId] = rootAncestorIncluded && isNodeSelfIncluded(rootIt->second);
            }

            std::function<std::pair<glm::mat4, bool>(uint64_t, int)> resolveNode =
                [&](uint64_t nodeId, int depth) -> std::pair<glm::mat4, bool> {
                if (const auto it = worldByNodeId.find(nodeId); it != worldByNodeId.end()) {
                    return { it->second, includedByNodeId[nodeId] };
                }
                const auto nIt = composedNodes.find(nodeId);
                if (nIt == composedNodes.end() || depth >= 128) {
                    return { rootWorld, rootAncestorIncluded };
                }
                const RawPrefabNode& node = nIt->second;
                const uint64_t parentId = static_cast<uint64_t>(node.ParentUUID);
                std::pair<glm::mat4, bool> parentRes{ rootWorld, rootAncestorIncluded };
                if (parentId != 0 && composedNodes.contains(parentId)) {
                    parentRes = resolveNode(parentId, depth + 1);
                }
                HierarchyComponent hc{};
                hc.InheritTransform = node.InheritTransform;
                hc.InheritScale = node.InheritScale;
                const glm::mat4 inheritedParent = InheritedParentTransform(parentRes.first, hc);
                const glm::mat4 localXf =
                    glm::translate(glm::mat4(1.0f), node.Translation) *
                    glm::mat4_cast(node.Rotation) *
                    glm::scale(glm::mat4(1.0f), node.Scale);
                const glm::mat4 worldXf = inheritedParent * localXf;
                const bool inc = parentRes.second && isNodeSelfIncluded(node);
                worldByNodeId[nodeId] = worldXf;
                includedByNodeId[nodeId] = inc;
                return { worldXf, inc };
            };

            for (const auto& [nid, node] : composedNodes) {
                const auto [worldXf, included] = resolveNode(nid, 0);
                uint64_t resolvedUuid = sep.UUID;
                if (nid != rootNodeId) {
                    const auto mapIt = sep.DeltaPic.NodeEntityUUIDMap.find(UUID(nid));
                    resolvedUuid = (mapIt != sep.DeltaPic.NodeEntityUUIDMap.end() && static_cast<u64>(mapIt->second) != 0)
                        ? static_cast<uint64_t>(mapIt->second)
                        : static_cast<uint64_t>(CombinePrefabNodeUUID(UUID(sep.UUID), UUID(nid)));
                }

                // Merge root's components onto root scene entity (preserving scene Transform/Tag).
                ExtractedEntitySnapshot snap;
                snap.IncludedInBake = included;
                if (nid == rootNodeId) {
                    auto merged = node.Components;
                    for (const auto& [cName, cTree] : sep.Components) {
                        if (cName != "TagComponent" && cName != "TransformComponent") {
                            merged[cName] = cTree;
                        }
                    }
                    PopulateSnapshotFromComponents(resolvedUuid, worldXf, merged, snap);
                } else {
                    PopulateSnapshotFromComponents(resolvedUuid, worldXf, node.Components, snap);
                }
                snapshots.push_back(std::move(snap));
            }
        }

        // Collect all referenced AgentTypeIds across active NavAgents.
        for (const auto& s : snapshots) {
            if (s.IncludedInBake && s.HasNavAgent) {
                outResult.ReferencedAgentTypeIds.insert(s.AgentTypeId);
            }
        }

        std::unordered_map<std::string, uint32_t> matTagCache;
        std::unordered_map<std::string, std::pair<std::vector<glm::vec3>, std::vector<uint32_t>>> meshCache;
        struct CachedTerrainNavGeo {
            bool Valid = false;
            std::vector<glm::vec3> Vertices;
            std::vector<uint32_t> Indices;
            std::vector<uint32_t> PerTriTagIds;
        };
        std::unordered_map<std::string, CachedTerrainNavGeo> terrainNavCache;

        // Build canonical NavGeometryInput for each active NavMeshVolumeComponent.
        for (const auto& volSnap : snapshots) {
            if (!volSnap.HasNavVolume || !volSnap.IncludedInBake) {
                continue;
            }
            const auto& volCfg = volSnap.NavVolume;
            ExtractedNavVolume outVol;
            outVol.VolumeEntityUUID = volCfg.EntityUUID;
            outVol.Priority = volCfg.Priority;
            outVol.EnableDynamicObstacles = volCfg.EnableDynamicObstacles;
            outVol.GeometrySourceMask = volCfg.GeometrySourceMask;
            outVol.MaxTileRebuildsPerTick = volCfg.MaxTileRebuildsPerTick;
            outVol.BakedAssetPath = volCfg.BakedAssetPath;
            outVol.BakedAssetUUID = volCfg.BakedAssetUUID;
            outVol.AgentProfiles = volCfg.AgentProfiles;
            outVol.AreaCosts = volCfg.AreaCosts;
            outVol.SurfaceRules = volCfg.SurfaceRules;
            ComputeVolumeBoundsFromWorld(volCfg.WorldTransform, volCfg.HalfExtents, outVol.BoundsMin, outVol.BoundsMax);

            Navigation::NavGeometryBuilder builder;
            builder.SetClipBounds(outVol.BoundsMin, outVol.BoundsMax);
            builder.SetSurfaceAreaRules(outVol.SurfaceRules);

            for (const auto& s : snapshots) {
                if (!s.IncludedInBake) {
                    continue;
                }

                if (!s.HasDynamicOrKinematicBody) {
                    if ((volCfg.GeometrySourceMask & 0x1u) != 0u && s.HasMesh && !s.MeshAssetPath.empty()) {
                        if (const auto builtin = ParseBuiltinMesh(s.MeshAssetPath)) {
                            builder.AppendBuiltinMesh(*builtin, s.WorldTransform, 0u, std::nullopt, Navigation::NavGeometrySourceKind::Scene);
                        } else {
                            auto it = meshCache.find(s.MeshAssetPath);
                            if (it == meshCache.end()) {
                                std::vector<glm::vec3> verts;
                                std::vector<uint32_t> indices;
                                TryLoadMeshDataForNav(
                                    FileSystem::ResolveAssetPath(PathFromUtf8(s.MeshAssetPath)),
                                    verts, indices);
                                it = meshCache.emplace(s.MeshAssetPath, std::make_pair(std::move(verts), std::move(indices))).first;
                            }
                            if (!it->second.first.empty() && !it->second.second.empty()) {
                                builder.AppendTriangleSoup(
                                    it->second.first,
                                    it->second.second,
                                    s.WorldTransform,
                                    0u,
                                    std::nullopt,
                                    Navigation::NavGeometrySourceKind::Scene);
                            }
                        }
                    }

                    if ((volCfg.GeometrySourceMask & 0x2u) != 0u) {
                        if (s.HasSingleCollider && !s.SingleCollider.IsTrigger) {
                            const uint32_t tagId = ResolveColliderSurfaceTagId(
                                s.SingleCollider.SurfaceTag,
                                s.SingleCollider.PhysicsMaterialPath,
                                matTagCache);
                            AppendColliderShape(builder, s.SingleCollider, s.WorldTransform, tagId, s.MeshAssetPath, meshCache);
                        }
                        for (const auto& sub : s.CompoundSubShapes) {
                            if (sub.IsTrigger) continue;
                            const uint32_t tagId = ResolveColliderSurfaceTagId(sub.SurfaceTag, sub.PhysicsMaterialPath, matTagCache);
                            AppendColliderShape(builder, sub, s.WorldTransform, tagId, s.MeshAssetPath, meshCache);
                        }
                    }
                    if ((volCfg.GeometrySourceMask & 0x4u) != 0u) {
                        if (s.HasTerrainV2) {
                            auto tIt = terrainNavCache.find(s.TerrainDataPath);
                            if (tIt == terrainNavCache.end()) {
                                CachedTerrainNavGeo cached;
                                const std::filesystem::path ktdcDisk = ResolveAssetReferenceFrom(sceneFilePath, s.TerrainDataPath);
                                if (!ktdcDisk.empty()) {
                                    const auto bytes = FileSystem::ReadBinaryFile(ktdcDisk);
                                    ParsedTerrainKtdc parsedTerr{};
                                    if (!bytes.empty() && TerrainCooker::ParseKtdcTerrain(bytes, parsedTerr, nullptr)) {
                                        TerrainCooker::BuildWalkableTriangles(
                                            parsedTerr, cached.Vertices, cached.Indices, &cached.PerTriTagIds, true);
                                        cached.Valid = !cached.Vertices.empty() && !cached.Indices.empty();
                                    }
                                }
                                tIt = terrainNavCache.emplace(s.TerrainDataPath, std::move(cached)).first;
                            }
                            if (tIt->second.Valid) {
                                builder.AppendTriangleSoup(
                                    tIt->second.Vertices,
                                    tIt->second.Indices,
                                    s.WorldTransform,
                                    tIt->second.PerTriTagIds,
                                    std::span<const uint8_t>{},
                                    Navigation::NavGeometrySourceKind::ExternalProvider);
                            }
                        }
                        if (s.HasSplineV2) {
                            std::vector<glm::vec3> roadVerts;
                            std::vector<uint32_t> roadIndices;
                            SplineCooker::BuildExtrudedRoadTriangles(s.SplineData, roadVerts, roadIndices);
                            if (!roadVerts.empty() && !roadIndices.empty()) {
                                builder.AppendTriangleSoup(
                                    roadVerts,
                                    roadIndices,
                                    s.WorldTransform,
                                    0u,
                                    Navigation::NavAreaId::Road,
                                    Navigation::NavGeometrySourceKind::ExternalProvider);
                            }
                        }
                        if (s.HasJunctionV1) {
                            std::vector<glm::vec3> jVerts;
                            std::vector<uint32_t> jIndices;
                            SplineCooker::BuildJunctionNavTriangles(s.JunctionData, jVerts, jIndices);
                            if (!jVerts.empty() && !jIndices.empty()) {
                                builder.AppendTriangleSoup(
                                    jVerts,
                                    jIndices,
                                    s.WorldTransform,
                                    0u,
                                    Navigation::NavAreaId::Road,
                                    Navigation::NavGeometrySourceKind::ExternalProvider);
                            }
                        }
                    }
                }

                if (s.HasNavModifier) {
                    const glm::vec3 wScale = ExtractScaleFromWorldMatrix(s.WorldTransform);
                    Navigation::NavModifierInput mi;
                    mi.Shape = (s.ModShape == static_cast<uint32_t>(Navigation::NavModifierShape::Cylinder))
                        ? Navigation::NavModifierShape::Cylinder
                        : Navigation::NavModifierShape::Box;
                    mi.Center = glm::vec3{ s.WorldTransform[3][0], s.WorldTransform[3][1], s.WorldTransform[3][2] };
                    mi.HalfExtents = s.ModHalfExtents * wScale;
                    mi.YawRadians = ExtractYawFromWorldMatrix(s.WorldTransform);
                    mi.Radius = s.ModRadius * std::max(wScale.x, wScale.z);
                    mi.Height = s.ModHeight * wScale.y;
                    mi.AreaId = static_cast<Navigation::NavAreaId>(
                        s.ModAreaId < 64u ? s.ModAreaId : static_cast<uint32_t>(Navigation::NavAreaId::Null));
                    mi.Priority = s.ModPriority;
                    mi.AgentTypeMask = s.ModAgentTypeMask;
                    mi.FromExternalProvider = false;
                    builder.AppendModifier(mi);
                }

                if (s.HasNavLink) {
                    const glm::vec4 s4 = s.WorldTransform * glm::vec4(s.LinkStartOffset, 1.0f);
                    const glm::vec4 e4 = s.WorldTransform * glm::vec4(s.LinkEndOffset, 1.0f);
                    Navigation::NavOffMeshLinkInput li;
                    li.Start = glm::vec3{ s4.x, s4.y, s4.z };
                    li.End = glm::vec3{ e4.x, e4.y, e4.z };
                    li.Radius = s.LinkRadius;
                    li.Bidirectional = s.LinkBidirectional;
                    li.AreaId = static_cast<Navigation::NavAreaId>(
                        s.LinkAreaId < 64u ? s.LinkAreaId : static_cast<uint32_t>(Navigation::NavAreaId::Jump));
                    li.UserId = s.LinkUserId;
                    li.AgentTypeMask = s.LinkAgentTypeMask;
                    builder.AppendOffMeshLink(li);
                }
            }

            outVol.Geometry = builder.Finalize(outVol.AgentProfiles, outVol.AreaCosts);
            outResult.Volumes.push_back(std::move(outVol));
        }

        return true;
    }

    bool NavigationGeometryAdapter::ExtractFromSceneFile(const std::filesystem::path& sceneFilePath,
                                                         ExtractedSceneNavigation& outResult,
                                                         std::string* outError) {
        const std::string text = FileSystem::ReadTextFile(sceneFilePath);
        if (text.empty()) {
            if (outError) *outError = "Failed reading scene file '" + PathToUtf8(sceneFilePath) + "'";
            return false;
        }
        return ExtractFromSceneString(text, sceneFilePath, outResult, outError);
    }

} // namespace Kite
