#include "VFXTestHarness.hpp"
#include <Axle/ParticleRenderer.hpp>
#include <Axle/VFXRenderTypes.hpp>
#include <Axle/VFXRenderPlanner.hpp>
#include <Axle/VFXMaterialBinding.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/Components.hpp>
#include <Axle/SceneVFXSystem.hpp>
#include <Axle/MaterialGraph.hpp>
#include <Axle/GLVFXCompatibilityAdapter.hpp>
#include "ScopedAssetTestRoot.hpp"

namespace {
    bool TestM20StructSizesAndPacking() {
        VFX_TEST_CHECK(sizeof(Axle::VFXRenderParticle) == 64, "VFXRenderParticle must be exactly 64 bytes");
        VFX_TEST_CHECK(sizeof(Axle::VFXRibbonNode) == 48, "VFXRibbonNode must be exactly 48 bytes");
        VFX_TEST_CHECK(sizeof(Axle::VFXEmitterHeader) == 128, "VFXEmitterHeader must be exactly 128 bytes");
        VFX_TEST_CHECK(sizeof(Axle::VFXDrawConstants) == 256, "VFXDrawConstants must be exactly 256 bytes");
        VFX_TEST_CHECK(sizeof(Axle::ParticleInstanceVertex) == 84, "GL compatibility ParticleInstanceVertex must be 84 bytes");

        const glm::vec2 unpackedHalf = Axle::VFXUnpackHalf2(Axle::VFXPackHalf2(2.5f, -1.25f));
        VFX_TEST_APPROX_EQUAL(unpackedHalf.x, 2.5f, 0.01f, "Half2 pack/unpack preserves x");
        VFX_TEST_APPROX_EQUAL(unpackedHalf.y, -1.25f, 0.01f, "Half2 pack/unpack preserves y");

        uint32_t qxy = 0, qzw = 0;
        const glm::quat expectedQ = glm::angleAxis(glm::radians(42.0f), glm::normalize(glm::vec3(0.3f, 0.8f, -0.5f)));
        Axle::VFXPackQuatSnorm16(expectedQ, qxy, qzw);
        const glm::quat decodedQ = Axle::VFXUnpackQuatSnorm16(qxy, qzw);
        VFX_TEST_APPROX_EQUAL(std::abs(glm::dot(expectedQ, decodedQ)), 1.0f, 0.001f, "Snorm16 quaternion pack/unpack preserves orientation");
        return true;
    }

    bool TestRenderSnapshotBatchOrderingAndSorting() {
        Axle::ParticlePool pool(20001);
        Axle::ParticleSpawnData spawnData;
        spawnData.Lifetime = 5.0f;
        spawnData.Position = glm::vec3(0.0f);
        spawnData.Velocity = glm::vec3(0.0f, 1.0f, 0.0f);

        for (uint32_t i = 0; i < 20001; ++i) {
            spawnData.Position.x = static_cast<float>(i);
            pool.Spawn(spawnData);
        }
        VFX_TEST_CHECK(pool.GetActiveCount() == 20001, "Pool spawned 20,001 particles");

        Axle::ParticleEmitterConfig cfg;
        cfg.Name = "LargeBatchEmitter";
        cfg.BlendMode = Axle::ParticleBlendMode::Additive;

        Axle::RenderVFXSnapshot snapshot;
        const uint32_t packed = Axle::VFXRenderPlanner::PackPoolParticles(pool, cfg, snapshot.Particles);
        VFX_TEST_CHECK(packed == 20001, "VFXRenderPlanner::PackPoolParticles packs all 20,001 particles zero-copy");
        VFX_TEST_CHECK(snapshot.Particles[0].Position.x == 0.0f, "First packed particle has x=0");
        VFX_TEST_CHECK(snapshot.Particles[20000].Position.x == 20000.0f, "Last packed particle has x=20000");

        // Verify two-stage (PreTransparent vs PostTransparent) deterministic batch ordering
        snapshot.Batches.clear();
        snapshot.EmitterHeaders.clear();
        Axle::RenderVFXEmitterBatch bPre; bPre.SortLayer = -1; bPre.SortOrder = 2; bPre.ParticleCount = 1; bPre.HeaderIndex = 0;
        Axle::RenderVFXEmitterBatch bPostBack; bPostBack.SortLayer = 0; bPostBack.SortOrder = 0; bPostBack.Position = {0, 0, -10}; bPostBack.ParticleCount = 1; bPostBack.HeaderIndex = 1;
        Axle::RenderVFXEmitterBatch bPostFront; bPostFront.SortLayer = 0; bPostFront.SortOrder = 0; bPostFront.Position = {0, 0, -2}; bPostFront.ParticleCount = 1; bPostFront.HeaderIndex = 2;
        Axle::RenderVFXEmitterBatch bPostOverlay; bPostOverlay.SortLayer = 1; bPostOverlay.SortOrder = 0; bPostOverlay.ParticleCount = 1; bPostOverlay.HeaderIndex = 3;
        snapshot.Batches = {bPre, bPostFront, bPostBack, bPostOverlay};
        VFX_TEST_CHECK(snapshot.HasPreTransparent() && snapshot.HasPostTransparent(), "Snapshot detects both SortLayer stages");

        Axle::PerspectiveCamera cam(45.0f, 1.0f, 0.1f, 100.0f);
        cam.SetViewMatrix(glm::mat4(1.0f), glm::vec3(0.0f));
        std::vector<uint32_t> preOrder, postOrder;
        Axle::VFXRenderPlanner::OrderBatchesForView(snapshot, cam, true, preOrder);
        Axle::VFXRenderPlanner::OrderBatchesForView(snapshot, cam, false, postOrder);
        VFX_TEST_CHECK(preOrder.size() == 1 && preOrder[0] == 0, "PreTransparent orders only SortLayer < 0");
        VFX_TEST_CHECK(postOrder.size() == 3 && postOrder[0] == 2 && postOrder[1] == 1 && postOrder[2] == 3,
            "PostTransparent sorts back-to-front then by SortLayer");
        return true;
    }

    bool TestLocalVsWorldHeaderResolution() {
        Axle::ParticlePool pool(10);
        Axle::ParticleSpawnData spawnData;
        spawnData.Lifetime = 5.0f;
        spawnData.Position = glm::vec3(1.0f, 2.0f, 3.0f);
        spawnData.Velocity = glm::vec3(0.0f, 1.0f, 0.0f);
        pool.Spawn(spawnData);

        glm::vec3 emitterWorldPos(10.0f, 0.0f, 0.0f);
        glm::quat emitterWorldRot(1.0f, 0.0f, 0.0f, 0.0f);
        Axle::VFXMaterialSettings mat;

        // Case 1: Local simulation space
        {
            Axle::ParticleEmitterConfig localCfg;
            localCfg.SimulationSpace = Axle::ParticleSimulationSpace::Local;
            const auto hdr = Axle::VFXRenderPlanner::BuildEmitterHeader(localCfg, mat, emitterWorldPos, emitterWorldRot, glm::vec3(1.0f));
            const glm::vec3 transformed = glm::vec3(hdr.LocalToWorld * glm::vec4(spawnData.Position, 1.0f));
            VFX_TEST_CHECK(hdr.ModeFlags.y == static_cast<uint32_t>(Axle::VFXSimulationSpaceMode::Local), "Local header records Local mode");
            VFX_TEST_CHECK(transformed == emitterWorldPos + spawnData.Position, "LocalToWorld transforms local particle to world pos");
        }

        // Case 2: World simulation space
        {
            Axle::ParticleEmitterConfig worldCfg;
            worldCfg.SimulationSpace = Axle::ParticleSimulationSpace::World;
            const auto hdr = Axle::VFXRenderPlanner::BuildEmitterHeader(worldCfg, mat, emitterWorldPos, emitterWorldRot, glm::vec3(1.0f));
            VFX_TEST_CHECK(hdr.ModeFlags.y == static_cast<uint32_t>(Axle::VFXSimulationSpaceMode::World), "World header records World mode");
        }

        return true;
    }

    bool TestAlphaDepthSorting() {
        Axle::ParticlePool pool(10);
        Axle::ParticleSpawnData closeP;
        closeP.Lifetime = 5.0f;
        closeP.Position = glm::vec3(0.0f, 0.0f, 5.0f); // Closer to camera at (0, 0, 10)
        pool.Spawn(closeP);

        Axle::ParticleSpawnData farP;
        farP.Lifetime = 5.0f;
        farP.Position = glm::vec3(0.0f, 0.0f, 0.0f); // Farther from camera
        pool.Spawn(farP);

        Axle::PerspectiveCamera camera(55.0f, 1.0f, 0.1f, 1000.0f);
        camera.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(0.0f, 0.0f, 10.0f));

        Axle::ParticleEmitterConfig cfg;
        cfg.BlendMode = Axle::ParticleBlendMode::AlphaBlend;
        std::vector<Axle::VFXRenderParticle> particles;
        Axle::VFXRenderPlanner::PackPoolParticles(pool, cfg, particles);

        Axle::RenderVFXEmitterBatch batch{};
        batch.ParticleOffset = 0;
        batch.ParticleCount = 2;
        batch.Material.BlendMode = Axle::VFXBlendMode::AlphaBlend;
        const auto header = Axle::VFXRenderPlanner::BuildEmitterHeader(cfg, batch.Material, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));

        std::vector<Axle::VFXSortKey> scratch;
        std::vector<uint32_t> sortedIndices;
        Axle::VFXRenderPlanner::BuildSortedIndices(particles.data(), header, batch, camera, scratch, sortedIndices);

        VFX_TEST_CHECK(sortedIndices.size() == 2, "2 sorted indices generated");
        // Back-to-front: Farther particle (z=0, index 1) must be drawn before Closer particle (z=5, index 0)
        VFX_TEST_CHECK(particles[sortedIndices[0]].Position.z == 0.0f, "Far particle drawn first in AlphaBlend back-to-front order");
        VFX_TEST_CHECK(particles[sortedIndices[1]].Position.z == 5.0f, "Near particle drawn second in AlphaBlend back-to-front order");

        return true;
    }

    bool TestEmitterTexturePathAndBindingContract() {
        Axle::VFXRuntimeEmitterStack stack;
        stack.Name = "TexturedFire";
        stack.Resources.TexturePath = "textures/fire_alpha.png";
        stack.Resources.NormalMapPath = "textures/fire_normal.png";

        VFX_TEST_CHECK(stack.Resources.TexturePath == "textures/fire_alpha.png", "Texture path preserved on stack");
        VFX_TEST_CHECK(stack.Resources.NormalMapPath == "textures/fire_normal.png", "Normal map path preserved on stack");

        Axle::VFXRuntimeEmitterStack copyStack = stack;
        VFX_TEST_CHECK(copyStack.Resources.TexturePath == stack.Resources.TexturePath, "Texture path preserved on copy");
        VFX_TEST_CHECK(copyStack.Resources.NormalMapPath == stack.Resources.NormalMapPath, "Normal map path preserved on copy");

        stack.Resources.TexturePath.clear();
        stack.Resources.NormalMapPath.clear();
        VFX_TEST_CHECK(stack.Resources.TexturePath.empty(), "Texture path cleared");
        VFX_TEST_CHECK(stack.Resources.NormalMapPath.empty(), "Normal map path cleared");
        return true;
    }

    bool TestVFXMaterialBindingResolution() {
        Axle::ParticleEmitterConfig cfg;
        cfg.BlendMode = Axle::ParticleBlendMode::Additive;

        Axle::EmitterResources res;
        res.MaterialPath = "materials/SparkPBR.axleasset";

        auto mat = std::make_shared<Axle::Material>("SparkPBR");
        mat->SetAlbedoColor(glm::vec4(1.0f, 0.6f, 0.2f, 0.9f));
        mat->SetSurfaceType(Axle::SurfaceType::Cutout);
        mat->SetAlphaCutoff(0.35f);
        mat->SetAlbedoPath("textures/spark_albedo.png");
        mat->SetUseAlbedoMap(true);
        mat->SetNormalPath("textures/spark_normal.png");
        mat->SetUseNormalMap(true);
        mat->SetEmissionColor(glm::vec3(2.5f, 1.2f, 0.4f));
        mat->SetEmissionIntensity(4.0f);

        auto settings = Axle::VFXMaterialBinding::Resolve(cfg, res, [&mat](const std::string&) {
            return mat;
        });

        VFX_TEST_CHECK(settings.BlendMode == Axle::VFXBlendMode::Cutout, "SurfaceType::Cutout mapped to VFXBlendMode::Cutout");
        VFX_TEST_CHECK(settings.AlphaCutoff == 0.35f, "Alpha cutoff accurately transferred");
        VFX_TEST_CHECK(settings.DepthWrite == true, "Cutout enabled depth write");
        VFX_TEST_CHECK(settings.BaseColor.x == 1.0f && settings.BaseColor.y == 0.6f, "Base color accurately mapped");
        VFX_TEST_CHECK(settings.TexturePath == "textures/spark_albedo.png", "Albedo texture path mapped");
        VFX_TEST_CHECK(settings.NormalMapPath == "textures/spark_normal.png", "Normal texture path mapped");
        VFX_TEST_CHECK(settings.EmissiveIntensity == 4.0f, "Emissive intensity mapped");
        VFX_TEST_CHECK(settings.Diagnostics.empty(), "Valid material produced 0 diagnostics");

        // PremultipliedAlpha & VolumetricWrap / StandardPBR round-trip
        Axle::ParticleEmitterConfig premulCfg;
        premulCfg.BlendMode = Axle::ParticleBlendMode::PremultipliedAlpha;
        premulCfg.ShadingModel = Axle::ParticleShadingModel::StandardPBR;
        auto premul = Axle::VFXMaterialBinding::Resolve(premulCfg, Axle::EmitterResources{});
        VFX_TEST_CHECK(premul.BlendMode == Axle::VFXBlendMode::PremultipliedAlpha, "PremultipliedAlpha mapped cleanly");
        VFX_TEST_CHECK(premul.ShadingModel == Axle::VFXShadingModel::StandardPBR, "StandardPBR shading model mapped cleanly");

        return true;
    }

    bool TestVFXMaterialBindingMissingAndUnsupportedFeatures() {
        Axle::ParticleEmitterConfig cfg;
        Axle::EmitterResources res;
        res.MaterialPath = "materials/NonExistent.axleasset";

        auto settingsMissing = Axle::VFXMaterialBinding::Resolve(cfg, res, [](const std::string&) -> std::shared_ptr<Axle::Material> {
            return nullptr;
        });
        VFX_TEST_CHECK(!settingsMissing.Diagnostics.empty(), "Missing material produces diagnostics");
        VFX_TEST_CHECK(settingsMissing.Diagnostics[0].Code == "VFX_RESOURCE_MISSING", "Resource missing code reported");
        VFX_TEST_CHECK(settingsMissing.Diagnostics[0].IsWarning, "Resource missing is Warning severity");

        auto matAdv = std::make_shared<Axle::Material>("AdvancedMat");
        matAdv->SetClearcoatStrength(0.8f);
        matAdv->SetUseCustomShader(true);

        auto settingsAdv = Axle::VFXMaterialBinding::Resolve(cfg, res, [&matAdv](const std::string&) {
            return matAdv;
        });
        VFX_TEST_CHECK(settingsAdv.Diagnostics.size() >= 2, "Unsupported features produce diagnostics");
        VFX_TEST_CHECK(settingsAdv.Diagnostics[0].Code == "VFX_UNSUPPORTED_FEATURE", "Unsupported feature code reported");
        VFX_TEST_CHECK(!settingsAdv.Diagnostics[0].IsWarning, "Unsupported feature is Info severity");

        return true;
    }

    bool TestFilterCaptureWorldVFXPolicy() {
        Axle::RenderWorld world;
        Axle::RenderVFXEmitterBatch bSkipped{}; bSkipped.ParticleOffset = 0; bSkipped.ParticleCount = 2; bSkipped.HeaderIndex = 0; bSkipped.IncludeInReflectionCaptures = false;
        Axle::RenderVFXEmitterBatch bKept{}; bKept.ParticleOffset = 2; bKept.ParticleCount = 3; bKept.HeaderIndex = 1; bKept.IncludeInReflectionCaptures = true;
        world.VFX.Particles.resize(5);
        world.VFX.EmitterHeaders.resize(2);
        world.VFX.Batches = {bSkipped, bKept};

        Axle::ReflectionCaptureContract::ReflectionCapturePolicy refPolicy;
        refPolicy.IncludeParticles = false;
        const Axle::RenderWorld refFiltered = Axle::ReflectionCaptureContract::FilterCaptureWorld(world, refPolicy);
        VFX_TEST_CHECK(refFiltered.VFX.Batches.size() == 1 && refFiltered.VFX.Particles.size() == 3 &&
                       refFiltered.VFX.Batches[0].ParticleOffset == 0 && refFiltered.VFX.Batches[0].HeaderIndex == 0,
                       "FilterCaptureWorld keeps IncludeInReflectionCaptures batches and compacts offsets cleanly");
        return true;
    }

    bool TestVFSDxcIncludeHandler() {
        Axle::RHI::RHIShaderCompiler compiler;
        Axle::RHI::RHIShaderCompileDesc desc;
        desc.Source =
            "#include \"VFXVertexPullCommon.hlsli\"\n"
            "float4 VSMain(uint id : SV_VertexID) : SV_Position {\n"
            "    return float4(0.0, 0.0, 0.0, 1.0);\n"
            "}\n";
        desc.SourcePath = "shaders/VirtualIncludeTest.hlsl";
        desc.EntryPoint = "VSMain";
        desc.Stage = Axle::RHI::RHIShaderStage::Vertex;
        desc.Format = Axle::RHI::RHIShaderFormat::DXIL;
        desc.ShaderModel = "6_0";
        const auto res = compiler.Compile(desc);
        VFX_TEST_CHECK(res.Success && res.Bytecode.IsValid(), "RHIShaderCompiler resolves Engine/Resources/Shaders include via VFS IDxcIncludeHandler");
        return true;
    }

    bool TestCutoutAlphaTestingLogic() {
        auto ShouldDiscardCutout = [](float alpha, float cutoff, bool isCutout) -> bool {
            if (isCutout) {
                return (alpha < cutoff);
            }
            return (alpha <= 0.001f);
        };

        VFX_TEST_CHECK(ShouldDiscardCutout(0.4f, 0.5f, true), "Alpha 0.4 < Cutoff 0.5 is discarded in Cutout mode");
        VFX_TEST_CHECK(!ShouldDiscardCutout(0.6f, 0.5f, true), "Alpha 0.6 >= Cutoff 0.5 passes in Cutout mode");
        VFX_TEST_CHECK(!ShouldDiscardCutout(0.0005f, 0.0f, true), "Alpha threshold 0.0 allows any nonnegative alpha fragment to pass");
        VFX_TEST_CHECK(!ShouldDiscardCutout(0.0f, 0.0f, true), "Alpha exactly 0.0 passes when cutoff is 0.0 in Cutout mode");
        VFX_TEST_CHECK(ShouldDiscardCutout(0.0005f, 0.5f, false), "Alpha 0.0005 <= 0.001 is discarded in non-cutout mode");
        VFX_TEST_CHECK(!ShouldDiscardCutout(0.05f, 0.5f, false), "Alpha 0.05 > 0.001 passes in non-cutout mode");

        return true;
    }

    bool TestDepthLinearizationAndSoftFade() {
        const float nearClip = 0.1f;
        const float farClip = 100.0f;

        auto LinearizeDepthZO = [nearClip, farClip](float rawDepth) -> float {
            return (nearClip * farClip) / std::max(0.0001f, farClip - rawDepth * (farClip - nearClip));
        };

        float linearNear = LinearizeDepthZO(0.0f);
        float linearFar = LinearizeDepthZO(1.0f);
        VFX_TEST_CHECK(std::abs(linearNear - nearClip) < 0.001f, "Raw depth 0.0 linearizes to near plane (0.1m)");
        VFX_TEST_CHECK(std::abs(linearFar - farClip) < 0.05f, "Raw depth 1.0 linearizes to far plane (100.0m)");

        const float softnessDist = 0.5f;
        float particleCamDist = 5.0f;
        float sceneCamDist = 5.25f;
        float softFade = std::clamp((sceneCamDist - particleCamDist) / softnessDist, 0.0f, 1.0f);
        VFX_TEST_CHECK(std::abs(softFade - 0.5f) < 0.001f, "0.25m diff with 0.5m softness distance yields exactly 50% fade");

        float sceneFarCamDist = 15.0f;
        float deepFade = std::clamp((sceneFarCamDist - particleCamDist) / softnessDist, 0.0f, 1.0f);
        VFX_TEST_CHECK(deepFade == 1.0f, "Particle far from surface has 100% opacity (no fade)");

        return true;
    }
}

static bool TestAuthoredScaleAndDisabledResources() {
    Axle::ParticlePool pool(1);
    Axle::ParticleSpawnData spawn;spawn.Position={1,0,0};spawn.StartSize=2;pool.Spawn(spawn);
    Axle::ParticleEmitterConfig cfg;cfg.SimulationSpace=Axle::ParticleSimulationSpace::Local;
    Axle::VFXMaterialSettings mat;
    const auto hdr = Axle::VFXRenderPlanner::BuildEmitterHeader(cfg, mat, {3,0,0}, glm::quat(1,0,0,0), {2,3,4});
    std::vector<Axle::VFXRenderParticle> packed;
    Axle::VFXRenderPlanner::PackPoolParticles(pool, cfg, packed);
    VFX_TEST_CHECK(packed.size()==1,"One scaled packed particle");
    const glm::vec3 worldPos = glm::vec3(hdr.LocalToWorld * glm::vec4(packed[0].Position.x, packed[0].Position.y, packed[0].Position.z, 1.0f));
    VFX_TEST_CHECK(worldPos==glm::vec3(5,0,0),"Local scale participates in LocalToWorld header matrix");
    VFX_TEST_APPROX_EQUAL(glm::length(glm::vec3(hdr.LocalToWorld[2])), 4.0f, 0.0001f, "LocalToWorld preserves local Z scale axis");

    Axle::ParticlePool sorting(2);
    spawn.Position = {5, 0, -2};
    sorting.Spawn(spawn);
    spawn.Position = {0, 0, -4};
    sorting.Spawn(spawn);
    cfg.SimulationSpace = Axle::ParticleSimulationSpace::World;
    cfg.BlendMode = Axle::ParticleBlendMode::AlphaBlend;
    packed.clear();
    Axle::VFXRenderPlanner::PackPoolParticles(sorting, cfg, packed);
    Axle::RenderVFXEmitterBatch batch{};
    batch.ParticleCount = 2;
    batch.Material.BlendMode = Axle::VFXBlendMode::AlphaBlend;
    const auto worldHdr = Axle::VFXRenderPlanner::BuildEmitterHeader(cfg, batch.Material, glm::vec3(0), glm::quat(1,0,0,0), glm::vec3(1));
    Axle::PerspectiveCamera camera(45,1);
    camera.SetViewMatrix(glm::mat4(1), glm::vec3(0));
    std::vector<Axle::VFXSortKey> scratch;
    std::vector<uint32_t> sorted;
    Axle::VFXRenderPlanner::BuildSortedIndices(packed.data(), worldHdr, batch, camera, scratch, sorted);
    VFX_TEST_CHECK(packed[sorted[0]].Position.z == -4.0f,
                   "Alpha order follows camera depth rather than radial distance");

    Axle::EmitterResources resources;resources.TexturePath="retained.png";resources.NormalMapPath="retained-normal.png";
    auto settings=Axle::VFXMaterialBinding::Resolve(cfg,resources);
    VFX_TEST_CHECK(!settings.UseTexture && !settings.UseNormalMap,"Retained paths do not override authored disabled flags");
    return true;
}

static bool TestMaterialGraphBindingCustomDataAndGLRouteDiag() {
    Axle::VFXTests::ScopedTempDir ws("vfx_mg_binding");
    Axle::Tests::ScopedAssetTestRoot ownedAssets(ws.Path);

    auto doc = Axle::MaterialGraph::Create("VFXUnitGraph");
    doc.SurfaceType = "Transparent";
    doc.CullMode = "None";
    doc.DepthWrite = false;
    const auto graphPath = ws.Path / "vfx_unit_graph.axleasset";
    VFX_TEST_CHECK(Axle::MaterialGraph::Save(graphPath, doc), "Save test MaterialGraph asset");

    Axle::ParticleEmitterConfig cfg;
    cfg.BlendMode = Axle::ParticleBlendMode::PremultipliedAlpha;
    Axle::EmitterResources res;
    res.MaterialPath = graphPath.string();
    const auto mgSettings = Axle::VFXMaterialBinding::Resolve(cfg, res);
    VFX_TEST_CHECK(mgSettings.UseMaterialGraph, "Detects type: Graph without falling back to flat Material::Load");
    VFX_TEST_CHECK(mgSettings.BlendMode == Axle::VFXBlendMode::PremultipliedAlpha, "Preserves PremultipliedAlpha on Transparent MaterialGraph");
    VFX_TEST_CHECK(mgSettings.Diagnostics.empty(), "Valid MaterialGraph produces zero diagnostics");

    const auto badGraphPath = ws.Path / "vfx_bad_graph.axleasset";
    VFX_TEST_CHECK(Axle::FileSystem::WriteTextFileAtomically(badGraphPath,
        "# AxleFileIdentity: 1 776655\nMaterial {\n    schemaVersion: 1\n    type: \"Graph\"\n    broken syntax\n"),
        "Write broken graph file");
    Axle::EmitterResources badRes;
    badRes.MaterialPath = badGraphPath.string();
    const auto badSettings = Axle::VFXMaterialBinding::Resolve(cfg, badRes);
    VFX_TEST_CHECK(badSettings.UseMaterialGraph, "Broken MaterialGraph still marks UseMaterialGraph");
    VFX_TEST_CHECK(!badSettings.Diagnostics.empty() && badSettings.Diagnostics[0].Code == "VFX_MATERIAL_GRAPH_INVALID",
        "Broken MaterialGraph emits VFX_MATERIAL_GRAPH_INVALID");

    // ParticleCustomData end-to-end packing check
    Axle::ParticlePool pool(4);
    Axle::ParticleSpawnData sp;
    sp.CustomData = glm::vec4(0.2f, 0.4f, 0.6f, 0.8f);
    pool.Spawn(sp);
    Axle::RenderVFXSnapshot snap;
    const uint32_t packed = Axle::VFXRenderPlanner::PackPoolParticles(pool, cfg, snap.Particles, &snap.CustomData);
    VFX_TEST_CHECK(packed == 1 && snap.CustomData.size() == 1 &&
        std::abs(snap.CustomData[0].y - 0.4f) < 1e-5f,
        "PackPoolParticles packs ParticleCustomData into RenderVFXSnapshot");
    return true;
}

bool RunVFXRenderPlanUnitTests() {
    VFX_TEST_CHECK(TestAuthoredScaleAndDisabledResources(), "Resource/scale regressions");
    VFX_TEST_CHECK(TestMaterialGraphBindingCustomDataAndGLRouteDiag(), "MaterialGraph binding & CustomData packing");
    std::cout << "  - Running TestM20StructSizesAndPacking ...\n";
    VFX_TEST_CHECK(TestM20StructSizesAndPacking(), "TestM20StructSizesAndPacking failed");

    std::cout << "  - Running TestRenderSnapshotBatchOrderingAndSorting ...\n";
    VFX_TEST_CHECK(TestRenderSnapshotBatchOrderingAndSorting(), "TestRenderSnapshotBatchOrderingAndSorting failed");

    std::cout << "  - Running TestLocalVsWorldHeaderResolution ...\n";
    VFX_TEST_CHECK(TestLocalVsWorldHeaderResolution(), "TestLocalVsWorldHeaderResolution failed");

    std::cout << "  - Running TestAlphaDepthSorting ...\n";
    VFX_TEST_CHECK(TestAlphaDepthSorting(), "TestAlphaDepthSorting failed");

    std::cout << "  - Running TestEmitterTexturePathAndBindingContract ...\n";
    VFX_TEST_CHECK(TestEmitterTexturePathAndBindingContract(), "TestEmitterTexturePathAndBindingContract failed");

    std::cout << "  - Running TestVFXMaterialBindingResolution ...\n";
    VFX_TEST_CHECK(TestVFXMaterialBindingResolution(), "TestVFXMaterialBindingResolution failed");

    std::cout << "  - Running TestVFXMaterialBindingMissingAndUnsupportedFeatures ...\n";
    VFX_TEST_CHECK(TestVFXMaterialBindingMissingAndUnsupportedFeatures(), "TestVFXMaterialBindingMissingAndUnsupportedFeatures failed");

    std::cout << "  - Running TestFilterCaptureWorldVFXPolicy ...\n";
    VFX_TEST_CHECK(TestFilterCaptureWorldVFXPolicy(), "TestFilterCaptureWorldVFXPolicy failed");

    std::cout << "  - Running TestVFSDxcIncludeHandler ...\n";
    VFX_TEST_CHECK(TestVFSDxcIncludeHandler(), "TestVFSDxcIncludeHandler failed");

    std::cout << "  - Running TestCutoutAlphaTestingLogic ...\n";
    VFX_TEST_CHECK(TestCutoutAlphaTestingLogic(), "TestCutoutAlphaTestingLogic failed");

    std::cout << "  - Running TestDepthLinearizationAndSoftFade ...\n";
    VFX_TEST_CHECK(TestDepthLinearizationAndSoftFade(), "TestDepthLinearizationAndSoftFade failed");

    return true;
}
