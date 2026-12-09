#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationStateMachine.hpp>
#include <Kite/Animator.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AssetTypes.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Package.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticleMeshSampler.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/ParticleVectorField.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/Timestep.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXBeamBuilder.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXParameterDistribution.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/VFXRoutePolicy.hpp>
#include <Kite/VectorFieldCooker.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    struct ScopedTempDir {
        std::filesystem::path Path;
        explicit ScopedTempDir(const std::string& name) {
            Path = std::filesystem::temp_directory_path() / name;
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
            std::filesystem::create_directories(Path, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
        }
    };

    struct ScopedVFSGuard {
        std::filesystem::path PrevAssetDir;
        bool PrevStrict = false;
        ScopedVFSGuard() {
            PrevAssetDir = Kite::FileSystem::GetAssetDirectory();
            PrevStrict = Kite::FileSystem::IsStrictPackageMode();
        }
        ~ScopedVFSGuard() {
            Kite::FileSystem::SetStrictPackageMode(PrevStrict);
            Kite::FileSystem::UnmountPackage();
            if (!PrevAssetDir.empty()) {
                Kite::FileSystem::SetAssetDirectory(PrevAssetDir);
            }
        }
    };

    void WriteTextFile(const std::filesystem::path& path, const std::string& text) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream f(path, std::ios::binary);
        f << text;
    }

    bool ReadbackRGBA8(Kite::RHI::RHIDevice& device,
                       Kite::RHI::RHITexture& tex,
                       Kite::RHI::RHIResourceLayout curLayout,
                       uint32_t w,
                       uint32_t h,
                       std::vector<uint32_t>& outPixels) {
        using namespace Kite::RHI;
        const uint64_t rowPitch = (static_cast<uint64_t>(w) * 4ull + 255ull) & ~255ull;
        const uint64_t totalBytes = rowPitch * static_cast<uint64_t>(h);
        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = totalBytes;
        rbDesc.Usage = RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M39D2_Readback";
        if (!rb.Init(rbDesc)) return false;

        RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) return false;
        if (curLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(totalBytes);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (curLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, curLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(&outPixels[static_cast<size_t>(y) * w],
                        mapped + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    double ComputePSNR_RGBA8(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mseSum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int c = 0; c < 3; ++c) {
                const double va = static_cast<double>((a[i] >> (c * 8)) & 0xFFu);
                const double vb = static_cast<double>((b[i] >> (c * 8)) & 0xFFu);
                const double d = va - vb;
                mseSum += d * d;
            }
        }
        const double mse = mseSum / (static_cast<double>(a.size()) * 3.0);
        if (mse <= 1e-9) return 99.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    std::string BuildValidFGA() {
        std::ostringstream ss;
        ss << "2,2,2,\n-1,-1,-1,\n1,1,1,\n";
        for (int i = 0; i < 8; ++i) {
            ss << "0.5, 1.0, 0.0,\n";
        }
        return ss.str();
    }

    bool RunCpuTests() {
        using namespace Kite;
        std::cout << "[CPU] Running M39 Wave 3 (C39-10/C39-11/C39-12) CPU Tests...\n";
        bool ok = true;

        // -----------------------------------------------------------------
        // 1. C39-10: O(1) Alias-Table ParticleMeshSampler & Route Policy
        // -----------------------------------------------------------------
        {
            // Triangle 0 has area 0.5 (1x1/2); Triangle 1 has area 4.5 (3x3/2) -> exact 10% / 90% split
            std::vector<glm::vec3> positions = {
                { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f },
                { 5.0f, 0.0f, 0.0f }, { 8.0f, 0.0f, 0.0f }, { 5.0f, 3.0f, 0.0f }
            };
            std::vector<uint32_t> indices = { 0u, 1u, 2u, 3u, 4u, 5u };
            ParticleMeshSampler sampler;
            ok &= Check(sampler.Build(positions, indices) && sampler.IsValid(),
                        "[C39-10] ParticleMeshSampler::Build failed");
            ok &= Check(sampler.GetAliasTable().size() == 2u && sampler.GetContentHash() != 0ull,
                        "[C39-10] Alias table size or ContentHash invalid");

            uint32_t hitTriB = 0u;
            constexpr uint32_t kRows = 100u;
            constexpr uint32_t kCols = 100u;
            constexpr uint32_t kSamples = kRows * kCols;
            for (uint32_t r = 0u; r < kRows; ++r) {
                const float uTri = (static_cast<float>(r) + 0.5f) / static_cast<float>(kRows);
                for (uint32_t c = 0u; c < kCols; ++c) {
                    const float uCoin = (static_cast<float>(c) + 0.5f) / static_cast<float>(kCols);
                    glm::vec3 pos(0.0f), nrm(0.0f);
                    sampler.SampleAliasDeterministic(pos, nrm, uTri, uCoin, 0.25f, 0.25f);
                    if (pos.x >= 4.5f) {
                        ++hitTriB;
                    }
                }
            }
            const float fracB = static_cast<float>(hitTriB) / static_cast<float>(kSamples);
            ok &= Check(fracB >= 0.87f && fracB <= 0.93f,
                        "[C39-10] O(1) alias sampling fraction expected ~0.90, got " + std::to_string(fracB));

            EmitterDefinition em{};
            em.Id = "mesh_gpu";
            em.RequestedRoute = VFXExecutionRoute::Auto;
            em.Config.MaxParticles = 512u;
            em.Config.Modules.Shape = true;
            em.Config.Shape.Type = ParticleEmitterShapeType::MeshSurface;
            const auto routeRes = VFXRoutePolicy::ResolveEmitter(em, nullptr, VFXRouteContext{});
            ok &= Check(routeRes.ResolvedRoute == VFXExecutionRoute::GPU,
                        "[C39-10] MeshSurface emitter must resolve to GPU route");
        }

        // -----------------------------------------------------------------
        // 2. C39-11: VFXBeamBuilder + Serialization + Decal Extraction Cap
        // -----------------------------------------------------------------
        {
            ParticleEmitterConfig cfg = ParticleEmitterConfig::CreateNeutral();
            cfg.SimulationSpace = ParticleSimulationSpace::World;
            cfg.Beam.StartOffset = glm::vec3(0.0f, 0.0f, 0.0f);
            cfg.Beam.EndOffset = glm::vec3(10.0f, 0.0f, 0.0f);
            cfg.Beam.SegmentCount = 8u;
            cfg.Beam.Width = 0.4f;
            cfg.Beam.NoiseAmplitude = 0.75f;
            cfg.Beam.TaperEnds = true;
            cfg.Beam.UseParticleEndpoints = false;

            const glm::mat4 worldXform = glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, 3.0f));
            VFXBeamBuilder beamWorld;
            beamWorld.Update(nullptr, cfg, 42u, 1.0f / 60.0f, worldXform);
            const auto& outW = beamWorld.GetOutput();
            ok &= Check(beamWorld.GetActiveBeamCount() == 1u &&
                        outW.Nodes.size() == 9u &&
                        outW.Indices.size() == 8u * 6u &&
                        glm::length(outW.Nodes.front().Position - glm::vec3(1.0f, 2.0f, 3.0f)) < 1e-4f &&
                        glm::length(outW.Nodes.back().Position - glm::vec3(11.0f, 2.0f, 3.0f)) < 1e-4f,
                        "[C39-11] World-space BeamBuilder node/index/endpoint validation failed");

            bool interiorDisplaced = false;
            for (size_t i = 1u; i + 1u < outW.Nodes.size(); ++i) {
                if (std::abs(outW.Nodes[i].Position.y - 2.0f) > 1e-3f ||
                    std::abs(outW.Nodes[i].Position.z - 3.0f) > 1e-3f) {
                    interiorDisplaced = true;
                }
            }
            ok &= Check(interiorDisplaced, "[C39-11] BeamBuilder interior jitter noise did not displace midpoint");

            cfg.SimulationSpace = ParticleSimulationSpace::Local;
            VFXBeamBuilder beamLocal;
            beamLocal.Update(nullptr, cfg, 42u, 1.0f / 60.0f, worldXform);
            ok &= Check(glm::length(beamLocal.GetOutput().Nodes.front().Position - glm::vec3(0.0f)) < 1e-4f &&
                        glm::length(beamLocal.GetOutput().Nodes.back().Position - glm::vec3(10.0f, 0.0f, 0.0f)) < 1e-4f,
                        "[C39-11] Local-space BeamBuilder must emit in emitter-local space");

            // Serialization + Dependencies + RoutePolicy for Beam & Decal
            auto effDef = CreateDefaultParticleEffect("BeamAndDecal");
            effDef.Emitters.resize(2);
            effDef.Emitters[0].Id = "beam_em";
            effDef.Emitters[0].Name = "Beam";
            effDef.Emitters[0].OutputKind = VFXOutputKind::Beam;
            effDef.Emitters[0].RequestedRoute = VFXExecutionRoute::GPU;
            effDef.Emitters[0].Config = cfg;

            effDef.Emitters[1].Id = "decal_em";
            effDef.Emitters[1].Name = "Decal";
            effDef.Emitters[1].OutputKind = VFXOutputKind::Decal;
            effDef.Emitters[1].RequestedRoute = VFXExecutionRoute::GPU;
            effDef.Emitters[1].Config.MaxParticles = 128u;
            effDef.Emitters[1].Config.Decal.MaterialPath = "Materials/ScorchDecal.kiteasset";
            effDef.Emitters[1].Config.Decal.BoxExtents = glm::vec3(1.5f, 1.5f, 1.0f);
            effDef.Emitters[1].Config.Decal.MaxDecalsPerEmitter = 80u;
            effDef.Emitters[1].Config.Decal.Opacity = 0.85f;
            effDef.Emitters[1].Config.Decal.AlignToVelocity = true;

            const std::string yaml = VFXAssetCodec::Serialize(effDef);
            ParticleEffectDefinition rtEff;
            std::vector<VFXDiagnostic> serDiags;
            ok &= Check(VFXAssetCodec::Deserialize(yaml, rtEff, &serDiags) && rtEff == effDef,
                        "[C39-11] VFXAssetCodec Beam+Decal roundtrip mismatch");

            const auto deps = VFXAssetCodec::EnumerateVFXDependencies(rtEff);
            bool foundDecalMatDep = false;
            for (const auto& d : deps) {
                if (d.Kind == VFXDependencyKind::Material &&
                    d.Role == VFXDependencyRole::RequiredForRuntime &&
                    d.Path == "Materials/ScorchDecal.kiteasset") {
                    foundDecalMatDep = true;
                }
            }
            ok &= Check(foundDecalMatDep, "[C39-11] EnumerateVFXDependencies missed Decal.MaterialPath");

            const auto beamRoute = VFXRoutePolicy::ResolveEmitter(rtEff.Emitters[0], &rtEff);
            const auto decalRoute = VFXRoutePolicy::ResolveEmitter(rtEff.Emitters[1], &rtEff);
            ok &= Check(beamRoute.ResolvedRoute == VFXExecutionRoute::CPU &&
                        beamRoute.DiagnosticCode == "VFX_ROUTE_BEAM_CPU_ONLY" &&
                        decalRoute.ResolvedRoute == VFXExecutionRoute::CPU &&
                        decalRoute.DiagnosticCode == "VFX_ROUTE_DECAL_CPU_ONLY",
                        "[C39-11] RoutePolicy must route Beam & Decal cleanly to CPU");

            // Scene extraction decal cap test (80 particles -> capped to kVFXMaxDecalsPerFrame = 64)
            Scene scene;
            auto ent = scene.CreateEntity("DecalBurstActor");
            auto& vfxComp = ent.AddComponent<VFXComponent>();
            ParticleEffectDefinition decalOnlyDef = CreateDefaultParticleEffect("DecalOnly");
            decalOnlyDef.Emitters.resize(1);
            decalOnlyDef.Emitters[0] = effDef.Emitters[1];
            decalOnlyDef.Emitters[0].Config.EmissionRate = 0.0f;
            decalOnlyDef.Emitters[0].Config.Bursts.push_back(ParticleBurst{ 0.0f, 80u, 80u, 1u, 0.0f });
            vfxComp.SetInlineDefinition(decalOnlyDef);
            vfxComp.AutoPlay = true;
            vfxComp.Active = true;

            scene.OnRuntimeStart(nullptr);
            scene.ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);

            SceneExtractionOptions extOpts{};
            RenderWorld rw = ExtractRenderWorld(scene, extOpts);
            ok &= Check(rw.Decals.size() == kVFXMaxDecalsPerFrame && rw.VFX.Batches.empty(),
                        "[C39-11] Decal emitter expected 64 capped RenderDecalVolumes and 0 billboard batches (got decals=" +
                        std::to_string(rw.Decals.size()) + ", batches=" + std::to_string(rw.VFX.Batches.size()) + ")");
            scene.OnRuntimeStop();
        }

        // -----------------------------------------------------------------
        // 3. C39-12: AssetLinter V001-V004 + Strict VFS VCRV/VFLD Loading
        // -----------------------------------------------------------------
        {
            ScopedTempDir tmpDir("KiteM39_LintAndVfs");
            ScopedVFSGuard vfsGuard;

            auto makeSnapshotFile = [&](const std::string& relPath, const std::string& content) -> CookSnapshotFile {
                const auto absPath = tmpDir.Path / PathFromUtf8(relPath);
                WriteTextFile(absPath, content);
                CookSnapshotFile f{};
                f.RelativePath = relPath;
                std::string norm = relPath;
                std::transform(norm.begin(), norm.end(), norm.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                f.NormalizedPath = norm;
                f.AbsolutePath = absPath;
                f.ByteSize = content.size();
                return f;
            };

            auto runLintOnEffect = [&](const std::string& relPath,
                                       const ParticleEffectDefinition& def,
                                       const std::vector<std::pair<std::string, std::string>>& extraFiles) {
                CookSnapshot snap{};
                snap.AssetDirectory = tmpDir.Path;
                snap.Files.push_back(makeSnapshotFile(relPath, VFXAssetCodec::Serialize(def)));
                snap.FileIndexByKey[snap.Files.back().NormalizedPath] = snap.Files.size() - 1u;
                for (const auto& [ep, ec] : extraFiles) {
                    snap.Files.push_back(makeSnapshotFile(ep, ec));
                    snap.FileIndexByKey[snap.Files.back().NormalizedPath] = snap.Files.size() - 1u;
                }
                CookGraph graph{};
                for (const auto& f : snap.Files) {
                    graph.ReachableRuntimeAssets.push_back(f.RelativePath);
                }
                AssetLintOptions opts{};
                opts.ValidateTextures = false;
                opts.ValidateNaniteGeometry = false;
                opts.ValidateLightingAndColorAssets = false;
                return AssetLinter::LintSnapshot(snap, graph, opts);
            };

            // Positive baseline
            {
                auto cleanDef = CreateDefaultParticleEffect("CleanM39");
                cleanDef.Emitters[0].Config.MaxParticles = 256u;
                cleanDef.Emitters[0].Config.VectorField.Enabled = true;
                cleanDef.Emitters[0].Config.VectorField.VectorFieldPath = "vfx/good.fga";
                cleanDef.Emitters[0].Config.ParticleLight.Enabled = true;
                cleanDef.Emitters[0].Config.ParticleLight.MaxLightsPerEmitter = 4u;
                const auto report = runLintOnEffect("vfx/clean.kiteasset", cleanDef, { { "vfx/good.fga", BuildValidFGA() } });
                bool sawVRule = false;
                for (const auto& d : report.Diagnostics) {
                    if (d.Code == "V001" || d.Code == "V002" || d.Code == "V003" || d.Code == "V004") {
                        sawVRule = true;
                    }
                }
                ok &= Check(!sawVRule, "[C39-12] Clean VFX asset must not trigger V001-V004");
            }

            // Negative triggers for V001, V002, V003, V004
            {
                auto badDef = CreateDefaultParticleEffect("BadM39");
                badDef.BoundsMin = glm::vec3(1.0f);
                badDef.BoundsMax = glm::vec3(1.0f); // zero-extent V001
                badDef.ExposedParameters.push_back(VFXExposedParameter{
                    "badFloat", "BadFloat", VFXValueType::Float, VFXTypedValue::FromFloat(1.0f)
                });

                badDef.Emitters.resize(2);
                badDef.Emitters[0].Id = "e0";
                badDef.Emitters[0].RequestedRoute = VFXExecutionRoute::GPU;
                badDef.Emitters[0].Config.MaxParticles = 500000u; // > 64MB GPU pool V001
                badDef.Emitters[0].Config.OffscreenResolution = VFXOffscreenResolution::Half;
                badDef.Emitters[0].Config.BlendMode = ParticleBlendMode::Cutout; // V003 unsafe HalfRes
                badDef.Emitters[0].Config.VectorField.Enabled = true;
                badDef.Emitters[0].Config.VectorField.VectorFieldPath = "vfx/corrupt.fga"; // V003 corrupt fga
                badDef.Emitters[0].Config.Modules.Shape = true;
                badDef.Emitters[0].Config.Shape.Type = ParticleEmitterShapeType::MeshSurface;
                badDef.Emitters[0].Config.Shape.MeshPath = "meshes/missing_surface.kiteasset"; // V003 missing mesh
                badDef.Emitters[0].Config.ParticleLight.Enabled = true;
                badDef.Emitters[0].Config.ParticleLight.MaxLightsPerEmitter = 40u; // V004 (> 16)

                VFXGraphNode scNode{};
                scNode.NodeId = "n_curve";
                scNode.Kind = VFXGraphNodeKind::SampleCurve;
                scNode.ParamId = "badFloat"; // V002 type mismatch (Float != Curve)
                badDef.Emitters[0].VisualGraph.Enabled = true;
                badDef.Emitters[0].VisualGraph.Nodes.push_back(scNode);

                badDef.Emitters[1] = badDef.Emitters[0];
                badDef.Emitters[1].Id = "e1";
                badDef.Emitters[1].Name = "Emitter1";
                badDef.Emitters[1].Config.ParticleLight.Enabled = true;
                badDef.Emitters[1].Config.ParticleLight.MaxLightsPerEmitter = 30u; // total 70 > 64 V004
                badDef.Emitters[1].Config.SubEmitters.clear();
                badDef.Emitters[1].VisualGraph.Nodes.clear();

                const auto report = runLintOnEffect("vfx/bad.kiteasset", badDef, { { "vfx/corrupt.fga", "not_a_fga" } });
                bool hasV001 = false, hasV002 = false, hasV003 = false, hasV004 = false;
                for (const auto& d : report.Diagnostics) {
                    if (d.Code == "V001") hasV001 = true;
                    if (d.Code == "V002") hasV002 = true;
                    if (d.Code == "V003") hasV003 = true;
                    if (d.Code == "V004") hasV004 = true;
                }
                ok &= Check(hasV001 && hasV002 && hasV003 && hasV004,
                            "[C39-12] AssetLinter expected V001..V004 diagnostics (got V001=" +
                            std::to_string(hasV001) + ", V002=" + std::to_string(hasV002) +
                            ", V003=" + std::to_string(hasV003) + ", V004=" + std::to_string(hasV004) + ")");
            }

            // Unified .kiteasset inline Mesh sampler test (cached + uncached DSL fallback + sample shard)
            {
                const auto prevAssetDir = FileSystem::GetAssetDirectory();
                std::error_code ec;
                const auto meshAssetPath = tmpDir.Path / "assets/meshes/test_inline.kiteasset";
                KiteMeshSource octa;
                octa.Name = "InlineSamplerOcta";
                octa.Vertices = {
                    {  1.0f,  0.0f,  0.0f }, { -1.0f,  0.0f,  0.0f },
                    {  0.0f,  1.0f,  0.0f }, {  0.0f, -1.0f,  0.0f },
                    {  0.0f,  0.0f,  1.0f }, {  0.0f,  0.0f, -1.0f }
                };
                octa.Normals = octa.Vertices;
                octa.UVs.assign(octa.Vertices.size(), { 0.5f, 0.5f });
                octa.Indices = {
                    0, 2, 4,   4, 2, 1,   1, 2, 5,   5, 2, 0,
                    4, 3, 0,   1, 3, 4,   5, 3, 1,   0, 3, 5
                };
                octa.BoundingSize = { 2.0f, 2.0f, 2.0f };
                octa.HalfExtent = { 1.0f, 1.0f, 1.0f };
                ok &= Check(AssetSerializer::SaveToKiteText(meshAssetPath, octa),
                            "[C39-10] Failed saving inline .kiteasset mesh");

                FileSystem::SetAssetDirectory(tmpDir.Path / "assets");
                ParticleMeshSampler cachedSampler;
                ok &= Check(cachedSampler.LoadFromVFS("meshes/test_inline.kiteasset") &&
                            cachedSampler.IsValid() && cachedSampler.GetTriangleCount() == 8u,
                            "[C39-10] ParticleMeshSampler failed loading .kiteasset (cached): " + cachedSampler.GetLastError());

                std::filesystem::remove_all(tmpDir.Path / "assets/meshes/.cache", ec);
                ParticleMeshSampler uncachedSampler;
                ok &= Check(uncachedSampler.LoadFromVFS("meshes/test_inline.kiteasset") &&
                            uncachedSampler.IsValid() && uncachedSampler.GetTriangleCount() == 8u,
                            "[C39-10] ParticleMeshSampler failed loading .kiteasset (uncached DSL): " + uncachedSampler.GetLastError());

                FileSystem::SetAssetDirectory(std::filesystem::path(KITE_SOURCE_DIR) / "Samples/VFXDemo/assets");
                ParticleMeshSampler sampleShardSampler;
                ok &= Check(sampleShardSampler.LoadFromVFS("meshes/debris_shard.kiteasset") &&
                            sampleShardSampler.IsValid() && sampleShardSampler.GetTriangleCount() > 0u,
                            "[C39-10] ParticleMeshSampler failed loading VFXDemo debris_shard.kiteasset: " + sampleShardSampler.GetLastError());

                FileSystem::SetAssetDirectory(prevAssetDir);
            }

            // Strict VFS roundtrip for cooked VCRV + VFLD payloads
            {
                const auto fgaPath = tmpDir.Path / "vfx/strict_wind.fga";
                WriteTextFile(fgaPath, BuildValidFGA());
                std::vector<uint8_t> vfldBytes;
                std::array<uint8_t, 32> key{};
                key[0] = 0x39u;
                std::string vfErr;
                ok &= Check(VectorFieldCooker::CookVectorFieldBinary(fgaPath, SHA256Digest{ key }, vfldBytes, vfErr),
                            "[C39-12] VectorFieldCooker::CookVectorFieldBinary failed: " + vfErr);

                VFXLutAtlas atlas(128u);
                atlas.AddScalarCurveRow(VFXScalarCurve::FromLinear(0.25f, 1.0f));
                std::vector<uint8_t> vcrvBytes;
                std::string lutDiag;
                ok &= Check(atlas.SerializeToKTDC(vcrvBytes, &lutDiag),
                            "[C39-12] VFXLutAtlas::SerializeToKTDC failed: " + lutDiag);

                const auto pakPath = tmpDir.Path / "M39Strict.kitepak";
                PackageWriter writer;
                ok &= Check(writer.Begin(pakPath) &&
                            writer.AddData("vfx/wind.vfld", vfldBytes.data(), vfldBytes.size()) &&
                            writer.AddData("vfx/curves.vcrv", vcrvBytes.data(), vcrvBytes.size()) &&
                            writer.Finish(),
                            "[C39-12] Failed writing Strict VFS test package");

                // Remove source FGA before mounting Strict VFS
                std::error_code ec;
                std::filesystem::remove(fgaPath, ec);
                FileSystem::SetAssetDirectory(tmpDir.Path);
                ok &= Check(FileSystem::MountPackage(pakPath), "[C39-12] Failed mounting test package");
                FileSystem::SetStrictPackageMode(true);

                ParticleVectorFieldData loadedVf;
                VFXLutAtlas loadedAtlas(128u);
                const std::vector<uint8_t> readCrv = FileSystem::ReadBinaryFile("vfx/curves.vcrv");
                ok &= Check(ParticleVectorFieldData::LoadFromFile("vfx/wind.vfld", loadedVf, &vfErr) && loadedVf.IsValid(),
                            "[C39-12] Strict VFS failed loading VFLD vector field: " + vfErr);
                ok &= Check(!readCrv.empty() && loadedAtlas.DeserializeFromKTDC(readCrv, &lutDiag) &&
                            loadedAtlas.GetRowCount() == 1u,
                            "[C39-12] Strict VFS failed loading VCRV LUT atlas: " + lutDiag);
            }
        }

        return ok;
    }

    std::shared_ptr<Kite::SkeletalMesh> CreateSingleBoneSkinnedQuad(const std::shared_ptr<Kite::Skeleton>& rig) {
        using namespace Kite;
        SkeletalMeshData md;
        md.Name = "M39D2_SkinnedQuad";
        md.SkeletonRef = rig;

        auto makeV = [](glm::vec3 p) {
            SkeletalVertex v{};
            v.Position = p;
            v.SetNormal({ 0.0f, 0.0f, 1.0f });
            v.SetTangent({ 1.0f, 0.0f, 0.0f, 1.0f });
            v.SetTexCoord({ 0.5f, 0.5f });
            v.SetColor({ 1.0f, 1.0f, 1.0f, 1.0f });
            v.SetJointIndices({ 0u, 0u, 0u, 0u });
            v.SetJointWeights({ 1.0f, 0.0f, 0.0f, 0.0f });
            return v;
        };
        md.Vertices = {
            makeV({ -0.5f, -0.5f, 0.0f }),
            makeV({  0.5f, -0.5f, 0.0f }),
            makeV({  0.5f,  0.5f, 0.0f }),
            makeV({ -0.5f,  0.5f, 0.0f })
        };
        md.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
        SkeletalSubmesh sub{};
        sub.FirstIndex = 0u;
        sub.IndexCount = 6u;
        sub.MaterialSlot = 0u;
        md.Submeshes = { sub };
        SkeletalMaterialSlot matSlot{};
        matSlot.Id = "Default";
        matSlot.Name = "Default";
        md.MaterialSlots = { matSlot };
        md.BoundsMin = { -0.5f, -0.5f, -0.1f };
        md.BoundsMax = {  0.5f,  0.5f,  0.1f };
        md.JointBounds = { JointLocalBounds{ md.BoundsMin, md.BoundsMax, true } };
        return SkeletalMesh::Create(std::move(md));
    }

    struct BackendCaptureResult {
        bool Passed = false;
        std::vector<uint32_t> BeamPixels;
        std::vector<uint32_t> DecalForwardPixels;
        std::vector<uint32_t> DecalVisPixels;
        bool RanVisBuffer = false;
    };

    BackendCaptureResult RunBackendGpuTests(Kite::RHI::RHIType backend) {
        using namespace Kite;
        BackendCaptureResult cap{};
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        std::cout << "[Backend] Running M39 Wave 3 GPU Tests on " << tag << "...\n";

        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
            cap.Passed = true;
            return cap;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                ImageTextureCache::Clear();
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } dGuard;

        bool ok = true;
        constexpr uint32_t kW = 128u;
        constexpr uint32_t kH = 128u;

        {
            RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                cap.Passed = Check(false, std::string(tag) + ": RHISceneRenderer::Init failed");
                return cap;
            }
            struct RendererGuard {
                RHI::RHIDevice* Dev;
                RHISceneRenderer* R;
                ~RendererGuard() {
                    if (Dev) Dev->WaitIdle();
                    if (R) R->Shutdown();
                }
            } rGuard{ &device, &renderer };

            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M39D2_Col");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            RHI::RHITexture col, dep;
            if (!col.Init(colDesc) ||
                !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M39D2_Dep"))) {
                cap.Passed = Check(false, std::string(tag) + ": RT creation failed");
                return cap;
            }
            auto viewTargets = std::make_shared<RHI::RHIViewTargets>();
            {
                RHI::RHIViewTargetDesc vtDesc{};
                vtDesc.Width = kW;
                vtDesc.Height = kH;
                vtDesc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
                vtDesc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
                vtDesc.Samples = 1u;
                vtDesc.HistoryCount = 2u;
                vtDesc.OwnPrimary = false;
                vtDesc.EnableNormal = true;
                vtDesc.EnableVelocity = true;
                if (!viewTargets->Configure(vtDesc, &col, &dep)) {
                    cap.Passed = Check(false, std::string(tag) + ": RHIViewTargets::Configure failed");
                    return cap;
                }
            }

            SceneRenderSettings baseSettings = Kite::TestSupport::MakeMinimalRenderSettings();
            baseSettings.EnableShadows = false;
            baseSettings.EnableSkybox = false;

            // -----------------------------------------------------------------
            // G1 (C39-10): Static MeshSurface GPU Spawn
            // -----------------------------------------------------------------
            {
                auto sampler = std::make_shared<ParticleMeshSampler>();
                std::vector<glm::vec3> qPos = {
                    { 2.0f, 1.0f, -3.0f }, { 4.0f, 1.0f, -3.0f },
                    { 4.0f, 3.0f, -3.0f }, { 2.0f, 3.0f, -3.0f }
                };
                std::vector<uint32_t> qIdx = { 0u, 1u, 2u, 0u, 2u, 3u };
                ok &= Check(sampler->Build(qPos, qIdx) && sampler->IsValid(),
                            std::string(tag) + " [C39-10]: Quad sampler build failed");

                auto scene = std::make_shared<Scene>();
                auto ent = scene->CreateEntity("StaticMeshSurfaceVFX");
                auto def = CreateDefaultParticleEffect("StaticMeshSurface");
                def.Emitters.resize(1);
                auto& em = def.Emitters[0];
                em.RequestedRoute = VFXExecutionRoute::GPU;
                em.Config.SimulationSpace = ParticleSimulationSpace::World;
                em.Config.MaxParticles = 128u;
                em.Config.EmissionRate = 0.0f;
                em.Config.InitialSpeed = { 0.0f, 0.0f };
                em.Config.GravityModifier = 0.0f;
                em.Config.Lifetime = { 5.0f, 5.0f };
                em.Config.Modules.Shape = true;
                em.Config.Shape.Type = ParticleEmitterShapeType::MeshSurface;
                em.Config.Shape.MeshSampler = sampler;
                em.Config.Bursts.push_back(ParticleBurst{ 0.0f, 32u, 32u, 1u, 0.0f });

                auto& vfx = ent.AddComponent<VFXComponent>();
                vfx.SetInlineDefinition(def);
                vfx.AutoPlay = true;
                vfx.Active = true;

                PerspectiveCamera cam;
                cam.SetPosition({ 3.0f, 2.0f, 4.0f });
                cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

                scene->OnRuntimeStart(nullptr);
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(scene, cam, &col, &dep, baseSettings, nullptr, viewTargets);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + " [C39-10]: Static MeshSurface render failed");

                const auto* inst = scene->GetVFXSystem().GetInstance(vfx.RuntimeHandle);
                const uint64_t poolKey = (inst && !inst->Emitters.empty()) ? inst->Emitters[0].GpuPoolKey : 0ull;
                VFXGpuPoolCountersReadback counters{};
                std::vector<VFXRenderParticle> particles;
                ok &= Check(poolKey != 0ull &&
                            renderer.InspectVFXGpuPoolCountersForTest(poolKey, counters) &&
                            counters.Valid && counters.AliveCount >= 16u &&
                            renderer.InspectVFXRenderParticlesForTest(poolKey, particles) &&
                            counters.AliveCount <= particles.size(),
                            std::string(tag) + " [C39-10]: Static MeshSurface GPU readback count < 16 (alive=" +
                            std::to_string(counters.AliveCount) + ", cap=" + std::to_string(particles.size()) + ")");
                // Tick 2 (steady-state frame without InitPoolCS): non-ribbon barriers must be <= 4.
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(scene, cam, &col, &dep, baseSettings, nullptr, viewTargets);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + " [C39-10]: Static MeshSurface steady-state frame failed");
                ok &= Check(renderer.GetLastVFXSimulationBarrierCount() <= 4u,
                            std::string(tag) + " [C39-10]: Steady-state non-ribbon VFXSimulation barrier budget exceeded 4 (got " +
                            std::to_string(renderer.GetLastVFXSimulationBarrierCount()) + ")");
                bool allOnQuad = (counters.AliveCount > 0u && counters.AliveCount <= particles.size());
                std::string badStaticDiag;
                for (uint32_t i = 0u; i < counters.AliveCount && i < particles.size(); ++i) {
                    const auto& p = particles[i];
                    if (p.ScaleX <= 0.0f ||
                        p.Position.x < 1.98f || p.Position.x > 4.02f ||
                        p.Position.y < 0.98f || p.Position.y > 3.02f ||
                        std::abs(p.Position.z - (-3.0f)) > 0.05f) {
                        allOnQuad = false;
                        badStaticDiag = " slot=" + std::to_string(i) + " pos=(" +
                            std::to_string(p.Position.x) + "," + std::to_string(p.Position.y) + "," +
                            std::to_string(p.Position.z) + ") scaleX=" + std::to_string(p.ScaleX);
                        break;
                    }
                }
                ok &= Check(allOnQuad, std::string(tag) + " [C39-10]: Static MeshSurface particles outside source quad" + badStaticDiag);
                scene->OnRuntimeStop();
            }

            // -----------------------------------------------------------------
            // G2 (C39-10): Phase-0 space6 Skinned MeshSurface (0-frame lag)
            // -----------------------------------------------------------------
            {
                auto rig = std::make_shared<Skeleton>("M39D2_Rig");
                Bone root{};
                root.Name = "Root";
                root.ParentID = -1;
                root.InverseBindMatrix = glm::mat4(1.0f);
                rig->AddBone(root);
                rig->RebuildDerivedData();

                auto skelMesh = CreateSingleBoneSkinnedQuad(rig);
                ok &= Check(skelMesh != nullptr, std::string(tag) + " [C39-10]: SkinnedQuad create failed");

                auto clip = std::make_shared<AnimationClip>("ShiftX", 1.0f, 30.0f);
                AnimationChannel ch{};
                ch.BoneName = "Root";
                ch.BoneIndex = 0;
                ch.Positions = {
                    Keyframe<glm::vec3>{ 0.0f, glm::vec3(4.0f, 0.0f, 0.0f) },
                    Keyframe<glm::vec3>{ 1.0f, glm::vec3(4.0f, 0.0f, 0.0f) }
                };
                clip->AddChannel(ch);

                AnimatorControllerDefinition cdef;
                cdef.Id = GenerateAnimationId();
                cdef.Name = "ShiftCtrl";
                cdef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(rig->GetBones());
                StateDefinition st{};
                st.Id = GenerateAnimationId();
                st.Name = "Shift";
                st.NodeType = AnimationNodeType::Clip;
                st.MotionAssetRef = "clip://shift";
                st.Loop = true;
                cdef.EntryStateId = st.Id;
                cdef.States.push_back(st);
                std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{ { "clip://shift", clip } };
                auto prog = CompiledControllerProgram::Compile(cdef, rig, clips);
                auto sm = std::make_shared<AnimationStateMachine>("ShiftSM");
                sm->SetResourceRig(rig);
                sm->SetSourceDefinition(cdef);
                sm->BindCompiledProgram(prog);
                auto animator = std::make_shared<Animator>(rig);
                animator->SetStateMachine(sm);
                animator->Update(0.05f);

                auto scene = std::make_shared<Scene>();
                auto actor = scene->CreateEntity("SkinnedVFXActor");
                auto& smc = actor.AddComponent<SkeletalMeshComponent>();
                smc.Mesh = skelMesh;
                smc.Visible = true;
                auto& ac = actor.AddComponent<AnimatorComponent>(animator);
                ac.CurrentLOD = 0;

                auto def = CreateDefaultParticleEffect("SkinnedSurface");
                def.Emitters.resize(1);
                auto& em = def.Emitters[0];
                em.RequestedRoute = VFXExecutionRoute::GPU;
                em.Config.SimulationSpace = ParticleSimulationSpace::World;
                em.Config.MaxParticles = 128u;
                em.Config.EmissionRate = 0.0f;
                em.Config.InitialSpeed = { 0.0f, 0.0f };
                em.Config.GravityModifier = 0.0f;
                em.Config.Lifetime = { 5.0f, 5.0f };
                em.Config.Modules.Shape = true;
                em.Config.Shape.Type = ParticleEmitterShapeType::MeshSurface;
                em.Config.Shape.MeshPath.clear();
                em.Config.Bursts.push_back(ParticleBurst{ 0.0f, 32u, 32u, 1u, 0.0f });

                auto& vfx = actor.AddComponent<VFXComponent>();
                vfx.SetInlineDefinition(def);
                vfx.AutoPlay = true;
                vfx.Active = true;

                PerspectiveCamera cam;
                cam.SetPosition({ 4.0f, 0.0f, 5.0f });
                cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

                scene->OnRuntimeStart(nullptr);
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(scene, cam, &col, &dep, baseSettings, nullptr, viewTargets);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + " [C39-10]: Skinned MeshSurface render failed");

                const auto* inst = scene->GetVFXSystem().GetInstance(vfx.RuntimeHandle);
                const uint64_t poolKey = (inst && !inst->Emitters.empty()) ? inst->Emitters[0].GpuPoolKey : 0ull;
                VFXGpuPoolCountersReadback counters{};
                std::vector<VFXRenderParticle> particles;
                ok &= Check(poolKey != 0ull &&
                            renderer.InspectVFXGpuPoolCountersForTest(poolKey, counters) &&
                            counters.Valid && counters.AliveCount >= 16u &&
                            renderer.InspectVFXRenderParticlesForTest(poolKey, particles) &&
                            counters.AliveCount <= particles.size(),
                            std::string(tag) + " [C39-10]: Skinned MeshSurface GPU readback < 16 (alive=" +
                            std::to_string(counters.AliveCount) + ", cap=" + std::to_string(particles.size()) + ")");
                bool allShifted = (counters.AliveCount > 0u && counters.AliveCount <= particles.size());
                std::string badSkelDiag;
                for (uint32_t i = 0u; i < counters.AliveCount && i < particles.size(); ++i) {
                    const auto& p = particles[i];
                    // Bind pose is [-0.5, 0.5]; animated bone shifts vertices to [+3.5, +4.5] at 0-frame lag
                    if (p.ScaleX <= 0.0f ||
                        p.Position.x < 3.45f || p.Position.x > 4.55f ||
                        p.Position.y < -0.55f || p.Position.y > 0.55f) {
                        allShifted = false;
                        badSkelDiag = " slot=" + std::to_string(i) + " pos=(" +
                            std::to_string(p.Position.x) + "," + std::to_string(p.Position.y) + "," +
                            std::to_string(p.Position.z) + ") scaleX=" + std::to_string(p.ScaleX);
                        break;
                    }
                }
                ok &= Check(allShifted,
                            std::string(tag) + " [C39-10]: Skinned MeshSurface particles did not reflect space6 deformed pose at 0-frame lag" + badSkelDiag);
                scene->OnRuntimeStop();
            }

            // -----------------------------------------------------------------
            // G3 (C39-11): Beam Output + Decal Output (Forward+ & Nanite VisBuffer)
            // -----------------------------------------------------------------
            {
                auto beamScene = std::make_shared<Scene>();
                auto beamEnt = beamScene->CreateEntity("BeamEmitter");
                auto bDef = CreateDefaultParticleEffect("CyanBeam");
                bDef.Looping = true;
                bDef.Duration = 10.0f;
                bDef.Emitters.resize(1);
                auto& bem = bDef.Emitters[0];
                bem.OutputKind = VFXOutputKind::Beam;
                bem.RequestedRoute = VFXExecutionRoute::Auto;
                bem.Config.Looping = true;
                bem.Config.Duration = 10.0f;
                bem.Config.SimulationSpace = ParticleSimulationSpace::World;
                bem.Config.BlendMode = ParticleBlendMode::Additive;
                bem.Config.StartColor = glm::vec4(0.1f, 0.9f, 1.0f, 1.0f);
                bem.Config.NearFadeEnabled = false;
                bem.Config.Beam.StartOffset = glm::vec3(-1.5f, 0.0f, -3.0f);
                bem.Config.Beam.EndOffset = glm::vec3(1.5f, 0.0f, -3.0f);
                bem.Config.Beam.SegmentCount = 12u;
                bem.Config.Beam.Width = 0.45f;
                bem.Config.Beam.NoiseAmplitude = 0.0f;
                auto& bvfx = beamEnt.AddComponent<VFXComponent>();
                bvfx.SetInlineDefinition(bDef);
                bvfx.AutoPlay = true;
                bvfx.Active = true;

                PerspectiveCamera camBeam;
                camBeam.SetPosition({ 0.0f, 0.0f, 1.5f });
                camBeam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

                beamScene->OnRuntimeStart(nullptr);
                beamScene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(beamScene, camBeam, &col, &dep, baseSettings, nullptr, viewTargets);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + " [C39-11]: Beam render failed");
                ok &= Check(ReadbackRGBA8(device, col, RHI::RHIResourceLayout::ColorAttachment, kW, kH, cap.BeamPixels),
                            std::string(tag) + " [C39-11]: Beam readback failed");
                uint32_t cyanHits = 0u;
                for (uint32_t px : cap.BeamPixels) {
                    const uint8_t g = static_cast<uint8_t>((px >> 8u) & 0xFFu);
                    const uint8_t b = static_cast<uint8_t>((px >> 16u) & 0xFFu);
                    if (g > 80u && b > 80u) ++cyanHits;
                }
                ok &= Check(cyanHits > 40u,
                            std::string(tag) + " [C39-11]: Beam render expected > 40 cyan pixels (got " + std::to_string(cyanHits) + ")");
                beamScene->OnRuntimeStop();
            }

            // Decal Output through Scene -> DecalBufferPass (Forward+ & Nanite VisBuffer)
            {
                ScopedTempDir matDir(std::string("KiteM39_DecalMat_") + tag);
                ScopedVFSGuard vfsGuard;
                FileSystem::SetAssetDirectory(matDir.Path);
                WriteTextFile(matDir.Path / "red_scorch.kiteasset",
                    "MaterialAsset:\n"
                    "  AlbedoColor: [0.95, 0.08, 0.05, 1.0]\n"
                    "  Roughness: 0.35\n"
                    "  Metallic: 0.0\n");

                auto cubeMesh = RHI::RHIMesh::CreateCube(1.0f);
                auto cubeView = cubeMesh ? cubeMesh->CaptureView() : nullptr;
                ok &= Check(cubeMesh && cubeView, std::string(tag) + " [C39-11]: Cube receiver mesh creation failed");

                auto decalScene = std::make_shared<Scene>();
                auto sunEnt = decalScene->CreateEntity("Sun");
                auto& dirLight = sunEnt.AddComponent<DirectionalLightComponent>();
                dirLight.Azimuth = 0.0f;
                dirLight.Elevation = 20.0f;
                dirLight.Intensity = 3.0f;
                dirLight.AmbientIntensity = 0.45f;
                dirLight.CastShadows = false;

                RHI::RHIMaterialDesc floorMatDesc{};
                floorMatDesc.Name = "M39D2_DecalFloorGray";
                floorMatDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
                floorMatDesc.BaseColor = glm::vec4(0.65f, 0.65f, 0.65f, 1.0f);
                floorMatDesc.Roughness = 0.5f;
                floorMatDesc.Metallic = 0.0f;
                auto floorMat = std::make_shared<RHI::RHIMaterial>(floorMatDesc);

                auto floorEnt = decalScene->CreateEntity("ReceiverWall");
                auto& ftc = floorEnt.GetComponent<TransformComponent>();
                ftc.Translation = glm::vec3(0.0f, 0.0f, -2.5f);
                ftc.Scale = glm::vec3(3.0f, 3.0f, 0.4f);
                (void)floorEnt.RecomputeWorldTransform();
                auto& mc = floorEnt.AddComponent<MeshComponent>(cubeMesh, floorMat);
                mc.ReceiveDecals = true;
                mc.DecalReceiverMask = 0xFFFFFFFFu;

                auto vfxEnt = decalScene->CreateEntity("DecalVFX");
                auto& vtc = vfxEnt.GetComponent<TransformComponent>();
                vtc.Translation = glm::vec3(0.0f, 0.0f, -2.2f);
                (void)vfxEnt.RecomputeWorldTransform();

                auto dDef = CreateDefaultParticleEffect("ScorchVFX");
                dDef.Emitters.resize(1);
                auto& dem = dDef.Emitters[0];
                dem.OutputKind = VFXOutputKind::Decal;
                dem.Config.MaxParticles = 8u;
                dem.Config.EmissionRate = 0.0f;
                dem.Config.SimulationSpace = ParticleSimulationSpace::Local;
                dem.Config.InitialSpeed = { 0.0f, 0.0f };
                dem.Config.GravityModifier = 0.0f;
                dem.Config.StartSize = { 1.0f, 1.0f };
                dem.Config.EndSize = { 1.0f, 1.0f };
                dem.Config.Lifetime = { 5.0f, 5.0f };
                dem.Config.StartColor = glm::vec4(1.0f);
                dem.Config.Decal.MaterialPath = "red_scorch.kiteasset";
                dem.Config.Decal.BoxExtents = glm::vec3(1.6f, 1.6f, 1.2f);
                dem.Config.Decal.Opacity = 1.0f;
                dem.Config.Bursts.push_back(ParticleBurst{ 0.0f, 1u, 1u, 1u, 0.0f });

                auto& dvfx = vfxEnt.AddComponent<VFXComponent>();
                dvfx.SetInlineDefinition(dDef);
                dvfx.AutoPlay = true;
                dvfx.Active = true;

                PerspectiveCamera camDecal;
                camDecal.SetPosition({ 0.0f, 0.0f, 1.5f });
                camDecal.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

                decalScene->OnRuntimeStart(nullptr);
                decalScene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);

                SceneRenderSettings decalSettings = baseSettings;
                decalSettings.EnableClusteredLighting = true;
                decalSettings.EnableBindlessMaterials = true;
                decalSettings.EnableDecals = true;
                decalSettings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;

                renderer.RenderScene(decalScene, camDecal, &col, &dep, decalSettings, nullptr, viewTargets);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + " [C39-11]: Decal Forward+ render failed");
                ok &= Check(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::NativeDBuffer,
                            std::string(tag) + " [C39-11]: Decal Forward+ expected NativeDBuffer route");
                ok &= Check(ReadbackRGBA8(device, col, RHI::RHIResourceLayout::ColorAttachment, kW, kH, cap.DecalForwardPixels),
                            std::string(tag) + " [C39-11]: Decal Forward+ readback failed");

                auto countRedHits = [](const std::vector<uint32_t>& px) {
                    uint32_t hits = 0u;
                    for (uint32_t p : px) {
                        const uint8_t r = static_cast<uint8_t>(p & 0xFFu);
                        const uint8_t g = static_cast<uint8_t>((p >> 8u) & 0xFFu);
                        if (r > static_cast<uint32_t>(g) + 35u) ++hits;
                    }
                    return hits;
                };
                const uint32_t fwdRedHits = countRedHits(cap.DecalForwardPixels);
                ok &= Check(fwdRedHits > 100u,
                            std::string(tag) + " [C39-11]: Decal Forward+ expected > 100 red projected pixels (got " +
                            std::to_string(fwdRedHits) + ")");

                if (device.GetCapabilities().SupportsVisibilityBufferFormats) {
                    decalSettings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                    renderer.RenderScene(decalScene, camDecal, &col, &dep, decalSettings, nullptr, viewTargets);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + " [C39-11]: Decal VisibilityBuffer render failed");
                    ok &= Check(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::NativeDBuffer,
                                std::string(tag) + " [C39-11]: Decal VisibilityBuffer expected NativeDBuffer route");
                    ok &= Check(ReadbackRGBA8(device, col, RHI::RHIResourceLayout::ColorAttachment, kW, kH, cap.DecalVisPixels),
                                std::string(tag) + " [C39-11]: Decal VisibilityBuffer readback failed");
                    const uint32_t visRedHits = countRedHits(cap.DecalVisPixels);
                    ok &= Check(visRedHits > 100u,
                                std::string(tag) + " [C39-11]: Decal VisibilityBuffer expected > 100 red projected pixels (got " +
                                std::to_string(visRedHits) + ")");
                    cap.RanVisBuffer = true;
                }

                decalScene->OnRuntimeStop();
            }
        }

        const uint64_t endVram = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXPools).CurrentBytes;
        (void)endVram;
        cap.Passed = ok;
        return cap;
    }

} // namespace

int main(int argc, char** argv) {
    bool cpuOnly = false;
    bool gpuOnly = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--cpu-only") cpuOnly = true;
        else if (std::string_view(argv[i]) == "--gpu-only") gpuOnly = true;
    }

    bool ok = true;
    if (!gpuOnly) {
        ok &= RunCpuTests();
    }
    if (!cpuOnly) {
        const auto dx12 = RunBackendGpuTests(Kite::RHI::RHIType::Direct3D12);
        const auto vk = RunBackendGpuTests(Kite::RHI::RHIType::Vulkan);
        ok &= dx12.Passed && vk.Passed;

        if (!dx12.BeamPixels.empty() && !vk.BeamPixels.empty()) {
            const double psnrBeam = ComputePSNR_RGBA8(dx12.BeamPixels, vk.BeamPixels);
            std::cout << "[Metric] Beam D3D12-vs-Vulkan PSNR = " << psnrBeam << " dB\n";
            ok &= Check(psnrBeam >= 40.0, "[C39-11] Beam D3D12-vs-Vulkan PSNR < 40 dB");
        }
        if (!dx12.DecalForwardPixels.empty() && !vk.DecalForwardPixels.empty()) {
            const double psnrDecalFwd = ComputePSNR_RGBA8(dx12.DecalForwardPixels, vk.DecalForwardPixels);
            std::cout << "[Metric] Decal Forward+ D3D12-vs-Vulkan PSNR = " << psnrDecalFwd << " dB\n";
            ok &= Check(psnrDecalFwd >= 40.0, "[C39-11] Decal Forward+ D3D12-vs-Vulkan PSNR < 40 dB");
        }
        if (dx12.RanVisBuffer && vk.RanVisBuffer &&
            !dx12.DecalVisPixels.empty() && !vk.DecalVisPixels.empty()) {
            const double psnrDecalVis = ComputePSNR_RGBA8(dx12.DecalVisPixels, vk.DecalVisPixels);
            std::cout << "[Metric] Decal VisBuffer D3D12-vs-Vulkan PSNR = " << psnrDecalVis << " dB\n";
            ok &= Check(psnrDecalVis >= 40.0, "[C39-11] Decal VisBuffer D3D12-vs-Vulkan PSNR < 40 dB");
        }
    }

    std::cout << (ok ? "[PASS] KiteM39MeshSurfaceBeamDecalTests\n"
                     : "[FAIL] KiteM39MeshSurfaceBeamDecalTests\n");
    return ok ? 0 : 1;
}
