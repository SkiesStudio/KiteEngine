#include <Kite/MaterialInstance.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>

#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/Path.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace Kite {
namespace {

    bool SetDiag(MaterialGraphDiagnostic* out,
                 std::string code,
                 std::string message,
                 std::string field = {}) {
        if (out) {
            *out = MaterialGraphDiagnostic{
                std::move(code),
                std::move(message),
                {},
                0,
                std::move(field),
                "MaterialInstance"
            };
        }
        return false;
    }

    std::string NormalizeLookupKey(std::string_view p) {
        if (p.empty()) return {};
        if (p.starts_with("builtin://")) {
            return std::string(p);
        }
        std::filesystem::path fp = PathFromUtf8(std::string(p));
        std::filesystem::path resolved = FileSystem::ResolveAssetPath(fp);
        std::error_code ec;
        if (!resolved.empty()) {
            const auto& root = FileSystem::GetAssetDirectory();
            if (!root.empty()) {
                auto rel = std::filesystem::relative(resolved, root, ec);
                if (!ec && !rel.empty() && !PathToUtf8(rel).starts_with("..")) {
                    std::string s = PathToUtf8(rel.lexically_normal());
                    std::replace(s.begin(), s.end(), '\\', '/');
                    return s;
                }
            }
            std::string s = PathToUtf8(resolved.lexically_normal());
            std::replace(s.begin(), s.end(), '\\', '/');
            return s;
        }
        std::string s(p);
        std::replace(s.begin(), s.end(), '\\', '/');
        return s;
    }

    const MaterialNodeProperty* FindNodeProp(const std::vector<MaterialNodeProperty>& props,
                                             std::string_view name) {
        for (const auto& prop : props) {
            if (prop.Name == name) return &prop;
        }
        return nullptr;
    }

    bool ParseMaterialValueFromProperty(const AssetProperty& prop,
                                        MaterialValue& outVal,
                                        std::string* outErr = nullptr) {
        auto trimFloatVec = [&](const std::vector<float>& vals) -> bool {
            if (vals.empty() || vals.size() > 4u) {
                if (outErr) *outErr = "Scalar/vector override must have 1..4 components";
                return false;
            }
            outVal.Type = static_cast<MaterialValueType>(vals.size() - 1u);
            outVal.Components.resize(vals.size());
            for (size_t i = 0; i < vals.size(); ++i) {
                if (!std::isfinite(vals[i])) {
                    if (outErr) *outErr = "Non-finite value in scalar/vector override";
                    return false;
                }
                outVal.Components[i] = vals[i];
            }
            return true;
        };

        std::string raw = prop.RawValue;
        while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) raw.erase(raw.begin());
        if (!raw.empty() && (raw.front() == '[' || raw.front() == '(')) {
            if (raw.front() == '(') {
                std::string bracketed = raw;
                std::replace(bracketed.begin(), bracketed.end(), '(', '[');
                std::replace(bracketed.begin(), bracketed.end(), ')', ']');
                AssetProperty tempProp = prop;
                tempProp.RawValue = std::move(bracketed);
                return trimFloatVec(tempProp.AsFloatArray());
            }
            return trimFloatVec(prop.AsFloatArray());
        }
        char* endPtr = nullptr;
        const double singleVal = std::strtod(raw.c_str(), &endPtr);
        if (endPtr == raw.c_str() || !std::isfinite(singleVal)) {
            if (outErr) *outErr = "Expected scalar or numeric list in ScalarOverrides";
            return false;
        }
        return trimFloatVec({static_cast<float>(singleVal)});
    }

    std::string FormatNumber(float v) {
        std::ostringstream ss;
        ss << std::setprecision(7) << v;
        std::string s = ss.str();
        if (s == "-0") s = "0";
        return s;
    }

    std::map<std::string, bool> CollectMasterStaticSwitchDefaults(const MaterialGraphDocument& doc) {
        std::map<std::string, bool> defaults;
        for (const auto& node : doc.Nodes) {
            if (node.Type != "StaticSwitch") continue;
            const auto* nameProp = FindNodeProp(node.Properties, "name");
            if (!nameProp) continue;
            const auto* nameStr = std::get_if<std::string>(&nameProp->Value);
            if (!nameStr || nameStr->empty()) continue;
            bool defVal = false;
            if (const auto* defProp = FindNodeProp(node.Properties, "defaultValue")) {
                if (const auto* b = std::get_if<bool>(&defProp->Value)) {
                    defVal = *b;
                }
            }
            defaults.emplace(*nameStr, defVal);
        }
        return defaults;
    }

    std::map<std::string, std::string> CollectMasterTextureParams(const MaterialGraphDocument& doc) {
        std::map<std::string, std::string> texParams;
        for (const auto& node : doc.Nodes) {
            if (node.Type != "TextureParameter2D" &&
                node.Type != "ParallaxOcclusionMapping" &&
                node.Type != "TriplanarSample" &&
                node.Type != "SampleTexture2DLOD") {
                continue;
            }
            std::string paramName;
            if (const auto* prop = FindNodeProp(node.Properties, "parameterName")) {
                if (const auto* s = std::get_if<std::string>(&prop->Value)) paramName = *s;
            }
            if (paramName.empty()) continue;
            std::string texPath;
            if (const auto* prop = FindNodeProp(node.Properties, "texturePath")) {
                if (const auto* s = std::get_if<std::string>(&prop->Value)) texPath = *s;
            }
            texParams.emplace(std::move(paramName), std::move(texPath));
        }
        return texParams;
    }

} // namespace

    MaterialInstanceDocument MaterialInstanceCodec::Create(std::string name,
                                                           std::string parentPath,
                                                           UUID parentUUID) {
        MaterialInstanceDocument doc;
        doc.Name = name.empty() ? std::string("NewMaterialInstance") : std::move(name);
        doc.ParentMaterialPath = std::move(parentPath);
        doc.ParentMaterialUUID = parentUUID;
        return doc;
    }

    std::string MaterialInstanceCodec::Serialize(const MaterialInstanceDocument& doc) {
        std::ostringstream ss;
        if (doc.Identity != 0) {
            ss << "# KiteFileIdentity: 1 " << static_cast<uint64_t>(doc.Identity) << "\n\n";
        }
        ss << "MaterialInstance {\n";
        ss << "    name: " << AssetDSL::QuoteString(doc.Name.empty() ? "NewMaterialInstance" : doc.Name) << "\n";
        if (doc.ParentMaterialUUID != 0) {
            ss << "    parentMaterialUUID: " << static_cast<uint64_t>(doc.ParentMaterialUUID) << "\n";
        }
        if (!doc.ParentMaterialPath.empty()) {
            ss << "    parentMaterialPath: " << AssetDSL::QuoteString(doc.ParentMaterialPath) << "\n";
        }
        if (doc.SurfaceTypeOverride && !doc.SurfaceTypeOverride->empty()) {
            ss << "    surfaceTypeOverride: " << AssetDSL::QuoteString(*doc.SurfaceTypeOverride) << "\n";
        }
        if (doc.CullModeOverride && !doc.CullModeOverride->empty()) {
            ss << "    cullModeOverride: " << AssetDSL::QuoteString(*doc.CullModeOverride) << "\n";
        }
        if (doc.DepthWriteOverride) {
            ss << "    depthWriteOverride: " << (*doc.DepthWriteOverride ? "true" : "false") << "\n";
        }

        if (!doc.ScalarOverrides.empty()) {
            ss << "\n    ScalarOverrides {\n";
            for (const auto& [param, val] : doc.ScalarOverrides) {
                ss << "        " << param << ": ";
                if (val.Type == MaterialValueType::Float && val.Components.size() >= 1u) {
                    ss << FormatNumber(val.Components[0]);
                } else {
                    ss << "[";
                    const size_t n = std::min<size_t>(val.Components.size(), 4u);
                    for (size_t i = 0; i < n; ++i) {
                        if (i > 0) ss << ", ";
                        ss << FormatNumber(val.Components[i]);
                    }
                    ss << "]";
                }
                ss << "\n";
            }
            ss << "    }\n";
        }

        if (!doc.TextureOverrides.empty()) {
            ss << "\n    TextureOverrides {\n";
            for (const auto& [param, path] : doc.TextureOverrides) {
                ss << "        " << param << ": " << AssetDSL::QuoteString(path) << "\n";
            }
            ss << "    }\n";
        }

        if (!doc.StaticSwitchOverrides.empty()) {
            ss << "\n    StaticSwitchOverrides {\n";
            for (const auto& [sw, val] : doc.StaticSwitchOverrides) {
                ss << "        " << sw << ": " << (val ? "true" : "false") << "\n";
            }
            ss << "    }\n";
        }

        if (!doc.LayerStack.empty()) {
            ss << "\n    LayerStack {\n";
            for (const auto& layer : doc.LayerStack) {
                ss << "        Layer {\n";
                ss << "            id: " << static_cast<uint64_t>(layer.LayerID) << "\n";
                if (!layer.Label.empty()) {
                    ss << "            label: " << AssetDSL::QuoteString(layer.Label) << "\n";
                }
                ss << "            enabled: " << (layer.Enabled ? "true" : "false") << "\n";
                ss << "            layerAsset: " << AssetDSL::QuoteString(layer.LayerAssetPath) << "\n";
                if (!layer.BlendAssetPath.empty()) {
                    ss << "            blendAsset: " << AssetDSL::QuoteString(layer.BlendAssetPath) << "\n";
                }
                if (!layer.MaskTexturePath.empty()) {
                    ss << "            maskTexture: " << AssetDSL::QuoteString(layer.MaskTexturePath) << "\n";
                }
                if (!layer.MaskTexturePath.empty() || (!layer.MaskChannel.empty() && layer.MaskChannel != "R")) {
                    ss << "            maskChannel: " << AssetDSL::QuoteString(layer.MaskChannel.empty() ? std::string("R") : layer.MaskChannel) << "\n";
                }
                auto writeScalarMap = [&](const char* blockName, const std::map<std::string, MaterialValue>& m) {
                    if (m.empty()) return;
                    ss << "            " << blockName << " {\n";
                    for (const auto& [param, val] : m) {
                        ss << "                " << param << ": ";
                        if (val.Type == MaterialValueType::Float && val.Components.size() >= 1u) {
                            ss << FormatNumber(val.Components[0]);
                        } else {
                            ss << "[";
                            const size_t n = std::min<size_t>(val.Components.size(), 4u);
                            for (size_t i = 0; i < n; ++i) {
                                if (i > 0) ss << ", ";
                                ss << FormatNumber(val.Components[i]);
                            }
                            ss << "]";
                        }
                        ss << "\n";
                    }
                    ss << "            }\n";
                };
                auto writeStringMap = [&](const char* blockName, const std::map<std::string, std::string>& m) {
                    if (m.empty()) return;
                    ss << "            " << blockName << " {\n";
                    for (const auto& [param, val] : m) {
                        ss << "                " << param << ": " << AssetDSL::QuoteString(val) << "\n";
                    }
                    ss << "            }\n";
                };
                auto writeBoolMap = [&](const char* blockName, const std::map<std::string, bool>& m) {
                    if (m.empty()) return;
                    ss << "            " << blockName << " {\n";
                    for (const auto& [param, val] : m) {
                        ss << "                " << param << ": " << (val ? "true" : "false") << "\n";
                    }
                    ss << "            }\n";
                };
                writeScalarMap("ScalarOverrides", layer.LayerScalarOverrides);
                writeStringMap("TextureOverrides", layer.LayerTextureOverrides);
                writeBoolMap("StaticSwitchOverrides", layer.LayerStaticSwitchOverrides);
                writeScalarMap("BlendScalarOverrides", layer.BlendScalarOverrides);
                writeStringMap("BlendTextureOverrides", layer.BlendTextureOverrides);
                ss << "        }\n";
            }
            ss << "    }\n";
        }

        ss << "}\n";
        return ss.str();
    }

    bool MaterialInstanceCodec::Parse(std::string_view source,
                                      MaterialInstanceDocument& outDoc,
                                      MaterialGraphDiagnostic* outError) {
        if (outError) *outError = {};
        uint64_t identity = 0;
        if (FileSystem::ParseFileIdentity(source, identity)) {
            // Optional file identity envelope present
        }
        AssetDocument doc;
        std::string parseErr;
        if (!AssetDSL::ParseSource(source, doc, &parseErr) || !doc.Root) {
            return SetDiag(outError, "MG_INSTANCE_PARSE",
                           parseErr.empty() ? "Failed parsing MaterialInstance DSL" : parseErr);
        }
        if (doc.Kind != AssetKind::MaterialInstance && doc.Root->Type != "MaterialInstance") {
            return SetDiag(outError, "MG_INSTANCE_PARSE",
                           "Expected root AssetKind::MaterialInstance, found '" + doc.Root->Type + "'");
        }

        MaterialInstanceDocument parsed;
        parsed.Identity = identity;
        parsed.Name = doc.Root->GetString("name", "NewMaterialInstance");
        if (const auto* uuidProp = doc.Root->GetProperty("parentMaterialUUID")) {
            parsed.ParentMaterialUUID = UUID(uuidProp->AsUInt64(0ull));
        }
        parsed.ParentMaterialPath = doc.Root->GetString("parentMaterialPath", "");
        if (const auto* surfProp = doc.Root->GetProperty("surfaceTypeOverride")) {
            std::string s = surfProp->AsString();
            if (!s.empty()) parsed.SurfaceTypeOverride = std::move(s);
        }
        if (const auto* cullProp = doc.Root->GetProperty("cullModeOverride")) {
            std::string s = cullProp->AsString();
            if (!s.empty()) parsed.CullModeOverride = std::move(s);
        }
        if (const auto* dwProp = doc.Root->GetProperty("depthWriteOverride")) {
            parsed.DepthWriteOverride = dwProp->AsBool(true);
        }

        for (const auto& childPtr : doc.Root->Children) {
            if (!childPtr) continue;
            const auto& child = *childPtr;
            if (child.Type == "ScalarOverrides") {
                for (const auto& prop : child.Properties) {
                    MaterialValue val;
                    std::string valErr;
                    if (!ParseMaterialValueFromProperty(prop, val, &valErr)) {
                        return SetDiag(outError, "MG_INSTANCE_PARSE",
                                       valErr + " (parameter '" + prop.Key + "')", prop.Key);
                    }
                    parsed.ScalarOverrides[prop.Key] = std::move(val);
                }
            } else if (child.Type == "TextureOverrides") {
                for (const auto& prop : child.Properties) {
                    parsed.TextureOverrides[prop.Key] = prop.AsString();
                }
            } else if (child.Type == "StaticSwitchOverrides") {
                for (const auto& prop : child.Properties) {
                    parsed.StaticSwitchOverrides[prop.Key] = prop.AsBool(false);
                }
            } else if (child.Type == "LayerStack") {
                for (const auto& layerPtr : child.Children) {
                    if (!layerPtr || layerPtr->Type != "Layer") continue;
                    const auto& lb = *layerPtr;
                    MaterialLayerStackEntry entry{};
                    entry.LayerID = lb.GetUInt64("id", 0ull);
                    if (entry.LayerID == 0ull) {
                        return SetDiag(outError, "MG_INSTANCE_PARSE", "MaterialInstance Layer missing valid nonzero 'id'", "LayerStack");
                    }
                    entry.Label = lb.GetString("label", "");
                    entry.Enabled = lb.GetBool("enabled", true);
                    entry.LayerAssetPath = lb.GetString("layerAsset", "");
                    entry.BlendAssetPath = lb.GetString("blendAsset", "");
                    entry.MaskTexturePath = lb.GetString("maskTexture", "");
                    entry.MaskChannel = lb.GetString("maskChannel", "R");
                    for (const auto& subPtr : lb.Children) {
                        if (!subPtr) continue;
                        const auto& sub = *subPtr;
                        if (sub.Type == "ScalarOverrides" || sub.Type == "BlendScalarOverrides") {
                            auto& dst = (sub.Type == "BlendScalarOverrides") ? entry.BlendScalarOverrides : entry.LayerScalarOverrides;
                            for (const auto& prop : sub.Properties) {
                                MaterialValue val;
                                std::string valErr;
                                if (!ParseMaterialValueFromProperty(prop, val, &valErr)) {
                                    return SetDiag(outError, "MG_INSTANCE_PARSE",
                                                   valErr + " (layer parameter '" + prop.Key + "')", prop.Key);
                                }
                                dst[prop.Key] = std::move(val);
                            }
                        } else if (sub.Type == "TextureOverrides" || sub.Type == "BlendTextureOverrides") {
                            auto& dst = (sub.Type == "BlendTextureOverrides") ? entry.BlendTextureOverrides : entry.LayerTextureOverrides;
                            for (const auto& prop : sub.Properties) {
                                dst[prop.Key] = prop.AsString();
                            }
                        } else if (sub.Type == "StaticSwitchOverrides") {
                            for (const auto& prop : sub.Properties) {
                                entry.LayerStaticSwitchOverrides[prop.Key] = prop.AsBool(false);
                            }
                        }
                    }
                    parsed.LayerStack.push_back(std::move(entry));
                }
            }
        }

        outDoc = std::move(parsed);
        return true;
    }

    bool MaterialInstanceCodec::Load(const std::filesystem::path& filepath,
                                     MaterialInstanceDocument& outDoc,
                                     MaterialGraphDiagnostic* outError) {
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(filepath);
        const std::string text = FileSystem::ReadTextFile(resolved.empty() ? filepath : resolved);
        if (text.empty()) {
            return SetDiag(outError, "MG_INSTANCE_IO",
                           "MaterialInstance file missing or empty: " + PathToUtf8(filepath));
        }
        if (!Parse(text, outDoc, outError)) {
            if (outError) outError->Source = {};
            return false;
        }
        if (outDoc.Identity == 0) {
            uint64_t id = 0;
            if (FileSystem::ReadFileIdentity(resolved.empty() ? filepath : resolved, id)) {
                outDoc.Identity = id;
            }
        }
        return true;
    }

    bool MaterialInstanceCodec::Save(const std::filesystem::path& filepath,
                                     const MaterialInstanceDocument& doc,
                                     std::string* outError) {
        const std::string serialized = Serialize(doc);
        if (doc.Identity != 0) {
            return FileSystem::WriteIdentifiedTextFile(filepath, serialized, outError, doc.Identity);
        }
        if (!FileSystem::WriteTextFileAtomically(filepath, serialized, outError)) {
            return false;
        }
        return true;
    }

    std::string MaterialInstanceResolver::ComputePermutationKey(
        const MaterialGraphDocument& baseMaster,
        const std::map<std::string, bool>& staticSwitchOverrides) {
        if (staticSwitchOverrides.empty()) {
            return {};
        }
        const auto defaults = CollectMasterStaticSwitchDefaults(baseMaster);
        std::string key;
        for (const auto& [swName, defVal] : defaults) {
            auto ovIt = staticSwitchOverrides.find(swName);
            const bool effective = (ovIt != staticSwitchOverrides.end()) ? ovIt->second : defVal;
            if (effective != defVal) {
                if (!key.empty()) key.push_back(';');
                key += swName;
                key.push_back('=');
                key.push_back(effective ? '1' : '0');
            }
        }
        return key;
    }

    uint64_t MaterialInstanceResolver::ComputeTextureOverrideKey(
        const std::map<std::string, std::string>& textureOverrides) {
        if (textureOverrides.empty()) {
            return 0ull;
        }
        uint64_t h = 14695981039346656037ull;
        auto mixBytes = [&](std::string_view sv) {
            for (unsigned char c : sv) {
                h ^= static_cast<uint64_t>(c);
                h *= 1099511628211ull;
            }
            h ^= 0xFFull;
            h *= 1099511628211ull;
        };
        for (const auto& [param, path] : textureOverrides) {
            mixBytes(param);
            mixBytes(NormalizeLookupKey(path));
        }
        return h == 0ull ? 1ull : h;
    }

    std::string MaterialInstanceResolver::ComputeStaticVariantKey(
        const ResolvedMaterialInstance& resolved,
        std::string_view backendTag) {
        std::string key;
        if (!backendTag.empty()) {
            key += "backend=" + std::string(backendTag);
        }
        if (!resolved.PermutationKey.empty()) {
            if (!key.empty()) key.push_back('|');
            key += resolved.PermutationKey;
        }
        return key;
    }

    MaterialInstanceLoadedAsset MaterialInstanceResolver::DefaultFileLookup(
        std::string_view assetPath,
        UUID assetUUID) {
        MaterialInstanceLoadedAsset out;
        std::filesystem::path resolved;
        if (assetUUID != 0) {
            resolved = AssetManager::GetAssetPath(assetUUID);
        }
        if (resolved.empty() && !assetPath.empty()) {
            if (const auto* builtin = BuiltinMasterMaterials::FindBuiltin(assetPath)) {
                out.CanonicalPath = std::string(assetPath);
                out.IdentityUUID = builtin->Identity;
                out.Graph = *builtin;
                out.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                return out;
            }
            if (assetPath.starts_with("builtin://")) {
                out.CanonicalPath = std::string(assetPath);
            } else {
                resolved = FileSystem::ResolveAssetPath(PathFromUtf8(std::string(assetPath)));
            }
        }
        if (resolved.empty()) {
            out.AssetKind = MaterialInstanceLoadedAsset::Kind::Missing;
            out.ErrorMessage = "Cannot resolve parent material asset";
            return out;
        }

        out.CanonicalPath = NormalizeLookupKey(PathToUtf8(resolved));
        const std::string text = FileSystem::ReadTextFile(resolved);
        if (text.empty()) {
            out.AssetKind = MaterialInstanceLoadedAsset::Kind::Missing;
            out.ErrorMessage = "Parent material file unreadable: " + out.CanonicalPath;
            return out;
        }

        const MaterialAssetFormat fmt = MaterialGraphSession::InspectMaterialAssetSource(text);
        if (fmt == MaterialAssetFormat::Instance) {
            MaterialGraphDiagnostic diag;
            if (!MaterialInstanceCodec::Parse(text, out.Instance, &diag)) {
                out.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                out.ErrorMessage = diag.Message;
                return out;
            }
            if (out.Instance.Identity == 0 && assetUUID != 0) {
                out.Instance.Identity = static_cast<uint64_t>(assetUUID);
            }
            out.IdentityUUID = out.Instance.Identity;
            out.AssetKind = MaterialInstanceLoadedAsset::Kind::Instance;
            return out;
        }

        if (fmt == MaterialAssetFormat::Graph) {
            MaterialGraphDiagnostic diag;
            if (!MaterialGraph::Parse(text, out.Graph, &diag)) {
                out.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                out.ErrorMessage = diag.Message;
                return out;
            }
            out.IdentityUUID = out.Graph.Identity != 0
                ? out.Graph.Identity
                : static_cast<uint64_t>(AssetManager::GetAssetUUID(resolved));
            out.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
            return out;
        }

        out.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
        out.ErrorMessage = "Parent material is neither MaterialGraph nor MaterialInstance";
        return out;
    }

    bool MaterialInstanceResolver::Resolve(
        const MaterialInstanceDocument& leafInstance,
        std::string_view leafPath,
        const MaterialInstanceLookupFn& lookupFn,
        ResolvedMaterialInstance& outResolved,
        MaterialGraphDiagnostic* outError) {
        if (outError) *outError = {};
        outResolved = {};
        outResolved.InstancePath = NormalizeLookupKey(leafPath);

        const std::filesystem::path leafParentDir = !leafPath.empty()
            ? PathFromUtf8(std::string(leafPath)).parent_path()
            : std::filesystem::path{};
        MaterialInstanceLookupFn localFirstLoader = [&](std::string_view assetPath, UUID assetUUID) -> MaterialInstanceLoadedAsset {
            if (!assetPath.empty() && !leafParentDir.empty() && !assetPath.starts_with("builtin://")) {
                const std::filesystem::path cand = leafParentDir / PathFromUtf8(assetPath);
                std::error_code ec;
                if (std::filesystem::exists(cand, ec) && std::filesystem::is_regular_file(cand, ec)) {
                    return DefaultFileLookup(PathToUtf8(cand), assetUUID);
                }
            }
            return DefaultFileLookup(assetPath, assetUUID);
        };
        const MaterialInstanceLookupFn& loader = lookupFn ? lookupFn : localFirstLoader;

        std::vector<MaterialInstanceDocument> chain;
        chain.push_back(leafInstance);

        std::vector<std::string> chainPaths;
        chainPaths.push_back(outResolved.InstancePath);

        std::unordered_set<std::string> visitedPaths;
        std::unordered_set<uint64_t> visitedUUIDs;
        if (!outResolved.InstancePath.empty()) {
            visitedPaths.insert(outResolved.InstancePath);
        }
        if (leafInstance.Identity != 0) {
            visitedUUIDs.insert(leafInstance.Identity);
        }

        MaterialGraphDocument rootGraph;
        std::string rootMasterPath;
        uint64_t rootMasterUUID = 0;

        for (;;) {
            const auto& curr = chain.back();
            if (curr.ParentMaterialPath.empty() && curr.ParentMaterialUUID == 0) {
                return SetDiag(outError, "MG_INSTANCE_MISSING_PARENT",
                               "MaterialInstance '" + curr.Name + "' has no parentMaterialPath or parentMaterialUUID",
                               "parentMaterialPath");
            }

            if (chain.size() >= MaxInheritanceDepth) {
                return SetDiag(outError, "MG_INSTANCE_DEPTH_EXCEEDED",
                               "MaterialInstance inheritance depth exceeded maximum (" +
                                   std::to_string(MaxInheritanceDepth) + ")",
                               "parentMaterialPath");
            }

            const std::string normalizedReq = NormalizeLookupKey(curr.ParentMaterialPath);
            if ((!normalizedReq.empty() && visitedPaths.contains(normalizedReq)) ||
                (curr.ParentMaterialUUID != 0 && visitedUUIDs.contains(static_cast<uint64_t>(curr.ParentMaterialUUID)))) {
                return SetDiag(outError, "MG_INSTANCE_CYCLE",
                               "Cyclic MaterialInstance parent reference detected at '" +
                                   (!normalizedReq.empty() ? normalizedReq : std::to_string(static_cast<uint64_t>(curr.ParentMaterialUUID))) + "'",
                               "parentMaterialPath");
            }

            MaterialInstanceLoadedAsset loaded = loader(curr.ParentMaterialPath, curr.ParentMaterialUUID);
            if (loaded.AssetKind == MaterialInstanceLoadedAsset::Kind::Missing) {
                return SetDiag(outError, "MG_INSTANCE_MISSING_PARENT",
                               loaded.ErrorMessage.empty()
                                   ? ("Missing parent material: " + curr.ParentMaterialPath)
                                   : loaded.ErrorMessage,
                               "parentMaterialPath");
            }
            if (loaded.AssetKind == MaterialInstanceLoadedAsset::Kind::Invalid) {
                return SetDiag(outError, "MG_INSTANCE_INVALID_PARENT",
                               loaded.ErrorMessage.empty()
                                   ? ("Invalid parent material: " + curr.ParentMaterialPath)
                                   : loaded.ErrorMessage,
                               "parentMaterialPath");
            }

            const std::string resolvedCanon = !loaded.CanonicalPath.empty()
                ? NormalizeLookupKey(loaded.CanonicalPath)
                : normalizedReq;

            if ((!resolvedCanon.empty() && visitedPaths.contains(resolvedCanon)) ||
                (loaded.IdentityUUID != 0 && visitedUUIDs.contains(loaded.IdentityUUID))) {
                return SetDiag(outError, "MG_INSTANCE_CYCLE",
                               "Cyclic MaterialInstance parent reference detected at '" + resolvedCanon + "'",
                               "parentMaterialPath");
            }
            if (!resolvedCanon.empty()) visitedPaths.insert(resolvedCanon);
            if (loaded.IdentityUUID != 0) visitedUUIDs.insert(loaded.IdentityUUID);

            if (loaded.AssetKind == MaterialInstanceLoadedAsset::Kind::Graph) {
                rootGraph = std::move(loaded.Graph);
                rootMasterPath = resolvedCanon;
                rootMasterUUID = loaded.IdentityUUID;
                chainPaths.push_back(rootMasterPath);
                break;
            }

            chain.push_back(std::move(loaded.Instance));
            chainPaths.push_back(resolvedCanon);
        }

        // Merge root-to-leaf (reverse of chain)
        std::map<std::string, MaterialValue> mergedScalars;
        std::map<std::string, std::string> mergedTextures;
        std::map<std::string, bool> mergedSwitches;
        std::optional<std::string> mergedSurface;
        std::optional<std::string> mergedCull;
        std::optional<bool> mergedDepthWrite;
        std::vector<MaterialLayerStackEntry> mergedLayerStack;
        std::map<uint64_t, MaterialLayerStackEntry> parentLayerByID;

        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            for (const auto& [k, v] : it->ScalarOverrides) {
                mergedScalars[k] = v;
            }
            for (const auto& [k, v] : it->TextureOverrides) {
                mergedTextures[k] = v;
            }
            for (const auto& [k, v] : it->StaticSwitchOverrides) {
                mergedSwitches[k] = v;
            }
            if (it->SurfaceTypeOverride && !it->SurfaceTypeOverride->empty()) {
                mergedSurface = *it->SurfaceTypeOverride;
            }
            if (it->CullModeOverride && !it->CullModeOverride->empty()) {
                mergedCull = *it->CullModeOverride;
            }
            if (it->DepthWriteOverride.has_value()) {
                mergedDepthWrite = *it->DepthWriteOverride;
            }
            if (!it->LayerStack.empty()) {
                std::vector<MaterialLayerStackEntry> nextStack;
                nextStack.reserve(it->LayerStack.size());
                for (const auto& childLayer : it->LayerStack) {
                    MaterialLayerStackEntry combined = childLayer;
                    if (auto pIt = parentLayerByID.find(childLayer.LayerID); pIt != parentLayerByID.end()) {
                        const auto& parentLayer = pIt->second;
                        auto mergeScalarMap = [](const std::map<std::string, MaterialValue>& base,
                                                 const std::map<std::string, MaterialValue>& overlay) {
                            auto r = base;
                            for (const auto& [k, v] : overlay) r[k] = v;
                            return r;
                        };
                        auto mergeStrMap = [](const std::map<std::string, std::string>& base,
                                              const std::map<std::string, std::string>& overlay) {
                            auto r = base;
                            for (const auto& [k, v] : overlay) r[k] = v;
                            return r;
                        };
                        auto mergeBoolMap = [](const std::map<std::string, bool>& base,
                                               const std::map<std::string, bool>& overlay) {
                            auto r = base;
                            for (const auto& [k, v] : overlay) r[k] = v;
                            return r;
                        };
                        combined.LayerScalarOverrides = mergeScalarMap(parentLayer.LayerScalarOverrides, childLayer.LayerScalarOverrides);
                        combined.LayerTextureOverrides = mergeStrMap(parentLayer.LayerTextureOverrides, childLayer.LayerTextureOverrides);
                        combined.LayerStaticSwitchOverrides = mergeBoolMap(parentLayer.LayerStaticSwitchOverrides, childLayer.LayerStaticSwitchOverrides);
                        combined.BlendScalarOverrides = mergeScalarMap(parentLayer.BlendScalarOverrides, childLayer.BlendScalarOverrides);
                        combined.BlendTextureOverrides = mergeStrMap(parentLayer.BlendTextureOverrides, childLayer.BlendTextureOverrides);
                    }
                    nextStack.push_back(std::move(combined));
                }
                mergedLayerStack = std::move(nextStack);
                for (const auto& l : mergedLayerStack) {
                    parentLayerByID[l.LayerID] = l;
                }
            }
        }

        MaterialGraphDocument effective = rootGraph;
        std::string stackPermKey;
        std::vector<std::string> stackDependencies;
        if (!mergedLayerStack.empty()) {
            MaterialLayerCompileOptions opts{};
            opts.OutputIdentity = leafInstance.Identity ? leafInstance.Identity : (rootMasterUUID ? rootMasterUUID : rootGraph.Identity);
            opts.OutputName = !leafInstance.Name.empty() ? leafInstance.Name : rootGraph.Name;
            opts.ShadingModel = rootGraph.ShadingModel;
            opts.SurfaceType = mergedSurface.value_or(rootGraph.SurfaceType);
            opts.CullMode = mergedCull.value_or(rootGraph.CullMode);
            opts.DepthWrite = mergedDepthWrite.value_or(rootGraph.DepthWrite);
            opts.ScopeSingleLayerParameters = true;

            const std::filesystem::path leafParentDir = PathFromUtf8(outResolved.InstancePath).parent_path();
            MaterialLayerLookupFn localLayerLookup = [&](std::string_view p, MaterialLayerDocument& outLayer, MaterialGraphDiagnostic* diag) -> bool {
                if (!p.empty() && !MaterialLayerRegistry::IsBuiltinLayerPath(p) && !leafParentDir.empty()) {
                    const std::filesystem::path cand = leafParentDir / PathFromUtf8(p);
                    std::error_code ec;
                    if (std::filesystem::exists(cand, ec) && std::filesystem::is_regular_file(cand, ec)) {
                        return MaterialLayerCodec::Load(cand, outLayer, diag);
                    }
                }
                return MaterialLayerRegistry::DefaultLayerLookup(p, outLayer, diag);
            };
            MaterialLayerBlendLookupFn localBlendLookup = [&](std::string_view p, MaterialLayerBlendDocument& outBlend, MaterialGraphDiagnostic* diag) -> bool {
                if (!p.empty() && !MaterialLayerRegistry::IsBuiltinBlendPath(p) && !leafParentDir.empty()) {
                    const std::filesystem::path cand = leafParentDir / PathFromUtf8(p);
                    std::error_code ec;
                    if (std::filesystem::exists(cand, ec) && std::filesystem::is_regular_file(cand, ec)) {
                        return MaterialLayerBlendCodec::Load(cand, outBlend, diag);
                    }
                }
                return MaterialLayerRegistry::DefaultBlendLookup(p, outBlend, diag);
            };

            MaterialLayerLowerResult lowered{};
            if (!MaterialLayerStackCompiler::LowerStack(mergedLayerStack, opts, lowered, outError, localLayerLookup, localBlendLookup)) {
                return false;
            }
            effective = std::move(lowered.Document);
            outResolved.HasLayerStack = true;
            outResolved.EffectiveLayerStack = mergedLayerStack;
            outResolved.SingleLayerFastPath = lowered.SingleLayerFastPath;
            stackPermKey = std::move(lowered.StackPermutationKey);
            outResolved.LayerStackKey = stackPermKey;
            stackDependencies = std::move(lowered.DependencyPaths);

            for (const auto& [k, v] : mergedScalars) lowered.EffectiveScalarOverrides[k] = v;
            for (const auto& [k, v] : mergedTextures) lowered.EffectiveTextureOverrides[k] = v;
            for (const auto& [k, v] : mergedSwitches) lowered.EffectiveStaticSwitchOverrides[k] = v;
            mergedScalars = std::move(lowered.EffectiveScalarOverrides);
            mergedTextures = std::move(lowered.EffectiveTextureOverrides);
            mergedSwitches = std::move(lowered.EffectiveStaticSwitchOverrides);
        }

        const MaterialGraphDocument& validationTargetGraph = outResolved.HasLayerStack ? effective : rootGraph;

        // Validate scalar override types against target MaterialGraph parameters
        for (const auto& [paramName, val] : mergedScalars) {
            const auto paramIt = std::find_if(validationTargetGraph.Parameters.begin(), validationTargetGraph.Parameters.end(),
                                              [&](const MaterialGraphParameter& p) { return p.Name == paramName; });
            if (paramIt == validationTargetGraph.Parameters.end()) {
                outResolved.Warnings.push_back({
                    "MG_INSTANCE_UNKNOWN_PARAM",
                    "Scalar override '" + paramName + "' is not declared on master MaterialGraph '" + rootMasterPath + "'",
                    {}, 0, paramName, "MaterialInstance"
                });
                continue;
            }
            if (paramIt->Default.Type != val.Type) {
                return SetDiag(outError, "MG_INSTANCE_TYPE_MISMATCH",
                               "Scalar override '" + paramName + "' component count mismatch against master MaterialGraph",
                               paramName);
            }
        }

        const auto texParams = CollectMasterTextureParams(validationTargetGraph);
        for (const auto& [slotName, texPath] : mergedTextures) {
            if (!texParams.contains(slotName)) {
                outResolved.Warnings.push_back({
                    "MG_INSTANCE_UNKNOWN_TEX_PARAM",
                    "Texture override '" + slotName + "' has no matching TextureParameter2D node on master MaterialGraph '" +
                        rootMasterPath + "'",
                    {}, 0, slotName, "MaterialInstance"
                });
            }
        }

        const auto switchDefaults = CollectMasterStaticSwitchDefaults(validationTargetGraph);
        for (const auto& [swName, _] : mergedSwitches) {
            if (!switchDefaults.contains(swName)) {
                outResolved.Warnings.push_back({
                    "MG_INSTANCE_UNKNOWN_SWITCH",
                    "StaticSwitch override '" + swName + "' not found on master MaterialGraph '" + rootMasterPath + "'",
                    {}, 0, swName, "MaterialInstance"
                });
            }
        }

        outResolved.RootMasterPath = std::move(rootMasterPath);
        outResolved.RootMasterUUID = rootMasterUUID;
        outResolved.ParentChainPaths = std::move(chainPaths);
        const std::string switchPermKey = ComputePermutationKey(validationTargetGraph, mergedSwitches);
        if (!stackPermKey.empty() && !switchPermKey.empty()) {
            outResolved.PermutationKey = stackPermKey + "|sw=" + switchPermKey;
        } else if (!stackPermKey.empty()) {
            outResolved.PermutationKey = stackPermKey;
        } else {
            outResolved.PermutationKey = switchPermKey;
        }
        outResolved.TextureOverrideKey = ComputeTextureOverrideKey(mergedTextures);

        const std::vector<std::pair<std::string, bool>> switchVec(mergedSwitches.begin(), mergedSwitches.end());
        effective = MaterialGraph::ApplyStaticSwitchOverrides(effective, switchVec);
        if (mergedSurface) effective.SurfaceType = *mergedSurface;
        if (mergedCull) effective.CullMode = *mergedCull;
        if (mergedDepthWrite.has_value()) effective.DepthWrite = *mergedDepthWrite;

        outResolved.EffectiveMasterGraph = std::move(effective);
        outResolved.EffectiveScalarOverrides = std::move(mergedScalars);
        outResolved.EffectiveTextureOverrides = std::move(mergedTextures);
        outResolved.EffectiveStaticSwitchOverrides = std::move(mergedSwitches);

        outResolved.DependencyPaths = outResolved.ParentChainPaths;
        for (const auto& dep : stackDependencies) {
            if (!dep.empty()) {
                outResolved.DependencyPaths.push_back(NormalizeLookupKey(dep));
            }
        }
        for (const auto& [_, texPath] : outResolved.EffectiveTextureOverrides) {
            if (!texPath.empty()) {
                outResolved.DependencyPaths.push_back(NormalizeLookupKey(texPath));
            }
        }
        return true;
    }

    bool MaterialInstanceResolver::ResolveFromPath(
        const std::filesystem::path& instancePath,
        ResolvedMaterialInstance& outResolved,
        MaterialGraphDiagnostic* outError) {
        MaterialInstanceDocument doc;
        if (!MaterialInstanceCodec::Load(instancePath, doc, outError)) {
            return false;
        }
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(instancePath);
        const std::filesystem::path effectivePath = resolved.empty() ? instancePath : resolved;
        const std::filesystem::path parentDir = effectivePath.parent_path();
        const std::string normPath = NormalizeLookupKey(PathToUtf8(effectivePath));
        MaterialInstanceLookupFn localFirstLookup = [&](std::string_view assetPath, UUID assetUUID) -> MaterialInstanceLoadedAsset {
            if (!assetPath.empty() && !parentDir.empty()) {
                const std::filesystem::path candidate = parentDir / PathFromUtf8(assetPath);
                std::error_code ec;
                if (std::filesystem::exists(candidate, ec) && std::filesystem::is_regular_file(candidate, ec)) {
                    return DefaultFileLookup(PathToUtf8(candidate), assetUUID);
                }
            }
            return DefaultFileLookup(assetPath, assetUUID);
        };
        return Resolve(doc, normPath, localFirstLookup, outResolved, outError);
    }

} // namespace Kite
