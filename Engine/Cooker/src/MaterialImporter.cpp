#include <Kite/MaterialImporter.hpp>

#include <Kite/AssetManager.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/HeightFromNormalSolver.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/TextureDescriptor.hpp>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace Kite {
namespace {

    using namespace AssetImportCommon;

    std::string DeriveDefaultMaterialName(const MaterialImportRequest& req) {
        if (!req.AssetName.empty()) {
            return SanitizeIdentifier(req.AssetName);
        }
        if (!req.SourcePath.empty()) {
            std::error_code ec;
            if (std::filesystem::is_directory(req.SourcePath, ec)) {
                auto norm = req.SourcePath.lexically_normal();
                if (!norm.has_filename() && norm.has_parent_path()) norm = norm.parent_path();
                const std::string base = PathToUtf8(norm.filename());
                if (!base.empty()) return SanitizeIdentifier(base);
            }
            const std::string stem = PathToUtf8(req.SourcePath.stem());
            if (!stem.empty()) return SanitizeIdentifier(stem);
        }
        if (!req.ExplicitTextures.Albedo.empty()) return SanitizeIdentifier(PathToUtf8(req.ExplicitTextures.Albedo.stem()));
        if (!req.ExplicitTextures.ORM.empty()) return SanitizeIdentifier(PathToUtf8(req.ExplicitTextures.ORM.stem()));
        if (!req.ExplicitTextures.Normal.empty()) return SanitizeIdentifier(PathToUtf8(req.ExplicitTextures.Normal.stem()));
        return "ImportedMaterial";
    }

    bool WriteMaterialAsset(const MaterialImportRequest& request,
                            const ResolvedProjectContext& projCtx,
                            const ResolvedMaterialSettings& matSettings,
                            const std::string& assetName,
                            const std::filesystem::path& matDestPath,
                            uint64_t& outUUID,
                            std::string& outError) {
        std::error_code ec;
        std::filesystem::create_directories(matDestPath.parent_path(), ec);

        if (!request.ParentMaterialPath.empty()) {
            std::string parentRef = PathToUtf8(request.ParentMaterialPath);
            uint64_t parentUUID = 0ull;
            MaterialGraphDocument loadedParentGraph{};
            const MaterialGraphDocument* parentDocPtr = nullptr;
            if (BuiltinMasterMaterials::IsBuiltinPath(parentRef)) {
                if (const auto* builtin = BuiltinMasterMaterials::FindBuiltin(parentRef)) {
                    parentUUID = builtin->Identity;
                    parentDocPtr = builtin;
                }
            } else {
                const std::filesystem::path parentCandidate = request.ParentMaterialPath.is_absolute()
                    ? request.ParentMaterialPath
                    : (projCtx.AssetDirectory / request.ParentMaterialPath);
                if (!std::filesystem::is_regular_file(parentCandidate, ec)) {
                    outError = "Parent material asset does not exist: " + PathToUtf8(parentCandidate);
                    return false;
                }
                if (!IsInsideDirectory(projCtx.AssetDirectory, parentCandidate)) {
                    outError = "Parent material escapes project AssetDirectory: " + PathToUtf8(parentCandidate);
                    return false;
                }
                FileSystem::MakeAssetReference(parentCandidate, parentRef);
                FileSystem::ReadFileIdentity(parentCandidate, parentUUID, nullptr);
                MaterialGraphDiagnostic loadDiag{};
                if (MaterialGraph::Load(parentCandidate, loadedParentGraph, &loadDiag)) {
                    parentDocPtr = &loadedParentGraph;
                }
            }

            MaterialInstanceDocument instDoc = MaterialInstanceCodec::Create(assetName, parentRef, parentUUID);

            auto hasTexParam = [&](std::string_view key) -> bool {
                if (!parentDocPtr) return false;
                for (const auto& n : parentDocPtr->Nodes) {
                    if (n.Type != "TextureParameter2D" && n.Type != "ParallaxOcclusionMapping" &&
                        n.Type != "SampleTexture2DLOD" && n.Type != "TriplanarSample") {
                        continue;
                    }
                    for (const auto& p : n.Properties) {
                        if (p.Name == "parameterName") {
                            if (const auto* s = std::get_if<std::string>(&p.Value); s && *s == key) return true;
                        }
                    }
                }
                return false;
            };
            auto hasSwitch = [&](std::string_view key) -> bool {
                if (!parentDocPtr) return false;
                for (const auto& n : parentDocPtr->Nodes) {
                    if (n.Type != "StaticSwitch") continue;
                    for (const auto& p : n.Properties) {
                        if (p.Name == "name") {
                            if (const auto* s = std::get_if<std::string>(&p.Value); s && *s == key) return true;
                        }
                    }
                }
                return false;
            };
            auto setScalarIfDeclared = [&](std::string_view key, MaterialValue val) {
                if (!parentDocPtr) return;
                for (const auto& param : parentDocPtr->Parameters) {
                    if (param.Name == key && param.Default.Type == val.Type) {
                        instDoc.ScalarOverrides[std::string(key)] = std::move(val);
                        return;
                    }
                }
            };
            auto bindTexSlot = [&](std::string_view canonicalKey, std::string_view legacyKey,
                                   std::string_view switchKey, const std::string& path) {
                if (path.empty()) return;
                if (hasTexParam(canonicalKey)) {
                    instDoc.TextureOverrides[std::string(canonicalKey)] = path;
                    if (!switchKey.empty() && hasSwitch(switchKey)) {
                        instDoc.StaticSwitchOverrides[std::string(switchKey)] = true;
                    }
                } else {
                    instDoc.TextureOverrides[std::string(legacyKey)] = path;
                }
            };

            bindTexSlot("AlbedoMap", "Albedo", "UseAlbedoMap", matSettings.AlbedoPath);
            bindTexSlot("NormalMap", "Normal", "UseNormalMap", matSettings.NormalPath);
            if (!matSettings.NormalPath.empty() && hasSwitch("FlipNormalY")) {
                instDoc.StaticSwitchOverrides["FlipNormalY"] = matSettings.FlipNormalY;
            }
            bindTexSlot("ORMMap", "ORM", "UseORMMap", matSettings.ORMPath);
            bindTexSlot("EmissiveMap", "Emissive", "UseEmissiveMap", matSettings.EmissivePath);
            if (!matSettings.RoughnessPath.empty() && !hasTexParam("RoughnessMap")) {
                if (hasTexParam("ORMMap")) {
                    // Preserve unmapped warning avoidance when caller specifically asked for M_StandardPBR
                } else {
                    instDoc.TextureOverrides["Roughness"] = matSettings.RoughnessPath;
                }
            } else if (!matSettings.RoughnessPath.empty()) {
                instDoc.TextureOverrides["RoughnessMap"] = matSettings.RoughnessPath;
            }
            if (!matSettings.MetallicPath.empty() && hasTexParam("MetallicMap")) {
                instDoc.TextureOverrides["MetallicMap"] = matSettings.MetallicPath;
            } else if (!matSettings.MetallicPath.empty() && !hasTexParam("ORMMap")) {
                instDoc.TextureOverrides["Metallic"] = matSettings.MetallicPath;
            }
            if (!matSettings.AOPath.empty() && hasTexParam("AOMap")) {
                instDoc.TextureOverrides["AOMap"] = matSettings.AOPath;
            } else if (!matSettings.AOPath.empty() && !hasTexParam("ORMMap")) {
                instDoc.TextureOverrides["AO"] = matSettings.AOPath;
            }
            if (!matSettings.HeightPath.empty()) {
                if (hasTexParam("HeightMap")) {
                    instDoc.TextureOverrides["HeightMap"] = matSettings.HeightPath;
                    const bool wantPom = (matSettings.ReliefMode == "ParallaxOcclusion" || matSettings.ReliefMode == "Auto");
                    const bool wantDisp = (matSettings.ReliefMode == "NaniteTessellation" ||
                                           (matSettings.ReliefMode == "Auto" && matSettings.DisplacementMagnitude > 1e-5f));
                    if (wantPom && hasSwitch("EnableParallaxOcclusion")) {
                        instDoc.StaticSwitchOverrides["EnableParallaxOcclusion"] = true;
                    }
                    if (wantDisp && hasSwitch("EnableDisplacement")) {
                        instDoc.StaticSwitchOverrides["EnableDisplacement"] = true;
                    }
                } else {
                    instDoc.TextureOverrides["Height"] = matSettings.HeightPath;
                }
            }

            setScalarIfDeclared("BaseColorTint", { MaterialValueType::Float3,
                { matSettings.AlbedoColor.r, matSettings.AlbedoColor.g, matSettings.AlbedoColor.b } });
            if (matSettings.AlbedoPath.empty()) {
                setScalarIfDeclared("BaseColor", { MaterialValueType::Float3,
                    { matSettings.AlbedoColor.r, matSettings.AlbedoColor.g, matSettings.AlbedoColor.b } });
            }
            setScalarIfDeclared("UVTiling", { MaterialValueType::Float2, { matSettings.UVScale.x, matSettings.UVScale.y } });
            setScalarIfDeclared("UVOffset", { MaterialValueType::Float2, { matSettings.UVOffset.x, matSettings.UVOffset.y } });
            setScalarIfDeclared("Roughness", { MaterialValueType::Float, { matSettings.Roughness } });
            setScalarIfDeclared("Metallic", { MaterialValueType::Float, { matSettings.Metallic } });
            setScalarIfDeclared("AOStrength", { MaterialValueType::Float, { matSettings.AOStrength } });
            setScalarIfDeclared("NormalStrength", { MaterialValueType::Float, { matSettings.NormalStrength } });
            setScalarIfDeclared("EmissiveColor", { MaterialValueType::Float3,
                { matSettings.EmissionColor.r, matSettings.EmissionColor.g, matSettings.EmissionColor.b } });
            setScalarIfDeclared("EmissiveIntensity", { MaterialValueType::Float, { matSettings.EmissionIntensity } });
            setScalarIfDeclared("HeightScale", { MaterialValueType::Float, { matSettings.HeightScale } });
            setScalarIfDeclared("ParallaxMinSteps", { MaterialValueType::Float, { static_cast<float>(matSettings.ParallaxMinSteps) } });
            setScalarIfDeclared("ParallaxMaxSteps", { MaterialValueType::Float, { static_cast<float>(matSettings.ParallaxMaxSteps) } });
            setScalarIfDeclared("ParallaxReferencePlane", { MaterialValueType::Float, { matSettings.ParallaxReferencePlane } });
            setScalarIfDeclared("POMSelfShadowStrength", { MaterialValueType::Float, { matSettings.POMSelfShadowStrength } });
            setScalarIfDeclared("DisplacementMagnitude", { MaterialValueType::Float, { matSettings.DisplacementMagnitude } });
            setScalarIfDeclared("DisplacementCenter", { MaterialValueType::Float, { matSettings.DisplacementCenter } });

            if (request.SurfaceType != "Opaque") instDoc.SurfaceTypeOverride = request.SurfaceType;
            if (request.CullMode != "Back") instDoc.CullModeOverride = request.CullMode;
            if (!MaterialInstanceCodec::Save(matDestPath, instDoc, &outError)) {
                if (outError.empty()) outError = "MaterialInstanceCodec::Save failed for: " + PathToUtf8(matDestPath);
                return false;
            }
            FileSystem::ReadFileIdentity(matDestPath, outUUID, nullptr);
            return true;
        }

        Material mat(assetName);
        mat.SetTextureMode(StringToTextureMode(matSettings.TextureMode));
        mat.SetSurfaceType(StringToSurfaceType(matSettings.SurfaceType));
        mat.SetCullMode(StringToCullMode(matSettings.CullMode));
        mat.SetAlphaCutoff(matSettings.AlphaCutoff);
        mat.SetAlbedoColor(matSettings.AlbedoColor);
        mat.SetFlipNormalY(matSettings.FlipNormalY);
        mat.SetNormalStrength(matSettings.NormalStrength);
        mat.SetRoughness(matSettings.Roughness);
        mat.SetMetallic(matSettings.Metallic);
        mat.SetAO(matSettings.AOStrength);
        mat.SetEmissionColor(matSettings.EmissionColor);
        mat.SetEmissionIntensity(matSettings.EmissionIntensity);
        mat.SetUVTiling(matSettings.UVScale);
        mat.SetUVOffset(matSettings.UVOffset);

        if (!matSettings.AlbedoPath.empty()) mat.SetAlbedoPath(matSettings.AlbedoPath);
        if (!matSettings.NormalPath.empty()) mat.SetNormalPath(matSettings.NormalPath);
        if (!matSettings.RoughnessPath.empty()) mat.SetRoughnessPath(matSettings.RoughnessPath);
        if (!matSettings.MetallicPath.empty()) mat.SetMetallicPath(matSettings.MetallicPath);
        if (!matSettings.AOPath.empty()) mat.SetAOPath(matSettings.AOPath);
        if (!matSettings.EmissivePath.empty()) mat.SetEmissivePath(matSettings.EmissivePath);
        if (!matSettings.ORMPath.empty()) mat.SetORMPath(matSettings.ORMPath);
        if (!matSettings.HeightPath.empty()) mat.SetHeightPath(matSettings.HeightPath);
        mat.SetReliefMode(StringToMaterialReliefMode(matSettings.ReliefMode));
        mat.SetHeightScale(matSettings.HeightScale);
        mat.SetParallaxMinSteps(matSettings.ParallaxMinSteps);
        mat.SetParallaxMaxSteps(matSettings.ParallaxMaxSteps);
        mat.SetParallaxReferencePlane(matSettings.ParallaxReferencePlane);
        mat.SetPOMSelfShadowStrength(matSettings.POMSelfShadowStrength);
        mat.SetDisplacementMagnitude(matSettings.DisplacementMagnitude);
        mat.SetDisplacementCenter(matSettings.DisplacementCenter);
        mat.SetPackORMHeightInAlpha(matSettings.PackORMHeightInAlpha);

        if (!mat.Save(matDestPath)) {
            outError = "Material::Save failed for: " + PathToUtf8(matDestPath);
            return false;
        }
        outUUID = static_cast<uint64_t>(mat.GetHandle());
        if (outUUID == 0ull) {
            FileSystem::ReadFileIdentity(matDestPath, outUUID, nullptr);
        }
        return true;
    }

    bool WriteTextureDescriptors(const std::vector<ImportedTextureSlot>& textures,
                                 const std::filesystem::path& assetDir,
                                 uint32_t maxResolution,
                                 std::vector<std::string>& outDescriptorVfs,
                                 std::string& outError) {
        outDescriptorVfs.clear();
        for (const auto& tex : textures) {
            if (tex.Slot == "Extra") continue;
            TextureDescriptor desc = TextureDescriptor::CreateFromImageFile(tex.DestinationPath, assetDir);
            desc.Source = tex.VfsReference;
            if (tex.Slot == "Normal") desc.Type = "NormalMap";
            else if (tex.Slot == "Albedo" || tex.Slot == "Emissive") desc.Type = "Color";
            else desc.Type = "Data";
            if (maxResolution > 0u) desc.MaxResolution = maxResolution;

            std::filesystem::path descPath = tex.DestinationPath;
            descPath.replace_extension(".kiteasset");
            if (!TextureDescriptor::Save(PathToUtf8(descPath), desc)) {
                outError = "Failed saving TextureDescriptor: " + PathToUtf8(descPath);
                return false;
            }
            std::string descVfs;
            FileSystem::MakeAssetReference(descPath, descVfs);
            outDescriptorVfs.push_back(std::move(descVfs));
        }
        return true;
    }

    bool AssignMaterialToSceneEntity(const std::filesystem::path& scenePath,
                                     const std::string& entityTag,
                                     const ResolvedMaterialSettings& matSettings,
                                     uint64_t materialUUID,
                                     const std::string& materialVfs,
                                     uint64_t& outEntityUUID,
                                     std::string& outError) {
        outEntityUUID = 0ull;
        if (entityTag.empty()) {
            outError = "Assigning material to a scene requires --entity <Tag>";
            return false;
        }

        SceneData sceneData;
        sceneData.SetPassiveOnlyDocument(true);
        const std::string rawSceneText = StripCarriageReturns(FileSystem::ReadTextFile(scenePath));
        if (rawSceneText.empty() || !SceneDataDocument::Deserialize(rawSceneText, sceneData)) {
            outError = "SceneDataDocument::Deserialize failed on: " + PathToUtf8(scenePath);
            return false;
        }
        const std::string sceneName = ExtractSceneHeaderName(rawSceneText, PathToUtf8(scenePath.stem()));

        Entity target{};
        for (const auto id : sceneData.GetRegistry().view<TagComponent>()) {
            Entity candidate{ id, &sceneData };
            if (candidate.GetComponent<TagComponent>().Tag == entityTag) {
                target = candidate;
                break;
            }
        }
        if (!target) {
            outError = "No entity with Tag '" + entityTag + "' found in scene: " + PathToUtf8(scenePath);
            return false;
        }

        if (target.HasComponent<PassiveExtensionComponent>()) {
            auto& sections = target.GetComponent<PassiveExtensionComponent>().Sections;
            sections.erase(
                std::remove_if(sections.begin(), sections.end(), [](const UnknownComponentSection& s) {
                    return s.SectionName == "MaterialComponent";
                }),
                sections.end());
        }

        sceneData.StorePassiveSection(
            target, "MaterialComponent",
            BuildMaterialSectionLines(matSettings, materialUUID, materialVfs));
        outEntityUUID = static_cast<uint64_t>(target.GetUUID());

        const std::string outSceneText = ReplaceSceneHeaderName(SceneDataDocument::Serialize(sceneData), sceneName);
        if (!FileSystem::WriteIdentifiedTextFile(scenePath, outSceneText, &outError)) {
            if (outError.empty()) outError = "Failed writing updated scene: " + PathToUtf8(scenePath);
            return false;
        }
        return true;
    }

} // namespace

    MaterialImportResult MaterialImporter::Import(const MaterialImportRequest& rawRequest) {
        MaterialImportResult result{};
        result.DryRun = rawRequest.DryRun;

        std::error_code ec;
        const std::filesystem::path callerCwd = std::filesystem::current_path(ec);
        MaterialImportRequest request = rawRequest;
        request.ProjectPath = AbsolutizeFromCallerCwd(request.ProjectPath, callerCwd);
        request.SourcePath = AbsolutizeFromCallerCwd(request.SourcePath, callerCwd);
        request.EnginePluginRoot = AbsolutizeFromCallerCwd(request.EnginePluginRoot, callerCwd);
        request.ExplicitTextures.Albedo = AbsolutizeFromCallerCwd(request.ExplicitTextures.Albedo, callerCwd);
        request.ExplicitTextures.Normal = AbsolutizeFromCallerCwd(request.ExplicitTextures.Normal, callerCwd);
        request.ExplicitTextures.Roughness = AbsolutizeFromCallerCwd(request.ExplicitTextures.Roughness, callerCwd);
        request.ExplicitTextures.Metallic = AbsolutizeFromCallerCwd(request.ExplicitTextures.Metallic, callerCwd);
        request.ExplicitTextures.AO = AbsolutizeFromCallerCwd(request.ExplicitTextures.AO, callerCwd);
        request.ExplicitTextures.Emissive = AbsolutizeFromCallerCwd(request.ExplicitTextures.Emissive, callerCwd);
        request.ExplicitTextures.ORM = AbsolutizeFromCallerCwd(request.ExplicitTextures.ORM, callerCwd);
        request.ExplicitTextures.Height = AbsolutizeFromCallerCwd(request.ExplicitTextures.Height, callerCwd);

        const bool hasExplicit = !request.ExplicitTextures.Albedo.empty() || !request.ExplicitTextures.Normal.empty() ||
                                 !request.ExplicitTextures.Roughness.empty() || !request.ExplicitTextures.Metallic.empty() ||
                                 !request.ExplicitTextures.AO.empty() || !request.ExplicitTextures.Emissive.empty() ||
                                 !request.ExplicitTextures.ORM.empty() || !request.ExplicitTextures.Height.empty();
        if (request.SourcePath.empty() && !hasExplicit) {
            result.ErrorMessage = "Missing SourcePath or explicit PBR textures (--albedo/--normal/--orm/...)";
            return result;
        }
        if (!request.SourcePath.empty() && !std::filesystem::exists(request.SourcePath, ec)) {
            result.ErrorMessage = "Material source path does not exist: " + PathToUtf8(request.SourcePath);
            return result;
        }

        ResolvedProjectContext projCtx{};
        if (!ResolveProjectContext(request.ProjectPath, projCtx, result.ErrorMessage)) {
            return result;
        }
        result.ProjectPath = projCtx.ProjectPath;
        result.AssetDirectory = projCtx.AssetDirectory;
        result.IsMaterialInstance = !request.ParentMaterialPath.empty();

        if (!request.ScenePath.empty() && !request.ScenePath.is_absolute()) {
            const std::filesystem::path cwdScene = (callerCwd / request.ScenePath).lexically_normal();
            if (IsInsideDirectory(projCtx.AssetDirectory, cwdScene) && std::filesystem::exists(cwdScene, ec)) {
                request.ScenePath = cwdScene;
            }
        }

        std::optional<ScopedAssetDirectoryGuard> assetDirGuard;
        assetDirGuard.emplace(projCtx.AssetDirectory, projCtx.ProjectRoot);

        result.ResolvedName = DeriveDefaultMaterialName(request);
        result.AssignedEntityTag = request.TargetEntityTag;

        const std::filesystem::path matRel = request.MaterialRelativePath.empty()
            ? (std::filesystem::path("materials") / (result.ResolvedName + ".kiteasset"))
            : NormalizeExtension(request.MaterialRelativePath, ".kiteasset");
        result.MaterialDestinationPath = ResolveRelativeInsideRoot(projCtx.AssetDirectory, matRel, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;
        FileSystem::MakeAssetReference(result.MaterialDestinationPath, result.MaterialVfsReference);

        const std::filesystem::path texRelDir = request.TextureRelativeDir.empty()
            ? (std::filesystem::path("textures") / result.ResolvedName)
            : request.TextureRelativeDir;
        const std::filesystem::path texDestDir = ResolveRelativeInsideRoot(projCtx.AssetDirectory, texRelDir, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;

        if (!request.ScenePath.empty()) {
            result.ScenePath = ResolveSceneTargetPath(request.ScenePath, projCtx.AssetDirectory, false, result.ErrorMessage);
            if (!result.ErrorMessage.empty()) return result;
            if (request.TargetEntityTag.empty()) {
                result.ErrorMessage = "TargetEntityTag (--entity) is required when --scene is specified";
                return result;
            }
        }

        DiscoverPBRTextures(request.SourcePath, {}, texDestDir,
                            true, request.CopyAllTextures,
                            request.PreferredResolution, request.MaxTextureResolution,
                            request.ExplicitTextures, result.Textures, result.IgnoredTextures, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;

        bool hasPbrMap = false;
        for (const auto& t : result.Textures) {
            if (t.Slot != "Extra") {
                hasPbrMap = true;
                break;
            }
        }
        if (!hasPbrMap) {
            result.ErrorMessage = "No recognized PBR textures found under source: " + PathToUtf8(request.SourcePath);
            return result;
        }

        ResolvedMaterialSettings matSettings = BuildMaterialSettings(result.Textures);
        matSettings.AlbedoColor = request.AlbedoColor;
        matSettings.UVScale = request.UVTiling;
        matSettings.UVOffset = request.UVOffset;
        matSettings.SurfaceType = request.SurfaceType;
        matSettings.CullMode = request.CullMode;
        matSettings.AlphaCutoff = request.AlphaCutoff;
        matSettings.NormalStrength = request.NormalStrength;
        if (request.RoughnessOverride.has_value()) matSettings.Roughness = *request.RoughnessOverride;
        if (request.MetallicOverride.has_value()) matSettings.Metallic = *request.MetallicOverride;

        // Apply physical-calibrated Megascans JSON / glTF displacement & normal hints before explicit CLI overrides.
        auto& packHints = result.Hints;
        if (HeightSynthesis::TryExtractMaterialPackHints(request.SourcePath, packHints)) {
            if (packHints.HasScale && packHints.RawDisplacementScale > 1e-5f) {
                matSettings.HeightScale = MaterialParameterBounds::ClampFinite(
                    packHints.CalibratedHeightScaleUV,
                    MaterialParameterBounds::MinHeightScale,
                    MaterialParameterBounds::MaxHeightScale,
                    MaterialParameterBounds::DefaultHeightScale);
                matSettings.DisplacementMagnitude = MaterialParameterBounds::ClampFinite(
                    packHints.DisplacementMagnitudeMeters,
                    MaterialParameterBounds::MinDisplacementMagnitude,
                    MaterialParameterBounds::MaxDisplacementMagnitude,
                    MaterialParameterBounds::DefaultDisplacementMagnitude);
            }
            if (packHints.HasBias) {
                const float clampedCenter = std::clamp(
                    packHints.DisplacementBias,
                    MaterialParameterBounds::MinDisplacementCenter,
                    MaterialParameterBounds::MaxDisplacementCenter);
                matSettings.DisplacementCenter = clampedCenter;
                matSettings.ParallaxReferencePlane = clampedCenter;
            }
        }

        auto findSlot = [&](std::string_view slotName) -> ImportedTextureSlot* {
            for (auto& t : result.Textures) {
                if (t.Slot == slotName) return &t;
            }
            return nullptr;
        };

        ImportedTextureSlot* ormSlot = findSlot("ORM");
        ImportedTextureSlot* normalSlot = findSlot("Normal");
        ImportedTextureSlot* aoSlot = findSlot("AO");
        ImportedTextureSlot* heightSlot = findSlot("Height");

        // Resolve Normal-Y convention priority: explicit override > pack JSON > filename tokens / height correlation.
        if (request.FlipNormalYOverride.has_value()) {
            result.NormalOrigin = "explicit";
            matSettings.FlipNormalY = *request.FlipNormalYOverride;
        } else if (packHints.HasNormalConvention) {
            result.NormalOrigin = "metadata";
            matSettings.FlipNormalY = packHints.FlipNormalY;
        } else if (normalSlot != nullptr) {
            bool detectedFlip = false;
            float corrY = 0.0f;
            if (HeightSynthesis::DetectNormalYConventionFromTextures(
                    normalSlot->SourcePath,
                    heightSlot ? heightSlot->SourcePath : std::filesystem::path{},
                    aoSlot ? aoSlot->SourcePath : (ormSlot ? ormSlot->SourcePath : std::filesystem::path{}),
                    detectedFlip,
                    corrY)) {
                matSettings.FlipNormalY = detectedFlip;
                result.NormalYCorrelation = corrY;
                const auto tokens = SplitLowerTokens(PathToUtf8(normalSlot->SourcePath.stem()));
                result.NormalOrigin = HasAnyToken(tokens, {"dx","normaldx","directx","normalgl","gl","opengl"})
                    ? "filename" : "heightCorrelation";
            }
        }
        result.FlipNormalY = matSettings.FlipNormalY;

        const bool wantOrmAlphaPack = request.PackORMHeightInAlpha && ormSlot &&
            (heightSlot || (normalSlot && (request.HeightFromNormal || request.AutoRelief)));
        const bool wantSynthHeight = (request.HeightFromNormal || request.AutoRelief) && heightSlot == nullptr;
        std::filesystem::path plannedSynthHeightDest;
        if (wantSynthHeight) {
            if (normalSlot == nullptr) {
                if (request.HeightFromNormal) {
                    result.ErrorMessage = "--height-from-normal requires a Normal map texture";
                    return result;
                }
            } else {
                result.SynthesizedHeightFromNormal = true;
                if (!wantOrmAlphaPack) {
                    plannedSynthHeightDest = (texDestDir / (result.ResolvedName + "_H.png")).lexically_normal();
                    std::string heightVfs;
                    FileSystem::MakeAssetReference(plannedSynthHeightDest, heightVfs);
                    result.Textures.push_back({ "Height", normalSlot->SourcePath, plannedSynthHeightDest, heightVfs, "normalPoisson" });
                    matSettings.HeightPath = heightVfs;
                    matSettings.UseHeightMap = true;
                    if (matSettings.ReliefMode == "None") {
                        matSettings.ReliefMode = request.AutoRelief ? "Auto" : "ParallaxOcclusion";
                    }
                    if (request.AutoRelief && matSettings.DisplacementMagnitude <= 1e-5f) {
                        matSettings.DisplacementMagnitude = 0.03f;
                    }
                }
            }
        }

        if (wantOrmAlphaPack) {
            if (ormSlot->DestinationPath.extension() != ".png") {
                ormSlot->DestinationPath.replace_extension(".png");
                FileSystem::MakeAssetReference(ormSlot->DestinationPath, ormSlot->VfsReference);
                matSettings.ORMPath = ormSlot->VfsReference;
            }
            if (heightSlot != nullptr || result.SynthesizedHeightFromNormal) {
                matSettings.PackORMHeightInAlpha = true;
                if (matSettings.ReliefMode == "None") matSettings.ReliefMode = "ParallaxOcclusion";
            }
        }

        if (request.HeightScaleOverride.has_value()) {
            matSettings.HeightScale = MaterialParameterBounds::ClampFinite(
                *request.HeightScaleOverride, MaterialParameterBounds::MinHeightScale,
                MaterialParameterBounds::MaxHeightScale, MaterialParameterBounds::DefaultHeightScale);
        }
        if (request.ParallaxMinStepsOverride.has_value()) {
            matSettings.ParallaxMinSteps = std::clamp(*request.ParallaxMinStepsOverride, MaterialParameterBounds::MinParallaxSteps, MaterialParameterBounds::MaxParallaxSteps);
        }
        if (request.ParallaxMaxStepsOverride.has_value()) {
            matSettings.ParallaxMaxSteps = std::clamp(*request.ParallaxMaxStepsOverride, matSettings.ParallaxMinSteps, MaterialParameterBounds::MaxParallaxSteps);
        }
        if (request.ParallaxReferencePlaneOverride.has_value()) {
            matSettings.ParallaxReferencePlane = MaterialParameterBounds::ClampFinite(
                *request.ParallaxReferencePlaneOverride, MaterialParameterBounds::MinParallaxReferencePlane,
                MaterialParameterBounds::MaxParallaxReferencePlane, MaterialParameterBounds::DefaultParallaxReferencePlane);
        }
        if (request.POMSelfShadowStrengthOverride.has_value()) {
            matSettings.POMSelfShadowStrength = MaterialParameterBounds::ClampFinite(
                *request.POMSelfShadowStrengthOverride, MaterialParameterBounds::MinPOMSelfShadowStrength,
                MaterialParameterBounds::MaxPOMSelfShadowStrength, MaterialParameterBounds::DefaultPOMSelfShadowStrength);
        }
        if (request.DisplacementMagnitudeOverride.has_value()) {
            matSettings.DisplacementMagnitude = MaterialParameterBounds::ClampFinite(
                *request.DisplacementMagnitudeOverride, MaterialParameterBounds::MinDisplacementMagnitude,
                MaterialParameterBounds::MaxDisplacementMagnitude, MaterialParameterBounds::DefaultDisplacementMagnitude);
        }
        if (request.DisplacementCenterOverride.has_value()) {
            matSettings.DisplacementCenter = MaterialParameterBounds::ClampFinite(
                *request.DisplacementCenterOverride, MaterialParameterBounds::MinDisplacementCenter,
                MaterialParameterBounds::MaxDisplacementCenter, MaterialParameterBounds::DefaultDisplacementCenter);
        }
        if (request.ReliefModeOverride.has_value()) {
            matSettings.ReliefMode = MaterialReliefModeToString(StringToMaterialReliefMode(*request.ReliefModeOverride));
        } else if (matSettings.DisplacementMagnitude > 1e-5f && (matSettings.UseHeightMap || matSettings.PackORMHeightInAlpha)) {
            matSettings.ReliefMode = "Auto";
        }
        result.TextureMode = matSettings.TextureMode;
        result.HeightScale = matSettings.HeightScale;
        result.Magnitude = matSettings.DisplacementMagnitude;
        result.Center = matSettings.DisplacementCenter;
        result.PackedHeight = matSettings.PackORMHeightInAlpha;
        for (const auto& tex : result.Textures) {
            auto& info = result.MapDetails.emplace_back();
            const auto bytes = FileSystem::ReadBinaryFile(tex.SourcePath);
            if (bytes.empty()) {
                result.ErrorMessage = "Cannot read texture " + PathToUtf8(tex.SourcePath);
                return result;
            }
            info.SourceHash = SHA256Hasher::Compute(bytes).ToHex();
            ImageInfo image{};
            if (!ProbeImageInfo(bytes, image)) continue;
            info.Width = info.TargetWidth = image.Width;
            info.Height = info.TargetHeight = image.Height;
            while (request.MaxTextureResolution && !image.HDR && tex.Slot != "Extra" &&
                   std::max(info.TargetWidth, info.TargetHeight) > request.MaxTextureResolution) {
                info.TargetWidth = std::max(1u, info.TargetWidth / 2);
                info.TargetHeight = std::max(1u, info.TargetHeight / 2);
            }
        }

        if (request.DryRun) {
            result.Success = true;
            return result;
        }

        std::vector<ImportedTextureSlot> copyTextures;
        copyTextures.reserve(result.Textures.size());
        for (const auto& t : result.Textures) {
            if (result.SynthesizedHeightFromNormal && !wantOrmAlphaPack && t.Slot == "Height" &&
                t.DestinationPath == plannedSynthHeightDest) {
                continue;
            }
            if (wantOrmAlphaPack && t.Slot == "ORM" &&
                (heightSlot != nullptr || result.SynthesizedHeightFromNormal)) {
                continue;
            }
            copyTextures.push_back(t);
        }
        if (!MaterializeImportedTextures(copyTextures, request.MaxTextureResolution, request.SkipExisting, result.ErrorMessage)) {
            return result;
        }

        // Refresh pointers after any earlier pushes (note result.Textures was finalized before DryRun).
        ormSlot = findSlot("ORM");
        normalSlot = findSlot("Normal");
        aoSlot = findSlot("AO");
        heightSlot = findSlot("Height");

        if (result.SynthesizedHeightFromNormal && !wantOrmAlphaPack && !plannedSynthHeightDest.empty() && normalSlot != nullptr) {
            const std::filesystem::path aoOrOrmPath = aoSlot ? aoSlot->SourcePath : (ormSlot ? ormSlot->SourcePath : std::filesystem::path{});
            HeightFromNormalOptions synthOpts{};
            synthOpts.InvertY = matSettings.FlipNormalY;
            if (!HeightSynthesis::SynthesizeHeightPngFromNormalFile(
                    normalSlot->SourcePath, aoOrOrmPath, plannedSynthHeightDest,
                    request.MaxTextureResolution, result.ErrorMessage, synthOpts)) {
                return result;
            }
        }
        if (wantOrmAlphaPack && ormSlot != nullptr) {
            const std::filesystem::path srcHeightOrNormal = heightSlot ? heightSlot->SourcePath : (normalSlot ? normalSlot->SourcePath : std::filesystem::path{});
            const bool isNormalSrc = (heightSlot == nullptr);
            HeightFromNormalOptions packOpts{};
            packOpts.InvertY = matSettings.FlipNormalY;
            if (!srcHeightOrNormal.empty() &&
                !HeightSynthesis::PackHeightIntoOrmAlphaPngFile(
                    ormSlot->SourcePath, srcHeightOrNormal, isNormalSrc, ormSlot->DestinationPath,
                    request.MaxTextureResolution, result.ErrorMessage, packOpts)) {
                return result;
            }
        }

        if (request.CreateTextureDescriptors &&
            !WriteTextureDescriptors(result.Textures, projCtx.AssetDirectory, request.MaxTextureResolution,
                                     result.TextureDescriptorVfs, result.ErrorMessage)) {
            return result;
        }

        if (!WriteMaterialAsset(request, projCtx, matSettings, result.ResolvedName,
                                result.MaterialDestinationPath, result.MaterialUUID, result.ErrorMessage)) {
            return result;
        }

        if (!result.ScenePath.empty() &&
            !AssignMaterialToSceneEntity(result.ScenePath, request.TargetEntityTag, matSettings,
                                          result.MaterialUUID, result.MaterialVfsReference,
                                          result.AssignedEntityUUID, result.ErrorMessage)) {
            return result;
        }

        assetDirGuard.reset();

        if (request.RunLint) {
            result.LintReport = RunProjectLint(result.ProjectPath, request.EnginePluginRoot);
            result.LintExecuted = true;
            result.LintPassed = result.LintReport.Passed();
            result.LintErrorCount = result.LintReport.ErrorCount;
            result.LintWarningCount = result.LintReport.WarningCount;
            if (!result.LintPassed || result.LintErrorCount) {
                result.ErrorMessage = "Material import failed project lint";
                return result;
            }
        }

        result.Success = true;
        return result;
    }

    std::string MaterialImportResult::FormatText() const {
        std::ostringstream oss;
        if (!Success) {
            oss << "KiteCooker import-material FAIL: " << ErrorMessage << "\n";
            return oss.str();
        }
        oss << "KiteCooker import-material " << (DryRun ? "DRY-RUN PASS" : "PASS")
            << " [" << ResolvedName << "]\n"
            << "  Project:   " << PathToUtf8(ProjectPath) << "\n"
            << "  AssetDir:  " << PathToUtf8(AssetDirectory) << "\n"
            << "  Material:  " << PathToUtf8(MaterialDestinationPath)
            << " (vfs=" << MaterialVfsReference << ", mode=" << TextureMode
            << (IsMaterialInstance ? ", kind=MaterialInstance" : ", kind=Material");
        if (!DryRun && MaterialUUID != 0ull) oss << ", uuid=" << MaterialUUID;
        oss << ")\n"
            << "  Textures:  " << Textures.size() << " mapped, " << IgnoredTextures.size() << " skipped\n";
        for (const auto& tex : Textures) {
            oss << "    - " << tex.Slot << ": " << tex.VfsReference << " <- " << PathToUtf8(tex.SourcePath) << "\n";
        }
        if (!ScenePath.empty()) {
            oss << "  Assigned:  " << PathToUtf8(ScenePath) << " (entity=" << AssignedEntityTag;
            if (!DryRun) oss << ", entityUUID=" << AssignedEntityUUID;
            oss << ")\n";
        }
        if (LintExecuted) {
            oss << "  Lint:      " << (LintPassed ? "PASS" : "FAIL")
                << " (" << LintErrorCount << " errors, " << LintWarningCount << " warnings)\n";
            for (const auto& d : LintReport.Diagnostics) {
                oss << "    [" << (d.Severity == CookGraphDiagnosticSeverity::Error ? "ERROR" : "WARN") << "] "
                    << d.Code << " " << d.TargetPath << ": " << d.Message << "\n";
            }
        }
        return oss.str();
    }

    std::string MaterialImportResult::FormatJsonV1() const {
        std::ostringstream out;
        out << "{\"schemaVersion\":1"
            << ",\"importer\":\"material\""
            << ",\"status\":\"" << (Success ? "pass" : "fail") << "\""
            << ",\"dryRun\":" << (DryRun ? "true" : "false")
            << ",\"error\":\"" << EscapeJsonString(ErrorMessage) << "\""
            << ",\"projectPath\":\"" << EscapeJsonString(PathToUtf8(ProjectPath)) << "\""
            << ",\"assetDirectory\":\"" << EscapeJsonString(PathToUtf8(AssetDirectory)) << "\""
            << ",\"resolvedName\":\"" << EscapeJsonString(ResolvedName) << "\""
            << ",\"isMaterialInstance\":" << (IsMaterialInstance ? "true" : "false")
            << ",\"textureMode\":\"" << EscapeJsonString(TextureMode) << "\""
            << ",\"synthesizedHeightFromNormal\":" << (SynthesizedHeightFromNormal ? "true" : "false")
            << ",\"flipNormalY\":" << (FlipNormalY ? "true" : "false")
            << ",\"normalYCorrelation\":" << NormalYCorrelation
            << ",\"normalOrigin\":\"" << NormalOrigin << "\""
            << ",\"scaleKey\":\"" << EscapeJsonString(Hints.ScaleKey) << "\""
            << ",\"scaleSource\":\"" << EscapeJsonString(Hints.ScaleSource) << "\""
            << ",\"scaleUnit\":\"" << EscapeJsonString(Hints.ScaleUnit) << "\""
            << ",\"unitWarning\":\"" << EscapeJsonString(Hints.Warning) << "\""
            << ",\"rawScale\":" << Hints.RawDisplacementScale
            << ",\"tileMeters\":"
            << (Hints.HasPhysicalSize ? "[" + std::to_string(Hints.PhysicalSizeMeters) + "," +
                                        std::to_string(Hints.TileHeightMeters) + "]" : "null")
            << ",\"heightScaleUV\":" << HeightScale
            << ",\"displacementMeters\":" << Magnitude
            << ",\"displacementCenter\":" << Center
            << ",\"packedHeight\":" << (PackedHeight ? "true" : "false")
            << ",\"materialDestination\":\"" << EscapeJsonString(PathToUtf8(MaterialDestinationPath)) << "\""
            << ",\"materialVfs\":\"" << EscapeJsonString(MaterialVfsReference) << "\""
            << ",\"materialUUID\":" << MaterialUUID
            << ",\"scenePath\":\"" << EscapeJsonString(PathToUtf8(ScenePath)) << "\""
            << ",\"assignedEntityTag\":\"" << EscapeJsonString(AssignedEntityTag) << "\""
            << ",\"assignedEntityUUID\":" << AssignedEntityUUID
            << ",\"textures\":[";
        for (size_t i = 0; i < Textures.size(); ++i) {
            if (i > 0) out << ",";
            const auto& tex = Textures[i];
            out << "{\"slot\":\"" << EscapeJsonString(tex.Slot) << "\""
                << ",\"source\":\"" << EscapeJsonString(PathToUtf8(tex.SourcePath)) << "\""
                << ",\"destination\":\"" << EscapeJsonString(PathToUtf8(tex.DestinationPath)) << "\""
                << ",\"vfs\":\"" << EscapeJsonString(tex.VfsReference) << "\""
                << ",\"origin\":\"" << tex.Origin << "\"";
            if (i < MapDetails.size()) {
                const auto& info = MapDetails[i];
                out << ",\"sourceSha256\":\"" << info.SourceHash << "\""
                    << ",\"sourceSize\":[" << info.Width << "," << info.Height << "]"
                    << ",\"plannedSize\":[" << info.TargetWidth << "," << info.TargetHeight << "]"
                    << ",\"resized\":" << (info.Width != info.TargetWidth || info.Height != info.TargetHeight ? "true" : "false");
            }
            out << "}";
        }
        out << "]"
            << ",\"ignoredTextures\":[";
        for (size_t i = 0; i < IgnoredTextures.size(); ++i) {
            if (i > 0) out << ",";
            out << "\"" << EscapeJsonString(PathToUtf8(IgnoredTextures[i])) << "\"";
        }
        out << "]"
            << ",\"lintExecuted\":" << (LintExecuted ? "true" : "false")
            << ",\"lintPassed\":" << (LintPassed ? "true" : "false")
            << ",\"lintErrorCount\":" << LintErrorCount
            << ",\"lintWarningCount\":" << LintWarningCount
            << "}";
        return out.str();
    }

} // namespace Kite
