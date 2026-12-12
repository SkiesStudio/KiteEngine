#include <Kite/ProjectCooker.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationClipCooker.hpp>
#include <Kite/PoseSearchCooker.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AssetTypes.hpp>
#include <Kite/CookGraph.hpp>
#include <Kite/CookManifest.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/NavigationCooker.hpp>
#include <Kite/NavigationGeometryAdapter.hpp>
#include <Kite/PhysicsShapeCooker.hpp>
#include <Kite/PhysicsShapeSerializer.hpp>
#include <Kite/SkeletalGeometryCooker.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/FoliageCooker.hpp>
#include <Kite/FoliageImpostorBaker.hpp>
#include <Kite/FoliageSpeciesAsset.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/SplineCooker.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/TextureCooker.hpp>
#include <Kite/VectorFieldCooker.hpp>
#include <Kite/WaterCooker.hpp>
#include <Kite/WorldPartitionContainer.hpp>
#include <Kite/WorldPartitionBuilder.hpp>
#include <Kite/TextureDescriptor.hpp>
#include <Kite/UUID.hpp>
#include <Kite/VFXAssetCodec.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Kite {

    namespace {

        bool IsCancelled(const CookSettings& settings) {
            return settings.CancelFlag && settings.CancelFlag->load();
        }

        std::filesystem::path FindExecutable(const std::string& name) {
            static const std::vector<std::filesystem::path> searchPaths = {
                "build/Runtime/Release",
                "build/Runtime/Debug",
                "build/Runtime",
                "build/Editor/Release",
                "build/Editor/Debug",
                "build/Editor",
                "Runtime/Release",
                "Runtime/Debug",
                "Editor/Release",
                "Editor/Debug",
                "bin/Release",
                "bin/Debug",
                "bin",
                "."
            };

            for (const auto& dir : searchPaths) {
                auto candidate = dir / name;
                std::error_code ec;
                if (std::filesystem::exists(candidate, ec) && !std::filesystem::is_directory(candidate, ec)) {
                    return std::filesystem::canonical(candidate, ec);
                }
            }

#ifdef _WIN32
            wchar_t exePathBuf[MAX_PATH];
            if (GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH)) {
                std::filesystem::path exeDir = std::filesystem::path(exePathBuf).parent_path();
                const std::vector<std::filesystem::path> relToExe = {
                    exeDir / name,
                    exeDir / ".." / name,
                    exeDir / ".." / "Runtime" / "Release" / name,
                    exeDir / ".." / "Runtime" / "Debug" / name,
                    exeDir / ".." / "Runtime" / name,
                    exeDir / ".." / ".." / "Runtime" / "Release" / name,
                    exeDir / ".." / ".." / "Runtime" / "Debug" / name,
                    exeDir / ".." / ".." / "Runtime" / name,
                    exeDir / ".." / ".." / "build" / "Runtime" / "Release" / name,
                    exeDir / ".." / ".." / "build" / "Runtime" / "Debug" / name,
                    exeDir / ".." / ".." / "build" / "Runtime" / name,
                    exeDir / ".." / ".." / "bin" / "Release" / name,
                    exeDir / ".." / ".." / "bin" / "Debug" / name,
                    exeDir / ".." / ".." / "bin" / name
                };
                for (const auto& p : relToExe) {
                    std::error_code ec;
                    if (std::filesystem::exists(p, ec) && !std::filesystem::is_directory(p, ec)) {
                        return std::filesystem::canonical(p, ec);
                    }
                }
            }
#endif

            auto assetDir = FileSystem::GetAssetDirectory();
            if (!assetDir.empty()) {
                std::vector<std::filesystem::path> roots = {
                    assetDir.parent_path(),
                    assetDir.parent_path().parent_path()
                };
                for (const auto& root : roots) {
                    for (const auto& dir : searchPaths) {
                        auto candidate = root / dir / name;
                        std::error_code ec;
                        if (std::filesystem::exists(candidate, ec) && !std::filesystem::is_directory(candidate, ec)) {
                            return std::filesystem::canonical(candidate, ec);
                        }
                    }
                }
            }

            return {};
        }

        std::string NormalizeCookRef(std::string ref) {
            for (char& ch : ref) {
                if (ch == '\\') ch = '/';
            }
            while (ref.rfind("./", 0) == 0) ref.erase(0, 2);
            while (!ref.empty() && ref.front() == '/') ref.erase(0, 1);
            std::string lower = ref;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (lower.rfind("assets/", 0) == 0) {
                lower.erase(0, 7);
            }
            return lower;
        }

        bool CollectTypedParticleDeps(const std::filesystem::path& filePath,
                                      AssetDependencyClosure& outClosure,
                                      std::string& outError) {
            ParticleEffectDefinition def;
            uint64_t identityUUID = 0;
            std::vector<VFXDiagnostic> diags;
            if (!VFXAssetCodec::LoadFromFile(PathToUtf8(filePath), def, &identityUUID, &diags, false)) {
                for (const auto& d : diags) {
                    if (!outError.empty()) outError += "; ";
                    outError += d.Message;
                }
                if (outError.empty()) {
                    outError = "Failed loading VFX asset for dependency closure";
                }
                return false;
            }
            const auto deps = VFXAssetCodec::EnumerateVFXDependencies(def);
            for (const auto& dep : deps) {
                if (dep.Path.empty()) continue;
                if (dep.Role == VFXDependencyRole::RequiredForRuntime) {
                    outClosure.RequiredRuntimeRefs.push_back(dep.Path);
                } else {
                    outClosure.EditorOnlyRefs.push_back(dep.Path);
                }
            }
            return true;
        }

        std::string ExtractLeadingIdentityLine(std::string_view text) {
            if (!text.starts_with("# KiteFileIdentity:")) return {};
            const size_t eol = text.find('\n');
            if (eol == std::string_view::npos) return {};
            return std::string(text.substr(0, eol + 1));
        }

        bool IsPrefabBlockEditorOnly(const AssetBlock& nodeBlock) {
            for (const auto& sub : nodeBlock.Children) {
                if (!sub || sub->Type != "Component") continue;
                if (sub->GetString("type", "") != "EntityStateComponent") continue;
                for (const auto& propBlock : sub->Children) {
                    if (!propBlock || propBlock->Type != "Property") continue;
                    if (propBlock->GetString("path", "") != "EditorOnly") continue;
                    if (propBlock->GetString("kind", "null") != "bool") continue;
                    const auto* val = propBlock->GetProperty("value");
                    if (val && val->AsBool(false)) return true;
                }
            }
            return false;
        }

        bool TryStripEditorOnlyFromPrefabText(const std::string& text,
                                              const std::filesystem::path& /*path*/,
                                              std::string& outStripped,
                                              size_t& outPrunedCount) {
            outStripped.clear();
            outPrunedCount = 0;

            AssetDocument dsl;
            std::string parseError;
            if (!AssetDSL::ParseSource(text, dsl, &parseError) || !dsl.Root || dsl.Kind != AssetKind::Prefab) {
                return false;
            }
            if (dsl.Root->GetUInt("schemaVersion", 0) != 1) {
                return false;
            }

            const uint64_t rootNodeUUID = dsl.Root->GetUInt64("rootNodeUUID", 0);
            const uint64_t basePrefabUUID = dsl.Root->GetUInt64("basePrefabUUID", 0);
            const std::string basePrefabRef = dsl.Root->GetString("basePrefabRef", "");
            const bool isVariant = (basePrefabUUID != 0 || !basePrefabRef.empty());
            if (!isVariant && rootNodeUUID == 0) {
                return false;
            }

            std::unordered_set<uint64_t> seenNodeUUIDs;
            std::unordered_map<uint64_t, uint64_t> parentByNode;
            std::unordered_set<uint64_t> prunedUUIDs;
            bool hasRootNode = false;

            for (const auto& child : dsl.Root->Children) {
                if (!child) continue;
                const bool isNode = (child->Type == "Node");
                const bool isAdded = (child->Type == "AddedNode");
                if (!isNode && !isAdded) continue;

                const uint64_t nodeUUID = child->GetUInt64("nodeUUID", 0);
                if (nodeUUID == 0 || !seenNodeUUIDs.insert(nodeUUID).second) {
                    return false;
                }
                const uint64_t parentUUID = child->GetUInt64("parentUUID", 0);
                parentByNode.emplace(nodeUUID, parentUUID);
                if (isNode && nodeUUID == rootNodeUUID) {
                    if (parentUUID != 0) return false;
                    hasRootNode = true;
                } else if (IsPrefabBlockEditorOnly(*child)) {
                    prunedUUIDs.insert(nodeUUID);
                }
            }

            if (!isVariant && !hasRootNode) {
                return false;
            }
            if (prunedUUIDs.empty()) {
                return false;
            }

            // Cascade pruning to all descendants of pruned non-root Node / AddedNode entries.
            bool expanded = true;
            while (expanded) {
                expanded = false;
                for (const auto& [nodeUUID, parentUUID] : parentByNode) {
                    if (parentUUID != 0 && prunedUUIDs.contains(parentUUID) && prunedUUIDs.insert(nodeUUID).second) {
                        expanded = true;
                    }
                }
            }

            auto& children = dsl.Root->Children;
            children.erase(
                std::remove_if(children.begin(), children.end(),
                               [&](const std::shared_ptr<AssetBlock>& child) {
                                   if (!child) return false;
                                   if (child->Type == "Node" || child->Type == "AddedNode") {
                                       return prunedUUIDs.contains(child->GetUInt64("nodeUUID", 0));
                                   }
                                   if (child->Type == "ComponentOverride" || child->Type == "PropertyOverride") {
                                       return prunedUUIDs.contains(child->GetUInt64("targetNodeUUID", 0));
                                   }
                                   return false;
                               }),
                children.end());

            const std::string serialized = AssetDSL::SerializeDocument(dsl);
            if (serialized.empty()) return false;
            const std::string header = ExtractLeadingIdentityLine(text);
            outStripped = header + serialized;
            outPrunedCount = prunedUUIDs.size();
            return true;
        }

        bool TryStripEditorOnlyFromSceneText(const std::string& text,
                                             std::string& outStripped,
                                             size_t& outPrunedCount) {
            outStripped.clear();
            outPrunedCount = 0;
            SceneData sceneData;
            sceneData.SetPassiveOnlyDocument(true);
            if (!SceneDataDocument::Deserialize(text, sceneData)) return false;

            auto& reg = sceneData.GetRegistry();
            std::unordered_set<uint64_t> prunedUUIDs;
            for (auto ent : reg.view<IDComponent, PassiveExtensionComponent>()) {
                const auto& pec = reg.get<PassiveExtensionComponent>(ent);
                for (const auto& sec : pec.Sections) {
                    if (sec.SectionName != "EntityStateComponent") continue;
                    for (const auto& line : sec.Lines) {
                        std::string k, v;
                        if (CodecYaml::TrySplitKeyValue(line, k, v) && k == "EditorOnly" && (v == "true" || v == "1")) {
                            prunedUUIDs.insert(static_cast<uint64_t>(reg.get<IDComponent>(ent).ID));
                            break;
                        }
                    }
                }
            }
            if (prunedUUIDs.empty()) return false;

            bool changed = true;
            while (changed) {
                changed = false;
                for (auto ent : reg.view<IDComponent, HierarchyComponent>()) {
                    const uint64_t selfId = static_cast<uint64_t>(reg.get<IDComponent>(ent).ID);
                    const entt::entity parentEnt = reg.get<HierarchyComponent>(ent).Parent;
                    if (parentEnt != entt::null && reg.valid(parentEnt) && reg.all_of<IDComponent>(parentEnt)) {
                        const uint64_t parentId = static_cast<uint64_t>(reg.get<IDComponent>(parentEnt).ID);
                        if (prunedUUIDs.contains(parentId) && prunedUUIDs.insert(selfId).second) {
                            changed = true;
                        }
                    }
                }
            }

            std::vector<Entity> toDestroy;
            for (auto ent : reg.view<IDComponent>()) {
                const uint64_t id = static_cast<uint64_t>(reg.get<IDComponent>(ent).ID);
                if (prunedUUIDs.contains(id)) {
                    toDestroy.emplace_back(ent, &sceneData);
                }
            }
            for (Entity e : toDestroy) {
                if (e && reg.valid(static_cast<entt::entity>(e))) sceneData.DestroyEntity(e);
            }

            std::string serialized = SceneDataDocument::Serialize(sceneData);
            if (serialized.empty()) return false;
            const std::string header = ExtractLeadingIdentityLine(text);
            outStripped = header + serialized;
            outPrunedCount = prunedUUIDs.size();
            return true;
        }

        CookResult CookInto(const CookSettings& settings, ProjectCooker::ProgressCallback progressCb) {
            CookResult result;
            result.Success = false;
            const auto effectiveAssets = settings.AssetDirectory.empty() ? FileSystem::GetAssetDirectory() : settings.AssetDirectory;

            if (IsCancelled(settings)) {
                result.Cancelled = true;
                result.ErrorMessage = "Cook cancelled";
                return result;
            }

            try {
                if (settings.Preflight && !settings.Preflight(result.ErrorMessage)) return result;
                if (settings.RunAssetLintPreflight && !settings.ProjectPath.empty()) {
                    AssetLintOptions lintOpts;
                    lintOpts.ProfileName = (settings.Profile == CookProfile::Shipping) ? "Shipping" : "Development";
                    lintOpts.WarningsAsErrors = settings.LintWarningsAsErrors;
                    lintOpts.GraphOptions.EnginePluginRoot = settings.EnginePluginRoot;
                    lintOpts.ShaderDirectory = settings.ShaderDirectory;
                    if (!AssetLinter::RunExportPreflight(settings.ProjectPath, lintOpts, result.ErrorMessage)) {
                        return result;
                    }
                }
                if (!std::filesystem::is_directory(effectiveAssets)) {
                    result.ErrorMessage = "Asset directory is unavailable: " + PathToUtf8(effectiveAssets);
                    return result;
                }
                for (const auto& entry : std::filesystem::recursive_directory_iterator(effectiveAssets)) {
                    if (IsCancelled(settings)) {
                        result.Cancelled = true;
                        result.ErrorMessage = "Cook cancelled";
                        return result;
                    }
                    if (!entry.is_regular_file()) continue;
                    auto extension = PathToUtf8(entry.path().extension());
                    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (extension != ".kitescene" && extension != ".kiteasset") continue;
                    const auto text = FileSystem::ReadTextFile(entry.path());
                    if (text.find("KitePlugin_") == std::string::npos) continue;
                    if (!settings.ValidatePluginDocument) {
                        result.ErrorMessage = "Plugin data requires a plugin-aware document preflight: " + PathToUtf8(entry.path());
                        return result;
                    }
                    if (!settings.ValidatePluginDocument(entry.path(), result.ErrorMessage)) {
                        result.ErrorMessage = PathToUtf8(entry.path()) + ": " + result.ErrorMessage;
                        return result;
                    }
                }
            } catch (const std::exception& error) {
                result.ErrorMessage = error.what();
                return result;
            }

            const auto resolveExecutable = [&](const char* name) {
                if (!settings.ExecutableDirectory.empty()) {
                    auto path = settings.ExecutableDirectory / name;
                    std::error_code error;
                    return std::filesystem::is_regular_file(path, error) ? path : std::filesystem::path{};
                }
                return FindExecutable(name);
            };
            std::filesystem::path runtimeExe, scriptsDll;
            if (settings.CopyExecutables) {
                runtimeExe = resolveExecutable("KiteRuntime.exe");
                if (settings.RequireScriptsDll) scriptsDll = resolveExecutable("KiteScripts.dll");
                if (runtimeExe.empty() || (settings.RequireScriptsDll && scriptsDll.empty())) {
                    result.ErrorMessage = "Standalone player or scripts module is missing. Build Runtime before exporting executables.";
                    return result;
                }
            }

            std::filesystem::path outputDir = settings.OutputDirectory;
            if (outputDir.empty()) {
                outputDir = "Export";
            }

            if (outputDir.is_relative()) {
                if (!settings.ProjectPath.empty()) {
                    outputDir = settings.ProjectPath.parent_path() / outputDir;
                } else {
                    auto assetDir = FileSystem::GetAssetDirectory();
                    if (!assetDir.empty()) {
                        auto candidateRoot = assetDir.parent_path().parent_path();
                        if (std::filesystem::exists(candidateRoot / "CMakeLists.txt")) {
                            outputDir = candidateRoot / outputDir;
                        } else if (std::filesystem::exists(assetDir.parent_path() / "CMakeLists.txt")) {
                            outputDir = assetDir.parent_path() / outputDir;
                        }
                    }
                }
            }

            std::error_code ec;
            std::filesystem::create_directories(outputDir, ec);
            if (ec) {
                result.ErrorMessage = "Failed to create output directory: " + ec.message();
                KITE_ERROR("ProjectCooker: {0}", result.ErrorMessage);
                return result;
            }

            std::filesystem::path pkgPath = outputDir / settings.PackageName;
            result.PackagePath = pkgPath;

            PackageWriter writer;
            if (!writer.Begin(pkgPath)) {
                result.ErrorMessage = "Failed to begin package at " + PathToUtf8(pkgPath);
                KITE_ERROR("ProjectCooker: {0}", result.ErrorMessage);
                return result;
            }

            KITE_INFO("ProjectCooker: Starting project cooking pipeline -> '{0}'", PathToUtf8(pkgPath));

            // 1. Project Configuration File
            std::filesystem::path projFile = settings.ProjectPath;
            if (projFile.empty() || !std::filesystem::exists(projFile)) {
                static const std::vector<std::filesystem::path> candidates = {
                    "Sandbox.kiteproj",
                    "Project.kiteproj",
                    FileSystem::ResolveAssetPath("Sandbox.kiteproj")
                };
                for (const auto& c : candidates) {
                    if (std::filesystem::exists(c)) {
                        projFile = c;
                        break;
                    }
                }
            }

            if (!projFile.empty() && std::filesystem::exists(projFile)) {
                if (!writer.AddFile("Project.kiteproj", projFile)) throw std::runtime_error("Failed to append required package input");
                if (PathToUtf8(projFile.filename()) != "Project.kiteproj") {
                    if (!writer.AddFile(PathToUtf8(projFile.filename()), projFile)) throw std::runtime_error("Failed to append required package input");
                }
                const auto configDir = projFile.parent_path() / "Config";
                for (const char* name : {"Engine.yaml", "Physics.yaml", "Input.yaml"}) {
                    const auto cfgPath = configDir / name;
                    if (std::filesystem::is_regular_file(cfgPath, ec)) {
                        if (!writer.AddFile(std::string("Config/") + name, cfgPath)) {
                            throw std::runtime_error("Failed to append project Config input");
                        }
                    }
                }
                result.TotalAssetsCooked++;
                KITE_INFO("ProjectCooker: Bundled project configuration '{0}'", PathToUtf8(projFile.filename()));
            }

            ProjectCookProfileConfig activeProfile{};
            activeProfile.Name = (settings.Profile == CookProfile::Shipping) ? "Shipping" : "Development";
            if (!projFile.empty() && std::filesystem::is_regular_file(projFile, ec)) {
                auto cfgProj = std::make_shared<Project>();
                ProjectSerializer cfgSer(cfgProj);
                if (cfgSer.Deserialize(projFile)) {
                    std::string resolvedProfName;
                    AssetLinter::ResolveProfile(cfgProj->GetConfig(), activeProfile.Name, activeProfile, resolvedProfName);
                }
            }
            const SHA256Digest profileHash = DerivedCacheStore::ComputeCookProfileHash(activeProfile);

            std::unique_ptr<DerivedCacheStore> derivedCache;
            if (settings.EnableDerivedCache) {
                std::filesystem::path cacheRoot = settings.DerivedCacheDirectory;
                if (cacheRoot.empty() && !projFile.empty()) {
                    cacheRoot = DerivedCacheStore::DefaultCacheRootForProject(projFile);
                }
                if (!cacheRoot.empty()) {
                    derivedCache = std::make_unique<DerivedCacheStore>(cacheRoot);
                }
            }

            std::vector<std::filesystem::path> prewarmMaterialGraphs;
            std::vector<std::filesystem::path> prewarmMaterialInstances;
            std::vector<std::filesystem::path> prewarmParticleEmitters;
            std::vector<std::filesystem::path> prewarmCustomShaders;

            // 2. Asset Directory Traversal
            const auto& assetDir = effectiveAssets;
            std::vector<std::filesystem::path> assetFiles;
            if (std::filesystem::exists(assetDir)) {
                KITE_INFO("ProjectCooker: Scanning asset directory '{0}'", PathToUtf8(assetDir));
                for (std::filesystem::recursive_directory_iterator it(assetDir), end; it != end; ++it) {
                    if (IsCancelled(settings)) {
                        result.Cancelled = true;
                        result.ErrorMessage = "Cook cancelled";
                        return result;
                    }
                    if (it->is_symlink()) throw std::runtime_error("Cook input contains a filesystem link");
                    if (it->is_directory() && it->path().filename() == ".cache") { it.disable_recursion_pending(); continue; }
                    const auto& entry = *it;
                    if (entry.is_regular_file()) {
                        assetFiles.push_back(entry.path());
                    }
                }
                std::sort(assetFiles.begin(), assetFiles.end(), [&](const auto& a, const auto& b) {
                    const auto na = NormalizeCookRef(PathToUtf8(std::filesystem::relative(a, assetDir)));
                    const auto nb = NormalizeCookRef(PathToUtf8(std::filesystem::relative(b, assetDir)));
                    if (na != nb) return na < nb;
                    return PathToUtf8(a) < PathToUtf8(b);
                });

                auto isRawTextureExt = [](const std::string& e) {
                    return e == ".png" || e == ".jpg" || e == ".jpeg" || e == ".tga" || e == ".bmp" || e == ".hdr";
                };
                auto usageTagToString = [](TextureUsageTag tag) -> std::string {
                    switch (tag) {
                        case TextureUsageTag::Color_sRGB: return "Color_sRGB";
                        case TextureUsageTag::NormalMap: return "NormalMap";
                        case TextureUsageTag::Data_Linear: return "Data_Linear";
                        case TextureUsageTag::HDR: return "HDR";
                        case TextureUsageTag::IES_LUT: return "IES_LUT";
                        case TextureUsageTag::ColorLUT_3D: return "ColorLUT_3D";
                        default: return {};
                    }
                };

                CookGraph discoveredGraph;
                if (!projFile.empty() && std::filesystem::is_regular_file(projFile, ec)) {
                    CookSnapshot discSnap;
                    CookGraphBuildOptions gOpts;
                    gOpts.EnginePluginRoot = settings.EnginePluginRoot;
                    gOpts.ValidateScriptSymbols = false;
                    CookGraphBuilder::BuildFromProject(projFile, discSnap, discoveredGraph, gOpts);
                }

                CookManifest cookManifest;
                std::unordered_set<std::string> emittedDerivedTexPaths;
                std::unordered_set<std::string> emittedDerivedPhysPaths;
                const bool highQualityBC7 = (settings.Profile == CookProfile::Shipping);

                auto cookAndEmitTexture = [&](const std::filesystem::path& srcDiskPath,
                                              const TextureCookRequest& req) {
                    bool hashOk = false;
                    const SHA256Digest srcHash = SHA256Hasher::ComputeFile(srcDiskPath, &hashOk);
                    if (!hashOk) {
                        throw std::runtime_error("Failed hashing texture source: " + PathToUtf8(srcDiskPath));
                    }
                    const SHA256Digest productKey = TextureCooker::ComputeTextureProductKey(req, srcHash);
                    const std::string hex16 = productKey.ToHex().substr(0, 16);
                    const std::string derivedPath = "derived/tex/" + hex16 + ".kitetex";

                    std::vector<uint8_t> ktdcBytes;
                    TextureCookResult produced;
                    std::string cacheErr;
                    auto produceTex = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                        const std::vector<uint8_t> raw = FileSystem::ReadBinaryFile(srcDiskPath);
                        if (raw.empty()) {
                            outErr = "TEXTURE_READ: empty or unreadable image '" + PathToUtf8(srcDiskPath) + "'";
                            return false;
                        }
                        if (req.UsageTag == "IES_LUT") {
                            produced = TextureCooker::CookIESBytes(raw, req, &srcHash);
                        } else if (req.UsageTag == "ColorLUT_3D") {
                            produced = TextureCooker::CookCubeLUTBytes(raw, req, &srcHash);
                        } else {
                            produced = TextureCooker::CookImageBytes(raw, req, &srcHash);
                        }
                        if (!produced.Success) {
                            outErr = produced.ErrorMessage;
                            return false;
                        }
                        outBytes = std::move(produced.KiteTexBytes);
                        return true;
                    };

                    if (derivedCache) {
                        bool fromCache = false;
                        if (!derivedCache->GetOrBuild(productKey, "TEX2", produceTex, ktdcBytes, &fromCache, &cacheErr)) {
                            throw std::runtime_error(cacheErr.empty() ? ("Failed texture cook: " + req.AuthoredRef) : cacheErr);
                        }
                        if (fromCache) ++result.DerivedCacheHits;
                        else ++result.DerivedCacheMisses;
                    } else {
                        if (!produceTex(ktdcBytes, cacheErr)) {
                            throw std::runtime_error(cacheErr);
                        }
                    }

                    CookManifestEntry entry;
                    entry.AuthoredRef = req.AuthoredRef;
                    entry.UsageTag = req.UsageTag;
                    entry.DerivedPath = derivedPath;
                    entry.SourceRevision = ImageContentRevision(ktdcBytes);

                    if (produced.Success) {
                        entry.PixelFormat = CookedPixelFormatToString(produced.PixelFormat);
                        entry.Width = produced.Width;
                        entry.Height = produced.Height;
                        entry.MipCount = produced.MipCount;
                    } else {
                        SectionedBinaryReader reader;
                        std::span<const uint8_t> metaSpan;
                        KiteTextureMetaHeaderV1 hdr{};
                        if (reader.Parse(ktdcBytes, "TEX2") &&
                            reader.ReadSection("META", CookedTextureCodec::SchemaVersion, metaSpan) == SectionedBinaryReader::SectionReadStatus::Ok &&
                            metaSpan.size() >= sizeof(KiteTextureMetaHeaderV1)) {
                            std::memcpy(&hdr, metaSpan.data(), sizeof(KiteTextureMetaHeaderV1));
                            entry.PixelFormat = CookedPixelFormatToString(static_cast<CookedPixelFormat>(hdr.Format));
                            entry.Width = hdr.Width;
                            entry.Height = hdr.Height;
                            entry.MipCount = hdr.MipCount;
                        }
                    }

                    if (emittedDerivedTexPaths.insert(derivedPath).second) {
                        // Store .kitetex uncompressed in KTPK v2 for O(1) FileSystem::ReadFileRange mip streaming (C36-10/C36-12)
                        if (!writer.AddData(derivedPath, ktdcBytes.data(), ktdcBytes.size(),
                                            UUID(req.SourceUUID), static_cast<uint16_t>(AssetType::Texture), false)) {
                            throw std::runtime_error("Failed to append cooked texture: " + derivedPath);
                        }
                        result.TotalAssetsCooked++;
                        result.TexturesCooked++;
                    }
                    cookManifest.AddTexture(std::move(entry));
                };

                std::unordered_set<std::string> requiredRuntimeSet;
                std::unordered_set<std::string> editorOnlySet;
                std::vector<std::pair<std::string, std::string>> requiredRuntimeRaw;

                for (const auto& rt : discoveredGraph.ReachableRuntimeAssets) {
                    const std::string norm = NormalizeCookRef(rt);
                    if (!norm.empty()) requiredRuntimeSet.insert(norm);
                }
                for (const auto& ed : discoveredGraph.EditorOnlyExcludedAssets) {
                    const std::string norm = NormalizeCookRef(ed);
                    if (!norm.empty()) editorOnlySet.insert(norm);
                }

                for (const auto& path : assetFiles) {
                    if (IsCancelled(settings)) {
                        result.Cancelled = true;
                        result.ErrorMessage = "Cook cancelled";
                        return result;
                    }
                    std::string ext = PathToUtf8(path.extension());
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ext != ".kiteasset") continue;

                    AssetDependencyClosure closure;
                    if (settings.InspectAssetDependencies) {
                        std::string inspectErr;
                        if (!settings.InspectAssetDependencies(path, closure, inspectErr)) {
                            result.ErrorMessage = PathToUtf8(path) + ": " + (inspectErr.empty() ? "Dependency inspection failed" : inspectErr);
                            KITE_ERROR("ProjectCooker: {0}", result.ErrorMessage);
                            return result;
                        }
                    } else if (AssetDSL::PeekAssetKindFromFile(path) == AssetKind::ParticleEmitter) {
                        std::string inspectErr;
                        if (!CollectTypedParticleDeps(path, closure, inspectErr)) {
                            result.ErrorMessage = PathToUtf8(path) + ": " + inspectErr;
                            KITE_ERROR("ProjectCooker: {0}", result.ErrorMessage);
                            return result;
                        }
                    }

                    for (const auto& req : closure.RequiredRuntimeRefs) {
                        const std::string norm = NormalizeCookRef(req);
                        if (!norm.empty() && requiredRuntimeSet.insert(norm).second) {
                            requiredRuntimeRaw.emplace_back(norm, req);
                        }
                    }
                    for (const auto& ed : closure.EditorOnlyRefs) {
                        const std::string norm = NormalizeCookRef(ed);
                        if (!norm.empty()) editorOnlySet.insert(norm);
                    }
                }

                std::unordered_map<std::string, std::filesystem::path> skelGeomToSkeletonPath;
                for (const auto& candidatePath : assetFiles) {
                    std::string cExt = PathToUtf8(candidatePath.extension());
                    std::transform(cExt.begin(), cExt.end(), cExt.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (cExt != ".kiteasset" || AssetDSL::PeekAssetKindFromFile(candidatePath) != AssetKind::SkeletalMesh) {
                        continue;
                    }
                    SkeletalMeshDefinition meshDef;
                    if (!AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(candidatePath), meshDef) ||
                        meshDef.GeometryRef.empty() || meshDef.SkeletonRef.empty()) {
                        continue;
                    }
                    auto resolveRelToAsset = [&](const std::string& ref) -> std::filesystem::path {
                        std::error_code resolveEc;
                        const std::filesystem::path p = PathFromUtf8(ref);
                        if (p.is_relative()) {
                            const auto relOwner = (candidatePath.parent_path() / p).lexically_normal();
                            if (std::filesystem::is_regular_file(relOwner, resolveEc)) return relOwner;
                            const auto relRoot = (assetDir / p).lexically_normal();
                            if (std::filesystem::is_regular_file(relRoot, resolveEc)) return relRoot;
                        } else if (std::filesystem::is_regular_file(p, resolveEc)) {
                            return p.lexically_normal();
                        }
                        return {};
                    };
                    const std::filesystem::path geomDisk = resolveRelToAsset(meshDef.GeometryRef);
                    const std::filesystem::path skelDisk = resolveRelToAsset(meshDef.SkeletonRef);
                    if (!geomDisk.empty() && !skelDisk.empty()) {
                        std::error_code relEc;
                        const auto relGeom = std::filesystem::relative(geomDisk, assetDir, relEc);
                        if (!relEc) {
                            const std::string normGeom = NormalizeCookRef(PathToUtf8(relGeom));
                            skelGeomToSkeletonPath.emplace(normGeom, skelDisk);
                        }
                    }
                }

                // M45-E1.1: Collect Nanite PreserveArea hints from FoliageSpecies (.kiteasset) and .kitefoliagecells
                struct FoliageNaniteHint {
                    bool PreserveArea = true;
                    float PreserveAreaScale = 1.0f;
                    bool FromSpeciesAsset = false;
                };
                std::unordered_map<std::string, FoliageNaniteHint> foliageNaniteHints;
                for (const auto& candFile : assetFiles) {
                    std::string fExt = PathToUtf8(candFile.extension());
                    std::transform(fExt.begin(), fExt.end(), fExt.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (fExt == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(candFile) == AssetKind::FoliageSpecies) {
                        FoliageSpeciesAsset sp{};
                        if (FoliageSpeciesAsset::Load(candFile, sp)) {
                            const float areaScale = std::clamp(sp.NanitePreserveAreaScale, 0.5f, 2.0f);
                            for (const auto& m : sp.MeshPaths) {
                                if (m.empty()) continue;
                                const std::string normM = NormalizeCookRef(m);
                                if (!normM.empty()) {
                                    foliageNaniteHints[normM] = { sp.EnableNanite && sp.NanitePreserveArea, areaScale, true };
                                }
                            }
                        }
                    } else if (fExt == ".kitefoliagecells") {
                        const auto rawFoli = FileSystem::ReadBinaryFile(candFile);
                        ParsedFoliageKtdc ktdc{};
                        if (!rawFoli.empty() && FoliageCooker::ParseFoliageKtdc(rawFoli, ktdc, nullptr)) {
                            for (const auto& m : ktdc.ReferencedMeshPaths) {
                                if (m.empty()) continue;
                                const std::string normM = NormalizeCookRef(m);
                                if (!normM.empty()) {
                                    foliageNaniteHints.try_emplace(normM, FoliageNaniteHint{ true, 1.0f, false });
                                }
                            }
                        }
                    }
                }

                std::unordered_set<std::string> packagedNormPaths;
                std::unordered_set<uint64_t> worldIds;
                size_t total = assetFiles.size();
                for (size_t i = 0; i < total; i++) {
                    if (IsCancelled(settings)) {
                        result.Cancelled = true;
                        result.ErrorMessage = "Cook cancelled";
                        return result;
                    }
                    const auto& path = assetFiles[i];
                    std::string ext = PathToUtf8(path.extension());
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

                    if (ext == ".meta" || ext == ".tmp" || ext == ".bak" || ext == ".log" ||
                        ext == ".fbx" || ext == ".gltf" || ext == ".glb" || ext == ".bin" ||
                        ext == ".obj" || ext == ".blend") {
                        continue;
                    }

                    auto relPath = std::filesystem::relative(path, assetDir);
                    std::string virtPath = PathToUtf8(relPath);
                    const std::string normVirt = NormalizeCookRef(virtPath);
                    if (editorOnlySet.count(normVirt) && !requiredRuntimeSet.count(normVirt)) {
                        KITE_INFO("ProjectCooker: Stripped EditorOnly asset '{0}'", virtPath);
                        continue;
                    }

                    std::uint64_t embeddedId = 0;
                    FileSystem::ReadFileIdentity(path, embeddedId);
                    UUID uuid = embeddedId;
                    uint16_t assetType = static_cast<uint16_t>(GetAssetTypeFromPath(path));
                    if (assetType == static_cast<uint16_t>(AssetType::AnimationRetargetProfile)) {
                        AnimationRetargetProfileDefinition rtProf;
                        if (!AnimationAssetCodec::LoadRetargetProfile(PathToUtf8(path), rtProf) || !rtProf.AllowRuntimeRetarget) {
                            continue;
                        }
                    }
                    if (settings.CookNavMeshes && ext == ".kitenav") {
                        continue;
                    }

                    const bool isStaticMeshFile =
                        (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(path) == AssetKind::Mesh);
                    if (isStaticMeshFile && settings.BakeMeshesToBinary) {
                        const auto cacheRel = relPath.parent_path() / ".cache" / (relPath.stem().wstring() + L".kitebin");
                        bool hashOk = false;
                        const SHA256Digest srcHash = SHA256Hasher::ComputeFile(path, &hashOk);
                        if (!hashOk) {
                            throw std::runtime_error("Failed hashing mesh source: " + PathToUtf8(path));
                        }
                        const StaticMeshLODProfile lodProfile = GeometryCooker::MakeLODProfileForCookProfile(activeProfile);
                        const StaticMeshletProfile meshletProfile{};
                        StaticClusterDAGProfile clusterDAGProfile{};
                        if (const auto fIt = foliageNaniteHints.find(normVirt);
                            fIt != foliageNaniteHints.end() && fIt->second.PreserveArea) {
                            clusterDAGProfile = GeometryCooker::MakeFoliageClusterDAGProfile(true, fIt->second.PreserveAreaScale);
                        }
                        const VirtualGeometryPageProfile vpagProfile{};
                        const bool generateClusterDAG = activeProfile.GenerateMeshlets || activeProfile.GenerateVirtualGeometryPages;
                        const bool generateVPAG = activeProfile.GenerateVirtualGeometryPages && generateClusterDAG;
                        const SHA256Digest productKey = GeometryCooker::ComputeStaticMeshProductKey(
                            static_cast<uint64_t>(uuid), normVirt, srcHash, profileHash,
                            lodProfile, activeProfile.GenerateMeshLODs,
                            meshletProfile, activeProfile.GenerateMeshlets,
                            clusterDAGProfile, generateClusterDAG,
                            vpagProfile, generateVPAG);

                        auto produceMesh = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                            KiteMeshSource mesh;
                            GeometryCookRequest geomReq;
                            geomReq.LODProfile = lodProfile;
                            geomReq.MeshletProfile = meshletProfile;
                            geomReq.ClusterDAGProfile = clusterDAGProfile;
                            geomReq.VPAGProfile = vpagProfile;
                            if (!AssetSerializer::LoadFromKiteText(path, mesh) ||
                                !GeometryCooker::CookStaticMeshBinary(
                                    mesh, productKey, geomReq, activeProfile.GenerateMeshLODs,
                                    outBytes, outErr, nullptr, activeProfile.GenerateMeshlets, nullptr,
                                    generateClusterDAG, nullptr, generateVPAG, nullptr)) {
                                if (outErr.empty()) {
                                    outErr = "Required mesh cannot be baked: " + PathToUtf8(path);
                                }
                                return false;
                            }
                            return true;
                        };

                        std::vector<uint8_t> ktdcBytes;
                        std::string cacheErr;
                        if (derivedCache) {
                            bool fromCache = false;
                            if (!derivedCache->GetOrBuild(productKey, "MESH", produceMesh, ktdcBytes, &fromCache, &cacheErr)) {
                                throw std::runtime_error(cacheErr.empty() ? ("Failed derived mesh cache build: " + PathToUtf8(path)) : cacheErr);
                            }
                            if (fromCache) ++result.DerivedCacheHits;
                            else ++result.DerivedCacheMisses;
                        } else {
                            if (!produceMesh(ktdcBytes, cacheErr)) {
                                throw std::runtime_error(cacheErr);
                            }
                        }

                        const bool hasVPAG = SectionedBinaryReader::HasSectionInBuffer(ktdcBytes, "VPAG", "MESH");
                        if (!writer.AddData(PathToUtf8(cacheRel), ktdcBytes.data(), ktdcBytes.size(), uuid, assetType, !hasVPAG)) {
                            throw std::runtime_error("Failed to append baked mesh");
                        }
                        result.TotalAssetsCooked++;
                    } else if (ext == ".skelgeom" && settings.BakeMeshesToBinary) {
                        bool hashOk = false;
                        const SHA256Digest srcHash = SHA256Hasher::ComputeFile(path, &hashOk);
                        if (!hashOk) {
                            throw std::runtime_error("Failed hashing skeletal geometry source: " + PathToUtf8(path));
                        }

                        std::shared_ptr<Skeleton> linkedRig;
                        SHA256Digest skelHash{};
                        if (const auto skelIt = skelGeomToSkeletonPath.find(normVirt); skelIt != skelGeomToSkeletonPath.end()) {
                            bool skelHashOk = false;
                            skelHash = SHA256Hasher::ComputeFile(skelIt->second, &skelHashOk);
                            SkeletonDefinition skelDef;
                            std::string skelDiag;
                            if (AnimationAssetCodec::LoadSkeleton(PathToUtf8(skelIt->second), skelDef, &skelDiag)) {
                                linkedRig = BuildAnimationSkeleton(skelDef, &skelDiag);
                            }
                        }

                        const SkeletalMeshLODProfile skelLodProfile = SkeletalGeometryCooker::MakeSkeletalLODProfileForCookProfile(
                            activeProfile, linkedRig ? linkedRig->GetBoneCount() : 0u);
                        const SHA256Digest productKey = SkeletalGeometryCooker::ComputeSkeletalMeshProductKey(
                            static_cast<uint64_t>(uuid), normVirt, srcHash, skelHash,
                            profileHash, skelLodProfile, activeProfile.GenerateMeshLODs);

                        auto produceSkel = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                            const auto rawBytes = FileSystem::ReadBinaryFile(path);
                            SkeletalMeshData geomData;
                            std::string rigSig;
                            if (!AnimationAssetCodec::DecodeGeometry(rawBytes, geomData, &rigSig, &outErr)) {
                                if (outErr.empty()) {
                                    outErr = "Failed decoding skeletal geometry: " + PathToUtf8(path);
                                }
                                return false;
                            }
                            if (linkedRig && SkeletonDefinition::ComputeSignature(linkedRig->GetBones()) == rigSig) {
                                geomData.SkeletonRef = linkedRig;
                            }
                            geomData.LODChain.reset();
                            geomData.LODDiagnostic.clear();
                            SkeletalGeometryCookRequest skelReq;
                            skelReq.LODProfile = skelLodProfile;
                            return SkeletalGeometryCooker::CookSkeletalMeshBinary(
                                geomData, rigSig, productKey, skelReq, activeProfile.GenerateMeshLODs, outBytes, outErr);
                        };

                        std::vector<uint8_t> ktdcBytes;
                        std::string cacheErr;
                        if (derivedCache) {
                            bool fromCache = false;
                            if (!derivedCache->GetOrBuild(productKey, "SKLG", produceSkel, ktdcBytes, &fromCache, &cacheErr)) {
                                throw std::runtime_error(cacheErr.empty() ? ("Failed derived skeletal cache build: " + PathToUtf8(path)) : cacheErr);
                            }
                            if (fromCache) ++result.DerivedCacheHits;
                            else ++result.DerivedCacheMisses;
                        } else {
                            if (!produceSkel(ktdcBytes, cacheErr)) {
                                throw std::runtime_error(cacheErr);
                            }
                        }

                        if (!writer.AddData(virtPath, ktdcBytes.data(), ktdcBytes.size(), uuid, assetType)) {
                            throw std::runtime_error("Failed to append cooked skeletal geometry");
                        }
                        packagedNormPaths.insert(normVirt);
                        result.TotalAssetsCooked++;
                        if (progressCb) {
                            const float p = 0.80f * static_cast<float>(i + 1) / static_cast<float>(std::max<size_t>(total, 1));
                            progressCb(virtPath, p);
                        }
                        continue;
                    } else if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(path) == AssetKind::AnimationClip) {
                        bool hashOk = false;
                        const SHA256Digest srcHash = SHA256Hasher::ComputeFile(path, &hashOk);
                        if (!hashOk) {
                            throw std::runtime_error("Failed hashing animation clip source: " + PathToUtf8(path));
                        }

                        const SHA256Digest productKey = AnimationClipCooker::ComputeAnimationClipProductKey(
                            static_cast<uint64_t>(uuid), normVirt, srcHash, profileHash);

                        auto produceAnim = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                            return AnimationClipCooker::CookAnimationClipBinary(path, productKey, outBytes, outErr);
                        };

                        std::vector<uint8_t> ktdcBytes;
                        std::string cacheErr;
                        if (derivedCache) {
                            bool fromCache = false;
                            if (!derivedCache->GetOrBuild(productKey, "ANIM", produceAnim, ktdcBytes, &fromCache, &cacheErr)) {
                                throw std::runtime_error(cacheErr.empty() ? ("Failed derived animation clip cache build: " + PathToUtf8(path)) : cacheErr);
                            }
                            if (fromCache) ++result.DerivedCacheHits;
                            else ++result.DerivedCacheMisses;
                        } else {
                            if (!produceAnim(ktdcBytes, cacheErr)) {
                                throw std::runtime_error(cacheErr);
                            }
                        }

                        if (!writer.AddData(virtPath, ktdcBytes.data(), ktdcBytes.size(), uuid, assetType)) {
                            throw std::runtime_error("Failed to append cooked animation clip");
                        }
                        packagedNormPaths.insert(normVirt);
                        result.TotalAssetsCooked++;
                        if (progressCb) {
                            const float p = 0.80f * static_cast<float>(i + 1) / static_cast<float>(std::max<size_t>(total, 1));
                            progressCb(virtPath, p);
                        }
                        continue;
                    } else if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(path) == AssetKind::PoseSearchDatabase) {
                        bool hashOk = false;
                        const SHA256Digest srcHash = SHA256Hasher::ComputeFile(path, &hashOk);
                        if (!hashOk) {
                            throw std::runtime_error("Failed hashing pose search database source: " + PathToUtf8(path));
                        }

                        const SHA256Digest productKey = PoseSearchCooker::ComputePoseSearchProductKey(
                            static_cast<uint64_t>(uuid), normVirt, srcHash, profileHash);

                        auto producePoseDb = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                            return PoseSearchCooker::CookPoseSearchDatabaseBinary(path, productKey, outBytes, outErr);
                        };

                        std::vector<uint8_t> ktdcBytes;
                        std::string cacheErr;
                        if (derivedCache) {
                            bool fromCache = false;
                            if (!derivedCache->GetOrBuild(productKey, "POSE", producePoseDb, ktdcBytes, &fromCache, &cacheErr)) {
                                throw std::runtime_error(cacheErr.empty() ? ("Failed derived pose search database cache build: " + PathToUtf8(path)) : cacheErr);
                            }
                            if (fromCache) ++result.DerivedCacheHits;
                            else ++result.DerivedCacheMisses;
                        } else {
                            if (!producePoseDb(ktdcBytes, cacheErr)) {
                                throw std::runtime_error(cacheErr);
                            }
                        }

                        if (!writer.AddData(virtPath, ktdcBytes.data(), ktdcBytes.size(), uuid, assetType)) {
                            throw std::runtime_error("Failed to append cooked pose search database");
                        }
                        packagedNormPaths.insert(normVirt);
                        result.TotalAssetsCooked++;
                        if (progressCb) {
                            const float p = 0.80f * static_cast<float>(i + 1) / static_cast<float>(std::max<size_t>(total, 1));
                            progressCb(virtPath, p);
                        }
                        continue;
                    } else if (ext == ".fga" ||
                               (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(path) == AssetKind::VectorField)) {
                        bool hashOk = false;
                        const SHA256Digest srcHash = SHA256Hasher::ComputeFile(path, &hashOk);
                        if (!hashOk) {
                            throw std::runtime_error("Failed hashing vector field source: " + PathToUtf8(path));
                        }

                        const SHA256Digest productKey = VectorFieldCooker::ComputeVectorFieldProductKey(
                            static_cast<uint64_t>(uuid), normVirt, srcHash, profileHash);

                        auto produceVf = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                            return VectorFieldCooker::CookVectorFieldBinary(path, productKey, outBytes, outErr);
                        };

                        std::vector<uint8_t> ktdcBytes;
                        std::string cacheErr;
                        if (derivedCache) {
                            bool fromCache = false;
                            if (!derivedCache->GetOrBuild(productKey, "VFLD", produceVf, ktdcBytes, &fromCache, &cacheErr)) {
                                throw std::runtime_error(cacheErr.empty() ? ("Failed derived vector field cache build: " + PathToUtf8(path)) : cacheErr);
                            }
                            if (fromCache) ++result.DerivedCacheHits;
                            else ++result.DerivedCacheMisses;
                        } else {
                            if (!produceVf(ktdcBytes, cacheErr)) {
                                throw std::runtime_error(cacheErr);
                            }
                        }

                        if (!writer.AddData(virtPath, ktdcBytes.data(), ktdcBytes.size(), uuid, assetType)) {
                            throw std::runtime_error("Failed to append cooked vector field binary");
                        }
                        packagedNormPaths.insert(normVirt);
                        result.TotalAssetsCooked++;
                        if (progressCb) {
                            const float p = 0.80f * static_cast<float>(i + 1) / static_cast<float>(std::max<size_t>(total, 1));
                            progressCb(virtPath, p);
                        }
                        continue;
                    } else if (settings.CookTextures && ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(path) == AssetKind::Texture) {
                        TextureDescriptor td;
                        const std::string tdText = FileSystem::ReadTextFile(path);
                        if (TextureDescriptor::Deserialize(tdText, td) && !td.Source.empty()) {
                            std::filesystem::path srcDisk = assetDir / PathFromUtf8(NormalizeCookRef(td.Source));
                            if (!std::filesystem::is_regular_file(srcDisk, ec)) {
                                srcDisk = FileSystem::ResolveAssetPath(PathFromUtf8(td.Source));
                            }
                            if (std::filesystem::is_regular_file(srcDisk, ec)) {
                                TextureCookRequest req;
                                req.AuthoredRef = normVirt;
                                req.UsageTag = (td.Type == "NormalMap") ? "NormalMap"
                                    : (td.Type == "Data") ? "Data_Linear"
                                    : (td.Type == "CubemapHDR") ? "HDR" : "Color_sRGB";
                                req.CompressionHint = td.Compression;
                                req.GenerateMips = td.GenerateMips;
                                req.FlipVertically = (req.UsageTag != "HDR" && req.UsageTag != "UI");
                                req.DescriptorMaxResolution = td.MaxResolution;
                                req.HighQualityBC7 = highQualityBC7;
                                req.Profile = activeProfile;
                                req.ProfileHash = profileHash;
                                req.SourceUUID = static_cast<uint64_t>(uuid);
                                cookAndEmitTexture(srcDisk, req);
                            }
                        }
                    }

                    if (settings.CookTextures && isRawTextureExt(ext)) {
                        std::vector<std::string> usages;
                        if (auto itU = discoveredGraph.TextureUsagesByRawPath.find(normVirt);
                            itU != discoveredGraph.TextureUsagesByRawPath.end()) {
                            for (const auto& rec : itU->second) {
                                const std::string u = usageTagToString(rec.Usage);
                                if (!u.empty() && std::find(usages.begin(), usages.end(), u) == usages.end()) {
                                    usages.push_back(u);
                                }
                            }
                        }
                        if (usages.empty()) {
                            usages.push_back(ext == ".hdr" ? "HDR" : "Color_sRGB");
                        }
                        for (const auto& usage : usages) {
                            TextureCookRequest req;
                            req.AuthoredRef = normVirt;
                            req.UsageTag = usage;
                            req.GenerateMips = true;
                            req.FlipVertically = (usage != "HDR" && usage != "UI");
                            req.HighQualityBC7 = highQualityBC7;
                            req.Profile = activeProfile;
                            req.ProfileHash = profileHash;
                            req.SourceUUID = static_cast<uint64_t>(uuid);
                            cookAndEmitTexture(path, req);
                        }
                        if (settings.StripRawCookedTextures) {
                            packagedNormPaths.insert(normVirt);
                            continue;
                        }
                    }

                    if (settings.CookTextures && (ext == ".ies" || ext == ".cube")) {
                        TextureCookRequest req;
                        req.AuthoredRef = normVirt;
                        req.UsageTag = (ext == ".ies") ? "IES_LUT" : "ColorLUT_3D";
                        req.GenerateMips = false;
                        req.FlipVertically = false;
                        req.HighQualityBC7 = highQualityBC7;
                        req.Profile = activeProfile;
                        req.ProfileHash = profileHash;
                        req.SourceUUID = static_cast<uint64_t>(uuid);
                        cookAndEmitTexture(path, req);
                        if (settings.StripRawCookedTextures) {
                            packagedNormPaths.insert(normVirt);
                            continue;
                        }
                    }

                    bool wroteStrippedDoc = false;
                    if (ext == ".kitescene") {
                        const std::string sceneText = FileSystem::ReadTextFile(path);
                        std::string strippedScene;
                        size_t prunedCount = 0;
                        const bool stripped = TryStripEditorOnlyFromSceneText(sceneText, strippedScene, prunedCount);
                        const auto& authored = stripped ? strippedScene : sceneText;
                        if (authored.find("WorldPartition:") != std::string::npos) {
                            SceneData header;
                            header.SetPassiveOnlyDocument(true);
                            std::string error;
                            if (!WorldPartitionDocument::BeginLoad(header, authored, &error))
                                throw std::runtime_error(virtPath + ": " + error);
                            auto* doc = WorldPartitionDocument::Get(header);
                            if (doc && doc->Streaming.Enabled) {
                                if (!worldIds.insert(doc->WorldUUID).second)
                                    throw std::runtime_error("Repeated world identity in " + virtPath);
                                WorldBuild built;
                                if (!WorldPartitionBuilder::Build(authored, built, error,
                                    [&](std::string_view) {
                                        // The composition preflight already validated all required extensions in this document.
                                        return bool(settings.ValidatePluginDocument);
                                    }, derivedCache.get()))
                                    throw std::runtime_error(virtPath + ": " + error);
                                std::vector<CookGraphDiagnostic> issues;
                                AssetLinter::ValidateWorldBuild(built,issues,true);
                                for (const auto& issue : issues) {
                                    if (issue.Severity == CookGraphDiagnosticSeverity::Error)
                                        throw std::runtime_error(issue.Code + " " + issue.SourcePath + " " + issue.Message);
                                    KITE_WARN("{} {} {}", issue.Code, issue.SourcePath, issue.Message);
                                }
                                for (auto& [name, bytes] : built.Files) {
                                    if (IsCancelled(settings)) {
                                        result.Cancelled = true;
                                        result.ErrorMessage = "World cook cancelled";
                                        return result;
                                    }
                                    if (!packagedNormPaths.insert(name).second ||
                                        !writer.AddData(name, bytes.data(), bytes.size(), UUID(0), 0, false))
                                        throw std::runtime_error("Failed to publish world entry " + name);
                                }
                                if (!writer.AddData(virtPath, built.Root.data(), built.Root.size(), uuid, assetType))
                                    throw std::runtime_error("Failed to publish world root " + virtPath);
                                KITE_INFO("World {0} packaged with {1} partition cells", doc->WorldUUID, built.Manifest.Cells.size());
                                wroteStrippedDoc = true;
                            }
                        }
                        if (stripped && !wroteStrippedDoc) {
                            if (!writer.AddData(virtPath, strippedScene.data(), strippedScene.size(), uuid, assetType)) {
                                throw std::runtime_error("Failed to append stripped scene: " + virtPath);
                            }
                            KITE_INFO("ProjectCooker: Pruned {0} EditorOnly entity subtree(s) from '{1}'", prunedCount, virtPath);
                            wroteStrippedDoc = true;
                        }
                    } else if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(path) == AssetKind::Prefab) {
                        const std::string prefabText = FileSystem::ReadTextFile(path);
                        std::string strippedPrefab;
                        size_t prunedCount = 0;
                        if (TryStripEditorOnlyFromPrefabText(prefabText, path, strippedPrefab, prunedCount)) {
                            if (!writer.AddData(virtPath, strippedPrefab.data(), strippedPrefab.size(), uuid, assetType)) {
                                throw std::runtime_error("Failed to append stripped prefab: " + virtPath);
                            }
                            KITE_INFO("ProjectCooker: Pruned {0} EditorOnly node(s) from prefab '{1}'", prunedCount, virtPath);
                            wroteStrippedDoc = true;
                        }
                    }

                    if (!wroteStrippedDoc) {
                        const bool allowPkgCompression = (ext != ".kiteterrain" && ext != ".kitefoliagecells" && ext != ".kitecell");
                        if (!writer.AddFile(virtPath, path, uuid, assetType, allowPkgCompression)) {
                            throw std::runtime_error("Failed to append required package input");
                        }
                    }
                    packagedNormPaths.insert(normVirt);
                    result.TotalAssetsCooked++;

                    if (ext == ".kiteasset") {
                        const AssetKind kind = AssetDSL::PeekAssetKindFromFile(path);
                        if (kind == AssetKind::Material) {
                            const std::string matText = FileSystem::ReadTextFile(path);
                            AssetDocument matDoc;
                            if (AssetDSL::ParseSource(matText, matDoc, nullptr) && matDoc.Root) {
                                std::string matType = matDoc.Root->GetString("type", "");
                                std::transform(matType.begin(), matType.end(), matType.begin(), [](unsigned char c) {
                                    return static_cast<char>(std::tolower(c));
                                });
                                if (matType == "graph") {
                                    prewarmMaterialGraphs.push_back(path);
                                }
                            }
                        } else if (kind == AssetKind::MaterialInstance) {
                            prewarmMaterialInstances.push_back(path);
                        } else if (kind == AssetKind::ParticleEmitter) {
                            prewarmParticleEmitters.push_back(path);
                        }
                    } else if (ext == ".hlsl") {
                        prewarmCustomShaders.push_back(path);
                    }

                    if (progressCb) {
                        const float p = 0.80f * static_cast<float>(i + 1) / static_cast<float>(std::max<size_t>(total, 1));
                        progressCb(virtPath, p);
                    }
                }

                for (const auto& [normReq, rawReq] : requiredRuntimeRaw) {
                    if (IsCancelled(settings)) {
                        result.Cancelled = true;
                        result.ErrorMessage = "Cook cancelled";
                        return result;
                    }
                    if (packagedNormPaths.count(normReq)) continue;
                    std::filesystem::path resolved = assetDir / PathFromUtf8(normReq);
                    if (!std::filesystem::is_regular_file(resolved, ec)) {
                        resolved = FileSystem::ResolveAssetPath(PathFromUtf8(rawReq));
                    }
                    if (std::filesystem::is_regular_file(resolved, ec)) {
                        std::uint64_t embeddedId = 0;
                        FileSystem::ReadFileIdentity(resolved, embeddedId);
                        UUID uuid = embeddedId;
                        uint16_t assetType = static_cast<uint16_t>(GetAssetTypeFromPath(resolved));
                        if (!writer.AddFile(normReq, resolved, uuid, assetType)) {
                            throw std::runtime_error("Failed to append required transitive dependency: " + normReq);
                        }
                        packagedNormPaths.insert(normReq);
                        result.TotalAssetsCooked++;
                    } else {
                        KITE_WARN("ProjectCooker: Required dependency '{0}' not found in asset tree", rawReq);
                    }
                }

                if (settings.CookPhysicsShapes) {
                    auto loadMeshSourceForPhysics = [](const std::filesystem::path& meshPath,
                                                       KiteMeshSource& outMesh) -> bool {
                        std::string mExt = PathToUtf8(meshPath.extension());
                        std::transform(mExt.begin(), mExt.end(), mExt.begin(), [](unsigned char c) {
                            return static_cast<char>(std::tolower(c));
                        });
                        if (mExt == ".kitebin") {
                            return AssetSerializer::LoadFromKiteBinary(meshPath, outMesh) && !outMesh.Vertices.empty();
                        }
                        if (AssetSerializer::LoadFromKiteText(meshPath, outMesh) && !outMesh.Vertices.empty()) {
                            return true;
                        }
                        const auto loadedPkg = AssetSerializer::LoadPackage(meshPath);
                        if (loadedPkg.Success && !loadedPkg.Parts.empty()) {
                            outMesh = {};
                            outMesh.Name = loadedPkg.Name.empty() ? PathToUtf8(meshPath.stem()) : loadedPkg.Name;
                            for (const auto& part : loadedPkg.Parts) {
                                const auto& src = part.LoadedMesh.SourceData;
                                const uint32_t baseV = static_cast<uint32_t>(outMesh.Vertices.size());
                                for (const glm::vec3& v : src.Vertices) {
                                    outMesh.Vertices.push_back(part.LocalTranslation + part.LocalRotation * (v * part.LocalScale));
                                }
                                for (const uint32_t idx : src.Indices) {
                                    outMesh.Indices.push_back(baseV + idx);
                                }
                            }
                            if (!outMesh.Vertices.empty()) return true;
                        }
                        const auto binFallback = AssetSerializer::GetCachePathFor(meshPath);
                        std::error_code binEc;
                        if (std::filesystem::is_regular_file(binFallback, binEc)) {
                            return AssetSerializer::LoadFromKiteBinary(binFallback, outMesh) && !outMesh.Vertices.empty();
                        }
                        return false;
                    };

                    auto fnvRevision64 = [](const std::vector<uint8_t>& bytes) -> uint64_t {
                        uint64_t h = 14695981039346656037ull;
                        for (uint8_t b : bytes) {
                            h ^= b;
                            h *= 1099511628211ull;
                        }
                        return h ? h : 1ull;
                    };

                    for (const auto& physUsage : discoveredGraph.RuntimePhysicsShapeUsages) {
                        if (IsCancelled(settings)) {
                            result.Cancelled = true;
                            result.ErrorMessage = "Cook cancelled";
                            return result;
                        }
                        if (editorOnlySet.count(physUsage.RawMeshRef) && !requiredRuntimeSet.count(physUsage.RawMeshRef)) {
                            continue;
                        }
                        std::filesystem::path meshDisk = assetDir / PathFromUtf8(physUsage.RawMeshRef);
                        if (!std::filesystem::is_regular_file(meshDisk, ec)) {
                            meshDisk = FileSystem::ResolveAssetPath(PathFromUtf8(physUsage.RawMeshRef));
                        }
                        if (!std::filesystem::is_regular_file(meshDisk, ec)) {
                            KITE_WARN("ProjectCooker: Mesh '{0}' referenced by runtime {1} collider not found for physics shape cook",
                                      physUsage.RawMeshRef, physUsage.ShapeKindTag);
                            continue;
                        }

                        bool hashOk = false;
                        const SHA256Digest srcHash = SHA256Hasher::ComputeFile(meshDisk, &hashOk);
                        if (!hashOk) {
                            throw std::runtime_error("Failed hashing mesh source for physics cook: " + PathToUtf8(meshDisk));
                        }
                        std::uint64_t meshUuid = 0;
                        FileSystem::ReadFileIdentity(meshDisk, meshUuid);

                        PhysicsShapeCookRequest physReq;
                        physReq.Kind = (physUsage.ShapeKindTag == "ConvexHull")
                            ? PhysicsShapeKind::ConvexHull
                            : PhysicsShapeKind::Mesh;
                        physReq.Scale = glm::vec3(1.0f);

                        const SHA256Digest productKey = PhysicsShapeCooker::ComputePhysicsShapeProductKey(
                            meshUuid, physUsage.RawMeshRef, srcHash, profileHash, physReq);
                        const std::string derivedPath = "derived/phys/" + productKey.ToHex().substr(0, 16) + ".kitephys";

                        std::vector<uint8_t> ktdcBytes;
                        PhysicsShapeCookResult producedPhys;
                        std::string cacheErr;
                        auto producePhys = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                            KiteMeshSource meshSrc;
                            if (!loadMeshSourceForPhysics(meshDisk, meshSrc)) {
                                outErr = "PHYSICS_MESH_LOAD: unable to load mesh source '" + PathToUtf8(meshDisk) + "'";
                                return false;
                            }
                            producedPhys = PhysicsShapeCooker::CookShapeBinary(meshSrc, productKey, physReq);
                            if (!producedPhys.Success) {
                                outErr = producedPhys.ErrorMessage.empty() ? "PhysicsShapeCooker failed" : producedPhys.ErrorMessage;
                                return false;
                            }
                            outBytes = std::move(producedPhys.CookedBytes);
                            return true;
                        };

                        if (derivedCache) {
                            bool fromCache = false;
                            if (!derivedCache->GetOrBuild(productKey, "PHYS", producePhys, ktdcBytes, &fromCache, &cacheErr)) {
                                KITE_WARN("ProjectCooker: Skipping physics shape cook for '{0}' ({1}): {2}",
                                          physUsage.RawMeshRef, physUsage.ShapeKindTag, cacheErr);
                                continue;
                            }
                            if (fromCache) ++result.DerivedCacheHits;
                            else ++result.DerivedCacheMisses;
                        } else {
                            if (!producePhys(ktdcBytes, cacheErr)) {
                                KITE_WARN("ProjectCooker: Skipping physics shape cook for '{0}' ({1}): {2}",
                                          physUsage.RawMeshRef, physUsage.ShapeKindTag, cacheErr);
                                continue;
                            }
                        }

                        CookPhysicsShapeManifestEntry physEntry;
                        physEntry.AuthoredMeshRef = physUsage.RawMeshRef;
                        physEntry.ShapeKindTag = physUsage.ShapeKindTag;
                        physEntry.DerivedPath = derivedPath;
                        physEntry.SourceRevision = fnvRevision64(ktdcBytes);

                        if (producedPhys.Success) {
                            physEntry.JoltVersion = producedPhys.JoltVersion;
                            physEntry.JoltFeatures = producedPhys.JoltFeatures;
                            physEntry.TriangleOrVertexCount = producedPhys.TriangleOrVertexCount;
                        } else {
                            SectionedBinaryReader reader;
                            std::span<const uint8_t> metaSpan;
                            CookedPhysicsShapeMetaV1 meta{};
                            if (reader.Parse(ktdcBytes, kPhysicsCookedDomain) &&
                                reader.ReadSection(kPhysicsMetaSection, kPhysicsCookedMetaSchemaVersion, metaSpan) ==
                                    SectionedBinaryReader::SectionReadStatus::Ok &&
                                metaSpan.size() >= sizeof(CookedPhysicsShapeMetaV1)) {
                                std::memcpy(&meta, metaSpan.data(), sizeof(CookedPhysicsShapeMetaV1));
                                physEntry.JoltVersion = meta.JoltVersion;
                                physEntry.JoltFeatures = meta.JoltFeatures;
                                physEntry.TriangleOrVertexCount = meta.TriangleOrVertexCount;
                            } else {
                                physEntry.JoltVersion = PhysicsShapeSerializer::GetExpectedJoltVersion();
                                physEntry.JoltFeatures = PhysicsShapeSerializer::GetExpectedJoltFeatures();
                            }
                        }

                        if (emittedDerivedPhysPaths.insert(derivedPath).second) {
                            if (!writer.AddData(derivedPath, ktdcBytes.data(), ktdcBytes.size(),
                                                UUID(meshUuid), static_cast<uint16_t>(AssetType::Mesh))) {
                                throw std::runtime_error("Failed to append cooked physics shape: " + derivedPath);
                            }
                            result.TotalAssetsCooked++;
                            result.PhysicsShapesCooked++;
                        }
                        cookManifest.AddPhysicsShape(std::move(physEntry));
                    }

                    // M33-D2.1a / M48-D1.2: Pre-cook KTDC TERR terrains, passive scene Splines & Water bodies
                    std::unordered_set<std::string> emittedDerivedWaterPaths;
                    for (const auto& fileDisk : assetFiles) {
                        if (IsCancelled(settings)) {
                            result.Cancelled = true;
                            result.ErrorMessage = "Cook cancelled";
                            return result;
                        }
                        std::string fExt = PathToUtf8(fileDisk.extension());
                        std::transform(fExt.begin(), fExt.end(), fExt.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        std::error_code relEc;
                        const auto relFile = std::filesystem::relative(fileDisk, assetDir, relEc);
                        if (relEc) continue;
                        const std::string normFile = NormalizeCookRef(PathToUtf8(relFile));
                        if (editorOnlySet.count(normFile) && !requiredRuntimeSet.count(normFile)) continue;

                        if (fExt == ".kiteterrain") {
                            bool hashOk = false;
                            const SHA256Digest srcHash = SHA256Hasher::ComputeFile(fileDisk, &hashOk);
                            if (!hashOk) continue;
                            std::uint64_t terrUuid = 0u;
                            FileSystem::ReadFileIdentity(fileDisk, terrUuid);
                            const SHA256Digest productKey = TerrainCooker::ComputeTerrainPhysicsProductKey(
                                terrUuid, normFile, srcHash, profileHash);
                            const std::string derivedPath = "derived/phys/terrain_" + productKey.ToHex().substr(0, 16) + ".kitephys";

                            std::vector<uint8_t> ktdcPhys;
                            TerrainPhysicsCookResult terrRes{};
                            std::string cacheErr;
                            auto produceTerrainPhys = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                                const auto rawTerrain = FileSystem::ReadBinaryFile(fileDisk);
                                ParsedTerrainKtdc parsedTerr{};
                                if (!TerrainCooker::ParseKtdcTerrain(rawTerrain, parsedTerr, &outErr)) {
                                    return false;
                                }
                                if (!TerrainCooker::CookTerrainPhysicsBinary(parsedTerr, productKey, terrRes)) {
                                    outErr = terrRes.ErrorMessage;
                                    return false;
                                }
                                outBytes = std::move(terrRes.CookedBytes);
                                return true;
                            };

                            if (derivedCache) {
                                bool fromCache = false;
                                if (!derivedCache->GetOrBuild(productKey, "PHYS", produceTerrainPhys, ktdcPhys, &fromCache, &cacheErr)) {
                                    KITE_WARN("ProjectCooker: Skipping terrain physics cook for '{0}': {1}", normFile, cacheErr);
                                    continue;
                                }
                                if (fromCache) ++result.DerivedCacheHits;
                                else ++result.DerivedCacheMisses;
                            } else if (!produceTerrainPhys(ktdcPhys, cacheErr)) {
                                KITE_WARN("ProjectCooker: Skipping terrain physics cook for '{0}': {1}", normFile, cacheErr);
                                continue;
                            }

                            CookPhysicsShapeManifestEntry physEntry;
                            physEntry.AuthoredMeshRef = normFile;
                            physEntry.ShapeKindTag = "TerrainMesh";
                            physEntry.DerivedPath = derivedPath;
                            physEntry.SourceRevision = fnvRevision64(ktdcPhys);
                            physEntry.JoltVersion = PhysicsShapeSerializer::GetExpectedJoltVersion();
                            physEntry.JoltFeatures = PhysicsShapeSerializer::GetExpectedJoltFeatures();
                            physEntry.TriangleOrVertexCount = terrRes.Success ? terrRes.TriangleCount : 0u;

                            if (emittedDerivedPhysPaths.insert(derivedPath).second) {
                                if (!writer.AddData(derivedPath, ktdcPhys.data(), ktdcPhys.size(),
                                                    UUID(terrUuid), static_cast<uint16_t>(AssetType::Mesh))) {
                                    throw std::runtime_error("Failed to append cooked terrain physics shape: " + derivedPath);
                                }
                                result.TotalAssetsCooked++;
                                result.PhysicsShapesCooked++;
                            }
                            cookManifest.AddPhysicsShape(std::move(physEntry));

                            // M34-C1.2: Pre-cook 4x4 distant terrain HLOD into DerivedCacheStore & pack
                            const auto rawTerrainBytes = FileSystem::ReadBinaryFile(fileDisk);
                            ParsedTerrainKtdc hlodParsed{};
                            std::string hlodParseErr;
                            if (!rawTerrainBytes.empty() && TerrainCooker::ParseKtdcTerrain(rawTerrainBytes, hlodParsed, &hlodParseErr)) {
                                const SHA256Digest hlodKey = TerrainCooker::ComputeTerrainHlodProductKey(
                                    terrUuid, normFile, hlodParsed.LayrAndHeightHash, profileHash);
                                const std::string hlodDerivedPath = "derived/hlod/terrain_" + hlodKey.ToHex().substr(0, 16) + ".kitehlod";
                                std::vector<uint8_t> ktdcHlod;
                                std::string hlodCacheErr;
                                TerrainHlodCookResult hlodRes{};
                                auto produceTerrainHlod = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                                    if (!TerrainCooker::CookTerrainHlodBinary(hlodParsed, hlodKey, hlodRes)) {
                                        outErr = hlodRes.ErrorMessage;
                                        return false;
                                    }
                                    outBytes = std::move(hlodRes.CookedBytes);
                                    return true;
                                };
                                bool hlodOk = false;
                                if (derivedCache) {
                                    bool fromCache = false;
                                    hlodOk = derivedCache->GetOrBuild(hlodKey, "HLOD", produceTerrainHlod, ktdcHlod, &fromCache, &hlodCacheErr);
                                    if (hlodOk) {
                                        if (fromCache) ++result.DerivedCacheHits;
                                        else ++result.DerivedCacheMisses;
                                    }
                                } else {
                                    hlodOk = produceTerrainHlod(ktdcHlod, hlodCacheErr);
                                }
                                if (hlodOk && !ktdcHlod.empty()) {
                                    CookPhysicsShapeManifestEntry hlodEntry;
                                    hlodEntry.AuthoredMeshRef = normFile;
                                    hlodEntry.ShapeKindTag = "TerrainHlod";
                                    hlodEntry.DerivedPath = hlodDerivedPath;
                                    hlodEntry.SourceRevision = fnvRevision64(ktdcHlod);
                                    hlodEntry.TriangleOrVertexCount = hlodRes.Success
                                        ? hlodRes.SuperChunkCount
                                        : ((hlodParsed.ChunksX + 3u) / 4u) * ((hlodParsed.ChunksZ + 3u) / 4u);
                                    cookManifest.AddPhysicsShape(std::move(hlodEntry));
                                    if (emittedDerivedPhysPaths.insert(hlodDerivedPath).second) {
                                        if (!writer.AddData(hlodDerivedPath, ktdcHlod.data(), ktdcHlod.size(),
                                                            UUID(terrUuid), static_cast<uint16_t>(AssetType::Mesh))) {
                                            throw std::runtime_error("Failed to append cooked terrain HLOD: " + hlodDerivedPath);
                                        }
                                        result.TotalAssetsCooked++;
                                    }
                                }

                                // M44-B2.1: Cook border-locked per-tile Nanite Landscape VPAG/CDAG into store-only KTPK v2
                                const SHA256Digest naniteKey = TerrainCooker::ComputeTerrainNaniteProductKey(
                                    terrUuid, normFile, hlodParsed.LayrAndHeightHash, profileHash);
                                TerrainNaniteCookResult naniteRes{};
                                if (TerrainCooker::CookTerrainNaniteTiles(hlodParsed, naniteKey, {}, naniteRes) && naniteRes.Success) {
                                    for (const auto& tileRec : naniteRes.Tiles) {
                                        if (tileRec.DerivedVfsPath.empty() || tileRec.CookedKitebinBytes.empty()) continue;
                                        if (emittedDerivedPhysPaths.insert(tileRec.DerivedVfsPath).second) {
                                            if (!writer.AddData(tileRec.DerivedVfsPath,
                                                                tileRec.CookedKitebinBytes.data(),
                                                                tileRec.CookedKitebinBytes.size(),
                                                                UUID(terrUuid),
                                                                static_cast<uint16_t>(AssetType::Mesh),
                                                                false /* store-only uncompressed KTPK v2 for O(1) VPAG range reads */)) {
                                                throw std::runtime_error("Failed to append store-only Nanite terrain tile: " + tileRec.DerivedVfsPath);
                                            }
                                            result.TotalAssetsCooked++;
                                        }
                                    }
                                }
                            }
                        } else if (fExt == ".kitecell") {
                            const auto cellBytes = FileSystem::ReadBinaryFile(fileDisk);
                            WorldPartitionCellPayload cellPayload{};
                            std::string cellErr;
                            if (!cellBytes.empty() &&
                                WorldPartitionContainer::DeserializeCell(cellBytes, cellPayload, &cellErr)) {
                                if (packagedNormPaths.insert(normFile).second) {
                                    std::uint64_t cellUuid = 0u;
                                    FileSystem::ReadFileIdentity(fileDisk, cellUuid);
                                    if (!writer.AddFile(normFile, fileDisk, UUID(cellUuid),
                                                        static_cast<uint16_t>(AssetType::Scene), false)) {
                                        throw std::runtime_error("Failed to append store-only WorldPartition cell: " + normFile);
                                    }
                                    result.TotalAssetsCooked++;
                                }
                            } else {
                                KITE_WARN("ProjectCooker: Skipping corrupt .kitecell '{0}': {1}", normFile, cellErr);
                            }
                        } else if (fExt == ".kitescene") {
                            const std::string sceneText = FileSystem::ReadTextFile(fileDisk);
                            SceneData sceneDocData;
                            sceneDocData.SetPassiveOnlyDocument(true);
                            if (!SceneDataDocument::Deserialize(sceneText, sceneDocData)) continue;
                            std::uint64_t sceneUuid = 0u;
                            FileSystem::ReadFileIdentity(fileDisk, sceneUuid);

                            auto& reg = sceneDocData.GetRegistry();
                            for (auto ent : reg.view<IDComponent>()) {
                                const std::uint64_t entUuid = static_cast<std::uint64_t>(reg.get<IDComponent>(ent).ID);
                                const auto* passive = sceneDocData.GetPassiveSections(Entity{ ent, &sceneDocData });
                                if (!passive) continue;
                                bool isEditorOnlyEnt = false;
                                for (const auto& sec : *passive) {
                                    if (sec.SectionName == "EntityStateComponent") {
                                        for (const auto& line : sec.Lines) {
                                            std::string k, v;
                                            if (CodecYaml::TrySplitKeyValue(line, k, v) && k == "EditorOnly" &&
                                                (v == "true" || v == "1")) {
                                                isEditorOnlyEnt = true;
                                            }
                                        }
                                    }
                                }
                                if (isEditorOnlyEnt) continue;
                                for (const auto& sec : *passive) {
                                    if (sec.SectionName == kSplinePluginPassiveSection) {
                                    std::string payloadHex, payloadText;
                                    for (const auto& line : sec.Lines) {
                                        std::string k, v;
                                        if (CodecYaml::TrySplitKeyValue(line, k, v) && k == "Payload") {
                                            payloadHex = v;
                                            break;
                                        }
                                    }
                                    ParsedPassiveSpline parsedSpline{};
                                    if (payloadHex.empty() ||
                                        !TerrainCooker::HexDecode(payloadHex, payloadText) ||
                                        !SplineCooker::ParsePassiveSplinePayload(payloadText, parsedSpline) ||
                                        !parsedSpline.GenerateCollider || !parsedSpline.EnableExtrusion) {
                                        continue;
                                    }
                                    const SHA256Digest productKey = SplineCooker::ComputeSplinePhysicsProductKey(
                                        sceneUuid, entUuid, parsedSpline, profileHash);
                                    const std::string derivedPath = "derived/phys/spline_" + productKey.ToHex().substr(0, 16) + ".kitephys";

                                    std::vector<uint8_t> ktdcPhys;
                                    SplinePhysicsCookResult spRes{};
                                    std::string cacheErr;
                                    auto produceSplinePhys = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                                        if (!SplineCooker::CookSplinePhysicsBinary(parsedSpline, productKey, spRes)) {
                                            outErr = spRes.ErrorMessage;
                                            return false;
                                        }
                                        outBytes = std::move(spRes.CookedBytes);
                                        return true;
                                    };
                                    if (derivedCache) {
                                        bool fromCache = false;
                                        if (!derivedCache->GetOrBuild(productKey, "PHYS", produceSplinePhys, ktdcPhys, &fromCache, &cacheErr)) {
                                            continue;
                                        }
                                        if (fromCache) ++result.DerivedCacheHits;
                                        else ++result.DerivedCacheMisses;
                                    } else if (!produceSplinePhys(ktdcPhys, cacheErr)) {
                                        continue;
                                    }

                                    CookPhysicsShapeManifestEntry physEntry;
                                    physEntry.AuthoredMeshRef = normFile + "#" + std::to_string(entUuid);
                                    physEntry.ShapeKindTag = "SplineRoadMesh";
                                    physEntry.DerivedPath = derivedPath;
                                    physEntry.SourceRevision = fnvRevision64(ktdcPhys);
                                    physEntry.JoltVersion = PhysicsShapeSerializer::GetExpectedJoltVersion();
                                    physEntry.JoltFeatures = PhysicsShapeSerializer::GetExpectedJoltFeatures();
                                    physEntry.TriangleOrVertexCount = spRes.Success ? spRes.TriangleCount : 0u;

                                    if (emittedDerivedPhysPaths.insert(derivedPath).second) {
                                        if (!writer.AddData(derivedPath, ktdcPhys.data(), ktdcPhys.size(),
                                                            UUID(sceneUuid ^ entUuid), static_cast<uint16_t>(AssetType::Mesh))) {
                                            throw std::runtime_error("Failed to append cooked spline physics shape: " + derivedPath);
                                        }
                                        result.TotalAssetsCooked++;
                                        result.PhysicsShapesCooked++;
                                    }
                                    cookManifest.AddPhysicsShape(std::move(physEntry));
                                } else if (sec.SectionName == kWaterLakePassiveSection || sec.SectionName == kWaterOceanPassiveSection) {
                                    std::string payloadHex, payloadText;
                                    for (const auto& line : sec.Lines) {
                                        std::string k, v;
                                        if (CodecYaml::TrySplitKeyValue(line, k, v) && k == "Payload") {
                                            payloadHex = v;
                                            break;
                                        }
                                    }
                                    if (payloadHex.empty() || !TerrainCooker::HexDecode(payloadHex, payloadText)) continue;
                                    SHA256Digest productKey{};
                                    std::string derivedPath;
                                    std::function<bool(std::vector<uint8_t>&, std::string&)> produceWater;
                                    if (sec.SectionName == kWaterLakePassiveSection) {
                                        ParsedPassiveLakeWater parsedLake{};
                                        if (!WaterCooker::ParsePassiveLakePayload(payloadText, parsedLake)) continue;
                                        productKey = WaterCooker::ComputeLakeWaterProductKey(
                                            sceneUuid, entUuid, parsedLake, profileHash);
                                        derivedPath = "derived/water/lake_" + productKey.ToHex().substr(0, 16) + ".kitewater";
                                        produceWater = [parsedLake, productKey](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                                            WaterCookResult wr{};
                                            if (!WaterCooker::CookLakeWaterBinary(parsedLake, productKey, wr)) {
                                                outErr = wr.ErrorMessage;
                                                return false;
                                            }
                                            outBytes = std::move(wr.CookedBytes);
                                            return true;
                                        };
                                    } else {
                                        ParsedPassiveOceanWater parsedOcean{};
                                        if (!WaterCooker::ParsePassiveOceanPayload(payloadText, parsedOcean)) continue;
                                        productKey = WaterCooker::ComputeOceanWaterProductKey(
                                            sceneUuid, entUuid, parsedOcean, profileHash);
                                        derivedPath = "derived/water/ocean_" + productKey.ToHex().substr(0, 16) + ".kitewater";
                                        produceWater = [parsedOcean, productKey](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                                            WaterCookResult wr{};
                                            if (!WaterCooker::CookOceanWaterBinary(parsedOcean, productKey, wr)) {
                                                outErr = wr.ErrorMessage;
                                                return false;
                                            }
                                            outBytes = std::move(wr.CookedBytes);
                                            return true;
                                        };
                                    }

                                    std::vector<uint8_t> ktdcWater;
                                    std::string cacheErr;
                                    bool waterOk = false;
                                    if (derivedCache) {
                                        bool fromCache = false;
                                        waterOk = derivedCache->GetOrBuild(productKey, "WATR", produceWater, ktdcWater, &fromCache, &cacheErr);
                                        if (waterOk) {
                                            if (fromCache) ++result.DerivedCacheHits;
                                            else ++result.DerivedCacheMisses;
                                        }
                                    } else {
                                        waterOk = produceWater(ktdcWater, cacheErr);
                                    }
                                    if (waterOk && !ktdcWater.empty() && emittedDerivedWaterPaths.insert(derivedPath).second) {
                                        if (!writer.AddData(derivedPath, ktdcWater.data(), ktdcWater.size(),
                                                            UUID(sceneUuid ^ entUuid ^ 0x57415452ull),
                                                            static_cast<uint16_t>(AssetType::Mesh))) {
                                            throw std::runtime_error("Failed to append cooked water data: " + derivedPath);
                                        }
                                        result.TotalAssetsCooked++;
                                    }
                                    }
                                }
                            }
                        }
                    }
                }

                // M35-D2.1: Pre-cook KTDC FOLI containers into DerivedCacheStore ("FOLI") & derived KTPK blobs
                {
                    std::unordered_set<std::string> emittedDerivedFoliagePaths;
                    for (const auto& fileDisk : assetFiles) {
                        if (IsCancelled(settings)) {
                            result.Cancelled = true;
                            result.ErrorMessage = "Cook cancelled";
                            return result;
                        }
                        std::string fExt = PathToUtf8(fileDisk.extension());
                        std::transform(fExt.begin(), fExt.end(), fExt.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        if (fExt != ".kitefoliagecells") continue;

                        std::error_code relEc;
                        const auto relFile = std::filesystem::relative(fileDisk, assetDir, relEc);
                        if (relEc) continue;
                        const std::string normFile = NormalizeCookRef(PathToUtf8(relFile));
                        if (editorOnlySet.count(normFile) && !requiredRuntimeSet.count(normFile)) continue;

                        bool hashOk = false;
                        const SHA256Digest srcHash = SHA256Hasher::ComputeFile(fileDisk, &hashOk);
                        if (!hashOk) continue;
                        std::uint64_t folUuid = 0u;
                        FileSystem::ReadFileIdentity(fileDisk, folUuid);
                        const SHA256Digest productKey = FoliageCooker::ComputeFoliageProductKey(
                            folUuid, normFile, srcHash, profileHash);
                        const std::string derivedPath = "derived/foliage/foliage_" + productKey.ToHex().substr(0, 16) + ".kitefoliagecells";

                        std::vector<uint8_t> ktdcFoli;
                        std::string cacheErr;
                        auto produceFoliageCook = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                            const auto rawFoliage = FileSystem::ReadBinaryFile(fileDisk);
                            ParsedFoliageKtdc parsedFoli{};
                            if (!FoliageCooker::ParseFoliageKtdc(rawFoliage, parsedFoli, &outErr)) {
                                return false;
                            }
                            FoliageCookResult folRes{};
                            if (!FoliageCooker::CookFoliageKtdcBinary(parsedFoli, productKey, folRes)) {
                                outErr = folRes.ErrorMessage;
                                return false;
                            }
                            outBytes = std::move(folRes.CookedBytes);
                            return true;
                        };

                        bool folOk = false;
                        if (derivedCache) {
                            bool fromCache = false;
                            folOk = derivedCache->GetOrBuild(productKey, "FOLI", produceFoliageCook, ktdcFoli, &fromCache, &cacheErr);
                            if (folOk) {
                                if (fromCache) ++result.DerivedCacheHits;
                                else ++result.DerivedCacheMisses;
                            } else {
                                KITE_WARN("ProjectCooker: Skipping foliage derived cook for '{0}': {1}", normFile, cacheErr);
                            }
                        } else {
                            folOk = produceFoliageCook(ktdcFoli, cacheErr);
                        }

                        if (folOk && !ktdcFoli.empty() && emittedDerivedFoliagePaths.insert(derivedPath).second) {
                            if (!writer.AddData(derivedPath, ktdcFoli.data(), ktdcFoli.size(),
                                                UUID(folUuid), static_cast<uint16_t>(AssetType::None))) {
                                throw std::runtime_error("Failed to append cooked foliage derived cells: " + derivedPath);
                            }
                            result.TotalAssetsCooked++;
                        }
                    }

                    // M45-D1.1: Auto-bake octahedral impostors for multi-LOD FoliageSpecies (.kiteasset) missing impostor atlases
                    std::unordered_set<std::string> emittedDerivedImpostorPaths;
                    for (const auto& fileDisk : assetFiles) {
                        if (IsCancelled(settings)) {
                            result.Cancelled = true;
                            result.ErrorMessage = "Cook cancelled";
                            return result;
                        }
                        std::string fExt = PathToUtf8(fileDisk.extension());
                        std::transform(fExt.begin(), fExt.end(), fExt.begin(), [](unsigned char c) {
                            return static_cast<char>(std::tolower(c));
                        });
                        const bool isSpeciesFile =
                            (fExt == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(fileDisk) == AssetKind::FoliageSpecies);
                        if (!isSpeciesFile) continue;

                        FoliageSpeciesAsset sp{};
                        if (!FoliageSpeciesAsset::Load(fileDisk, sp)) continue;
                        if (sp.LODCount < 3u) continue;
                        const bool missingPath =
                            sp.ImpostorAlbedoPath.empty() ||
                            sp.ImpostorNormalPath.empty() ||
                            sp.ImpostorDepthPath.empty();
                        if (!missingPath) continue;

                        std::string safeId = sp.SpeciesId.empty() ? sp.Name : sp.SpeciesId;
                        for (char& ch : safeId) {
                            if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_' && ch != '-') {
                                ch = '_';
                            }
                        }
                        if (safeId.empty()) safeId = "species";

                        std::string meshResolved;
                        if (!sp.MeshPaths[0].empty()) {
                            std::error_code mEc;
                            const auto relM = assetDir / PathFromUtf8(sp.MeshPaths[0]);
                            if (std::filesystem::is_regular_file(relM, mEc)) {
                                meshResolved = PathToUtf8(relM);
                            } else {
                                meshResolved = sp.MeshPaths[0];
                            }
                        }
                        std::string matResolved;
                        if (!sp.MaterialPath.empty()) {
                            std::error_code matEc;
                            const auto relMat = assetDir / PathFromUtf8(sp.MaterialPath);
                            if (std::filesystem::is_regular_file(relMat, matEc)) {
                                matResolved = PathToUtf8(relMat);
                            } else {
                                matResolved = sp.MaterialPath;
                            }
                        }

                        std::uint64_t spUuid = 0u;
                        FileSystem::ReadFileIdentity(fileDisk, spUuid);
                        FoliageImpostorBakeRequest impReq{};
                        impReq.SpeciesId = safeId;
                        impReq.MeshPath = meshResolved;
                        impReq.MaterialPath = matResolved;
                        impReq.TileResolution = 64u;
                        impReq.GridSize = 8u;
                        impReq.Profile = activeProfile;
                        impReq.SourceUUID = spUuid;

                        const FoliageImpostorBakeResult impRes = FoliageImpostorBaker::BakeToMemory(impReq);
                        if (!impRes.Success) continue;

                        const std::string baseImp = "derived/foliage/impostors/" + safeId;
                        const std::array<std::pair<std::string, const std::vector<uint8_t>*>, 3> impPayloads = {{
                            { baseImp + "_albedo.kitetex", &impRes.AlbedoKiteTex },
                            { baseImp + "_normal.kitetex", &impRes.NormalKiteTex },
                            { baseImp + "_depth.kitetex", &impRes.DepthKiteTex }
                        }};
                        for (const auto& [derivedImpPath, bytesPtr] : impPayloads) {
                            if (!bytesPtr->empty() && emittedDerivedImpostorPaths.insert(derivedImpPath).second) {
                                if (!writer.AddData(derivedImpPath, bytesPtr->data(), bytesPtr->size(),
                                                    UUID(spUuid), static_cast<uint16_t>(AssetType::Texture))) {
                                    throw std::runtime_error("Failed to append auto-baked impostor atlas: " + derivedImpPath);
                                }
                                result.TotalAssetsCooked++;
                            }
                        }
                    }
                }

                if (settings.CookNavMeshes) {
                    std::unordered_set<std::string> emittedNavPaths;
                    for (const auto& sceneDisk : assetFiles) {
                        if (IsCancelled(settings)) {
                            result.Cancelled = true;
                            result.ErrorMessage = "Cook cancelled";
                            return result;
                        }
                        std::string sExt = PathToUtf8(sceneDisk.extension());
                        std::transform(sExt.begin(), sExt.end(), sExt.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        if (sExt != ".kitescene") {
                            continue;
                        }
                        const auto sceneRel = std::filesystem::relative(sceneDisk, assetDir, ec);
                        if (ec) {
                            ec.clear();
                            continue;
                        }
                        const std::string sceneNormVirt = NormalizeCookRef(PathToUtf8(sceneRel));
                        if (editorOnlySet.count(sceneNormVirt) && !requiredRuntimeSet.count(sceneNormVirt)) {
                            continue;
                        }

                        ExtractedSceneNavigation extractedNav;
                        std::string navExtErr;
                        if (!NavigationGeometryAdapter::ExtractFromSceneFile(sceneDisk, extractedNav, &navExtErr) ||
                            extractedNav.Volumes.empty()) {
                            continue;
                        }

                        std::uint64_t sceneUuid = 0;
                        FileSystem::ReadFileIdentity(sceneDisk, sceneUuid);

                        for (const auto& vol : extractedNav.Volumes) {
                            if (IsCancelled(settings)) {
                                result.Cancelled = true;
                                result.ErrorMessage = "Cook cancelled";
                                return result;
                            }

                            auto cleanPackageRelPath = [](std::string p) -> std::string {
                                for (char& ch : p) {
                                    if (ch == '\\') ch = '/';
                                }
                                while (p.rfind("./", 0) == 0) p.erase(0, 2);
                                while (!p.empty() && p.front() == '/') p.erase(0, 1);
                                if (p.size() >= 7u) {
                                    std::string head = p.substr(0, 7u);
                                    std::transform(head.begin(), head.end(), head.begin(), [](unsigned char c) {
                                        return static_cast<char>(std::tolower(c));
                                    });
                                    if (head == "assets/") p.erase(0, 7u);
                                }
                                return p;
                            };

                            std::string navVirtPath = !vol.BakedAssetPath.empty()
                                ? cleanPackageRelPath(vol.BakedAssetPath)
                                : ("derived/nav/" + std::to_string(vol.VolumeEntityUUID) + ".kitenav");
                            if (navVirtPath.empty()) {
                                navVirtPath = "derived/nav/" + std::to_string(vol.VolumeEntityUUID) + ".kitenav";
                            }
                            const std::string navNormKey = NormalizeCookRef(navVirtPath);
                            if (!emittedNavPaths.insert(navNormKey).second || packagedNormPaths.count(navNormKey)) {
                                continue;
                            }

                            std::vector<uint8_t> navKtdcBytes;
                            bool usedPrebakedExternal = false;

                            if (extractedNav.HasTerrainPluginComponents && !vol.BakedAssetPath.empty()) {
                                std::filesystem::path prebakedDisk = assetDir / PathFromUtf8(vol.BakedAssetPath);
                                if (!std::filesystem::is_regular_file(prebakedDisk, ec)) {
                                    ec.clear();
                                    prebakedDisk = sceneDisk.parent_path() / PathFromUtf8(vol.BakedAssetPath);
                                }
                                if (!std::filesystem::is_regular_file(prebakedDisk, ec)) {
                                    ec.clear();
                                    prebakedDisk = FileSystem::ResolveAssetPath(PathFromUtf8(vol.BakedAssetPath));
                                }
                                if (std::filesystem::is_regular_file(prebakedDisk, ec)) {
                                    std::vector<uint8_t> prebakedBytes = FileSystem::ReadBinaryFile(prebakedDisk);
                                    std::string valErr;
                                    if (!prebakedBytes.empty() &&
                                        NavigationCooker::ValidatePrebakedNavMesh(prebakedBytes, vol, true, &valErr)) {
                                        navKtdcBytes = std::move(prebakedBytes);
                                        usedPrebakedExternal = true;
                                    }
                                }
                            }

                            if (!usedPrebakedExternal) {
                                const SHA256Digest productKey = NavigationCooker::ComputeNavMeshProductKey(
                                    sceneUuid,
                                    vol.VolumeEntityUUID,
                                    sceneNormVirt,
                                    vol.Geometry.SceneGeometryHash,
                                    vol.Geometry.ConfigAndLinksHash,
                                    profileHash);

                                std::string cacheErr;
                                auto produceNav = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                                    const NavMeshCookResult cookRes = NavigationCooker::CookVolumeToKTDC(vol, &productKey);
                                    if (!cookRes.Succeeded) {
                                        outErr = cookRes.ErrorMessage;
                                        return false;
                                    }
                                    outBytes = std::move(cookRes.CookedBytes);
                                    return true;
                                };

                                if (derivedCache) {
                                    bool fromCache = false;
                                    if (!derivedCache->GetOrBuild(productKey, "NAVM", produceNav, navKtdcBytes, &fromCache, &cacheErr)) {
                                        KITE_WARN("ProjectCooker: Skipping NavMesh cook for volume {} in '{}': {}",
                                                  vol.VolumeEntityUUID, sceneNormVirt, cacheErr);
                                        continue;
                                    }
                                    if (fromCache) ++result.DerivedCacheHits;
                                    else ++result.DerivedCacheMisses;
                                } else {
                                    if (!produceNav(navKtdcBytes, cacheErr)) {
                                        KITE_WARN("ProjectCooker: Skipping NavMesh cook for volume {} in '{}': {}",
                                                  vol.VolumeEntityUUID, sceneNormVirt, cacheErr);
                                        continue;
                                    }
                                }
                            }

                            const UUID navUuid = (vol.BakedAssetUUID != 0ull)
                                ? UUID(vol.BakedAssetUUID)
                                : UUID(vol.VolumeEntityUUID);
                            if (!writer.AddData(navVirtPath, navKtdcBytes.data(), navKtdcBytes.size(),
                                                navUuid, static_cast<uint16_t>(AssetType::NavMesh))) {
                                throw std::runtime_error("Failed to append cooked NavMesh: " + navVirtPath);
                            }
                            packagedNormPaths.insert(navNormKey);
                            result.TotalAssetsCooked++;
                            result.NavMeshesCooked++;
                        }
                    }
                }

                if (!cookManifest.IsEmpty()) {
                    std::string manifestText;
                    cookManifest.Serialize(manifestText);
                    if (!writer.AddData(CookManifest::CanonicalPackagePath, manifestText.data(), manifestText.size())) {
                        throw std::runtime_error("Failed to append derived CookManifest");
                    }
                    result.TotalAssetsCooked++;
                }
            }

            // 3. Engine Resources & Shaders + Unified Prewarm (.kiteshader)
            std::filesystem::path resolvedShaderDir;
            if (settings.IncludeShaders) {
                if (IsCancelled(settings)) {
                    result.Cancelled = true;
                    result.ErrorMessage = "Cook cancelled";
                    return result;
                }
                static const std::vector<std::filesystem::path> shaderSearchRoots = {
                    "Engine/Resources/Shaders",
                    "Engine/Resources/shaders",
                    "../../Engine/Resources/Shaders",
                    "../../../Engine/Resources/Shaders",
                    "Resources/Shaders",
                    "Resources/shaders"
                };

                std::filesystem::path shaderDir = settings.ShaderDirectory;
                if (!shaderDir.empty() && !std::filesystem::is_directory(shaderDir)) throw std::runtime_error("Product shader directory is missing");
                for (const auto& root : shaderSearchRoots) {
                    if (!shaderDir.empty()) break;
                    if (std::filesystem::exists(root)) {
                        shaderDir = root;
                        break;
                    }
                }
                resolvedShaderDir = shaderDir;

                if (!shaderDir.empty()) {
                    KITE_INFO("ProjectCooker: Packaging engine shaders from '{0}'", PathToUtf8(shaderDir));
                    for (const auto& entry : std::filesystem::directory_iterator(shaderDir)) {
                        if (IsCancelled(settings)) {
                            result.Cancelled = true;
                            result.ErrorMessage = "Cook cancelled";
                            return result;
                        }
                        if (entry.is_regular_file()) {
                            std::string virtPath = "shaders/" + PathToUtf8(entry.path().filename());
                            if (!writer.AddFile(virtPath, entry.path())) throw std::runtime_error("Failed to append required package input");
                            result.TotalAssetsCooked++;
                        }
                    }
                }

                if (settings.PrewarmShaders) {
                    if (progressCb) {
                        progressCb("Prewarming shaders...", 0.84f);
                    }
                    ShaderPrewarmRequest prewarmReq;
                    prewarmReq.ShaderDirectory = resolvedShaderDir;
                    prewarmReq.AssetDirectory = assetDir;
                    prewarmReq.TargetBackends = settings.TargetBackends;
                    prewarmReq.MaterialGraphAssets = prewarmMaterialGraphs;
                    prewarmReq.MaterialInstanceAssets = prewarmMaterialInstances;
                    prewarmReq.ParticleEmitterAssets = prewarmParticleEmitters;
                    prewarmReq.CustomShaderAssets = prewarmCustomShaders;
                    prewarmReq.IncludeEngineShaders = !resolvedShaderDir.empty();
                    prewarmReq.StrictEngineInventory = false;
                    prewarmReq.DerivedCache = derivedCache.get();
                    prewarmReq.ProfileHash = profileHash;
                    prewarmReq.CancelFlag = settings.CancelFlag;

                    const ShaderPrewarmResult prewarmRes = ShaderPrewarmer::Prewarm(prewarmReq);
                    if (prewarmRes.Cancelled) {
                        result.Cancelled = true;
                        result.ErrorMessage = prewarmRes.ErrorMessage.empty() ? "Cook cancelled" : prewarmRes.ErrorMessage;
                        return result;
                    }
                    if (!prewarmRes.Success) {
                        result.ErrorMessage = prewarmRes.ErrorMessage;
                        return result;
                    }
                    result.DerivedCacheHits += prewarmRes.CacheHits;
                    result.DerivedCacheMisses += prewarmRes.CacheMisses;
                    for (const auto& artifact : prewarmRes.Artifacts) {
                        if (!writer.AddData(artifact.VirtualPath, artifact.Bytes.data(), artifact.Bytes.size())) {
                            throw std::runtime_error("Failed to append prewarmed shader: " + artifact.VirtualPath);
                        }
                        result.TotalAssetsCooked++;
                        result.ShadersPrewarmed++;
                    }
                    KITE_INFO("ProjectCooker: Prewarmed {0} .kiteshader artifact(s) for backends '{1}' (cache hits={2}, misses={3})",
                        result.ShadersPrewarmed, settings.TargetBackends, prewarmRes.CacheHits, prewarmRes.CacheMisses);
                }
            }

            // 4. Finalize Monolithic Package Archive
            if (progressCb) {
                progressCb("Finalizing package archive...", 0.88f);
            }
            if (!writer.Finish()) {
                result.ErrorMessage = "Failed writing final package archive: " + PathToUtf8(pkgPath);
                KITE_ERROR("ProjectCooker: {0}", result.ErrorMessage);
                return result;
            }
            std::filesystem::remove_all(outputDir / ".cook-cache");

            result.PackageSizeBytes = std::filesystem::file_size(pkgPath, ec);
            result.Success = true;

            KITE_INFO("ProjectCooker: Package archive '{0}' created ({1} assets, {2} KB)",
                settings.PackageName, result.TotalAssetsCooked, result.PackageSizeBytes / 1024);

            // 5. Copy Standalone Executables & DLLs (omit DXC & loose Resources in Shipping)
            if (settings.CopyExecutables) {
                const auto companionDir = !settings.ExecutableDirectory.empty()
                    ? settings.ExecutableDirectory
                    : (!runtimeExe.empty() ? runtimeExe.parent_path() : std::filesystem::path{});
                if (settings.Profile == CookProfile::Shipping) {
                    for (const auto* companion : {"KiteRuntimeHost.dll", "KiteRuntime.build.receipt"}) {
                        if (companionDir.empty()) continue;
                        const auto source = companionDir / companion;
                        if (!std::filesystem::exists(source, ec)) continue;
                        std::filesystem::copy(source, outputDir / companion,
                            std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
                    }
                } else {
                    for (const auto* companion : {"KiteRuntimeHost.dll", "dxcompiler.dll", "dxil.dll", "Resources", "KiteRuntime.build.receipt"}) {
                        if (companionDir.empty()) continue;
                        const auto source = companionDir / companion;
                        if (!std::filesystem::exists(source, ec)) continue;
                        std::filesystem::copy(source, outputDir / companion,
                            std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
                    }
                }
                if (!runtimeExe.empty()) {
                    auto targetExe = outputDir / "KiteRuntime.exe";
                    std::filesystem::copy_file(runtimeExe, targetExe, std::filesystem::copy_options::overwrite_existing, ec);
                    if (!ec) {
                        result.RuntimeCopied = true;
                        KITE_INFO("ProjectCooker: Bundled standalone player '{0}' (from '{1}')", PathToUtf8(targetExe), PathToUtf8(runtimeExe));
                    } else {
                        result.Success = false;
                        result.ErrorMessage = "Failed to copy standalone player: " + ec.message();
                        return result;
                    }
                } else {
                    KITE_WARN("ProjectCooker: KiteRuntime.exe not found in search paths. Standalone player was not copied.");
                }

                if (!scriptsDll.empty()) {
                    auto targetDll = outputDir / "KiteScripts.dll";
                    std::filesystem::copy_file(scriptsDll, targetDll, std::filesystem::copy_options::overwrite_existing, ec);
                    if (!ec) {
                        result.ScriptsCopied = true;
                        KITE_INFO("ProjectCooker: Bundled scripts module '{0}' (from '{1}')", PathToUtf8(targetDll), PathToUtf8(scriptsDll));
                    } else {
                        result.Success = false;
                        result.ErrorMessage = "Failed to copy scripts module: " + ec.message();
                        return result;
                    }
                }
            }

            return result;
        }

        std::string JsonEscape(std::string_view text) {
            std::string out;
            out.reserve(text.size() + 8);
            for (unsigned char c : text) {
                switch (c) {
                    case '"': out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (c < 0x20) {
                            std::ostringstream hex;
                            hex << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<unsigned>(c);
                            out += hex.str();
                        } else {
                            out.push_back(static_cast<char>(c));
                        }
                        break;
                }
            }
            return out;
        }

        std::string DefaultToolchainString() {
            std::ostringstream ss;
#if defined(_MSC_VER)
            ss << "MSVC-" << _MSC_VER;
#elif defined(__clang__)
            ss << "Clang-" << __clang_major__ << "." << __clang_minor__;
#elif defined(__GNUC__)
            ss << "GCC-" << __GNUC__ << "." << __GNUC_MINOR__;
#else
            ss << "UnknownCompiler";
#endif
#if defined(_WIN32)
            ss << ";Platform=Windows-x64";
#elif defined(__linux__)
            ss << ";Platform=Linux-x64";
#else
            ss << ";Platform=Unknown";
#endif
#if defined(NDEBUG)
            ss << ";Config=Release";
#else
            ss << ";Config=Debug";
#endif
            return ss.str();
        }

        bool IsAutoMountedPackageName(std::string_view name) {
            return name == "Data.kitepak" || name == "Game.kitepak" || name == "assets.kitepak";
        }

        bool RunStagedRuntimeCheckContent(const std::filesystem::path& stageDir,
                                          const std::filesystem::path& logFilePath,
                                          const CookSettings& settings,
                                          bool& outCancelled,
                                          std::string& outError) {
            outCancelled = false;
#ifdef _WIN32
            const std::filesystem::path runtimeExe = stageDir / "KiteRuntime.exe";
            std::error_code ec;
            if (!std::filesystem::is_regular_file(runtimeExe, ec)) {
                outError = "Staged KiteRuntime.exe is missing for content preflight";
                return false;
            }

            struct TempLogGuard {
                std::filesystem::path Path;
                ~TempLogGuard() {
                    if (!Path.empty()) {
                        std::error_code cleanupEc;
                        std::filesystem::remove(Path, cleanupEc);
                    }
                }
            } logGuard{ logFilePath };

            SECURITY_ATTRIBUTES sa{};
            sa.nLength = sizeof(sa);
            sa.bInheritHandle = TRUE;

            HANDLE logHandle = CreateFileW(
                logFilePath.c_str(),
                GENERIC_WRITE,
                FILE_SHARE_READ,
                &sa,
                CREATE_ALWAYS,
                FILE_ATTRIBUTE_TEMPORARY,
                nullptr);
            if (logHandle == INVALID_HANDLE_VALUE) {
                outError = "Failed creating temporary log file for staged runtime content preflight";
                return false;
            }

            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdOutput = logHandle;
            si.hStdError = logHandle;
            si.hStdInput = nullptr;

            std::wstring cmdLine = L"\"" + runtimeExe.wstring() + L"\" --check-content";
            std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
            cmdBuf.push_back(L'\0');

            PROCESS_INFORMATION pi{};
            const BOOL launched = CreateProcessW(
                runtimeExe.wstring().c_str(),
                cmdBuf.data(),
                nullptr,
                nullptr,
                TRUE,
                CREATE_NO_WINDOW,
                nullptr,
                stageDir.wstring().c_str(),
                &si,
                &pi);
            CloseHandle(logHandle);

            if (!launched) {
                outError = "Failed to launch staged KiteRuntime.exe --check-content (Win32 error " +
                           std::to_string(::GetLastError()) + ")";
                return false;
            }

            struct ProcessGuard {
                PROCESS_INFORMATION Pi{};
                ~ProcessGuard() {
                    if (Pi.hThread) CloseHandle(Pi.hThread);
                    if (Pi.hProcess) CloseHandle(Pi.hProcess);
                }
            } procGuard{ pi };

            const auto startTime = std::chrono::steady_clock::now();
            constexpr auto kTimeout = std::chrono::seconds(60);
            while (true) {
                const DWORD waitRes = WaitForSingleObject(pi.hProcess, 50);
                if (waitRes == WAIT_OBJECT_0) {
                    break;
                }
                if (waitRes == WAIT_FAILED) {
                    TerminateProcess(pi.hProcess, 1);
                    WaitForSingleObject(pi.hProcess, 2000);
                    outError = "WaitForSingleObject failed on staged KiteRuntime.exe --check-content";
                    return false;
                }
                if (IsCancelled(settings)) {
                    TerminateProcess(pi.hProcess, 1);
                    WaitForSingleObject(pi.hProcess, 5000);
                    outCancelled = true;
                    outError = "Cook cancelled during staged runtime validation";
                    return false;
                }
                if (std::chrono::steady_clock::now() - startTime > kTimeout) {
                    TerminateProcess(pi.hProcess, 1);
                    WaitForSingleObject(pi.hProcess, 5000);
                    outError = "Staged KiteRuntime --check-content timed out";
                    return false;
                }
            }

            DWORD exitCode = 1;
            if (!GetExitCodeProcess(pi.hProcess, &exitCode)) {
                outError = "Failed querying staged KiteRuntime --check-content exit code";
                return false;
            }
            if (exitCode != 0) {
                std::string tail;
                std::ifstream logIn(logFilePath, std::ios::binary);
                if (logIn.is_open()) {
                    std::string content((std::istreambuf_iterator<char>(logIn)), std::istreambuf_iterator<char>());
                    if (content.size() > 1024) {
                        content = content.substr(content.size() - 1024);
                    }
                    for (char& c : content) {
                        if (c == '\r' || c == '\n') c = ' ';
                    }
                    tail = content;
                }
                outError = "Staged KiteRuntime --check-content failed (exit " + std::to_string(exitCode) + ")";
                if (!tail.empty()) {
                    outError += ": " + tail;
                }
                return false;
            }
            return true;
#else
            (void)stageDir;
            (void)logFilePath;
            (void)settings;
            (void)outError;
            return true;
#endif
        }

        struct StagedOutputFileEntry {
            std::string RelativePath;
            uint64_t SizeBytes = 0;
            std::string SHA256;
        };

        void WriteExportReceiptJson(const std::filesystem::path& stageDir,
                                    const CookSettings& settings,
                                    const std::string& cookManifestSHA256,
                                    CookResult& result) {
            std::error_code ec;
            const std::filesystem::path stagedPkgPath = stageDir / settings.PackageName;
            bool pkgHashOk = false;
            const SHA256Digest pkgDigest = SHA256Hasher::ComputeFile(stagedPkgPath, &pkgHashOk);
            if (!pkgHashOk) {
                throw std::runtime_error("Cannot hash staged package archive for ExportReceipt.json");
            }
            result.PackageSHA256 = pkgDigest.ToHex();

            std::string projectName;
            int projectSchemaVersion = 0;
            std::string runtimeSnapshot;
            std::string projectSHA256;
            if (!settings.ProjectPath.empty() && std::filesystem::is_regular_file(settings.ProjectPath, ec)) {
                bool projHashOk = false;
                const SHA256Digest projDigest = SHA256Hasher::ComputeFile(settings.ProjectPath, &projHashOk);
                if (projHashOk) {
                    projectSHA256 = projDigest.ToHex();
                }
                auto proj = std::make_shared<Project>();
                ProjectSerializer ser(proj);
                if (ser.Deserialize(settings.ProjectPath)) {
                    projectName = proj->GetConfig().Name;
                    projectSchemaVersion = static_cast<int>(proj->GetConfig().SchemaVersion);
                    runtimeSnapshot = proj->GetConfig().RuntimeSnapshot;
                }
            }

            std::string runtimeExeSHA256;
            if (result.RuntimeCopied && std::filesystem::is_regular_file(stageDir / "KiteRuntime.exe", ec)) {
                bool exeHashOk = false;
                const SHA256Digest exeDigest = SHA256Hasher::ComputeFile(stageDir / "KiteRuntime.exe", &exeHashOk);
                if (exeHashOk) runtimeExeSHA256 = exeDigest.ToHex();
            }

            std::string scriptsDllSHA256;
            if (result.ScriptsCopied && std::filesystem::is_regular_file(stageDir / "KiteScripts.dll", ec)) {
                bool dllHashOk = false;
                const SHA256Digest dllDigest = SHA256Hasher::ComputeFile(stageDir / "KiteScripts.dll", &dllHashOk);
                if (dllHashOk) scriptsDllSHA256 = dllDigest.ToHex();
            }

            std::vector<StagedOutputFileEntry> outputs;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(stageDir)) {
                if (!entry.is_regular_file()) continue;
                std::string rel = PathToUtf8(std::filesystem::relative(entry.path(), stageDir));
                for (char& ch : rel) {
                    if (ch == '\\') ch = '/';
                }
                if (rel == "ExportReceipt.json") continue;
                bool fileHashOk = false;
                const SHA256Digest fileDigest = SHA256Hasher::ComputeFile(entry.path(), &fileHashOk);
                if (!fileHashOk) {
                    throw std::runtime_error("Cannot hash staged export artifact: " + rel);
                }
                StagedOutputFileEntry item;
                item.RelativePath = std::move(rel);
                item.SizeBytes = std::filesystem::file_size(entry.path(), ec);
                item.SHA256 = fileDigest.ToHex();
                outputs.push_back(std::move(item));
            }
            std::sort(outputs.begin(), outputs.end(), [](const StagedOutputFileEntry& a, const StagedOutputFileEntry& b) {
                return a.RelativePath < b.RelativePath;
            });

            const std::string profileStr = (settings.Profile == CookProfile::Shipping) ? "Shipping" : "Development";
            const std::string toolchainStr = settings.ToolchainInfo.empty() ? DefaultToolchainString() : settings.ToolchainInfo;

            std::ostringstream json;
            json << "{\n"
                 << "  \"schemaVersion\": 1,\n"
                 << "  \"profile\": \"" << JsonEscape(profileStr) << "\",\n"
                 << "  \"toolchain\": \"" << JsonEscape(toolchainStr) << "\",\n"
                 << "  \"projectName\": \"" << JsonEscape(projectName) << "\",\n"
                 << "  \"projectSchemaVersion\": " << projectSchemaVersion << ",\n"
                 << "  \"projectSHA256\": \"" << JsonEscape(projectSHA256) << "\",\n"
                 << "  \"runtimeSnapshot\": \"" << JsonEscape(runtimeSnapshot) << "\",\n"
                 << "  \"packageName\": \"" << JsonEscape(settings.PackageName) << "\",\n"
                 << "  \"packageEntryCount\": " << result.PackageEntryCount << ",\n"
                 << "  \"packageSizeBytes\": " << result.PackageSizeBytes << ",\n"
                 << "  \"packageSHA256\": \"" << JsonEscape(result.PackageSHA256) << "\",\n"
                 << "  \"cookManifestSHA256\": \"" << JsonEscape(cookManifestSHA256) << "\",\n"
                 << "  \"runtimeExeSHA256\": \"" << JsonEscape(runtimeExeSHA256) << "\",\n"
                 << "  \"scriptsDllSHA256\": \"" << JsonEscape(scriptsDllSHA256) << "\",\n"
                 << "  \"totalAssetsCooked\": " << result.TotalAssetsCooked << ",\n"
                 << "  \"texturesCooked\": " << result.TexturesCooked << ",\n"
                 << "  \"shadersPrewarmed\": " << result.ShadersPrewarmed << ",\n"
                 << "  \"derivedCacheHits\": " << result.DerivedCacheHits << ",\n"
                 << "  \"derivedCacheMisses\": " << result.DerivedCacheMisses << ",\n"
                 << "  \"verifiedPackageIntegrity\": " << (result.VerifiedPackageIntegrity ? "true" : "false") << ",\n"
                 << "  \"verifiedRuntimeContent\": " << (result.VerifiedRuntimeContent ? "true" : "false") << ",\n"
                 << "  \"outputs\": [\n";
            for (size_t i = 0; i < outputs.size(); ++i) {
                const auto& item = outputs[i];
                json << "    { \"path\": \"" << JsonEscape(item.RelativePath) << "\", "
                     << "\"sizeBytes\": " << item.SizeBytes << ", "
                     << "\"sha256\": \"" << JsonEscape(item.SHA256) << "\" }";
                if (i + 1 < outputs.size()) json << ",";
                json << "\n";
            }
            json << "  ]\n}\n";

            const std::filesystem::path jsonPath = stageDir / "ExportReceipt.json";
            std::ofstream out(jsonPath, std::ios::binary);
            out << json.str();
            out.close();
            if (!out) {
                throw std::runtime_error("Cannot write staged ExportReceipt.json");
            }
        }

    } // namespace

    CookResult ProjectCooker::CookProject(const CookSettings& settings, ProgressCallback progressCb) {
        CookResult result;
        if (IsCancelled(settings)) {
            result.Cancelled = true;
            result.ErrorMessage = "Cook cancelled";
            return result;
        }

        std::filesystem::path stage, backup, output;
        try {
            auto requested = settings.OutputDirectory.empty() ? std::filesystem::path("Export") : settings.OutputDirectory;
            if (requested.is_relative()) {
                requested = (settings.ProjectPath.empty() ? std::filesystem::current_path() : settings.ProjectPath.parent_path()) / requested;
            }
            output = std::filesystem::weakly_canonical(requested);
            const auto overlaps = [](const auto& a, const auto& b) {
                if (a.empty() || b.empty()) return false;
                const auto left = std::filesystem::weakly_canonical(a), right = std::filesystem::weakly_canonical(b);
                const auto within = [](const auto& child, const auto& parent) {
                    const auto rel = child.lexically_relative(parent);
                    return !rel.empty() && *rel.begin() != "..";
                };
                return within(left, right) || within(right, left);
            };
            const auto assets = settings.AssetDirectory.empty() ? FileSystem::GetAssetDirectory() : settings.AssetDirectory;
            if (output == output.root_path() || output.filename().empty() || overlaps(output, assets) ||
                (!settings.ExecutableDirectory.empty() && overlaps(output, settings.ExecutableDirectory)) ||
                (!settings.ProjectPath.empty() && overlaps(output, settings.ProjectPath))) {
                result.ErrorMessage = "Export output overlaps a protected product input";
                return result;
            }
            if (settings.PackageName.empty() || std::filesystem::path(settings.PackageName).filename() != settings.PackageName) {
                result.ErrorMessage = "Package name must be a filename";
                return result;
            }
            const bool hasOwnedReceipt = std::filesystem::is_regular_file(output / "KiteExport.receipt") ||
                                         std::filesystem::is_regular_file(output / "ExportReceipt.json");
            if (std::filesystem::exists(output) && (!std::filesystem::is_directory(output) ||
                (!std::filesystem::is_empty(output) && !hasOwnedReceipt))) {
                result.ErrorMessage = "Export output contains files not owned by an earlier export";
                return result;
            }
            std::filesystem::create_directories(output.parent_path());
#ifdef _WIN32
            struct OutputLock {
                HANDLE File = INVALID_HANDLE_VALUE;
                ~OutputLock() { if (File != INVALID_HANDLE_VALUE) CloseHandle(File); }
            } lock;
            const auto lockPath = output.parent_path() / (output.filename().wstring() + L".export.lock");
            lock.File = CreateFileW(lockPath.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr,
                CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (lock.File == INVALID_HANDLE_VALUE) {
                result.ErrorMessage = "Another export owns this output directory";
                return result;
            }
#endif
            const auto suffix = std::to_string(static_cast<std::uint64_t>(UUID()));
            stage = output.parent_path() / (output.filename().wstring() + L".staging-" + std::filesystem::path(suffix).wstring());
            backup = output.parent_path() / (output.filename().wstring() + L".previous-" + std::filesystem::path(suffix).wstring());
            auto staged = settings;
            staged.OutputDirectory = stage;
            result = CookInto(staged, progressCb);
            if (!result.Success) {
                std::error_code cleanup;
                std::filesystem::remove_all(stage, cleanup);
                return result;
            }
            if (IsCancelled(settings)) {
                result.Success = false;
                result.Cancelled = true;
                result.ErrorMessage = "Cook cancelled";
                std::error_code cleanup;
                std::filesystem::remove_all(stage, cleanup);
                return result;
            }

            std::string cookManifestSHA256;
            const std::filesystem::path stagedPkgPath = stage / settings.PackageName;
            {
                if (progressCb) {
                    progressCb("Verifying package integrity...", 0.90f);
                }
                Package pkg;
                std::string pkgErr;
                if (!pkg.Open(stagedPkgPath, &pkgErr)) {
                    result.Success = false;
                    result.ErrorMessage = "Staged package failed to open: " + pkgErr;
                    std::error_code cleanup;
                    std::filesystem::remove_all(stage, cleanup);
                    return result;
                }
                result.PackageEntryCount = pkg.GetEntryCount();
                if (settings.VerifyStagedPackageIntegrity) {
                    std::string verifyErr;
                    if (!pkg.VerifyIntegrity(&verifyErr)) {
                        pkg.Close();
                        result.Success = false;
                        result.ErrorMessage = "Staged package integrity verification failed: " + verifyErr;
                        std::error_code cleanup;
                        std::filesystem::remove_all(stage, cleanup);
                        return result;
                    }
                    result.VerifiedPackageIntegrity = true;
                }
                if (pkg.HasEntry(CookManifest::CanonicalPackagePath)) {
                    const std::vector<uint8_t> manifestBytes = pkg.ReadEntry(CookManifest::CanonicalPackagePath);
                    if (!manifestBytes.empty()) {
                        cookManifestSHA256 = SHA256Hasher::Compute(manifestBytes.data(), manifestBytes.size()).ToHex();
                    }
                }
                pkg.Close();
            }

            if (IsCancelled(settings)) {
                result.Success = false;
                result.Cancelled = true;
                result.ErrorMessage = "Cook cancelled";
                std::error_code cleanup;
                std::filesystem::remove_all(stage, cleanup);
                return result;
            }

            if (settings.CopyExecutables && result.RuntimeCopied &&
                settings.VerifyStagedRuntimeContent && IsAutoMountedPackageName(settings.PackageName)) {
                if (progressCb) {
                    progressCb("Validating staged runtime content...", 0.94f);
                }
                const auto checkLogPath = output.parent_path() /
                    (output.filename().wstring() + L".check-" + std::filesystem::path(suffix).wstring() + L".log");
                bool checkCancelled = false;
                std::string checkErr;
                if (!RunStagedRuntimeCheckContent(stage, checkLogPath, settings, checkCancelled, checkErr)) {
                    result.Success = false;
                    result.Cancelled = checkCancelled;
                    result.ErrorMessage = checkErr;
                    std::error_code cleanup;
                    std::filesystem::remove_all(stage, cleanup);
                    return result;
                }
                result.VerifiedRuntimeContent = true;
            }

            if (IsCancelled(settings)) {
                result.Success = false;
                result.Cancelled = true;
                result.ErrorMessage = "Cook cancelled";
                std::error_code cleanup;
                std::filesystem::remove_all(stage, cleanup);
                return result;
            }

            if (settings.Preflight && !settings.Preflight(result.ErrorMessage)) {
                result.Success = false;
                std::error_code cleanup;
                std::filesystem::remove_all(stage, cleanup);
                return result;
            }

            if (progressCb) {
                progressCb("Writing export receipt...", 0.97f);
            }
            std::ofstream marker(stage / "KiteExport.receipt", std::ios::binary);
            marker << "schema=1\npackage=" << settings.PackageName << '\n';
            marker.close();
            if (!marker) throw std::runtime_error("Cannot finish export receipt");

            WriteExportReceiptJson(stage, settings, cookManifestSHA256, result);

            if (IsCancelled(settings)) {
                result.Success = false;
                result.Cancelled = true;
                result.ErrorMessage = "Cook cancelled";
                std::error_code cleanup;
                std::filesystem::remove_all(stage, cleanup);
                return result;
            }

            if (std::filesystem::exists(output)) std::filesystem::rename(output, backup);
            try {
                std::filesystem::rename(stage, output);
            } catch (...) {
                if (std::filesystem::exists(backup)) std::filesystem::rename(backup, output);
                throw;
            }
            std::error_code cleanup;
            std::filesystem::remove_all(backup, cleanup);
            result.PackagePath = output / settings.PackageName;
            result.ReceiptPath = output / "ExportReceipt.json";
            if (progressCb) {
                progressCb("Export complete", 1.0f);
            }
        } catch (const std::exception& exception) {
            result.Success = false;
            result.ErrorMessage = exception.what();
            std::error_code cleanup;
            if (!stage.empty()) std::filesystem::remove_all(stage, cleanup);
        }
        return result;
    }

    CookResult ProjectCooker::PackProject(const CookSettings& settings, ProgressCallback progressCb) {
        return CookProject(settings, std::move(progressCb));
    }

}
