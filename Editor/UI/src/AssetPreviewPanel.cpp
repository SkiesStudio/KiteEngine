#include "AssetPreviewPanelInternal.hpp"
#include <Kite/Path.hpp>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorIconAtlas.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Extensions/NRIHelper.h>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/Window.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/Log.hpp>
#include <imgui.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <array>
#include <vector>
#include <functional>

#include "PreviewShadowView.hpp"

namespace Kite {
    namespace AssetPreviewInternal {
        bool UsesRefractionPreview(const MaterialComponent& material) {
            return RHI::RHIDevice::Get().IsNativeReady() && material.SurfaceType == SurfaceType::Transparent &&
                !material.UseCustomShader && !material.UseMaterialGraph && material.RefractionEnabled;
        }

        std::pair<std::vector<PreviewTextureSpec>, std::string> CollectPreviewTextures(const MaterialComponent& mat) {
            std::vector<PreviewTextureSpec> specs;
            std::string signature;
            if (mat.UseMaterialGraph || mat.UseCustomShader) {
                return {specs, signature};
            }
            const bool packedORM = (mat.TextureMode == TextureMode::PackedORM || mat.UseORMMap) && !mat.ORMPath.empty();
            auto append = [&](bool enabled, const std::string& path, bool srgb) {
                if (!enabled || path.empty()) return;
                signature += (srgb ? "C:" : "L:");
                signature += path;
                signature.push_back('|');
                for (const auto& existing : specs) {
                    if (existing.Path == path && existing.ColorSRGB == srgb) return;
                }
                specs.push_back({path, srgb});
            };
            append(mat.UseAlbedoMap, mat.AlbedoPath, true);
            append(mat.UseNormalMap, mat.NormalPath, false);
            append(packedORM, mat.ORMPath, false);
            append(!packedORM && mat.UseRoughnessMap, mat.RoughnessPath, false);
            append(!packedORM && mat.UseMetallicMap, mat.MetallicPath, false);
            append(!packedORM && mat.UseAOMap, mat.AOPath, false);
            append(mat.UseEmissiveMap, mat.EmissivePath, true);
            append(mat.UseClearcoatMap, mat.ClearcoatPath, false);
            append(mat.UseAnisotropyFlowMap, mat.AnisotropyFlowPath, false);
            append(mat.UseDetailNormalMap, mat.DetailNormalPath, false);
            append(mat.UseDetailMaskMap, mat.DetailMaskPath, false);
            append(mat.UseHeightMap, mat.HeightPath, false);
            return {specs, signature};
        }

        MaterialComponent StripPreviewTextureMaps(MaterialComponent mat) {
            mat.MaterialAsset.reset();
            mat.RHIMaterialAsset.reset();
            mat.UseAlbedoMap = false; mat.AlbedoPath.clear();
            mat.UseNormalMap = false; mat.NormalPath.clear();
            mat.UseORMMap = false; mat.ORMPath.clear();
            mat.UseRoughnessMap = false; mat.RoughnessPath.clear();
            mat.UseMetallicMap = false; mat.MetallicPath.clear();
            mat.UseAOMap = false; mat.AOPath.clear();
            mat.UseEmissiveMap = false; mat.EmissivePath.clear();
            mat.UseClearcoatMap = false; mat.ClearcoatPath.clear();
            mat.UseAnisotropyFlowMap = false; mat.AnisotropyFlowPath.clear();
            mat.UseDetailNormalMap = false; mat.DetailNormalPath.clear();
            mat.UseDetailMaskMap = false; mat.DetailMaskPath.clear();
            mat.UseHeightMap = false; mat.HeightPath.clear();
            return mat;
        }
    } // namespace AssetPreviewInternal
    using namespace AssetPreviewInternal;

    AssetPreviewPanel::AssetPreviewPanel() = default;

    AssetPreviewPanel::~AssetPreviewPanel() {
        ShutdownPreview();
    }
    void AssetPreviewPanel::ShutdownPreview() {
        RetirePreviewShadows(this);
        RetirePendingPreloads(true);
        m_MatchedEnvEntities.clear();
        m_HasMatchedSceneLights = false;
        m_PreviewRenderDirty = true;
        m_HasValidPreviewFrame = false;
        m_LastPreviewDeviceEpoch = 0;
        m_PreviewLight = {};
        m_PreviewFillLight = {};
        m_PreviewSky = {};
        if (m_PreviewScene) {
            m_PreviewScene->Clear();
            m_PreviewScene.reset();
        }
    }

    void AssetPreviewPanel::RetirePendingPreloads(bool waitForCompletion) {
        ++m_TexturePreloadGeneration;
        m_TexturePreloadPending = false;
        if (m_PendingPreload) {
            m_RetiredPreloads.push_back(std::move(m_PendingPreload));
        }
        if (waitForCompletion) {
            for (auto& preload : m_RetiredPreloads) {
                if (!preload) continue;
                for (auto& fut : preload->Jobs) {
                    if (fut.valid()) fut.wait();
                }
            }
            m_RetiredPreloads.clear();
        } else {
            m_RetiredPreloads.erase(
                std::remove_if(m_RetiredPreloads.begin(), m_RetiredPreloads.end(),
                    [](const auto& preload) {
                        return !preload || preload->Remaining.load(std::memory_order_acquire) == 0;
                    }),
                m_RetiredPreloads.end());
        }
    }

    void AssetPreviewPanel::StartMaterialTexturePreload(const MaterialComponent& mat) {
        auto [specs, signature] = CollectPreviewTextures(mat);
        if (signature.empty()) {
            RetirePendingPreloads(false);
            m_PreloadedTextureSignature.clear();
            return;
        }
        if (signature == m_PreloadedTextureSignature && !m_TexturePreloadPending) {
            return;
        }
        if (m_PendingPreload && m_PendingPreload->Signature == signature) {
            return;
        }

        RetirePendingPreloads(false);
        auto preload = std::make_shared<PendingTexturePreload>();
        preload->Generation = m_TexturePreloadGeneration;
        preload->Signature = std::move(signature);
        preload->Remaining.store(specs.size(), std::memory_order_release);
        preload->Jobs.reserve(specs.size());

        for (const auto& spec : specs) {
            ImageDecodeOptions opts{};
            opts.FlipVertically = true;
            opts.SRGB = spec.ColorSRGB;
            opts.GenerateMips = true;
            opts.UsageHint = spec.ColorSRGB ? ImageUsageHint::Color_sRGB : ImageUsageHint::Auto;
            preload->Jobs.push_back(std::async(std::launch::async,
                [preload, path = spec.Path, opts]() {
                    LoadImageSource(PathFromUtf8(path), opts);
                    preload->Remaining.fetch_sub(1, std::memory_order_acq_rel);
                }));
        }

        m_TexturePreloadPending = true;
        m_PendingPreload = std::move(preload);
    }

    void AssetPreviewPanel::ApplyPreviewMaterialToEntity() {
        if (!m_PreviewEntity || !m_PreviewScene || !m_PreviewEntity.HasComponent<MaterialComponent>()) {
            return;
        }
        auto& comp = m_PreviewEntity.GetComponent<MaterialComponent>();
        MaterialComponent effectiveMat = MaterialPreviewEnvironment::BuildEffectivePreviewMaterial(m_ActiveMaterial, m_LookDevConfig, m_PreviewMeshType);
        comp = m_TexturePreloadPending ? StripPreviewTextureMaps(std::move(effectiveMat)) : std::move(effectiveMat);
        comp.SyncToRHI();
        MarkPreviewDirty();
    }

    void AssetPreviewPanel::PollMaterialTexturePreload() {
        m_RetiredPreloads.erase(
            std::remove_if(m_RetiredPreloads.begin(), m_RetiredPreloads.end(),
                [](const auto& preload) {
                    return !preload || preload->Remaining.load(std::memory_order_acquire) == 0;
                }),
            m_RetiredPreloads.end());

        if (!m_PendingPreload) {
            m_TexturePreloadPending = false;
            return;
        }
        if (m_PendingPreload->Remaining.load(std::memory_order_acquire) == 0) {
            for (auto& fut : m_PendingPreload->Jobs) {
                if (fut.valid()) fut.get();
            }
            m_PreloadedTextureSignature = m_PendingPreload->Signature;
            m_PendingPreload.reset();
            m_TexturePreloadPending = false;
            ApplyPreviewMaterialToEntity();
        }
    }

    void AssetPreviewPanel::FlushTexturePreload() {
        if (m_PendingPreload) {
            for (auto& fut : m_PendingPreload->Jobs) {
                if (fut.valid()) fut.wait();
            }
        }
        PollMaterialTexturePreload();
    }

    void AssetPreviewPanel::UpdatePreviewLighting() {
        if (!m_PreviewScene || m_EnvironmentMode == PreviewEnvironmentMode::MatchScene) {
            return;
        }
        m_LookDevConfig.KeyAzimuthDeg = m_SunAzimuth;
        m_LookDevConfig.KeyElevationDeg = m_SunElevation;
        m_LookDevConfig.EnableKeyLight = m_EnableKeyLight;
        m_LookDevConfig.EnableRimLight = m_EnableSecondaryLight;
        const bool isTransparent = IsMaterialPreview() && MaterialPreviewEnvironment::MaterialIsTransparentOrRefractive(m_ActiveMaterial);
        MaterialPreviewEnvironment::ApplyStudioEnvironmentToScene(
            *m_PreviewScene, m_LookDevConfig, isTransparent, m_PreviewLight, m_PreviewFillLight, m_PreviewSky);
        MarkPreviewDirty();
    }

    void AssetPreviewPanel::InitRHI(ImGuiLayer* imguiLayer) {
        m_ImGuiLayer = imguiLayer;
        m_TextureRegistrar = imguiLayer ? imguiLayer->GetTextureRegistrar() : GuiTextureRegistrar{};
        m_DeferredRelease = imguiLayer ? imguiLayer->GetDeferredReleaser() : GuiDeferredReleaser{};
        if (!m_ImGuiLayer) return;

        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (!m_RHIViewport) {
                m_RHIViewport = std::make_unique<RHIViewportDescriptor>();
            }
            RHIViewportDesc desc;
            desc.Width = m_ViewportWidth;
            desc.Height = m_ViewportHeight;
            desc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            desc.EnableDepth = true;
            desc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            desc.DebugName = "AssetPreviewViewport";
            m_RHIViewport->Init(m_ImGuiLayer, desc);
            m_SceneNeedsRebuild = true;
            m_HasValidPreviewFrame = false;
            MarkPreviewDirty();
        }
    }

    void AssetPreviewPanel::SetSceneContext(Scene* scene, PhysicsScene* physicsScene, const SceneSerializerContext* serializerContext) {
        m_Scene = scene;
        m_PhysicsScene = physicsScene;
        m_SerializerContext = serializerContext;

        if (m_HasAsset) {
            m_SceneNeedsRebuild = true;
            MarkPreviewDirty();
        }
    }

    void AssetPreviewPanel::RefreshMaterialDecalEligibility(const std::filesystem::path& assetPath) {
        m_LastMaterialDecalEligible = true;
        m_LastMaterialDecalSummary.clear();
        const std::string sourceText = FileSystem::ReadTextFile(assetPath);
        if (sourceText.empty()) {
            m_LastMaterialDecalEligible = false;
            m_LastMaterialDecalSummary = "DECAL_MAT_INVALID: Empty or unreadable material asset source.";
            return;
        }
        DecalMaterialEligibility eligibility{};
        MaterialGraphDiagnostic mgDiag{};
        if (!MaterialGraphHLSL::ValidateDecalMaterialEligibility(sourceText, eligibility, &mgDiag) || !eligibility.Eligible) {
            m_LastMaterialDecalEligible = false;
            const std::string code = !eligibility.DiagnosticCode.empty()
                ? eligibility.DiagnosticCode
                : (!mgDiag.Code.empty() ? mgDiag.Code : "DECAL_MAT_INELIGIBLE");
            const std::string reason = !eligibility.Reason.empty()
                ? eligibility.Reason
                : (!mgDiag.Message.empty() ? mgDiag.Message : "Material is not eligible for projected decals.");
            m_LastMaterialDecalSummary = code + ": " + reason;
            return;
        }
        m_LastMaterialDecalEligible = true;
        m_LastMaterialDecalSummary = eligibility.Extracted.IsGraph ? "Eligible (MaterialGraph)" : "Eligible (Flat PBR)";
    }

    void AssetPreviewPanel::SetAsset(const std::filesystem::path& assetPath) {
        if (m_CurrentAssetPath != assetPath) m_LookDevConfig.Mapping = {};
        m_GroundDistance = 0.f;
        m_CurrentAssetPath = assetPath;
        m_LastMaterialDecalEligible = true;
        m_LastMaterialDecalSummary.clear();
        if (assetPath.empty() || !std::filesystem::exists(assetPath)) {
            RetirePendingPreloads(false);
            m_PreloadedTextureSignature.clear();
            m_HasAsset = false;
            m_IsPrefab = false;
            m_HasValidPreviewFrame = false;
            MarkPreviewDirty();
            m_CurrentPackage = {};
            m_CurrentPrefab = {};
            return;
        }

        std::string ext = PathToUtf8(assetPath.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);

        const AssetKind dslKind = (ext == ".kiteasset") ? AssetDSL::PeekAssetKindFromFile(PathToUtf8(assetPath)) : AssetKind::Unknown;
        bool isMaterial = dslKind == AssetKind::Material || dslKind == AssetKind::MaterialInstance;
        if (!isMaterial) {
            RetirePendingPreloads(false);
            m_PreloadedTextureSignature.clear();
        }
        bool isPrefab = (dslKind == AssetKind::Prefab);
        bool is3D = (ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx" ||
            isMaterial || isPrefab || (dslKind == AssetKind::Mesh));
        if (!is3D) {
            m_HasAsset = false;
            m_IsPrefab = false;
            m_HasValidPreviewFrame = false;
            MarkPreviewDirty();
            m_CurrentPackage = {};
            m_CurrentPrefab = {};
            return;
        }

        if (isMaterial) {
            MaterialComponent mat;
            const bool loaded = dslKind == AssetKind::MaterialInstance
                ? SceneHierarchyPanel::ApplyMaterialAssetToComponent(assetPath, mat, nullptr)
                : SceneHierarchyPanel::LoadMaterialAsset(assetPath, mat);
            if (loaded) {
                m_IsPrefab = false;
                m_CurrentPackage = {};
                m_CurrentPackage.Name = PathToUtf8(assetPath.stem());
                m_CurrentPackage.BoundingSize = glm::vec3(1.0f);
                m_CurrentPackage.HalfExtent = glm::vec3(0.5f);
                m_CurrentPackage.Success = true;

                KitePackagePart previewPart;
                previewPart.LoadedMesh.Success = true;

                switch (m_PreviewMeshType) {
                    case PreviewMeshType::Cube:
                        previewPart.Name = "MaterialCube";
                        m_TotalVertices = 36;
                        m_TotalTriangles = 12;
                        break;
                    case PreviewMeshType::Cylinder:
                        previewPart.Name = "MaterialCylinder";
                        m_TotalVertices = 192;
                        m_TotalTriangles = 96;
                        break;
                    case PreviewMeshType::Plane:
                        previewPart.Name = "MaterialPlane";
                        m_TotalVertices = 4;
                        m_TotalTriangles = 2;
                        break;
                    case PreviewMeshType::SubdividedPlane:
                        previewPart.Name = "MaterialSubdivPlane";
                        m_TotalVertices = 33 * 33;
                        m_TotalTriangles = 32 * 32 * 2;
                        break;
                    case PreviewMeshType::Sphere:
                    default:
                        previewPart.Name = "MaterialSphere";
                        m_TotalVertices = 768;
                        m_TotalTriangles = 512;
                        break;
                }

                previewPart.LoadedMesh.SourceData.ColorPrimary = mat.AlbedoColor;
                previewPart.LoadedMesh.SourceData.ColorSecondary = mat.AlbedoColor * 0.85f;
                previewPart.LoadedMesh.SourceData.PatternMode = 2; // Spherical PBR
                previewPart.LoadedMesh.SourceData.TileScale = 1.0f;
                previewPart.LoadedMesh.SourceData.Vertices = { glm::vec3(-0.5f), glm::vec3(0.5f) };
                previewPart.LoadedMesh.SourceData.Indices = { 0, 1, 0 };
                m_CurrentPackage.Parts.push_back(previewPart);

                m_HasAsset = true;
                m_Center = glm::vec3(0.0f);
                m_Size = glm::vec3(1.0f);
                m_MaxDim = 1.0f;
                m_Pitch = 0.0f;
                m_Yaw = 0.0f;
                m_ObjectYaw = 30.0f;
                m_ObjectPitch = -15.0f;
                m_Zoom = 1.0f;
                m_PanOffset = glm::vec3(0.0f);
                m_ActiveMaterial = mat;
                m_PreloadedTextureSignature.clear();
                StartMaterialTexturePreload(mat);
                RefreshMaterialDecalEligibility(assetPath);
                m_SceneNeedsRebuild = true;
                m_HasValidPreviewFrame = false;
                MarkPreviewDirty();
                return;
            }
        }

        if (isPrefab && PrefabSerializer::IsPrefabFile(assetPath)) {
            m_IsPrefab = true;
            m_CurrentPrefab = PrefabSerializer::LoadPrefabDocument(assetPath);
            m_HasAsset = m_CurrentPrefab.IsValid;
            if (!m_HasAsset) return;

            glm::vec3 minBound(1e9f);
            glm::vec3 maxBound(-1e9f);
            size_t totalVertices = 0;
            size_t totalIndices = 0;

            Scene boundsScene;
            if (PrefabSerializer::InstantiateDocument(m_CurrentPrefab, &boundsScene, nullptr, glm::vec3(0.0f), m_SerializerContext, true, false)) {
                boundsScene.UpdateWorldTransforms();
                auto meshView = boundsScene.GetRegistry().view<MeshInstance3D, TransformComponent>();
                for (auto entId : meshView) {
                    const auto& mesh = meshView.get<MeshInstance3D>(entId);
                    const glm::mat4 worldMat = meshView.get<TransformComponent>(entId).WorldMatrix;
                    const auto& source = mesh.Source;
                    if (source && !source->Vertices.empty()) {
                        for (const auto& vertex : source->Vertices) {
                            const auto position = glm::vec3(worldMat * glm::vec4(vertex, 1.0f));
                            minBound = glm::min(minBound, position);
                            maxBound = glm::max(maxBound, position);
                        }
                        totalVertices += source->Vertices.size();
                        totalIndices += source->Indices.size();
                    } else {
                        auto half = glm::vec3(0.5f);
                        if (auto builtin = ParseBuiltinMesh(mesh.AssetPath)) {
                            const auto* definition = GetBuiltinMeshDefinition(*builtin);
                            if (definition->Radius > 0) half = {definition->Radius, definition->Height > 0 ? definition->Height * 0.5f : definition->Radius, definition->Radius};
                        } else if (!mesh.AssetPath.empty()) {
                            const auto loaded = AssetSerializer::LoadMesh(FileSystem::ResolveAssetPath(mesh.AssetPath));
                            if (loaded.Success) half = loaded.SourceData.HalfExtent;
                        }
                        for (int x : {-1, 1}) for (int y : {-1, 1}) for (int z : {-1, 1}) {
                            const auto position = glm::vec3(worldMat * glm::vec4(half * glm::vec3(x, y, z), 1.0f));
                            minBound = glm::min(minBound, position);
                            maxBound = glm::max(maxBound, position);
                        }
                        totalVertices += 24;
                        totalIndices += 36;
                    }
                }
            }

            if (minBound.x > maxBound.x) {
                minBound = glm::vec3(-1.0f);
                maxBound = glm::vec3(1.0f);
            }

            m_Center = (minBound + maxBound) * 0.5f;
            m_Size = maxBound - minBound;
            m_MaxDim = std::max({ m_Size.x, m_Size.y, m_Size.z, 0.2f });
            m_TotalVertices = totalVertices;
            m_TotalTriangles = totalIndices / 3;

            m_Pitch = 20.0f;
            m_Yaw = 35.0f;
            m_ObjectYaw = 0.0f;
            m_ObjectPitch = 0.0f;
            m_Zoom = 1.0f;
            m_PanOffset = glm::vec3(0.0f);
            m_SceneNeedsRebuild = true;
            m_HasValidPreviewFrame = false;
            MarkPreviewDirty();
            return;
        }

        m_IsPrefab = false;
        m_CurrentPackage = AssetSerializer::LoadPackage(assetPath);
        if (!m_CurrentPackage.Success || m_CurrentPackage.Parts.empty()) {
            m_HasAsset = false;
            m_HasValidPreviewFrame = false;
            MarkPreviewDirty();
            return;
        }

        m_HasAsset = true;

        // Compute aggregate bounding box
        glm::vec3 minBound(1e9f);
        glm::vec3 maxBound(-1e9f);
        size_t totalVertices = 0;
        size_t totalIndices = 0;

        for (const auto& part : m_CurrentPackage.Parts) {
            if (!part.LoadedMesh.Success) continue;
            const auto& verts = part.LoadedMesh.SourceData.Vertices;
            glm::mat4 localMat = glm::translate(glm::mat4(1.0f), part.LocalTranslation)
                               * glm::mat4_cast(part.LocalRotation)
                               * glm::scale(glm::mat4(1.0f), part.LocalScale);

            for (const auto& v : verts) {
                glm::vec3 worldV = glm::vec3(localMat * glm::vec4(v, 1.0f));
                minBound = glm::min(minBound, worldV);
                maxBound = glm::max(maxBound, worldV);
            }
            totalVertices += verts.size();
            totalIndices += part.LoadedMesh.SourceData.Indices.size();
        }

        if (minBound.x > maxBound.x) {
            minBound = glm::vec3(-0.5f);
            maxBound = glm::vec3(0.5f);
        }

        m_Center = (minBound + maxBound) * 0.5f;
        m_Size = maxBound - minBound;
        m_MaxDim = std::max({ m_Size.x, m_Size.y, m_Size.z, 0.05f });
        m_TotalVertices = totalVertices;
        m_TotalTriangles = totalIndices / 3;

        // Reset camera framing
        m_Pitch = 20.0f;
        m_Yaw = 35.0f;
        m_ObjectYaw = 0.0f;
        m_ObjectPitch = 0.0f;
        m_Zoom = 1.0f;
        m_PanOffset = glm::vec3(0.0f);
        m_SceneNeedsRebuild = true;
        m_HasValidPreviewFrame = false;
        MarkPreviewDirty();
    }

    bool AssetPreviewPanel::PreviewMapsPresent() const {
        const auto [maps, signature] = CollectPreviewTextures(m_ActiveMaterial);
        for (const auto& map : maps)
            if (!std::filesystem::is_regular_file(FileSystem::ResolveAssetPath(map.Path))) return false;
        return !m_ActiveMaterial.UseHeightMap || !m_ActiveMaterial.HeightPath.empty();
    }

    bool AssetPreviewPanel::IsMaterialPreview() const {
        if (m_CurrentAssetPath.empty() || m_CurrentAssetPath.extension() != ".kiteasset") return false;
        const auto kind = AssetDSL::PeekAssetKindFromFile(PathToUtf8(m_CurrentAssetPath));
        return kind == AssetKind::Material || kind == AssetKind::MaterialInstance;
    }

    glm::quat AssetPreviewPanel::GetPreviewRotation() const {
        float cameraYaw = glm::radians(m_Yaw);
        glm::vec3 cameraRight(std::cos(cameraYaw), 0.0f, -std::sin(cameraYaw));
        glm::quat rotation = glm::angleAxis(glm::radians(m_ObjectPitch), cameraRight)
             * glm::angleAxis(glm::radians(m_ObjectYaw), glm::vec3(0.0f, 1.0f, 0.0f));
        // The built-in planes lie on XZ; face them toward the fixed material camera.
        const bool isFlatPlane =
            m_PreviewMeshType == PreviewMeshType::Plane ||
            m_PreviewMeshType == PreviewMeshType::SubdividedPlane;
        if (IsMaterialPreview() && isFlatPlane)
            rotation *= glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
        return rotation;
    }

    float AssetPreviewPanel::GetPreviewScale() const {
        float meshScale = IsMaterialPreview() && m_PreviewMeshType == PreviewMeshType::Cube ? 2.0f / 3.0f : 1.0f;
        return meshScale / m_Zoom;
    }

    glm::mat4 AssetPreviewPanel::GetPreviewTransform() const {
        return glm::translate(glm::mat4(1.0f), m_PanOffset)
             * glm::mat4_cast(GetPreviewRotation())
             * glm::scale(glm::mat4(1.0f), glm::vec3(GetPreviewScale()));
    }

    void AssetPreviewPanel::SpawnCurrentAssetIntoScene() {
        if (!m_Scene || !m_HasAsset) return;

        if (m_IsPrefab) {
            auto spawned = m_Scene->InstantiatePrefab(m_CurrentAssetPath, m_PhysicsScene, glm::vec3(0.0f, 1.0f, 0.0f), m_SerializerContext);
            KITE_INFO("AssetPreviewPanel: Instantiated Prefab '{0}'", PathToUtf8(m_CurrentAssetPath.filename()));
            return;
        }

        if (m_CurrentPackage.Parts.empty()) return;

        glm::vec3 spawnPos(0.0f, m_CurrentPackage.HalfExtent.y, 0.0f);
        if (m_CurrentPackage.IsPackage) {
            std::string rootTag = m_CurrentPackage.Name.empty() ? PathToUtf8(m_CurrentAssetPath.stem()) : m_CurrentPackage.Name;
            auto rootEntity = m_Scene->CreateEntity(rootTag);
            rootEntity.AddComponent<TransformComponent>(spawnPos, glm::vec3(1.0f));
            auto& rootHierarchy = rootEntity.AddComponent<HierarchyComponent>();

            rootEntity.AddComponent<CollisionShape3D>(CollisionShapeType::Box, m_CurrentPackage.HalfExtent, 0.70f, 0.15f);
            rootEntity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, true);
            if (m_PhysicsScene && m_Scene) {
                ScenePhysicsBridge::CreateBodyForEntity(*m_Scene, static_cast<entt::entity>(rootEntity), m_PhysicsScene);
                m_PhysicsScene->OptimizeBroadPhase();
            }

            for (size_t i = 0; i < m_CurrentPackage.Parts.size(); ++i) {
                const auto& part = m_CurrentPackage.Parts[i];
                auto childEntity = m_Scene->CreateEntity(part.Name);
                auto& ct = childEntity.AddComponent<TransformComponent>(part.LocalTranslation, part.LocalScale);
                ct.Rotation = part.LocalRotation;

                auto partFullPath = m_CurrentAssetPath.parent_path() / part.RelativePath;
                auto& mc = childEntity.AddComponent<MeshInstance3D>(
                    PathToUtf8(partFullPath),
                    part.LoadedMesh.SourceData.PatternMode,
                    part.LoadedMesh.SourceData.TileScale,
                    part.LoadedMesh.SourceData.ColorPrimary,
                    part.LoadedMesh.SourceData.ColorSecondary
                );
                mc.Source = std::make_shared<KiteMeshSource>(part.LoadedMesh.SourceData);

                childEntity.AddComponent<HierarchyComponent>(static_cast<entt::entity>(rootEntity));
                rootHierarchy.Children.push_back(static_cast<entt::entity>(childEntity));
            }
            KITE_INFO("AssetPreviewPanel: Instantiated package '{0}' ({1} subparts)", rootTag, m_CurrentPackage.Parts.size());
        } else {
            const auto& part = m_CurrentPackage.Parts[0];
            std::string tag = m_CurrentPackage.Name.empty() ? PathToUtf8(m_CurrentAssetPath.stem()) : m_CurrentPackage.Name;
            auto entity = m_Scene->CreateEntity(tag);
            entity.AddComponent<TransformComponent>(spawnPos, part.LocalScale);
            auto& mc = entity.AddComponent<MeshInstance3D>(
                PathToUtf8(m_CurrentAssetPath),
                part.LoadedMesh.SourceData.PatternMode,
                part.LoadedMesh.SourceData.TileScale,
                part.LoadedMesh.SourceData.ColorPrimary,
                part.LoadedMesh.SourceData.ColorSecondary
            );
            mc.Source = std::make_shared<KiteMeshSource>(part.LoadedMesh.SourceData);

            entity.AddComponent<CollisionShape3D>(CollisionShapeType::Box, part.LoadedMesh.SourceData.HalfExtent, 0.70f, 0.15f);
            entity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, true);
            if (m_PhysicsScene && m_Scene) {
                ScenePhysicsBridge::CreateBodyForEntity(*m_Scene, static_cast<entt::entity>(entity), m_PhysicsScene);
                m_PhysicsScene->OptimizeBroadPhase();
            }
            KITE_INFO("AssetPreviewPanel: Instantiated single mesh '{0}'", tag);
        }
    }

    void AssetPreviewPanel::SetPreviewMeshType(PreviewMeshType type) {
        m_GroundDistance = 0.f;
        m_PreviewMeshType = type;
        m_SceneNeedsRebuild = true;
        MarkPreviewDirty();
        if (IsMaterialPreview()) {
            const bool isFlatPlane = (type == PreviewMeshType::Plane || type == PreviewMeshType::SubdividedPlane);
            m_ObjectYaw = isFlatPlane ? 0.0f : 30.0f;
            m_ObjectPitch = isFlatPlane ? 0.0f : -15.0f;
            m_Zoom = 1.0f;
            m_PanOffset = glm::vec3(0.0f);
        }
    }

    void AssetPreviewPanel::LoadCustomPreviewMesh(const std::filesystem::path& meshPath) {
        if (!std::filesystem::exists(meshPath)) return;
        m_CustomMeshPath = meshPath;
        KiteLoadedPackage pkg = AssetSerializer::LoadPackage(meshPath);
        if (pkg.Success && !pkg.Parts.empty()) {
            m_TotalVertices = pkg.Parts[0].LoadedMesh.SourceData.Vertices.size();
            m_TotalTriangles = pkg.Parts[0].LoadedMesh.SourceData.Indices.size() / 3;
            m_SceneNeedsRebuild = true;
            SetPreviewMeshType(PreviewMeshType::Custom);
        }
    }

    void AssetPreviewPanel::UpdateMaterialPreview(const MaterialComponent& mat) {
        const bool backdropChanged = UsesRefractionPreview(m_ActiveMaterial) != UsesRefractionPreview(mat);
        m_ActiveMaterial = mat;
        StartMaterialTexturePreload(mat);
        if (!backdropChanged && m_PreviewEntity && m_PreviewScene && m_PreviewEntity.HasComponent<MaterialComponent>()) {
            ApplyPreviewMaterialToEntity();
        } else {
            m_SceneNeedsRebuild = true;
        }
        MarkPreviewDirty();

        if (!m_CurrentPackage.Parts.empty()) {
            m_CurrentPackage.Parts[0].LoadedMesh.SourceData.ColorPrimary = mat.AlbedoColor;
            m_CurrentPackage.Parts[0].LoadedMesh.SourceData.ColorSecondary = mat.AlbedoColor * 0.85f;
        }
    }

    void AssetPreviewPanel::SetSunAzimuth(float deg) {
        m_SunAzimuth = deg;
        m_LookDevConfig.KeyAzimuthDeg = deg;
        UpdatePreviewLighting();
    }

    void AssetPreviewPanel::SetSunElevation(float deg) {
        m_SunElevation = std::clamp(deg, 5.0f, 85.0f);
        m_LookDevConfig.KeyElevationDeg = m_SunElevation;
        UpdatePreviewLighting();
    }

    void AssetPreviewPanel::SetEnvironmentMode(PreviewEnvironmentMode mode) {
        m_LookDevConfig.Preset = (mode == PreviewEnvironmentMode::MatchScene)
            ? MaterialPreviewPreset::MatchScene
            : MaterialPreviewPreset::DarkStudio;
        if (m_EnvironmentMode == mode) return;
        m_EnvironmentMode = mode;
        m_PendingHistoryReset = true;
        m_SceneNeedsRebuild = true;
        MarkPreviewDirty();
    }

    void AssetPreviewPanel::SetPreviewPreset(MaterialPreviewPreset preset) {
        m_LookDevConfig.Preset = preset;
        m_EnvironmentMode = (preset == MaterialPreviewPreset::MatchScene)
            ? PreviewEnvironmentMode::MatchScene
            : PreviewEnvironmentMode::Studio;
        m_PendingHistoryReset = true;
        m_SceneNeedsRebuild = true;
        MarkPreviewDirty();
    }

    void AssetPreviewPanel::SetTessellationEnabled(bool enabled) {
        m_TessellationOverride = enabled;
        m_LookDevConfig.EnableTessellation = enabled;
        m_LookDevConfig.AutoTessellation = false;
        m_PendingHistoryReset = true;
        MarkPreviewDirty();
    }

    void AssetPreviewPanel::SetPreviewUVTiling(float tiling) {
        m_LookDevConfig.PreviewUVTiling = std::clamp(tiling, 0.25f, 8.0f);
        ApplyPreviewMaterialToEntity();
    }

    MaterialPreviewTelemetrySummary AssetPreviewPanel::GetTelemetrySummary() const {
        const bool isMaterial = IsMaterialPreview();
        const bool wantsTess = isMaterial &&
            MaterialPreviewEnvironment::ResolveEffectiveTessellation(m_LookDevConfig, &m_ActiveMaterial);
        return MaterialPreviewEnvironment::BuildTelemetrySummary(
            m_LookDevConfig,
            wantsTess,
            isMaterial ? &m_ActiveMaterial : nullptr,
            m_LastEffectiveRoute,
            m_HasMatchedSceneLights,
            m_LastMicroTriangles);
    }

    void AssetPreviewPanel::SetMatchSceneRenderPolicy(bool enabled) {
        if (m_MatchSceneRenderPolicy == enabled) return;
        m_MatchSceneRenderPolicy = enabled;
        m_PendingHistoryReset = true;
        MarkPreviewDirty();
    }

    void AssetPreviewPanel::SetSceneRenderSettings(const SceneRenderSettings& settings) {
        m_SceneRenderSettings = settings;
        m_HasSceneRenderSettings = true;
        if (m_MatchSceneRenderPolicy || m_EnvironmentMode == PreviewEnvironmentMode::MatchScene) {
            MarkPreviewDirty();
        }
    }

    void AssetPreviewPanel::ClearMatchedSceneLighting() {
        MaterialPreviewEnvironment::ClearMatchedSceneLighting(
            m_PreviewScene.get(), m_MatchedEnvEntities, m_HasMatchedSceneLights);
    }

    void AssetPreviewPanel::SyncMatchedSceneLighting() {
        if (!m_PreviewScene) return;

        auto applyStudio = [&]() {
            m_LookDevConfig.KeyAzimuthDeg = m_SunAzimuth;
            m_LookDevConfig.KeyElevationDeg = m_SunElevation;
            m_LookDevConfig.EnableKeyLight = m_EnableKeyLight;
            m_LookDevConfig.EnableRimLight = m_EnableSecondaryLight;
            const bool isTransparent = IsMaterialPreview() &&
                MaterialPreviewEnvironment::MaterialIsTransparentOrRefractive(m_ActiveMaterial);
            MaterialPreviewEnvironment::ApplyStudioEnvironmentToScene(
                *m_PreviewScene, m_LookDevConfig, isTransparent, m_PreviewLight, m_PreviewFillLight, m_PreviewSky);
        };

        if (m_EnvironmentMode == PreviewEnvironmentMode::Studio) {
            ClearMatchedSceneLighting();
            m_EnvironmentFallbackReason.clear();
            applyStudio();
            return;
        }

        if (!MaterialPreviewEnvironment::SyncMatchedSceneLighting(
                m_PreviewScene.get(), m_Scene, m_MatchedEnvEntities, m_HasMatchedSceneLights, m_EnvironmentFallbackReason)) {
            applyStudio();
            return;
        }
        MaterialPreviewEnvironment::DestroyStudioEnvironmentEntities(
            *m_PreviewScene, m_PreviewLight, m_PreviewFillLight, m_PreviewSky);
    }

} // namespace Kite
