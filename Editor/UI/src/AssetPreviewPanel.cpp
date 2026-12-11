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
#include <Kite/AssetPreviewPanel.hpp>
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
#include <Kite/FileSystem.hpp>
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/Log.hpp>
#include <imgui.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <array>
#include <vector>
#include <functional>

namespace Kite {
    namespace {
        bool UsesRefractionPreview(const MaterialComponent& material) {
            return RHI::RHIDevice::Get().IsNativeReady() && material.SurfaceType == SurfaceType::Transparent &&
                !material.UseCustomShader && !material.UseMaterialGraph && material.RefractionEnabled;
        }

        struct PreviewTextureSpec {
            std::string Path;
            bool ColorSRGB = false;
        };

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
    }

    AssetPreviewPanel::AssetPreviewPanel() = default;

    AssetPreviewPanel::~AssetPreviewPanel() {
        ShutdownPreview();
    }
    void AssetPreviewPanel::ShutdownPreview() {
        RetirePendingPreloads(true);
        m_MatchedEnvEntities.clear();
        m_HasMatchedSceneLights = false;
        m_PreviewLight = {};
        m_PreviewFillLight = {};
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
        comp = m_TexturePreloadPending ? StripPreviewTextureMaps(m_ActiveMaterial) : m_ActiveMaterial;
        comp.SyncToRHI();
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
        if (m_PreviewLight && m_PreviewLight.HasComponent<DirectionalLightComponent>()) {
            auto& dlc = m_PreviewLight.GetComponent<DirectionalLightComponent>();
            dlc.Intensity = m_EnableKeyLight ? 1.0f : 0.0f;
            dlc.AmbientIntensity = m_EnableKeyLight ? 0.65f : 0.25f;
        }
        if (m_PreviewFillLight && m_PreviewFillLight.HasComponent<DirectionalLightComponent>()) {
            auto& flc = m_PreviewFillLight.GetComponent<DirectionalLightComponent>();
            flc.Intensity = m_EnableSecondaryLight ? 1.0f : 0.0f;
        }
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
        }
    }

    void AssetPreviewPanel::SetSceneContext(Scene* scene, PhysicsScene* physicsScene, const SceneSerializerContext* serializerContext) {
        m_Scene = scene;
        m_PhysicsScene = physicsScene;
        m_SerializerContext = serializerContext;

        if (m_HasAsset) m_SceneNeedsRebuild=true;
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
        m_CurrentAssetPath = assetPath;
        m_LastMaterialDecalEligible = true;
        m_LastMaterialDecalSummary.clear();
        if (assetPath.empty() || !std::filesystem::exists(assetPath)) {
            RetirePendingPreloads(false);
            m_PreloadedTextureSignature.clear();
            m_HasAsset = false;
            m_IsPrefab = false;
            m_CurrentPackage = {};
            m_CurrentPrefab = {};
            return;
        }

        std::string ext = PathToUtf8(assetPath.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);

        const AssetKind dslKind = (ext == ".kiteasset") ? AssetDSL::PeekAssetKindFromFile(PathToUtf8(assetPath)) : AssetKind::Unknown;
        bool isMaterial = (dslKind == AssetKind::Material);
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
            m_CurrentPackage = {};
            m_CurrentPrefab = {};
            return;
        }

        if (isMaterial) {
            MaterialComponent mat;
            if (SceneHierarchyPanel::LoadMaterialAsset(assetPath, mat)) {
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
            return;
        }

        m_IsPrefab = false;
        m_CurrentPackage = AssetSerializer::LoadPackage(assetPath);
        if (!m_CurrentPackage.Success || m_CurrentPackage.Parts.empty()) {
            m_HasAsset = false;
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
    }

    bool AssetPreviewPanel::IsMaterialPreview() const {
        return !m_CurrentAssetPath.empty() && m_CurrentAssetPath.extension() == ".kiteasset"
            && AssetDSL::PeekAssetKindFromFile(PathToUtf8(m_CurrentAssetPath)) == AssetKind::Material;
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
        m_PreviewMeshType = type;
        m_SceneNeedsRebuild = true;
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

        if (!m_CurrentPackage.Parts.empty()) {
            m_CurrentPackage.Parts[0].LoadedMesh.SourceData.ColorPrimary = mat.AlbedoColor;
            m_CurrentPackage.Parts[0].LoadedMesh.SourceData.ColorSecondary = mat.AlbedoColor * 0.85f;
        }
    }

    void AssetPreviewPanel::SetSunAzimuth(float deg) {
        m_SunAzimuth = deg;
        if (m_PreviewLight && m_PreviewScene && m_PreviewLight.HasComponent<DirectionalLightComponent>()) {
            m_PreviewLight.GetComponent<DirectionalLightComponent>().Azimuth = m_SunAzimuth;
        }
    }

    void AssetPreviewPanel::SetSunElevation(float deg) {
        m_SunElevation = std::clamp(deg, 5.0f, 85.0f);
        if (m_PreviewLight && m_PreviewScene && m_PreviewLight.HasComponent<DirectionalLightComponent>()) {
            m_PreviewLight.GetComponent<DirectionalLightComponent>().Elevation = m_SunElevation;
        }
    }

    void AssetPreviewPanel::SetEnvironmentMode(PreviewEnvironmentMode mode) {
        if (m_EnvironmentMode == mode) return;
        m_EnvironmentMode = mode;
        m_PendingHistoryReset = true;
        m_SceneNeedsRebuild = true;
    }

    void AssetPreviewPanel::SetMatchSceneRenderPolicy(bool enabled) {
        if (m_MatchSceneRenderPolicy == enabled) return;
        m_MatchSceneRenderPolicy = enabled;
        m_PendingHistoryReset = true;
    }

    void AssetPreviewPanel::SetSceneRenderSettings(const SceneRenderSettings& settings) {
        m_SceneRenderSettings = settings;
        m_HasSceneRenderSettings = true;
    }

    void AssetPreviewPanel::ClearMatchedSceneLighting() {
        if (m_PreviewScene) {
            auto& reg = m_PreviewScene->GetRegistry();
            for (Entity ent : m_MatchedEnvEntities) {
                if (ent && reg.valid(static_cast<entt::entity>(ent))) {
                    m_PreviewScene->DestroyEntity(ent);
                }
            }
        }
        m_MatchedEnvEntities.clear();
        m_HasMatchedSceneLights = false;
    }

    void AssetPreviewPanel::SyncMatchedSceneLighting() {
        if (!m_PreviewScene) return;

        auto ensureStudioLights = [&]() {
            if (!m_PreviewFillLight || !m_PreviewScene->GetRegistry().valid(static_cast<entt::entity>(m_PreviewFillLight))) {
                m_PreviewFillLight = m_PreviewScene->CreateEntity("PreviewFillLight");
                auto& flc = m_PreviewFillLight.AddComponent<DirectionalLightComponent>();
                flc.Azimuth = 0.0f;
                flc.Elevation = -90.0f;
                flc.Color = glm::vec3(0.7f);
                flc.Intensity = m_EnableSecondaryLight ? 1.0f : 0.0f;
                flc.AmbientIntensity = 0.65f;
                flc.CastShadows = false;
            }
            if (!m_PreviewLight || !m_PreviewScene->GetRegistry().valid(static_cast<entt::entity>(m_PreviewLight))) {
                m_PreviewLight = m_PreviewScene->CreateEntity("PreviewSunLight");
                auto& dlc = m_PreviewLight.AddComponent<DirectionalLightComponent>();
                dlc.Azimuth = m_SunAzimuth;
                dlc.Elevation = m_SunElevation;
                dlc.Color = glm::vec3(1.0f);
                dlc.Intensity = m_EnableKeyLight ? 1.0f : 0.0f;
                dlc.AmbientIntensity = m_EnableKeyLight ? 0.65f : 0.25f;
                dlc.CastShadows = false;
            }
        };

        auto destroyStudioLights = [&]() {
            auto& reg = m_PreviewScene->GetRegistry();
            if (m_PreviewLight && reg.valid(static_cast<entt::entity>(m_PreviewLight))) {
                m_PreviewScene->DestroyEntity(m_PreviewLight);
            }
            if (m_PreviewFillLight && reg.valid(static_cast<entt::entity>(m_PreviewFillLight))) {
                m_PreviewScene->DestroyEntity(m_PreviewFillLight);
            }
            m_PreviewLight = {};
            m_PreviewFillLight = {};
        };

        if (m_EnvironmentMode == PreviewEnvironmentMode::Studio) {
            ClearMatchedSceneLighting();
            m_EnvironmentFallbackReason.clear();
            ensureStudioLights();
            return;
        }

        std::vector<entt::entity> sourceEnvEntities;
        if (m_Scene && m_Scene->CanMutate()) {
            auto& srcReg = m_Scene->GetRegistry();
            auto maybeAdd = [&](entt::entity id) {
                if (std::find(sourceEnvEntities.begin(), sourceEnvEntities.end(), id) == sourceEnvEntities.end()) {
                    sourceEnvEntities.push_back(id);
                }
            };
            for (auto id : srcReg.view<DirectionalLightComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<SkyboxComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<ReflectionProbeComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<VolumetricFogComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<DDGIProbeGridComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<PointLightComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<SpotLightComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<RectLightComponent>()) maybeAdd(id);
        }

        if (sourceEnvEntities.empty()) {
            ClearMatchedSceneLighting();
            m_EnvironmentFallbackReason = m_Scene
                ? "Fallback: Studio lighting (active scene has no lights or skybox)"
                : "Fallback: Studio lighting (no active scene)";
            ensureStudioLights();
            return;
        }

        m_EnvironmentFallbackReason.clear();
        destroyStudioLights();

        auto& srcReg = m_Scene->GetRegistry();
        auto& dstReg = m_PreviewScene->GetRegistry();

        auto computeMatchID = [&](entt::entity srcEnt) -> uint64_t {
            uint64_t base = srcReg.all_of<IDComponent>(srcEnt)
                ? static_cast<uint64_t>(srcReg.get<IDComponent>(srcEnt).ID)
                : static_cast<uint64_t>(entt::to_integral(srcEnt) + 1u);
            return base ? base : 1ULL;
        };

        std::unordered_map<uint64_t, Entity> existingByID;
        for (Entity prev : m_MatchedEnvEntities) {
            if (prev && dstReg.valid(static_cast<entt::entity>(prev))) {
                existingByID[static_cast<uint64_t>(prev.GetUUID())] = prev;
            }
        }

        std::vector<Entity> nextMatched;
        nextMatched.reserve(sourceEnvEntities.size());
        for (entt::entity srcEnt : sourceEnvEntities) {
            const uint64_t matchID = computeMatchID(srcEnt);
            Entity dstEnt;
            if (auto it = existingByID.find(matchID); it != existingByID.end()) {
                dstEnt = it->second;
                existingByID.erase(it);
            } else {
                const std::string tag = srcReg.all_of<TagComponent>(srcEnt)
                    ? srcReg.get<TagComponent>(srcEnt).Tag
                    : "MatchedEnv";
                dstEnt = m_PreviewScene->CreateEntityWithUUID(UUID(matchID), tag);
            }

            if (dstEnt && dstEnt.HasComponent<TransformComponent>()) {
                const glm::mat4 worldMat = m_Scene->GetWorldTransform(srcEnt);
                const glm::vec3 axisX(worldMat[0]);
                const glm::vec3 axisY(worldMat[1]);
                const glm::vec3 axisZ(worldMat[2]);
                auto safeLen = [](const glm::vec3& v) {
                    const float len = glm::length(v);
                    return (std::isfinite(len) && len > 1e-5f) ? len : 1.0f;
                };
                const glm::vec3 scale(safeLen(axisX), safeLen(axisY), safeLen(axisZ));
                auto& dstTc = dstEnt.GetComponent<TransformComponent>();
                dstTc.Translation = glm::vec3(worldMat[3]);
                dstTc.Scale = scale;
                const glm::mat3 rotMat(axisX / scale.x, axisY / scale.y, axisZ / scale.z);
                dstTc.Rotation = glm::normalize(glm::quat_cast(rotMat));
            }

            auto syncComp = [&]<typename T>() {
                if (srcReg.all_of<T>(srcEnt)) {
                    dstReg.emplace_or_replace<T>(static_cast<entt::entity>(dstEnt), srcReg.get<T>(srcEnt));
                } else {
                    dstReg.remove<T>(static_cast<entt::entity>(dstEnt));
                }
            };
            syncComp.template operator()<DirectionalLightComponent>();
            syncComp.template operator()<SkyboxComponent>();
            syncComp.template operator()<ReflectionProbeComponent>();
            syncComp.template operator()<VolumetricFogComponent>();
            syncComp.template operator()<DDGIProbeGridComponent>();
            syncComp.template operator()<PointLightComponent>();
            syncComp.template operator()<SpotLightComponent>();
            syncComp.template operator()<RectLightComponent>();

            nextMatched.push_back(dstEnt);
        }

        for (auto& [unusedID, staleEnt] : existingByID) {
            if (staleEnt && dstReg.valid(static_cast<entt::entity>(staleEnt))) {
                m_PreviewScene->DestroyEntity(staleEnt);
            }
        }
        m_MatchedEnvEntities = std::move(nextMatched);
        m_HasMatchedSceneLights = true;
    }

    SceneRenderSettings AssetPreviewPanel::BuildEffectivePreviewSettings(bool isMaterial, bool wantsSSS) const {
        SceneRenderSettings settings = (m_MatchSceneRenderPolicy && m_HasSceneRenderSettings)
            ? m_SceneRenderSettings
            : SceneRenderSettings{};

        if (!m_MatchSceneRenderPolicy || !m_HasSceneRenderSettings) {
            settings.EnableToneMapping = true;
            settings.ToneMappingMode = 0;
            settings.EnableFXAA = true;
            settings.EnableTAA = false;
            settings.EnableAutoExposure = false;
            settings.EnableVirtualShadowMaps = false;
            settings.EnableVolumetricFog = false;
            settings.EnableGTAO = false;
            settings.EnableContactShadows = false;
            settings.EnableSSR = false;
            settings.EnableBloom = false;
        }

        settings.Wireframe = m_WireframeMode;
        settings.ShowPhysicsDebug = false;
        settings.EnablePlanarReflections = false;
        settings.EnableStudioLightLobes = false;

        const bool usingMatchedScene = (m_EnvironmentMode == PreviewEnvironmentMode::MatchScene && m_HasMatchedSceneLights);
        if (!usingMatchedScene) {
            settings.EnableShadows = false;
            settings.EnableSkybox = false;
            settings.EnableVolumetricFog = false;
            settings.EnableDDGI = false;
            settings.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
        } else {
            bool hasSky = false, hasFog = false, hasDDGI = false;
            if (m_PreviewScene) {
                const auto& reg = m_PreviewScene->GetRegistry();
                for (auto id : reg.view<SkyboxComponent>()) {
                    if (reg.get<SkyboxComponent>(id).Enabled) { hasSky = true; break; }
                }
                for (auto id : reg.view<VolumetricFogComponent>()) {
                    if (reg.get<VolumetricFogComponent>(id).Enabled) { hasFog = true; break; }
                }
                for (auto id : reg.view<DDGIProbeGridComponent>()) {
                    if (reg.get<DDGIProbeGridComponent>(id).Enabled) { hasDDGI = true; break; }
                }
            }
            if (!m_MatchSceneRenderPolicy || !m_HasSceneRenderSettings) {
                settings.EnableShadows = true;
                settings.EnableSkybox = hasSky;
                settings.EnableVolumetricFog = hasFog;
                settings.EnableDDGI = false;
            } else {
                settings.EnableSkybox = settings.EnableSkybox && hasSky;
                settings.EnableVolumetricFog = settings.EnableVolumetricFog && hasFog;
                settings.EnableDDGI = settings.EnableDDGI && hasDDGI;
            }
            settings.ClearColor = settings.EnableSkybox
                ? glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)
                : glm::vec4(0.06f, 0.07f, 0.09f, 1.0f);
        }

        const bool needsSingleSample = wantsSSS || (isMaterial && UsesRefractionPreview(m_ActiveMaterial));
        settings.MSAASamples = needsSingleSample ? 1u : 4u;
        if (!needsSingleSample && m_MatchSceneRenderPolicy && m_HasSceneRenderSettings) {
            settings.MSAASamples = m_SceneRenderSettings.MSAASamples;
        }
        return settings;
    }

    void AssetPreviewPanel::RebuildPreviewScene() {
        if (!m_PreviewScene) {
            m_PreviewScene = std::make_shared<Scene>();
        }
        ClearMatchedSceneLighting();
        m_PreviewLight = {};
        m_PreviewFillLight = {};
        m_PreviewScene->Clear();
        // Mesh parts share one transform. Lights remain outside this hierarchy.
        m_PreviewEntity = m_PreviewScene->CreateEntity("PreviewObject");

        bool isMaterial = (!m_CurrentAssetPath.empty() && 
                           m_CurrentAssetPath.extension() == ".kiteasset" && 
                           AssetDSL::PeekAssetKindFromFile(PathToUtf8(m_CurrentAssetPath)) == AssetKind::Material);

        if (isMaterial) {
            auto& tc = m_PreviewEntity.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(0.0f);
            tc.Scale = glm::vec3(1.0f);

            auto& mc = m_PreviewEntity.AddComponent<MeshInstance3D>();
            switch (m_PreviewMeshType) {
                case PreviewMeshType::Sphere:
                    mc.AssetPath = "builtin://sphere";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
                    break;
                case PreviewMeshType::Cube:
                    mc.AssetPath = "builtin://cube";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
                    break;
                case PreviewMeshType::Cylinder:
                    mc.AssetPath = "builtin://cylinder";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetCylinder();
                    break;
                case PreviewMeshType::Plane:
                    mc.AssetPath = "builtin://plane";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetPlane();
                    break;
                case PreviewMeshType::SubdividedPlane:
                    mc.AssetPath = "builtin://subdivided_plane";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetSubdividedPlane();
                    break;
                case PreviewMeshType::Custom:
                    if (!m_CustomMeshPath.empty()) {
                        mc.AssetPath = PathToUtf8(m_CustomMeshPath);
                        mc.RHIMeshAsset.reset();
                    }
                    break;
            }

            auto& matComp = m_PreviewEntity.AddComponent<MaterialComponent>(
                m_TexturePreloadPending ? StripPreviewTextureMaps(m_ActiveMaterial) : m_ActiveMaterial);
            matComp.SyncToRHI();
            if (UsesRefractionPreview(matComp)) {
                // ImGui's checkerboard is drawn after the viewport. Put an opaque
                // reference in the scene so refraction can sample its edges.
                auto addBackdrop = [&](const char* name, glm::vec3 position, glm::vec3 size, float luminance) {
                    auto part = m_PreviewScene->CreateEntity(name);
                    auto& transform = part.GetComponent<TransformComponent>();
                    transform.Translation = position;
                    transform.Scale = size;
                    part.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
                    auto& material = part.AddComponent<MaterialComponent>();
                    material.AlbedoColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
                    material.EnableSpecularHighlights = false;
                    material.EmissionColor = glm::vec3(luminance);
                    material.EmissionIntensity = 1.0f;
                };
                addBackdrop("Refraction backdrop", {0.0f, 0.0f, -4.5f}, {32.0f, 10.0f, 0.1f}, 0.14f);
                for (int stripe = -4; stripe <= 4; ++stripe)
                    addBackdrop("Refraction stripe", {stripe * 0.8f, 0.0f, -4.4f}, {0.36f, 10.0f, 0.04f}, 0.7f);
            }
        } else if (m_IsPrefab) {
            auto centeredRoot = m_PreviewScene->CreateEntity("Prefab origin");
            centeredRoot.SetParent(m_PreviewEntity, false);
            centeredRoot.GetComponent<TransformComponent>().Translation = -m_Center;
            Entity prefabRoot = PrefabSerializer::InstantiateDocument(
                m_CurrentPrefab, m_PreviewScene.get(), nullptr, glm::vec3(0.0f), m_SerializerContext, true, false);
            if (prefabRoot) {
                prefabRoot.SetParent(centeredRoot, false);
            }
        } else {
            for (size_t i = 0; i < m_CurrentPackage.Parts.size(); ++i) {
                const auto& part = m_CurrentPackage.Parts[i];
                auto partEnt = m_PreviewScene->CreateEntity(part.Name.empty() ? "Part" : part.Name);
                partEnt.SetParent(m_PreviewEntity, false);
                auto& ptc = partEnt.GetComponent<TransformComponent>();
                ptc.Translation = part.LocalTranslation - m_Center;
                ptc.Rotation = part.LocalRotation;
                ptc.Scale = part.LocalScale;

                auto& pmc = partEnt.AddComponent<MeshInstance3D>();
                if (!m_CurrentAssetPath.empty()) {
                    auto partFullPath = m_CurrentAssetPath.parent_path() / part.RelativePath;
                    pmc.AssetPath = PathToUtf8(partFullPath);
                }
                pmc.Source=std::make_shared<KiteMeshSource>(part.LoadedMesh.SourceData);
                pmc.Color1 = part.LoadedMesh.SourceData.ColorPrimary;
                pmc.Color2 = part.LoadedMesh.SourceData.ColorSecondary;
                pmc.PatternMode = part.LoadedMesh.SourceData.PatternMode;
                pmc.TileScale = part.LoadedMesh.SourceData.TileScale;
            }
        }

        SyncMatchedSceneLighting();

        m_SceneNeedsRebuild = false;
    }

    void AssetPreviewPanel::RenderPreview(float width, float height) {
        if (!m_HasAsset) return;

        PollMaterialTexturePreload();

        if (m_SceneNeedsRebuild || !m_PreviewScene) {
            RebuildPreviewScene();
        }
        if (!m_PreviewScene) return;

        if (m_EnvironmentMode == PreviewEnvironmentMode::MatchScene) {
            SyncMatchedSceneLighting();
        }

        // Apply manual rotation even while automatic rotation is paused.
        if (m_PreviewEntity && m_PreviewEntity.HasComponent<TransformComponent>()) {
            auto& tc = m_PreviewEntity.GetComponent<TransformComponent>();
            tc.Translation = m_PanOffset;
            tc.Rotation = GetPreviewRotation();
            tc.Scale = glm::vec3(GetPreviewScale());
        }

        // Camera setup
        float pitchRad = glm::radians(m_Pitch);
        float yawRad = glm::radians(m_Yaw);
        bool isMaterial = IsMaterialPreview();
        float distance = m_MaxDim * (isMaterial ? 3.0f : 2.2f);

        glm::vec3 camPos = glm::vec3(
            distance * std::cos(pitchRad) * std::sin(yawRad),
            distance * std::sin(pitchRad),
            distance * std::cos(pitchRad) * std::cos(yawRad)
        );

        // Two fixed world-space lights, independent of all mouse gestures.
        if (m_PreviewLight && m_PreviewLight.HasComponent<DirectionalLightComponent>()) {
            auto& dlc = m_PreviewLight.GetComponent<DirectionalLightComponent>();
            dlc.Elevation = m_SunElevation;
            dlc.Azimuth = m_SunAzimuth;
            dlc.Intensity = m_EnableKeyLight ? 1.0f : 0.0f;
            dlc.AmbientIntensity = m_EnableKeyLight ? 0.65f : 0.25f;
        }
        if (m_PreviewFillLight && m_PreviewFillLight.HasComponent<DirectionalLightComponent>()) {
            auto& flc = m_PreviewFillLight.GetComponent<DirectionalLightComponent>();
            flc.Intensity = m_EnableSecondaryLight ? 1.0f : 0.0f;
        }

        float aspect = (height > 0.0f) ? (width / height) : 1.0f;
        // Built-in material meshes have unit radius. Keep the whole sphere in frame at the default zoom.
        PerspectiveCamera camera(45.0f, aspect, 0.05f, distance * 8.0f);
        glm::mat4 view = glm::lookAt(camPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        camera.SetViewMatrix(view, camPos);

        SceneRenderSettings settings = BuildEffectivePreviewSettings(isMaterial, false);
        const uint32_t probeSampleCount = (!m_MatchSceneRenderPolicy || !m_HasSceneRenderSettings || isMaterial) ? 1u : settings.MSAASamples;
        const bool wantsSSS = m_PreviewScene &&
            Kite::SceneRequiresSubsurfacePass(*m_PreviewScene, settings, probeSampleCount);
        settings = BuildEffectivePreviewSettings(isMaterial, wantsSSS);
        m_LastEffectiveSettings = settings;

        ViewRequest request;
        request.Kind = RenderViewKind::AssetPreview;
        request.Width = m_ViewportWidth;
        request.Height = m_ViewportHeight;
        request.Camera = camera;
        request.CameraCut = m_PendingHistoryReset;
        request.DeltaTime = ImGui::GetIO().DeltaTime;
        request.Settings = settings;
        request.Name = "AssetPreview";
        if (m_EnvironmentMode == PreviewEnvironmentMode::MatchScene && m_HasMatchedSceneLights && m_Scene) {
            const auto lifetime = m_Scene->GetLifetime();
            request.ReflectionCaptureSource = RenderWorld::SceneIdentity{
                m_Scene->GetInstanceId(), lifetime ? lifetime->Epoch.load(std::memory_order_relaxed) : 0};
        }

        const auto authoredFog = m_PreviewScene ? Kite::ExtractVolumetricFog(*m_PreviewScene) : std::nullopt;
        const auto authoredDDGI = m_PreviewScene ? Kite::ExtractDDGIProbeGrid(*m_PreviewScene) : std::nullopt;
        if (RHI::RHIDevice::Get().IsNativeReady() && m_RHIViewport && m_RHIViewport->IsValid()) {
            if (!m_RHIViewport->SetRenderOptions(settings, authoredFog ? &*authoredFog : nullptr,
                                                 authoredDDGI ? &*authoredDDGI : nullptr, wantsSSS)) {
                m_RenderDiagnostic = "Preview target reconfiguration failed";
                return;
            }
            request.ColorTarget = m_RHIViewport->GetColorTexture();
            request.DepthTarget = m_RHIViewport->GetDepthTexture();
            request.ViewTargets = m_RHIViewport->GetTargets();
        } else {
            m_RenderDiagnostic = "Asset preview RHI target unavailable";
            return;
        }

        RenderWorld previewWorld;
        RenderService::ExtractViewWorld(*m_PreviewScene, request, previewWorld);

        RenderResult result{};
        auto renderFn = [&] {
            result = RenderService::Get().RenderView(std::move(previewWorld), request);
        };
        if (m_ImGuiLayer) {
            if (!m_ImGuiLayer->ExecuteOnOwnerThread(renderFn)) {
                m_RenderDiagnostic = "Asset preview owner-thread marshal failed";
                return;
            }
        } else {
            ImGuiLayer::ExecuteOnActiveOwnerThread(renderFn);
        }
        m_LastEffectiveRoute = result.EffectiveRoute;
        m_RenderDiagnostic=result.ErrorMessage;
        if (result.Success) m_PendingHistoryReset = false;
        std::vector<std::string> readiness;
        m_PreviewScene->ExtensionsReady(readiness);
        readiness.insert(readiness.end(), result.Fallbacks.begin(), result.Fallbacks.end());
        if (m_MatchSceneRenderPolicy && m_HasSceneRenderSettings) {
            if (m_SceneRenderSettings.EnablePlanarReflections)
                readiness.emplace_back("Planar reflections require a scene reflector and are disabled in Asset Preview.");
            if (settings.MSAASamples != m_SceneRenderSettings.MSAASamples)
                readiness.emplace_back("Asset Preview uses single-sample targets for material refraction or subsurface scattering.");
        }
        for (const auto& diagnostic : readiness) {
            if (!m_RenderDiagnostic.empty()) m_RenderDiagnostic += '\n';
            m_RenderDiagnostic += diagnostic;
        }
        if (!result.Success) KITE_CORE_WARN("Asset preview failed: {0}",m_RenderDiagnostic);
    }

    void AssetPreviewPanel::RenderPreviewViewport() {
        if (!m_HasAsset) return;

        if (m_TurntableActive && !m_IsViewportHovered) {
            m_ObjectYaw += ImGui::GetIO().DeltaTime * m_TurntableSpeed * 30.0f;
            if (m_ObjectYaw > 360.0f) m_ObjectYaw -= 360.0f;
        }

        bool isMaterial = IsMaterialPreview();
        float uiScale = ImGui::GetFontSize() / 15.5f;
        float availW = ImGui::GetContentRegionAvail().x;
        float viewportH = std::clamp(availW * 0.54f, 150.0f, 240.0f);

        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 p1 = ImVec2(p0.x + availW, p0.y + viewportH);
        ImDrawList* drawList = ImGui::GetWindowDrawList();

        // 1. Godot-style Checkerboard background grid (Refined Neutral Mid-Gray Studio)
        const float tileSize = 32.0f * uiScale;
        for (float y = p0.y; y < p1.y; y += tileSize) {
            for (float x = p0.x; x < p1.x; x += tileSize) {
                int cx = static_cast<int>((x - p0.x) / tileSize);
                int cy = static_cast<int>((y - p0.y) / tileSize);
                ImU32 col = ((cx + cy) % 2 == 0) ? IM_COL32(128, 128, 128, 255) : IM_COL32(64, 64, 64, 255);
                ImVec2 tileMax(std::min(x + tileSize, p1.x), std::min(y + tileSize, p1.y));
                drawList->AddRectFilled(ImVec2(x, y), tileMax, col);
            }
        }

        // 2. Render 3D Scene into Viewport
        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (!m_RHIViewport && m_ImGuiLayer) {
                InitRHI(m_ImGuiLayer);
            }
            if (m_RHIViewport && m_RHIViewport->IsValid()) {
                const auto width = static_cast<uint32_t>(std::max(1.0f, availW));
                const auto height = static_cast<uint32_t>(viewportH);
                if ((width == m_RHIViewport->GetWidth() && height == m_RHIViewport->GetHeight()) ||
                    m_RHIViewport->Resize(width, height)) {
                    m_ViewportWidth = width;
                    m_ViewportHeight = height;
                    RenderPreview(availW, viewportH);
                } else {
                    m_RenderDiagnostic = "Preview target resize failed";
                }
                uint64_t rhiTexID = m_RHIViewport->GetImTextureID();
                if (rhiTexID != 0) {
                    glm::vec2 uv0 = m_RHIViewport->GetUV0();
                    glm::vec2 uv1 = m_RHIViewport->GetUV1();
                    const ImVec2 imgMin = ImGui::GetCursorScreenPos();
                    ImGui::Image((ImTextureID)(intptr_t)rhiTexID, ImVec2(availW, viewportH), ImVec2(uv0.x, uv0.y), ImVec2(uv1.x, uv1.y));
                    if (m_TexturePreloadPending) {
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        const char* loadingLabel = "Loading textures...";
                        const ImVec2 txtSz = ImGui::CalcTextSize(loadingLabel);
                        const ImVec2 pad(10.0f, 5.0f);
                        const float badgeH = txtSz.y + pad.y * 2.0f;
                        const ImVec2 boxMin(imgMin.x + 8.0f, imgMin.y + viewportH - badgeH - 8.0f);
                        const ImVec2 boxMax(boxMin.x + txtSz.x + pad.x * 2.0f, boxMin.y + badgeH);
                        dl->AddRectFilled(boxMin, boxMax, IM_COL32(20, 20, 20, 205), 4.0f);
                        dl->AddText(ImVec2(boxMin.x + pad.x, boxMin.y + pad.y), IM_COL32(228, 168, 72, 255), loadingLabel);
                    }
                }
            }
        } else {
            ImGui::Dummy(ImVec2(availW, viewportH));
        }

        m_IsViewportHovered = ImGui::IsItemHovered();

        // Drag & Drop custom mesh into preview turntable
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                const wchar_t* pathStr = (const wchar_t*)payload->Data;
                std::filesystem::path droppedPath(pathStr);
                std::string ext = PathToUtf8(droppedPath.extension());
                std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });
                if (ext == ".obj" || ext == ".glb" || ext == ".gltf" ||
                    (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(droppedPath)) == AssetKind::Mesh)) {
                    LoadCustomPreviewMesh(droppedPath);
                }
            }
            ImGui::EndDragDropTarget();
        }

        // Flat, inset icon strips match the reference without covering the material.
        // Place every button explicitly: ImGui's normal line flow would put the
        // second light at the left edge instead of below the first one.
        const float inset = 2.0f * uiScale;
        const float buttonSize = 28.0f * uiScale;
        const float rowStep = 32.0f * uiScale;
        const float iconSize = 16.0f * uiScale;
        drawList->PushClipRect(p0, p1, true);
        const ImVec2 savedCursor = ImGui::GetCursorScreenPos();
        auto DrawPreviewIcon = [&](const char* id, EditorIconId iconId, const char* fallback,
                                   ImVec2 position, bool enabled, const char* tooltip) {
            ImGui::SetCursorScreenPos(position);
            ImGui::PushID(id);
            bool clicked = ImGui::InvisibleButton("##button", ImVec2(buttonSize, buttonSize));
            bool hovered = ImGui::IsItemHovered();
            if (hovered || ImGui::IsItemActive()) m_IsViewportHovered = false;
            if (hovered) {
                ImGui::SetTooltip("%s", tooltip);
            }

            // Crisp translucent pill backdrop so icons never sink into checkerboard tiles
            const ImVec2 pMax(position.x + buttonSize, position.y + buttonSize);
            const ImVec4 pillBg = enabled
                ? EditorTheme::AccentBlueSoft
                : (hovered ? EditorTheme::WithAlpha(EditorTheme::BgHover, 0.92f) : EditorTheme::BgFloatingHud);
            const ImVec4 pillBorder = enabled
                ? EditorTheme::AccentBlue
                : (hovered ? EditorTheme::BorderStrong : EditorTheme::BorderHud);
            drawList->AddRectFilled(position, pMax, EditorTheme::ToU32(pillBg), 5.0f * uiScale);
            drawList->AddRect(position, pMax, EditorTheme::ToU32(pillBorder), 5.0f * uiScale, 0, 1.0f);

            ImU32 tint = enabled ? EditorTheme::ToU32(GetEditorIconSemanticColor(iconId))
                                 : (hovered ? IM_COL32(235, 235, 235, 245) : IM_COL32(190, 190, 190, 225));
            ImVec2 iconPos(position.x + (buttonSize - iconSize) * 0.5f,
                           position.y + (buttonSize - iconSize) * 0.5f);
            if (!EditorIconAtlas::Get().Draw(drawList, iconPos, iconSize, iconId, tint)) {
                ImVec2 textSize = ImGui::CalcTextSize(fallback);
                drawList->AddText(ImVec2(position.x + (buttonSize - textSize.x) * 0.5f,
                                         position.y + (buttonSize - textSize.y) * 0.5f), tint, fallback);
            }
            ImGui::PopID();
            return clicked;
        };

        if (isMaterial) {
            float left = p0.x + inset;
            float right = p1.x - inset - buttonSize;
            if (DrawPreviewIcon("sphere", EditorIconId::MeshSphere, "O", ImVec2(left, p0.y + inset),
                                m_PreviewMeshType == PreviewMeshType::Sphere, "Preview on sphere"))
                SetPreviewMeshType(PreviewMeshType::Sphere);
            if (DrawPreviewIcon("cube", EditorIconId::MeshCube, "#", ImVec2(left, p0.y + inset + rowStep),
                                m_PreviewMeshType == PreviewMeshType::Cube, "Preview on cube"))
                SetPreviewMeshType(PreviewMeshType::Cube);
            if (DrawPreviewIcon("plane", EditorIconId::MeshPlane, "-", ImVec2(left, p0.y + inset + rowStep * 2.0f),
                                m_PreviewMeshType == PreviewMeshType::Plane, "Preview on quad"))
                SetPreviewMeshType(PreviewMeshType::Plane);
            if (DrawPreviewIcon("light1", EditorIconId::LightKey, "1", ImVec2(right, p0.y + inset),
                                m_EnableKeyLight, "Toggle first light")) {
                m_EnableKeyLight = !m_EnableKeyLight;
                UpdatePreviewLighting();
            }
            if (DrawPreviewIcon("light2", EditorIconId::LightFill, "2", ImVec2(right, p0.y + inset + rowStep),
                                m_EnableSecondaryLight, "Toggle second light")) {
                m_EnableSecondaryLight = !m_EnableSecondaryLight;
                UpdatePreviewLighting();
            }
        }
        drawList->PopClipRect();
        ImGui::SetCursorScreenPos(savedCursor);
        ImGui::Dummy(ImVec2(0.0f, 0.0f));

        // Keep extra preview actions available without adding toolbar clutter.
        if (m_IsViewportHovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
            ImGui::OpenPopup("PreviewOptions");
        if (ImGui::BeginPopup("PreviewOptions")) {
            ImGui::MenuItem("Auto-rotate", nullptr, &m_TurntableActive);
            if (ImGui::BeginMenu("Preview mesh")) {
                if (ImGui::MenuItem("Sphere")) SetPreviewMeshType(PreviewMeshType::Sphere);
                if (ImGui::MenuItem("Cube")) SetPreviewMeshType(PreviewMeshType::Cube);
                if (ImGui::MenuItem("Quad")) SetPreviewMeshType(PreviewMeshType::Plane);
                if (ImGui::MenuItem("Subdivided Plane")) SetPreviewMeshType(PreviewMeshType::SubdividedPlane);
                if (ImGui::MenuItem("Cylinder")) SetPreviewMeshType(PreviewMeshType::Cylinder);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Lighting Environment")) {
                if (ImGui::MenuItem("Studio Lighting", nullptr, m_EnvironmentMode == PreviewEnvironmentMode::Studio)) {
                    SetEnvironmentMode(PreviewEnvironmentMode::Studio);
                }
                if (ImGui::MenuItem("Match Active Scene", nullptr, m_EnvironmentMode == PreviewEnvironmentMode::MatchScene)) {
                    SetEnvironmentMode(PreviewEnvironmentMode::MatchScene);
                }
                ImGui::Separator();
                bool matchPolicy = m_MatchSceneRenderPolicy;
                if (ImGui::MenuItem("Match Scene/Runtime Render Policy", nullptr, &matchPolicy)) {
                    SetMatchSceneRenderPolicy(matchPolicy);
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Reset preview")) {
                const bool isFlatPlane =
                    m_PreviewMeshType == PreviewMeshType::Plane ||
                    m_PreviewMeshType == PreviewMeshType::SubdividedPlane;
                m_Pitch = isMaterial ? 0.0f : 20.0f;
                m_Yaw = isMaterial ? 0.0f : 35.0f;
                m_ObjectPitch = isMaterial && !isFlatPlane ? -15.0f : 0.0f;
                m_ObjectYaw = isMaterial && !isFlatPlane ? 30.0f : 0.0f;
                m_Zoom = 1.0f;
                m_PanOffset = glm::vec3(0.0f);
                m_SunAzimuth = 45.0f;
                m_SunElevation = 35.264f;
                m_EnableKeyLight = true;
                m_EnableSecondaryLight = true;
                m_SceneNeedsRebuild = true;
            }
            ImGui::EndPopup();
        }
        if (ImGui::IsPopupOpen("PreviewOptions")) m_IsViewportHovered = false;

        if (!m_EnvironmentFallbackReason.empty()) {
            drawList->PushClipRect(p0, p1, true);
            const ImVec2 msgSize = ImGui::CalcTextSize(m_EnvironmentFallbackReason.c_str());
            const ImVec2 boxMin(p0.x + 8.0f * uiScale, p1.y - msgSize.y - 14.0f * uiScale);
            const ImVec2 boxMax(boxMin.x + msgSize.x + 12.0f * uiScale, p1.y - 6.0f * uiScale);
            drawList->AddRectFilled(boxMin, boxMax, IM_COL32(28, 24, 16, 215), 3.0f * uiScale);
            drawList->AddText(ImVec2(boxMin.x + 6.0f * uiScale, boxMin.y + 4.0f * uiScale),
                              IM_COL32(255, 200, 90, 255), m_EnvironmentFallbackReason.c_str());
            drawList->PopClipRect();
        }

        // Full-width resource type row with Slate Obsidian surface and border
        const float footerGap = 4.0f * uiScale;
        const float footerHeight = 32.0f * uiScale;
        ImVec2 footer0(p0.x, p1.y + footerGap);
        ImVec2 footer1(p1.x, footer0.y + footerHeight);
        drawList->AddRectFilled(footer0, footer1, EditorTheme::ToU32(EditorTheme::BgElevated), 4.0f * uiScale);
        drawList->AddRect(footer0, footer1, EditorTheme::ToU32(EditorTheme::BorderSubtle), 4.0f * uiScale, 0, 1.0f);
        std::string badgeText = isMaterial ? "BaseMaterial3D" : (m_IsPrefab ? "Prefab3D" : "MeshInstance3D");
        if (m_EnvironmentMode == PreviewEnvironmentMode::MatchScene) {
            badgeText += m_HasMatchedSceneLights ? " [Match Scene]" : " [Studio Fallback]";
        }
        ImVec2 textSize = ImGui::CalcTextSize(badgeText.c_str());
        float labelWidth = textSize.x + iconSize + 6.0f * uiScale;
        float labelX = p0.x + (availW - labelWidth) * 0.5f;
        const EditorIconId footerIcon = isMaterial ? EditorIconId::Material : (m_IsPrefab ? EditorIconId::Prefab : EditorIconId::Mesh);
        ImVec2 iconPos(labelX, footer0.y + (footerHeight - iconSize) * 0.5f);
        EditorIconAtlas::Get().Draw(drawList, iconPos, iconSize, footerIcon,
                                    EditorTheme::ToU32(GetEditorIconSemanticColor(footerIcon)));
        drawList->AddText(ImVec2(labelX + iconSize + 6.0f * uiScale, footer0.y + (footerHeight - textSize.y) * 0.5f),
                          IM_COL32(210, 210, 210, 255), badgeText.c_str());
        ImGui::SetCursorScreenPos(footer0);
        ImGui::Dummy(ImVec2(availW, footerHeight));
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(PathToUtf8(m_CurrentAssetPath.filename()).c_str());
            if (!m_LastEffectiveRoute.EffectiveGeometryRoute.empty()) {
                ImGui::Separator();
                ImGui::Text("Route: %s | Lighting: %s | Material: %s",
                            m_LastEffectiveRoute.EffectiveGeometryRoute.c_str(),
                            m_LastEffectiveRoute.EffectiveLightingRoute.c_str(),
                            m_LastEffectiveRoute.EffectiveMaterialRoute.c_str());
                ImGui::Text("Probes: %s (%s) | Decals: %s",
                            m_LastEffectiveRoute.EffectiveProbeStorageMode.c_str(),
                            m_LastEffectiveRoute.ProbeStorageSummary.c_str(),
                            m_LastEffectiveRoute.EffectiveDecalRoute.c_str());
            }
            if (!m_LastMaterialDecalSummary.empty()) {
                ImGui::TextColored(
                    m_LastMaterialDecalEligible ? ImVec4(0.46f, 0.86f, 0.56f, 1.0f) : ImVec4(0.96f, 0.62f, 0.34f, 1.0f),
                    "Decal Eligibility: %s", m_LastMaterialDecalSummary.c_str());
            }
            if (!m_RenderDiagnostic.empty()) {
                ImGui::Separator();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
                ImGui::TextUnformatted(m_RenderDiagnostic.c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::EndTooltip();
        }

        if (m_IsViewportHovered) {
            // Zoom scales the object, leaving the camera and lights fixed.
            float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.0f) {
                m_Zoom -= wheel * 0.12f;
                m_Zoom = std::clamp(m_Zoom, 0.25f, 4.0f);
            }

            // Left drag rotates the object around its center, not the camera.
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                ImVec2 delta = ImGui::GetIO().MouseDelta;
                m_ObjectYaw += delta.x * 0.75f;
                m_ObjectPitch += delta.y * 0.75f;
                m_ObjectPitch = std::clamp(m_ObjectPitch, -85.0f, 85.0f);
            }

            // Pan moves the object along the fixed camera's screen axes.
            if (ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
                ImVec2 delta = ImGui::GetIO().MouseDelta;
                float cameraYaw = glm::radians(m_Yaw);
                float cameraPitch = glm::radians(m_Pitch);
                glm::vec3 right(std::cos(cameraYaw), 0.0f, -std::sin(cameraYaw));
                glm::vec3 up(-std::sin(cameraPitch) * std::sin(cameraYaw), std::cos(cameraPitch),
                             -std::sin(cameraPitch) * std::cos(cameraYaw));
                m_PanOffset += (right * delta.x - up * delta.y) * 0.005f * m_MaxDim;
            }
        }
    }

    void AssetPreviewPanel::OnImGuiRender(bool* p_open) {
        if (p_open && !*p_open) return;

        ImGui::Begin("Asset Preview", p_open);

        if (!m_HasAsset) {
            ImGui::Spacing();
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.45f, 0.70f, 0.95f, 1.0f), "  No 3D Asset Selected");
            ImGui::Spacing();
            ImGui::TextDisabled("  Click any 3D model asset (.kiteasset, .glb, .obj)\n  in the Content Browser to inspect it in 3D.");
            ImGui::End();
            return;
        }

        RenderPreviewViewport();

        ImGui::Spacing();

        // Action Buttons
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.48f, 0.78f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.25f, 0.58f, 0.90f, 1.0f));
        if (ImGui::Button("+ Instantiate into Scene", ImVec2(-1.0f, 28.0f))) {
            SpawnCurrentAssetIntoScene();
        }
        ImGui::PopStyleColor(2);

        ImGui::End();
    }

}
