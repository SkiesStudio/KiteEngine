#include <Kite/Path.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/AssetThumbnailManager.hpp>
#include <Kite/Application.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/TextureDescriptor.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/ViewRequest.hpp>
#include <Extensions/NRIHelper.h>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/Window.hpp>
#include <Kite/Log.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/FileSystem.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <chrono>

namespace Kite {

    AssetThumbnailManager* AssetThumbnailManager::s_Instance = nullptr;

    uint64_t AssetThumbnailManager::GetPreview(const std::filesystem::path& path) {
        return s_Instance ? s_Instance->GetOrCreateThumbnail(path) : 0;
    }

    AssetThumbnailManager::AssetThumbnailManager() {
        s_Instance = this;
    }

    AssetThumbnailManager::~AssetThumbnailManager() {
        Clear();
        if (s_Instance == this) {
            s_Instance = nullptr;
        }
    }

    void AssetThumbnailManager::InvalidateThumbnail(const std::filesystem::path& path) {
        std::string key = PathToUtf8(path.lexically_normal());
        m_GuiThumbnails.erase(key);
        std::vector<uint64_t> handles;
        std::vector<std::shared_ptr<RHI::RHITexture>> textures;
        if (auto it = m_ThumbnailCache.find(key); it != m_ThumbnailCache.end()) {
            handles.push_back(it->second);
            m_ThumbnailCache.erase(it);
        }
        if (auto it = m_RHIThumbnails.find(key); it != m_RHIThumbnails.end()) {
            textures.push_back(std::move(it->second));
            m_RHIThumbnails.erase(it);
        }
        m_ThumbnailDimensions.erase(key);
        m_MetaCache.erase(key);
        m_AssetRevisions.erase(key);
        m_LastRevisionCheckFrame.erase(key);
        m_SourceDependencies.erase(key);

        auto qIt = std::find(m_PendingQueue.begin(), m_PendingQueue.end(), path);
        if (qIt != m_PendingQueue.end()) {
            m_PendingQueue.erase(qIt);
        }
        m_PendingImageKeys.erase(key);
        m_PendingImageQueue.erase(
            std::remove_if(m_PendingImageQueue.begin(), m_PendingImageQueue.end(),
                [&](const PendingImageRequest& req) { return req.CacheKey == key; }),
            m_PendingImageQueue.end());

        RetireTextures(std::move(handles), std::move(textures));
    }

    void AssetThumbnailManager::Invalidate(const std::filesystem::path& path) {
        if (s_Instance) {
            s_Instance->InvalidateThumbnail(path);
        }
    }

    void AssetThumbnailManager::SetImGuiLayer(ImGuiLayer* layer) {
        m_ImGuiLayer = layer;
        m_TextureRegistrar = layer ? layer->GetTextureRegistrar() : GuiTextureRegistrar{};
        m_DeferredRelease = layer ? layer->GetDeferredReleaser() : GuiDeferredReleaser{};
    }

    void AssetThumbnailManager::RetireTextures(std::vector<uint64_t> /*handles*/,
            std::vector<std::shared_ptr<RHI::RHITexture>> textures) {
        if (textures.empty()) return;
        auto release = [textures = std::move(textures)] {};
        if (m_DeferredRelease) m_DeferredRelease(std::move(release));
    }

    void AssetThumbnailManager::Clear() {
        ++m_ImageJobGeneration;
        m_PendingImageKeys.clear();
        m_PendingImageQueue.clear();
        auto jobs = std::move(m_PendingImageJobs);
        m_PendingImageJobs.clear();
        for (auto& job : jobs) {
            if (job.Future.valid()) {
                job.Future.wait();
            }
        }
        m_GuiThumbnails.clear();
        std::vector<uint64_t> handles;
        std::vector<std::shared_ptr<RHI::RHITexture>> textures;
        for (const auto& entry : m_ThumbnailCache) if (entry.second) handles.push_back(entry.second);
        for (auto& entry : m_RHIThumbnails) textures.push_back(std::move(entry.second));
        RetireTextures(std::move(handles), std::move(textures));
        m_ThumbnailCache.clear();
        m_ThumbnailDimensions.clear();
        m_RHIThumbnails.clear();
        m_MetaCache.clear();
        m_AssetRevisions.clear();
        m_LastRevisionCheckFrame.clear();
        m_SourceDependencies.clear();
        m_PendingQueue.clear();
    }

    glm::vec2 AssetThumbnailManager::GetThumbnailDimensions(const std::filesystem::path& path) const {
        std::string key = PathToUtf8(path.lexically_normal());
        auto it = m_ThumbnailDimensions.find(key);
        if (it != m_ThumbnailDimensions.end()) {
            return it->second;
        }
        return glm::vec2(1.0f, 1.0f);
    }

    const AssetCachedMeta* AssetThumbnailManager::GetCachedMeta(const std::filesystem::path& path) const {
        std::string key = PathToUtf8(path.lexically_normal());
        auto it = m_MetaCache.find(key);
        if (it != m_MetaCache.end()) {
            return &it->second;
        }
        return nullptr;
    }

    uint64_t AssetThumbnailManager::GetRevision(const std::filesystem::path& path) const {
        uint64_t revision=FileSystem::GetSourceGeneration();
        auto append=[&](const auto& source) {
            std::error_code error;
            auto file=FileSystem::ResolveAssetPath(source);
            auto time=std::filesystem::last_write_time(file,error);
            const uint64_t value=error?0:static_cast<uint64_t>(time.time_since_epoch().count());
            revision^=value+0x9e3779b97f4a7c15ull+(revision<<6)+(revision>>2);
        };
        append(path);
        if(auto dependencies=m_SourceDependencies.find(PathToUtf8(path.lexically_normal()));dependencies!=m_SourceDependencies.end())
            for(const auto& source:dependencies->second)append(source);
        return revision;
    }

    uint64_t AssetThumbnailManager::GetOrCreateThumbnail(const std::filesystem::path& path) {


        std::string key = PathToUtf8(path.lexically_normal());
        auto found = m_AssetRevisions.find(key);
        if (found != m_AssetRevisions.end()) {
            const uint64_t srcGen = FileSystem::GetSourceGeneration();
            const auto checkIt = m_LastRevisionCheckFrame.find(key);
            const bool shouldPollRevision = (srcGen != m_LastSourceGeneration) ||
                (checkIt == m_LastRevisionCheckFrame.end()) ||
                (m_FrameCounter >= checkIt->second + 60ull);
            if (shouldPollRevision) {
                m_LastSourceGeneration = srcGen;
                m_LastRevisionCheckFrame[key] = m_FrameCounter;
                if (found->second != GetRevision(path)) {
                    InvalidateThumbnail(path);
                }
            }
        }
        if (auto it = m_ThumbnailCache.find(key); it != m_ThumbnailCache.end()) {
            if (auto lease = m_GuiThumbnails.find(key); lease != m_GuiThumbnails.end() && lease->second.IsValid()) {
                return lease->second.GetID();
            }
            if (it->second != 0) {
                return it->second;
            }
        }
        if (!m_ThumbnailCache.contains(key)) {
            while (m_ThumbnailCache.size() >= MaxCacheEntries) {
                InvalidateThumbnail(m_ThumbnailCache.begin()->first);
            }
        }

        auto ext = PathToUtf8(path.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });

        // Resolve source image path if this is a Texture descriptor or raw media
        std::filesystem::path imagePath;
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".hdr") {
            imagePath = FileSystem::ResolveAssetPath(path);
        } else if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(path)) == AssetKind::Texture) {
            TextureDescriptor desc;
            if (TextureDescriptor::Load(PathToUtf8(path), desc) && !desc.Source.empty()) {
                imagePath = FileSystem::ResolveAssetPath(desc.Source);
            }
        }

        if (!imagePath.empty()) {
            DrainReadyImageJobs(m_MaxGenerationsPerFrame);
            if (auto it = m_ThumbnailCache.find(key); it != m_ThumbnailCache.end()) {
                if (auto lease = m_GuiThumbnails.find(key); lease != m_GuiThumbnails.end() && lease->second.IsValid()) {
                    return lease->second.GetID();
                }
                if (it->second != 0) {
                    return it->second;
                }
            }
            if (!RHI::RHIDevice::Get().IsNativeReady()) return 0;
            if (!m_PendingImageKeys.contains(key) && m_PendingImageKeys.size() < MaxCacheEntries) {
                m_PendingImageKeys.insert(key);
                m_PendingImageQueue.push_back({key, path, imagePath, m_ImageJobGeneration});
            }
            PumpImageDecodeQueue();
            return 0;
        }


        // 3. 3D Meshes & Assemblies
        if (!RHI::RHIDevice::Get().IsNativeReady()) {
            return 0;
        }

        // Check if path is supported 3D format
        const auto kind=ext==".kiteasset"?AssetDSL::PeekAssetKindFromFile(PathToUtf8(path)):AssetKind::Unknown;
        bool isSupported = ((ext == ".kiteasset" && (kind == AssetKind::Material || kind == AssetKind::Mesh)) || ext == ".kitebin" ||
                            ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx");
        if (!isSupported) {
            return 0;
        }

        // Queue for background frame slicing
        if (m_PendingQueue.size() < MaxCacheEntries && std::find(m_PendingQueue.begin(), m_PendingQueue.end(), path) == m_PendingQueue.end()) {
            m_PendingQueue.push_back(path);
        }

        return 0;
    }

    void AssetThumbnailManager::PumpImageDecodeQueue() {
        while (!m_PendingImageQueue.empty() && m_PendingImageJobs.size() < MaxConcurrentImageDecodes) {
            PendingImageRequest req = std::move(m_PendingImageQueue.front());
            m_PendingImageQueue.erase(m_PendingImageQueue.begin());
            if (req.Generation != m_ImageJobGeneration || !m_PendingImageKeys.contains(req.CacheKey)) {
                continue;
            }
            if (m_ThumbnailCache.contains(req.CacheKey)) {
                m_PendingImageKeys.erase(req.CacheKey);
                continue;
            }
            ImageDecodeOptions opts{};
            opts.FlipVertically = false;
            opts.SRGB = true;
            opts.GenerateMips = false;
            opts.MaxResolution = m_ThumbnailResolution;
            opts.UsageHint = ImageUsageHint::Color_sRGB;
            auto future = std::async(std::launch::async, [p = std::move(req.ImagePath), opts]() {
                return LoadImageSource(p, opts);
            });
            m_PendingImageJobs.push_back({std::move(req.CacheKey), std::move(req.AssetPath), req.Generation, std::move(future)});
        }
    }

    void AssetThumbnailManager::DrainReadyImageJobs(size_t maxUploads) {
        if (m_PendingImageJobs.empty() || !RHI::RHIDevice::Get().IsNativeReady()) return;
        size_t uploaded = 0;
        for (size_t i = 0; i < m_PendingImageJobs.size() && uploaded < maxUploads;) {
            auto& job = m_PendingImageJobs[i];
            if (!job.Future.valid()) {
                m_PendingImageKeys.erase(job.CacheKey);
                m_PendingImageJobs.erase(m_PendingImageJobs.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }
            if (job.Future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                ++i;
                continue;
            }
            PendingImageJob finished = std::move(job);
            m_PendingImageJobs.erase(m_PendingImageJobs.begin() + static_cast<ptrdiff_t>(i));

            ImageSourceData source = finished.Future.get();
            const bool active = (finished.Generation == m_ImageJobGeneration) && m_PendingImageKeys.erase(finished.CacheKey) > 0;
            if (!active || m_ThumbnailCache.contains(finished.CacheKey)) {
                continue;
            }

            while (m_ThumbnailCache.size() >= MaxCacheEntries) {
                InvalidateThumbnail(m_ThumbnailCache.begin()->first);
            }

            std::shared_ptr<RHI::RHITexture> texture;
            const auto uploadFn = [&] {
                if (!RHI::RHIDevice::Get().CanCreateResources()) return;
                texture = ImageTextureCache::GetNative(source);
            };
            if (m_ImGuiLayer) m_ImGuiLayer->ExecuteOnOwnerThread(uploadFn);
            else ImGuiLayer::ExecuteOnActiveOwnerThread(uploadFn);

            if (!texture) {
                m_ThumbnailCache[finished.CacheKey] = 0;
                m_AssetRevisions[finished.CacheKey] = GetRevision(finished.AssetPath);
                m_LastRevisionCheckFrame[finished.CacheKey] = m_FrameCounter;
                ++uploaded;
                continue;
            }
            auto token = m_TextureRegistrar ? m_TextureRegistrar(*texture) : GuiTextureLease{};
            if (!token.IsValid()) {
                m_ThumbnailCache[finished.CacheKey] = 0;
                m_AssetRevisions[finished.CacheKey] = GetRevision(finished.AssetPath);
                m_LastRevisionCheckFrame[finished.CacheKey] = m_FrameCounter;
                ++uploaded;
                continue;
            }
            const auto id = token.GetID();
            m_ThumbnailDimensions[finished.CacheKey] = {texture->GetWidth(), texture->GetHeight()};
            m_AssetRevisions[finished.CacheKey] = GetRevision(finished.AssetPath);
            m_LastRevisionCheckFrame[finished.CacheKey] = m_FrameCounter;
            m_GuiThumbnails[finished.CacheKey] = std::move(token);
            m_RHIThumbnails[finished.CacheKey] = std::move(texture);
            m_ThumbnailCache[finished.CacheKey] = id;
            ++uploaded;
        }
    }

    void AssetThumbnailManager::OnUpdate() {
        ++m_FrameCounter;
        if (!RHI::RHIDevice::Get().IsNativeReady()) return;
        DrainReadyImageJobs(m_MaxGenerationsPerFrame);
        PumpImageDecodeQueue();
        if (m_PendingQueue.empty()) return;

        size_t count = 0;
        while (!m_PendingQueue.empty() && count < m_MaxGenerationsPerFrame) {
            auto path = m_PendingQueue.front();
            m_PendingQueue.erase(m_PendingQueue.begin());

            std::string key = PathToUtf8(path.lexically_normal());
            if (m_ThumbnailCache.find(key) != m_ThumbnailCache.end()) {
                continue;
            }

            uint64_t handle = 0;
            while(m_ThumbnailCache.size()>=MaxCacheEntries) InvalidateThumbnail(m_ThumbnailCache.begin()->first);
            AssetCachedMeta meta;
            if (RenderThumbnail(path, handle, meta)) {
                m_ThumbnailCache[key] = handle;
                m_MetaCache[key] = meta;
            } else {
                m_ThumbnailCache[key] = 0; // Mark failed to avoid infinite retry
            }
            count++;
            m_AssetRevisions[key]=GetRevision(path);
            m_LastRevisionCheckFrame[key]=m_FrameCounter;
        }
    }

    bool AssetThumbnailManager::RenderThumbnail(const std::filesystem::path& path, uint64_t& outTexHandle, AssetCachedMeta& outMeta) {
        if (!std::filesystem::exists(path)) return false;
        auto ext = PathToUtf8(path.extension());
        std::transform(ext.begin(),ext.end(),ext.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
        RenderWorld world;
        glm::vec3 minimum(1e9f), maximum(-1e9f);
        outMeta.Name = PathToUtf8(path.stem());
        auto bounds = [&](const glm::mat4& matrix, const auto& vertices, size_t indices) {
            for (const auto& vertex : vertices) {
                const auto position = glm::vec3(matrix * glm::vec4(vertex, 1));
                minimum = glm::min(minimum, position); maximum = glm::max(maximum, position);
            }
            outMeta.VertexCount += vertices.size(); outMeta.TriangleCount += indices / 3;
        };
        if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(path))==AssetKind::Material) {
            MaterialComponent material;
            if (!SceneHierarchyPanel::LoadMaterialAsset(path, material)) return false;
            Scene scene; auto sphere = scene.CreateEntity("Material thumbnail");
            sphere.AddComponent<MeshInstance3D>().AssetPath = "builtin://sphere";
            sphere.AddComponent<MaterialComponent>() = material;
            world = ExtractRenderWorld(scene); minimum = glm::vec3(-1); maximum = glm::vec3(1);
        } else if (ext == ".kiteasset" && PrefabSerializer::IsPrefabFile(path)) {
            const auto prefab = PrefabSerializer::LoadPrefabDocument(path);
            if (!prefab.IsValid) return false;
            Scene scene;
            if (!PrefabSerializer::InstantiateDocument(prefab, &scene, nullptr, glm::vec3(0.0f), nullptr, true, false)) return false;
            world = ExtractRenderWorld(scene);
            for (const auto& mesh : world.Meshes) {
                const auto* meshRec = world.FindMeshRecord(mesh);
                const std::string meshURI = meshRec ? meshRec->MeshURI : std::string{};
                if (const auto builtin = ParseBuiltinMesh(meshURI)) {
                    const auto* definition = GetBuiltinMeshDefinition(*builtin);
                    const auto half = definition->Radius > 0 ? glm::vec3(definition->Radius, definition->Height > 0 ? definition->Height * 0.5f : definition->Radius, definition->Radius) : glm::vec3(definition->Size * 0.5f);
                    std::vector<glm::vec3> corners;
                    for (int z : {-1,1}) for (int y : {-1,1}) for (int x : {-1,1}) corners.emplace_back(half * glm::vec3(x,y,z));
                    bounds(mesh.WorldTransform, corners, 0);
                } else {
                    const auto source = AssetSerializer::LoadMesh(FileSystem::ResolveAssetPath(meshURI));
                    if (!source.Success) return false;
                    bounds(mesh.WorldTransform, source.SourceData.Vertices, source.SourceData.Indices.size());
                }
            }
        } else {
            const auto package = AssetSerializer::LoadPackage(path);
            if (!package.Success) return false;
            for (const auto& part : package.Parts) {
                if (!part.LoadedMesh.Success) return false;
                RenderMeshInstance mesh{};
                RenderMeshRecord meshRec{};
                RenderMaterialRecord matRec{};
                meshRec.MeshURI = (path.parent_path()/part.RelativePath).string();
                meshRec.Source = std::make_shared<KiteMeshSource>(part.LoadedMesh.SourceData);
                mesh.WorldTransform = glm::translate(glm::mat4(1), part.LocalTranslation) * glm::mat4_cast(part.LocalRotation) * glm::scale(glm::mat4(1), part.LocalScale);
                matRec.AlbedoColor = meshRec.Source->ColorPrimary; matRec.SecondaryColor = meshRec.Source->ColorSecondary;
                matRec.PatternMode = meshRec.Source->PatternMode; matRec.TileScale = glm::vec2(meshRec.Source->TileScale);
                bounds(mesh.WorldTransform, meshRec.Source->Vertices, meshRec.Source->Indices.size());
                world.EmplaceMeshInstance(mesh, std::move(meshRec), std::move(matRec));
            }
        }
        if (world.Meshes.empty() || !world.ErrorMessage.empty() || minimum.x > maximum.x) return false;
        std::vector<std::filesystem::path> dependencies;
        auto dependency=[&](const std::string& source) {if(!source.empty() && !ParseBuiltinMesh(source))dependencies.emplace_back(source);};
        for(const auto& mesh:world.Meshes) {
            const auto* meshRec = world.FindMeshRecord(mesh);
            const auto& matRec = world.GetMaterialRecord(mesh);
            if (meshRec) dependency(meshRec->MeshURI);
            dependency(matRec.MaterialPath);
            if(auto material=matRec.RHIMaterialAsset) for(uint32_t slot=0;slot<static_cast<uint32_t>(RHI::RHITextureSlot::Count);++slot)
                dependency(material->GetTexturePath(static_cast<RHI::RHITextureSlot>(slot)));
            if(matRec.UseCustomShader) {
                dependency(matRec.CustomShaderPath);
                const auto includes=RHI::RHIShaderCompiler::ExtractIncludeDependencies(FileSystem::ResolveAssetPath(matRec.CustomShaderPath));
                dependencies.insert(dependencies.end(),includes.begin(),includes.end());
            } else if (matRec.UseMaterialGraph && !matRec.MaterialPath.empty()) {
                const auto resolvedGraph = FileSystem::ResolveAssetPath(PathFromUtf8(matRec.MaterialPath));
                if (MaterialGraphSession::InspectMaterialAssetFile(resolvedGraph) == MaterialAssetFormat::Graph) {
                    MaterialGraphDocument doc;
                    if (MaterialGraph::Load(resolvedGraph, doc)) {
                        for (const auto& node : doc.Nodes) {
                            for (const auto& prop : node.Properties) {
                                if (prop.Name == "texturePath") {
                                    if (const auto* s = std::get_if<std::string>(&prop.Value)) {
                                        dependency(*s);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        m_SourceDependencies[PathToUtf8(path.lexically_normal())]=std::move(dependencies);
        outMeta.Center = (minimum + maximum) * 0.5f; outMeta.BoundingSize = maximum - minimum;
        outMeta.MaxDimension = std::max({outMeta.BoundingSize.x, outMeta.BoundingSize.y, outMeta.BoundingSize.z, 0.05f});
        outMeta.SubPartCount = world.Meshes.size(); outMeta.IsPackage = world.Meshes.size() > 1;
        for (auto& mesh : world.Meshes) mesh.WorldTransform = glm::translate(glm::mat4(1), -outMeta.Center) * mesh.WorldTransform;
        RenderDirectionalLight key; key.Direction = glm::normalize(glm::vec3(0.5f,0.85f,0.6f)); key.CastsShadows = false;
        world.DirectionalLight = key;
        RenderDirectionalLight fill; fill.Direction = glm::normalize(glm::vec3(-0.4f,0.5f,-0.6f)); fill.Intensity = 0.35f;
        world.AdditionalDirectionalLights.push_back(fill);
        ViewRequest request; request.Kind = RenderViewKind::Thumbnail; request.Width = request.Height = m_ThumbnailResolution;
        request.Settings.EnableShadows = request.Settings.EnableSkybox = false;
        request.Settings.ClearColor = {0.11f,0.13f,0.17f,1}; request.Name = "Thumbnail " + PathToUtf8(path.filename());
        const float distance = outMeta.MaxDimension * 1.85f;
        const glm::vec3 position = glm::normalize(glm::vec3(0.6f,0.45f,0.8f)) * distance;
        request.Camera = PerspectiveCamera(45,1,0.01f,distance*6);
        request.Camera.SetViewMatrix(glm::lookAt(position,glm::vec3(0),glm::vec3(0,1,0)),position);
        const auto cacheKey = PathToUtf8(path.lexically_normal());
        if (!RHI::RHIDevice::Get().IsNativeReady()) return false;
        std::shared_ptr<RHI::RHIViewTargets> targets;
        bool renderOk = false;
        auto renderThumbFn = [&] {
            if (!RHI::RHIDevice::Get().CanSubmit()) return;
            targets = std::make_shared<RHI::RHIViewTargets>();
            RHI::RHIViewTargetDesc desc; desc.Width = desc.Height = m_ThumbnailResolution;
            if (!targets->Configure(desc)) return;
            request.ViewTargets = targets;
            renderOk = RenderService::Get().RenderView(world, request).Success;
        };
        if (m_ImGuiLayer) {
            if (!m_ImGuiLayer->ExecuteOnOwnerThread(renderThumbFn)) return false;
        } else if (!ImGuiLayer::ExecuteOnActiveOwnerThread(renderThumbFn)) {
            return false;
        }
        if (!renderOk || !targets) return false;
        auto* color = targets->Get(RHI::RHIViewTarget::Color);
        auto lease = m_TextureRegistrar ? m_TextureRegistrar(*color) : GuiTextureLease{};
        if (!lease.IsValid()) return false;
        outTexHandle = lease.GetID(); m_GuiThumbnails[cacheKey] = std::move(lease);
        m_RHIThumbnails[cacheKey] = std::shared_ptr<RHI::RHITexture>(targets,color);
        m_ThumbnailDimensions[cacheKey] = {m_ThumbnailResolution,m_ThumbnailResolution};
        return true;
    }
}
