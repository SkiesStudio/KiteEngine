#include <Axle/ProjectCooker.hpp>
#include <Axle/AssetLinter.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/AssetSerializer.hpp>
#include <Axle/AssetTypes.hpp>
#include <Axle/CookGraph.hpp>
#include <Axle/CookManifest.hpp>
#include <Axle/CookedTexture.hpp>
#include <Axle/CryptoHash.hpp>
#include <Axle/DerivedCacheStore.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/Path.hpp>
#include <Axle/Project.hpp>
#include <Axle/ProjectSerializer.hpp>
#include <Axle/SectionedBinaryContainer.hpp>
#include <Axle/ShaderPrewarmer.hpp>
#include <Axle/TextureCooker.hpp>
#include <Axle/TextureDescriptor.hpp>
#include <Axle/UUID.hpp>
#include <Axle/VFXAssetCodec.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Axle {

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
                    if (extension != ".axlescene" && extension != ".axle" && extension != ".axleasset") continue;
                    const auto text = FileSystem::ReadTextFile(entry.path());
                    if (text.find("AxlePlugin_") == std::string::npos) continue;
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
                runtimeExe = resolveExecutable("AxleRuntime.exe");
                if (settings.RequireScriptsDll) scriptsDll = resolveExecutable("AxleScripts.dll");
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
                AXLE_ERROR("ProjectCooker: {0}", result.ErrorMessage);
                return result;
            }

            std::filesystem::path pkgPath = outputDir / settings.PackageName;
            result.PackagePath = pkgPath;

            PackageWriter writer;
            if (!writer.Begin(pkgPath)) {
                result.ErrorMessage = "Failed to begin package at " + PathToUtf8(pkgPath);
                AXLE_ERROR("ProjectCooker: {0}", result.ErrorMessage);
                return result;
            }

            AXLE_INFO("ProjectCooker: Starting project cooking pipeline -> '{0}'", PathToUtf8(pkgPath));

            // 1. Project Configuration File
            std::filesystem::path projFile = settings.ProjectPath;
            if (projFile.empty() || !std::filesystem::exists(projFile)) {
                static const std::vector<std::filesystem::path> candidates = {
                    "Sandbox.axleproj",
                    "Project.axleproj",
                    FileSystem::ResolveAssetPath("Sandbox.axleproj")
                };
                for (const auto& c : candidates) {
                    if (std::filesystem::exists(c)) {
                        projFile = c;
                        break;
                    }
                }
            }

            if (!projFile.empty() && std::filesystem::exists(projFile)) {
                if (!writer.AddFile("Project.axleproj", projFile)) throw std::runtime_error("Failed to append required package input");
                if (PathToUtf8(projFile.filename()) != "Project.axleproj") {
                    if (!writer.AddFile(PathToUtf8(projFile.filename()), projFile)) throw std::runtime_error("Failed to append required package input");
                }
                result.TotalAssetsCooked++;
                AXLE_INFO("ProjectCooker: Bundled project configuration '{0}'", PathToUtf8(projFile.filename()));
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
            std::vector<std::filesystem::path> prewarmParticleEmitters;
            std::vector<std::filesystem::path> prewarmCustomShaders;

            // 2. Asset Directory Traversal
            const auto& assetDir = effectiveAssets;
            std::vector<std::filesystem::path> assetFiles;
            if (std::filesystem::exists(assetDir)) {
                AXLE_INFO("ProjectCooker: Scanning asset directory '{0}'", PathToUtf8(assetDir));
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
                        default: return {};
                    }
                };

                CookGraph discoveredGraph;
                if (settings.CookTextures && !projFile.empty() && std::filesystem::is_regular_file(projFile, ec)) {
                    CookSnapshot discSnap;
                    CookGraphBuildOptions gOpts;
                    gOpts.EnginePluginRoot = settings.EnginePluginRoot;
                    gOpts.ValidateScriptSymbols = false;
                    CookGraphBuilder::BuildFromProject(projFile, discSnap, discoveredGraph, gOpts);
                }

                CookManifest cookManifest;
                std::unordered_set<std::string> emittedDerivedTexPaths;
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
                    const std::string derivedPath = "derived/tex/" + hex16 + ".axletex";

                    std::vector<uint8_t> axdcBytes;
                    TextureCookResult produced;
                    std::string cacheErr;
                    auto produceTex = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                        const std::vector<uint8_t> raw = FileSystem::ReadBinaryFile(srcDiskPath);
                        if (raw.empty()) {
                            outErr = "TEXTURE_READ: empty or unreadable image '" + PathToUtf8(srcDiskPath) + "'";
                            return false;
                        }
                        produced = TextureCooker::CookImageBytes(raw, req, &srcHash);
                        if (!produced.Success) {
                            outErr = produced.ErrorMessage;
                            return false;
                        }
                        outBytes = std::move(produced.AxleTexBytes);
                        return true;
                    };

                    if (derivedCache) {
                        bool fromCache = false;
                        if (!derivedCache->GetOrBuild(productKey, "TEX2", produceTex, axdcBytes, &fromCache, &cacheErr)) {
                            throw std::runtime_error(cacheErr.empty() ? ("Failed texture cook: " + req.AuthoredRef) : cacheErr);
                        }
                        if (fromCache) ++result.DerivedCacheHits;
                        else ++result.DerivedCacheMisses;
                    } else {
                        if (!produceTex(axdcBytes, cacheErr)) {
                            throw std::runtime_error(cacheErr);
                        }
                    }

                    CookManifestEntry entry;
                    entry.AuthoredRef = req.AuthoredRef;
                    entry.UsageTag = req.UsageTag;
                    entry.DerivedPath = derivedPath;
                    entry.SourceRevision = ImageContentRevision(axdcBytes);

                    if (produced.Success) {
                        entry.PixelFormat = CookedPixelFormatToString(produced.PixelFormat);
                        entry.Width = produced.Width;
                        entry.Height = produced.Height;
                        entry.MipCount = produced.MipCount;
                    } else {
                        SectionedBinaryReader reader;
                        std::span<const uint8_t> metaSpan;
                        AxleTextureMetaHeaderV1 hdr{};
                        if (reader.Parse(axdcBytes, "TEX2") &&
                            reader.ReadSection("META", CookedTextureCodec::SchemaVersion, metaSpan) == SectionedBinaryReader::SectionReadStatus::Ok &&
                            metaSpan.size() >= sizeof(AxleTextureMetaHeaderV1)) {
                            std::memcpy(&hdr, metaSpan.data(), sizeof(AxleTextureMetaHeaderV1));
                            entry.PixelFormat = CookedPixelFormatToString(static_cast<CookedPixelFormat>(hdr.Format));
                            entry.Width = hdr.Width;
                            entry.Height = hdr.Height;
                            entry.MipCount = hdr.MipCount;
                        }
                    }

                    if (emittedDerivedTexPaths.insert(derivedPath).second) {
                        if (!writer.AddData(derivedPath, axdcBytes.data(), axdcBytes.size(),
                                            UUID(req.SourceUUID), static_cast<uint16_t>(AssetType::Texture))) {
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

                for (const auto& path : assetFiles) {
                    if (IsCancelled(settings)) {
                        result.Cancelled = true;
                        result.ErrorMessage = "Cook cancelled";
                        return result;
                    }
                    std::string ext = PathToUtf8(path.extension());
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ext != ".axleasset") continue;

                    AssetDependencyClosure closure;
                    if (settings.InspectAssetDependencies) {
                        std::string inspectErr;
                        if (!settings.InspectAssetDependencies(path, closure, inspectErr)) {
                            result.ErrorMessage = PathToUtf8(path) + ": " + (inspectErr.empty() ? "Dependency inspection failed" : inspectErr);
                            AXLE_ERROR("ProjectCooker: {0}", result.ErrorMessage);
                            return result;
                        }
                    } else if (AssetDSL::PeekAssetKindFromFile(path) == AssetKind::ParticleEmitter) {
                        std::string inspectErr;
                        if (!CollectTypedParticleDeps(path, closure, inspectErr)) {
                            result.ErrorMessage = PathToUtf8(path) + ": " + inspectErr;
                            AXLE_ERROR("ProjectCooker: {0}", result.ErrorMessage);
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

                std::unordered_set<std::string> packagedNormPaths;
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
                        AXLE_INFO("ProjectCooker: Stripped EditorOnly asset '{0}'", virtPath);
                        continue;
                    }

                    std::uint64_t embeddedId = 0;
                    FileSystem::ReadFileIdentity(path, embeddedId);
                    UUID uuid = embeddedId;
                    uint16_t assetType = static_cast<uint16_t>(GetAssetTypeFromPath(path));
                    if (assetType == static_cast<uint16_t>(AssetType::AnimationRetargetProfile)) {
                        continue;
                    }

                    if ((ext == ".axle" || ext == ".axlemesh") && settings.BakeMeshesToBinary) {
                        const auto cacheRel = relPath.parent_path() / ".cache" / (relPath.stem().wstring() + L".axlebin");
                        bool hashOk = false;
                        const SHA256Digest srcHash = SHA256Hasher::ComputeFile(path, &hashOk);
                        if (!hashOk) {
                            throw std::runtime_error("Failed hashing mesh source: " + PathToUtf8(path));
                        }
                        DerivedProductKeyInput keyInput;
                        keyInput.CanonicalAssetUUID = static_cast<uint64_t>(uuid);
                        keyInput.NormalizedPath = normVirt;
                        keyInput.SourceContentHash = srcHash;
                        keyInput.CookProfileHash = profileHash;
                        keyInput.ProducerTag = "MeshAxleBin";
                        keyInput.ProducerSchemaVersion = AssetSerializer::AXLEBIN_BASE_SCHEMA_VERSION;
                        keyInput.ProducerToolVersion = 1;
                        const SHA256Digest productKey = DerivedCacheStore::ComputeProductKey(keyInput);

                        auto produceMesh = [&](std::vector<uint8_t>& outBytes, std::string& outErr) -> bool {
                            AxleMeshSource mesh;
                            if (!AssetSerializer::LoadFromAxleText(path, mesh) ||
                                !AssetSerializer::SerializeAxleBinaryToMemory(mesh, outBytes, productKey)) {
                                outErr = "Required mesh cannot be baked: " + PathToUtf8(path);
                                return false;
                            }
                            return true;
                        };

                        std::vector<uint8_t> axdcBytes;
                        std::string cacheErr;
                        if (derivedCache) {
                            bool fromCache = false;
                            if (!derivedCache->GetOrBuild(productKey, "MESH", produceMesh, axdcBytes, &fromCache, &cacheErr)) {
                                throw std::runtime_error(cacheErr.empty() ? ("Failed derived mesh cache build: " + PathToUtf8(path)) : cacheErr);
                            }
                            if (fromCache) ++result.DerivedCacheHits;
                            else ++result.DerivedCacheMisses;
                        } else {
                            if (!produceMesh(axdcBytes, cacheErr)) {
                                throw std::runtime_error(cacheErr);
                            }
                        }

                        if (!writer.AddData(PathToUtf8(cacheRel), axdcBytes.data(), axdcBytes.size(), uuid, assetType)) {
                            throw std::runtime_error("Failed to append baked mesh");
                        }
                        result.TotalAssetsCooked++;
                    } else if (settings.CookTextures && ext == ".axleasset" && AssetDSL::PeekAssetKindFromFile(path) == AssetKind::Texture) {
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

                    if (!writer.AddFile(virtPath, path, uuid, assetType)) throw std::runtime_error("Failed to append required package input");
                    packagedNormPaths.insert(normVirt);
                    result.TotalAssetsCooked++;

                    if (ext == ".axleasset") {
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
                        } else if (kind == AssetKind::ParticleEmitter) {
                            prewarmParticleEmitters.push_back(path);
                        }
                    } else if (ext == ".hlsl") {
                        prewarmCustomShaders.push_back(path);
                    }

                    if (progressCb) {
                        float p = static_cast<float>(i + 1) / static_cast<float>(total);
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
                        AXLE_WARN("ProjectCooker: Required dependency '{0}' not found in asset tree", rawReq);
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

            // 3. Engine Resources & Shaders + Unified Prewarm (.axleshader)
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
                    AXLE_INFO("ProjectCooker: Packaging engine shaders from '{0}'", PathToUtf8(shaderDir));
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
                    ShaderPrewarmRequest prewarmReq;
                    prewarmReq.ShaderDirectory = resolvedShaderDir;
                    prewarmReq.AssetDirectory = assetDir;
                    prewarmReq.TargetBackends = settings.TargetBackends;
                    prewarmReq.MaterialGraphAssets = prewarmMaterialGraphs;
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
                    AXLE_INFO("ProjectCooker: Prewarmed {0} .axleshader artifact(s) for backends '{1}' (cache hits={2}, misses={3})",
                        result.ShadersPrewarmed, settings.TargetBackends, prewarmRes.CacheHits, prewarmRes.CacheMisses);
                }
            }

            // 4. Finalize Monolithic Package Archive
            if (!writer.Finish()) {
                result.ErrorMessage = "Failed writing final package archive: " + PathToUtf8(pkgPath);
                AXLE_ERROR("ProjectCooker: {0}", result.ErrorMessage);
                return result;
            }
            std::filesystem::remove_all(outputDir / ".cook-cache");

            result.PackageSizeBytes = std::filesystem::file_size(pkgPath, ec);
            result.Success = true;

            AXLE_INFO("ProjectCooker: Package archive '{0}' created ({1} assets, {2} KB)",
                settings.PackageName, result.TotalAssetsCooked, result.PackageSizeBytes / 1024);

            // 5. Copy Standalone Executables & DLLs (omit DXC & loose Resources in Shipping)
            if (settings.CopyExecutables) {
                if (settings.Profile == CookProfile::Shipping) {
                    for (const auto* companion : {"AxleRuntimeHost.dll", "AxleRuntime.build.receipt"}) {
                        const auto source = settings.ExecutableDirectory / companion;
                        if (settings.ExecutableDirectory.empty() || !std::filesystem::exists(source)) continue;
                        std::filesystem::copy(source, outputDir / companion,
                            std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
                    }
                } else {
                    for (const auto* companion : {"AxleRuntimeHost.dll", "dxcompiler.dll", "dxil.dll", "Resources", "AxleRuntime.build.receipt"}) {
                        const auto source = settings.ExecutableDirectory / companion;
                        if (settings.ExecutableDirectory.empty() || !std::filesystem::exists(source)) continue;
                        std::filesystem::copy(source, outputDir / companion,
                            std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
                    }
                }
                if (!runtimeExe.empty()) {
                    auto targetExe = outputDir / "AxleRuntime.exe";
                    std::filesystem::copy_file(runtimeExe, targetExe, std::filesystem::copy_options::overwrite_existing, ec);
                    if (!ec) {
                        result.RuntimeCopied = true;
                        AXLE_INFO("ProjectCooker: Bundled standalone player '{0}' (from '{1}')", PathToUtf8(targetExe), PathToUtf8(runtimeExe));
                    } else {
                        result.Success = false;
                        result.ErrorMessage = "Failed to copy standalone player: " + ec.message();
                        return result;
                    }
                } else {
                    AXLE_WARN("ProjectCooker: AxleRuntime.exe not found in search paths. Standalone player was not copied.");
                }

                if (!scriptsDll.empty()) {
                    auto targetDll = outputDir / "AxleScripts.dll";
                    std::filesystem::copy_file(scriptsDll, targetDll, std::filesystem::copy_options::overwrite_existing, ec);
                    if (!ec) {
                        result.ScriptsCopied = true;
                        AXLE_INFO("ProjectCooker: Bundled scripts module '{0}' (from '{1}')", PathToUtf8(targetDll), PathToUtf8(scriptsDll));
                    } else {
                        result.Success = false;
                        result.ErrorMessage = "Failed to copy scripts module: " + ec.message();
                        return result;
                    }
                }

                // Legacy loose audio copy preserved strictly until M21-C1.2 VFS AudioSource lands.
                auto audioSrcDir = assetDir / "audio";
                if (std::filesystem::exists(audioSrcDir, ec)) {
                    auto audioDstDir = outputDir / "assets" / "audio";
                    std::filesystem::create_directories(audioDstDir, ec);
                    std::filesystem::copy(audioSrcDir, audioDstDir, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, ec);
                    if (ec) throw std::runtime_error("Cannot copy required loose audio: " + ec.message());
                    AXLE_INFO("ProjectCooker: Bundled companion audio assets to '{0}'", PathToUtf8(audioDstDir));
                }

                for (const auto& path : assetFiles) {
                    std::string ext = PathToUtf8(path.extension());
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac") {
                        auto rel = std::filesystem::relative(path, assetDir);
                        auto targetAudioPath = outputDir / "assets" / rel;
                        std::filesystem::create_directories(targetAudioPath.parent_path(), ec);
                        std::filesystem::copy_file(path, targetAudioPath, std::filesystem::copy_options::overwrite_existing, ec);
                        if (ec) throw std::runtime_error("Cannot copy required audio file: " + ec.message());
                    }
                }
            }

            return result;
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
            if (std::filesystem::exists(output) && (!std::filesystem::is_directory(output) ||
                (!std::filesystem::is_empty(output) && !std::filesystem::is_regular_file(output / "AxleExport.receipt")))) {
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
            result = CookInto(staged, std::move(progressCb));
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
            if (settings.Preflight && !settings.Preflight(result.ErrorMessage)) {
                result.Success = false;
                std::error_code cleanup;
                std::filesystem::remove_all(stage, cleanup);
                return result;
            }
            std::ofstream marker(stage / "AxleExport.receipt");
            marker << "schema=1\npackage=" << settings.PackageName << '\n';
            marker.close();
            if (!marker) throw std::runtime_error("Cannot finish export receipt");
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
