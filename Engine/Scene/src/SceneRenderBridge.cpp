#include <Axle/SceneRenderBridge.hpp>
#include <Axle/SceneVFXSystem.hpp>
#include <Axle/Scene.hpp>
#include <Axle/GLSkeletalMeshAdapter.hpp>
#include <Axle/MeshResourceResolver.hpp>
#include <Axle/SceneMeshResourceResolver.hpp>
#include <Axle/SceneData.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/RenderCommand.hpp>
#include <Axle/VertexArray.hpp>
#include <Axle/Buffer.hpp>
#include <Axle/SkinningPipeline.hpp>
#include <Axle/MaterialCache.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/AssetSerializer.hpp>
#include <Axle/FileSystem.hpp>
#include <algorithm>

namespace Axle {

    std::shared_ptr<VertexArray> CreateVertexArrayFromMeshSource(const AxleMeshSource& source) {
        if (source.Vertices.empty()) return nullptr;

        glm::vec3 minBound(1e9f);
        glm::vec3 maxBound(-1e9f);
        for (const auto& v : source.Vertices) {
            minBound = glm::min(minBound, v);
            maxBound = glm::max(maxBound, v);
        }
        glm::vec3 size = glm::max(maxBound - minBound, glm::vec3(0.01f));

        std::vector<f32> vertexBufferData;
        vertexBufferData.reserve(source.Vertices.size() * 5);
        for (size_t i = 0; i < source.Vertices.size(); ++i) {
            const auto& v = source.Vertices[i];
            vertexBufferData.push_back(v.x);
            vertexBufferData.push_back(v.y);
            vertexBufferData.push_back(v.z);
            float u = source.UVs.size() == source.Vertices.size() ? source.UVs[i].x : (v.x - minBound.x) / size.x;
            float v_coord = source.UVs.size() == source.Vertices.size() ? source.UVs[i].y : (v.z - minBound.z) / size.z;
            vertexBufferData.push_back(u);
            vertexBufferData.push_back(v_coord);
        }

        auto va = std::make_shared<VertexArray>();
        auto vb = std::make_shared<VertexBuffer>(vertexBufferData.data(), static_cast<u32>(vertexBufferData.size() * sizeof(f32)));
        vb->SetLayout({
            { ShaderDataType::Float3, "a_Position" },
            { ShaderDataType::Float2, "a_TexCoord" }
        });
        va->AddVertexBuffer(vb);

        auto ib = std::make_shared<IndexBuffer>(source.Indices.data(), static_cast<u32>(source.Indices.size()));
        va->SetIndexBuffer(ib);
        return va;
    }

    static bool GetPrimaryDirectionalLightInternal(const SceneData& scene, DirectionalLightComponent& outLight) {
        const auto& reg = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        auto view = reg.view<DirectionalLightComponent>();
        for (auto entity : view) {
            if (!IsEntityVisible(reg, entity, isRuntime)) continue;
            outLight = view.get<DirectionalLightComponent>(entity);
            return true;
        }
        return false;
    }

    static bool GetPrimarySkyboxInternal(const SceneData& scene, SkyboxComponent& outSkybox) {
        const auto& reg = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        auto view = reg.view<SkyboxComponent>();
        for (auto entity : view) {
            if (!IsEntityVisible(reg, entity, isRuntime)) continue;
            outSkybox = view.get<SkyboxComponent>(entity);
            return true;
        }
        return false;
    }

    void SceneRenderBridge::RenderGeometryPass(SceneData& scene, const PerspectiveCamera& camera, Shader& shader,
                                               const glm::mat4& lightSpaceMatrix, const glm::vec3& lightDir, int shadowMapSlot,
                                               const std::vector<glm::mat4>& cascadeMatrices,
                                               const std::vector<float>& cascadeSplitDistances) {
        auto& registry = scene.GetRegistry();

        // 1. Query active directional sun light in scene
        DirectionalLightComponent sunLight;
        bool hasSunLight = GetPrimaryDirectionalLightInternal(scene, sunLight);

        glm::vec3 activeLightDir = hasSunLight ? sunLight.GetDirection() : lightDir;
        glm::vec3 activeLightColor = hasSunLight ? sunLight.Color : glm::vec3(0.0f);
        float activeIntensity = hasSunLight ? sunLight.Intensity : 0.0f;
        float activeAmbient = hasSunLight ? sunLight.AmbientIntensity : 0.0f;
        int activeShadows = (hasSunLight && sunLight.CastShadows) ? 1 : 0;
        float activeExposure = hasSunLight ? sunLight.Exposure : 1.0f;
        int activeToneMapping = hasSunLight ? sunLight.ToneMappingMode : 0;
        float activeGamma = hasSunLight ? sunLight.Gamma : 2.2f;

        // 2. Bind shader & setup camera, CSM, and light uniforms
        shader.Bind();
        shader.SetMat4("u_ViewProjection", camera.GetViewProjectionMatrix());
        shader.SetMat4("u_View", camera.GetViewMatrix());
        shader.SetMat4("u_LightSpaceMatrix", lightSpaceMatrix);

        if (!cascadeMatrices.empty()) {
            shader.SetMat4Array("u_CascadeLightSpaceMatrices", cascadeMatrices.data(), static_cast<u32>(cascadeMatrices.size()));
        }
        if (!cascadeSplitDistances.empty()) {
            shader.SetFloatArray("u_CascadeSplitDistances", cascadeSplitDistances.data(), static_cast<u32>(cascadeSplitDistances.size()));
        }

        shader.SetFloat3("u_LightDir", activeLightDir);
        shader.SetFloat3("u_LightColor", activeLightColor);
        shader.SetFloat("u_LightIntensity", activeIntensity);
        shader.SetFloat("u_AmbientIntensity", activeAmbient);
        shader.SetInt("u_ShadowsEnabled", activeShadows);
        shader.SetInt("u_ShadowMap", shadowMapSlot);
        shader.SetFloat("u_ShadowBias", (hasSunLight && sunLight.ShadowBias > 0.0f) ? sunLight.ShadowBias : 0.0008f);
        shader.SetFloat("u_ShadowSlopeBias", (hasSunLight && sunLight.ShadowSlopeBias > 0.0f) ? sunLight.ShadowSlopeBias : 0.0020f);
        shader.SetFloat("u_ShadowNormalBias", (hasSunLight && sunLight.ShadowNormalBias > 0.0f) ? sunLight.ShadowNormalBias : 0.0150f);
        shader.SetFloat("u_ShadowFilterRadius", (hasSunLight && sunLight.ShadowFilterRadius > 0.0f) ? sunLight.ShadowFilterRadius : 1.0f);

        shader.SetFloat("u_Exposure", activeExposure);
        shader.SetInt("u_ToneMappingMode", activeToneMapping);
        shader.SetFloat("u_Gamma", activeGamma);

        // 3. Query active atmospheric skybox for hemisphere ambient irradiance
        SkyboxComponent skybox;
        bool hasSkybox = GetPrimarySkyboxInternal(scene, skybox);
        int useHemisphereAmbient = (hasSkybox && skybox.Enabled && skybox.EnvironmentLighting && skybox.HemisphereAmbient) ? 1 : 0;
        glm::vec3 skyZenith = hasSkybox ? skybox.ZenithColor : glm::vec3(0.18f, 0.42f, 0.78f);
        glm::vec3 skyHorizon = hasSkybox ? skybox.HorizonColor : glm::vec3(0.70f, 0.82f, 0.95f);
        glm::vec3 skyGround = hasSkybox ? skybox.GroundColor : glm::vec3(0.18f, 0.16f, 0.14f);

        shader.SetFloat3("u_CameraPos", camera.GetPosition());
        shader.SetInt("u_UseHemisphereAmbient", useHemisphereAmbient);
        shader.SetFloat3("u_SkyZenithColor", skyZenith);
        shader.SetFloat3("u_SkyHorizonColor", skyHorizon);
        shader.SetFloat3("u_SkyGroundColor", skyGround);

        // 4. Upload dynamic Point Lights
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        auto pointLightView = registry.view<PointLightComponent, TransformComponent>();
        int numPointLights = 0;
        for (auto entity : pointLightView) {
            if (numPointLights >= 4) break;
            if (!IsEntityVisible(registry, entity, isRuntime)) continue;
            const auto& plc = pointLightView.get<PointLightComponent>(entity);
            if (plc.Intensity <= 0.0f) continue;
            glm::mat4 worldTransform = scene.GetWorldTransform(entity);
            glm::vec3 worldPos = glm::vec3(worldTransform[3]);

            std::string prefix = "u_PointLights[" + std::to_string(numPointLights) + "].";
            shader.SetFloat3(prefix + "Position", worldPos);
            shader.SetFloat3(prefix + "Color", plc.Color);
            shader.SetFloat(prefix + "Intensity", plc.Intensity);
            shader.SetFloat(prefix + "Radius", plc.Radius);
            numPointLights++;
        }
        shader.SetInt("u_NumPointLights", numPointLights);

        // 5. Upload dynamic Spot Lights
        auto spotLightView = registry.view<SpotLightComponent, TransformComponent>();
        int numSpotLights = 0;
        for (auto entity : spotLightView) {
            if (numSpotLights >= 4) break;
            if (!IsEntityVisible(registry, entity, isRuntime)) continue;
            const auto& slc = spotLightView.get<SpotLightComponent>(entity);
            if (!slc.Enabled || slc.Intensity <= 0.0f) continue;
            glm::mat4 worldTransform = scene.GetWorldTransform(entity);
            glm::vec3 worldPos = glm::vec3(worldTransform[3]);
            glm::vec3 worldDir = glm::normalize(glm::vec3(worldTransform * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f)));

            std::string prefix = "u_SpotLights[" + std::to_string(numSpotLights) + "].";
            shader.SetFloat3(prefix + "Position", worldPos);
            shader.SetFloat3(prefix + "Direction", worldDir);
            shader.SetFloat3(prefix + "Color", slc.Color);
            shader.SetFloat(prefix + "Intensity", slc.Intensity);
            shader.SetFloat(prefix + "Range", slc.Range);
            shader.SetFloat(prefix + "InnerCutOff", std::cos(glm::radians(slc.InnerConeAngle)));
            shader.SetFloat(prefix + "OuterCutOff", std::cos(glm::radians(slc.OuterConeAngle)));
            numSpotLights++;
        }
        shader.SetInt("u_NumSpotLights", numSpotLights);

        // Texture sampler slot assignments
        shader.SetInt("u_AlbedoMap", 0);
        shader.SetInt("u_NormalMap", 2);
        shader.SetInt("u_RoughnessMap", 3);
        shader.SetInt("u_MetallicMap", 4);
        shader.SetInt("u_IrradianceMap", 5);
        shader.SetInt("u_PrefilterMap", 6);
        shader.SetInt("u_BRDFLUT", 7);

        int useIBL = (hasSkybox && skybox.Enabled && skybox.EnvironmentLighting &&
                      skybox.Type == SkyboxType::HDRCubemap && !skybox.HDRPath.empty()) ? 1 : 0;
        shader.SetInt("u_UseIBL", useIBL);
        shader.SetFloat("u_EnvironmentIntensity", hasSkybox ? skybox.Intensity : 1.0f);
        shader.SetFloat("u_EnvironmentRotation", useIBL ? skybox.EnvironmentRotation : 0.0f);

        // Default texture & material parameters
        shader.SetInt("u_UseAlbedoMap", 0);
        shader.SetInt("u_UseNormalMap", 0);
        shader.SetInt("u_UseRoughnessMap", 0);
        shader.SetInt("u_UseMetallicMap", 0);
        shader.SetFloat2("u_UVScale", glm::vec2(1.0f, 1.0f));
        shader.SetFloat("u_Roughness", 0.5f);
        shader.SetFloat("u_Metallic", 0.0f);

        // 6. Render all entities with MeshInstance3D and TransformComponent
        auto renderView = registry.view<MeshInstance3D, TransformComponent>();
        for (auto entity : renderView) {
            if (!IsEntityVisible(registry, entity, isRuntime)) continue;
            auto& mesh = registry.get<MeshInstance3D>(entity);
            if (!mesh.VAO) ResolveMeshResources(mesh);
            if (mesh.VAO) {
                glm::mat4 worldTransform = scene.GetWorldTransform(entity);
                shader.SetMat4("u_Transform", worldTransform);

                if (registry.all_of<MaterialComponent>(entity)) {
                    auto& mat = registry.get<MaterialComponent>(entity);
                    mat.Bind(shader);
                    shader.SetInt("u_PatternMode", 3); // Solid Color PBR Material
                    shader.SetFloat4("u_Color1", mat.GetAlbedoColor());
                    shader.SetFloat4("u_Color2", mat.GetAlbedoColor());
                } else {
                    shader.SetInt("u_PatternMode", mesh.PatternMode);
                    shader.SetFloat("u_TileScale", mesh.TileScale);
                    Material::BindDefault(shader, mesh.Color1, (mesh.PatternMode == 3) ? mesh.Color1 : mesh.Color2);
                }

                RenderCommand::DrawIndexed(mesh.VAO);
            }
        }
    }

    void SceneRenderBridge::RenderShadowPass(SceneData& scene, Shader& shadowShader, const glm::mat4& lightSpaceMatrix) {
        shadowShader.Bind();
        shadowShader.SetMat4("u_LightSpaceMatrix", lightSpaceMatrix);

        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        auto renderView = registry.view<MeshInstance3D, TransformComponent>();
        for (auto entity : renderView) {
            if (!IsEntityVisible(registry, entity, isRuntime)) continue;
            auto& mesh = registry.get<MeshInstance3D>(entity);
            if (!mesh.VAO) ResolveMeshResources(mesh);
            if (mesh.VAO) {
                glm::mat4 worldTransform = scene.GetWorldTransform(entity);
                shadowShader.SetMat4("u_Transform", worldTransform);
                RenderCommand::DrawIndexed(mesh.VAO);
            }
        }
    }

    void SceneRenderBridge::RenderSkeletalMeshes(SceneData& scene, SkinningPipeline& skinningPipeline, const PerspectiveCamera& camera,
                                                 const glm::mat4& lightSpaceMatrix, const glm::vec3& lightDir, bool shadowPass) {
        auto& registry = scene.GetRegistry();
        auto view = registry.view<SkeletalMeshComponent, TransformComponent>();
        if (view.begin() == view.end()) return;

        auto shader = shadowPass ? skinningPipeline.GetShadowShader() : skinningPipeline.GetShader();
        if (!shader) return;

        shader->Bind();
        if (shadowPass) {
            shader->SetMat4("u_LightSpaceMatrix", lightSpaceMatrix);
        } else {
            shader->SetMat4("u_ViewProjection", camera.GetViewProjectionMatrix());
            shader->SetMat4("u_View", camera.GetViewMatrix());
            shader->SetFloat3("u_LightDir", lightDir);
            shader->SetFloat3("u_CameraPos", camera.GetPosition());
        }

        const bool isRuntime = scene.IsRuntimeSimulationActive();
        for (auto entity : view) {
            if (!IsEntityVisible(registry, entity, isRuntime)) continue;
            const auto& smc = view.get<SkeletalMeshComponent>(entity);
            const auto vao = smc.Visible ? AcquireGLSkeletalMeshVAO(smc.Mesh) : nullptr;
            if (!smc.Visible || !smc.Mesh || !vao) continue;
            if (shadowPass && !smc.CastShadows) continue;

            glm::mat4 worldTransform = scene.GetWorldTransform(entity);
            shader->SetMat4("u_Transform", worldTransform);

            if (!shadowPass) {
                shader->SetFloat4("u_Color1", smc.Color1);
            }

            if (registry.all_of<AnimatorComponent>(entity)) {
                const auto& ac = registry.get<AnimatorComponent>(entity);
                if (ac.AnimatorInstance) {
                    const auto& skinningMatrices = ac.AnimatorInstance->GetSkinningMatrices();
                    skinningPipeline.UploadBonePalette(*shader, skinningMatrices);
                } else {
                    skinningPipeline.UploadIdentityPalette(*shader);
                }
            } else {
                skinningPipeline.UploadIdentityPalette(*shader);
            }

            RenderCommand::DrawIndexed(vao);
        }
    }

}
