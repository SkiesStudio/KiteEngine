#include <Kite/AssetDSL.hpp>
#include <Kite/AssetTypes.hpp>
#include <Kite/ClusteredLightData.hpp>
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
#include <Kite/ParticleSystem.hpp>
#include <Kite/ParticleVectorField.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/Timestep.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXHashPRNG.hpp>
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
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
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

    bool NearFloat(float a, float b, float eps = 1e-4f) {
        return std::abs(a - b) <= eps;
    }

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 5e-2f) {
        return glm::length(a - b) <= eps;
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

    std::string BuildSyntheticFGA(uint32_t sx,
                                  uint32_t sy,
                                  uint32_t sz,
                                  const glm::vec3& bMin,
                                  const glm::vec3& bMax,
                                  bool modeSwirl) {
        std::ostringstream ss;
        ss << sx << "," << sy << "," << sz << ",\n";
        ss << bMin.x << "," << bMin.y << "," << bMin.z << ",\n";
        ss << bMax.x << "," << bMax.y << "," << bMax.z << ",\n";
        for (uint32_t z = 0u; z < sz; ++z) {
            const float fz = (sz > 1u) ? (static_cast<float>(z) / static_cast<float>(sz - 1u)) : 0.5f;
            for (uint32_t y = 0u; y < sy; ++y) {
                const float fy = (sy > 1u) ? (static_cast<float>(y) / static_cast<float>(sy - 1u)) : 0.5f;
                for (uint32_t x = 0u; x < sx; ++x) {
                    const float fx = (sx > 1u) ? (static_cast<float>(x) / static_cast<float>(sx - 1u)) : 0.5f;
                    glm::vec3 v(0.0f);
                    if (modeSwirl) {
                        v = glm::vec3(1.5f + 2.0f * (fx - 0.5f),
                                      2.0f + 1.5f * fy,
                                      -1.0f + 2.0f * (fz - 0.5f));
                    } else {
                        v = glm::vec3(-4.0f, 1.5f, 0.25f);
                    }
                    ss << v.x << "," << v.y << "," << v.z << ",\n";
                }
            }
        }
        return ss.str();
    }

    bool WriteTextFileDisk(const std::filesystem::path& p, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream ofs(p, std::ios::binary);
        if (!ofs) return false;
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        return ofs.good();
    }

    bool WriteBytesDisk(const std::filesystem::path& p, const std::vector<uint8_t>& bytes) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream ofs(p, std::ios::binary);
        if (!ofs) return false;
        if (!bytes.empty()) {
            ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
        return ofs.good();
    }

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using Kite::RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
            case nri::Layout::RESOLVE_SOURCE:           return RHIResourceLayout::ResolveSource;
            case nri::Layout::RESOLVE_DESTINATION:      return RHIResourceLayout::ResolveDest;
            case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
            default:                                    return RHIResourceLayout::Undefined;
        }
    }

    bool WriteUncompressedTGA32(const std::filesystem::path& p,
                                uint16_t width,
                                uint16_t height,
                                const std::vector<uint32_t>& rgbaPixels) {
        if (rgbaPixels.size() != static_cast<size_t>(width) * height) return false;
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream ofs(p, std::ios::binary);
        if (!ofs) return false;

        std::array<uint8_t, 18> hdr{};
        hdr[2] = 2u; // Uncompressed true-color
        hdr[12] = static_cast<uint8_t>(width & 0xFFu);
        hdr[13] = static_cast<uint8_t>((width >> 8u) & 0xFFu);
        hdr[14] = static_cast<uint8_t>(height & 0xFFu);
        hdr[15] = static_cast<uint8_t>((height >> 8u) & 0xFFu);
        hdr[16] = 32u;
        hdr[17] = 0x28u; // Top-left origin + 8-bit alpha
        ofs.write(reinterpret_cast<const char*>(hdr.data()), hdr.size());

        std::vector<uint8_t> bgra(static_cast<size_t>(width) * height * 4u);
        for (size_t i = 0u; i < rgbaPixels.size(); ++i) {
            const uint32_t px = rgbaPixels[i];
            bgra[i * 4u + 0u] = static_cast<uint8_t>((px >> 16u) & 0xFFu); // B
            bgra[i * 4u + 1u] = static_cast<uint8_t>((px >> 8u) & 0xFFu);  // G
            bgra[i * 4u + 2u] = static_cast<uint8_t>(px & 0xFFu);          // R
            bgra[i * 4u + 3u] = static_cast<uint8_t>((px >> 24u) & 0xFFu); // A
        }
        ofs.write(reinterpret_cast<const char*>(bgra.data()), static_cast<std::streamsize>(bgra.size()));
        return ofs.good();
    }

    bool ReadbackRGBA8(Kite::RHI::RHIDevice& device,
                       const Kite::RHI::RHITexture& tex,
                       Kite::RHI::RHIResourceLayout currentLayout,
                       uint32_t width,
                       uint32_t height,
                       std::vector<uint32_t>& outPixels) {
        using namespace Kite::RHI;
        outPixels.clear();
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const auto& memAlign = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        const uint32_t align = std::max<uint32_t>(256u, memAlign.uploadBufferTextureRow);
        const uint32_t rowBytes = width * 4u;
        const uint32_t rowPitch = (rowBytes + align - 1u) & ~(align - 1u);
        const uint32_t sliceAlign = std::max<uint32_t>(512u, memAlign.uploadBufferTextureSlice);
        const uint32_t slicePitch = (rowPitch * height + sliceAlign - 1u) & ~(sliceAlign - 1u);

        RHIBuffer rb;
        RHIBufferDesc bd{};
        bd.Size = slicePitch;
        bd.MemoryLocation = RHIMemoryLocation::HostReadback;
        bd.DebugName = "M39C2_RGBA8Readback";
        if (!rb.Init(bd)) return false;

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin() ||
            !cmd.KeepAlive(tex.AcquireLease()) || !cmd.KeepAlive(rb.AcquireLease())) {
            return false;
        }
        if (currentLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), currentLayout, RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = rowPitch;
        dl.slicePitch = slicePitch;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(width);
        region.height = static_cast<nri::Dim_t>(height);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (currentLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(width) * height);
        for (uint32_t y = 0u; y < height; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * width,
                        mapped + static_cast<size_t>(y) * rowPitch,
                        rowBytes);
        }
        rb.Unmap();
        return true;
    }

    Kite::RenderVFXGpuEmitterStep BuildGpuVectorFieldStep(
        uint64_t poolKey,
        const Kite::ParticleEmitterConfig& cfg,
        const std::shared_ptr<const Kite::ParticleVectorFieldData>& vfData,
        uint64_t tickId,
        float dt,
        float simTime,
        uint32_t rateSpawns,
        bool resetPool,
        const glm::vec3& origin) {
        using namespace Kite;
        RenderVFXGpuEmitterStep step{};
        step.PersistentPoolKey = poolKey;
        step.LogicalTickID = tickId;
        step.PoolCapacity = cfg.MaxParticles;
        step.BatchIndex = 0u;
        step.ResetPool = resetPool;
        step.SimulateStep = true;

        auto& p = step.Params;
        p.LocalToWorld = glm::translate(glm::mat4(1.0f), origin);
        p.ConstantAccelAndGravity = glm::vec4(cfg.ConstantAcceleration, cfg.GravityModifier * -9.81f);
        p.TimeAndDrag = glm::vec4(dt, simTime, cfg.Drag, cfg.EmissionRate);
        p.Ranges0 = glm::vec4(cfg.Lifetime.Min, cfg.Lifetime.Max, cfg.InitialSpeed.Min, cfg.InitialSpeed.Max);
        p.Ranges1 = glm::vec4(cfg.StartSize.Min, cfg.StartSize.Max, cfg.EndSize.Min, cfg.EndSize.Max);
        p.RotRanges = glm::vec4(cfg.StartRotation.Min, cfg.StartRotation.Max, cfg.AngularVelocity.Min, cfg.AngularVelocity.Max);
        p.StartColor = cfg.StartColor;
        p.EndColor = cfg.StartColor;
        p.ShapeParams = glm::vec4(cfg.Shape.Radius, cfg.Shape.Radius, cfg.Shape.ConeAngle, cfg.Shape.LineLength);
        p.ShapeDirAndSurface = glm::vec4(glm::normalize(cfg.Shape.Direction), 0.0f);
        p.CountsAndSeed = glm::uvec4(cfg.MaxParticles, rateSpawns, 777u, 99u);
        uint32_t simFlags = 256u; // Forces active
        if (resetPool) simFlags |= 4u;
        p.FlagsAndBridge = glm::uvec4(
            cfg.SimulationSpace == ParticleSimulationSpace::Local ? 1u : 0u,
            static_cast<uint32_t>(cfg.Shape.Type),
            0u,
            simFlags);
        p.IndirectAndFlipbook = glm::uvec4(6u, 1u, 1000u, 1u | (1u << 8));
        p.PrevEmitterPosAndDistance = glm::vec4(origin, 0.0f);

        if (cfg.VectorField.Enabled && vfData && vfData->IsValid()) {
            step.VectorFieldHash = vfData->ContentHash;
            step.VectorFieldSizeX = vfData->SizeX;
            step.VectorFieldSizeY = vfData->SizeY;
            step.VectorFieldSizeZ = vfData->SizeZ;
            step.VectorFieldRGBA16F = std::shared_ptr<const std::vector<uint16_t>>(vfData, &vfData->PackedRGBA16F);
            uint32_t vfFlags = 1u;
            if (cfg.VectorField.LocalSpace) vfFlags |= 2u;
            if (cfg.VectorField.Tiled) vfFlags |= 4u;
            p.VectorFieldBoundsMinAndIntensity = glm::vec4(vfData->BoundsMin, cfg.VectorField.Intensity);
            p.VectorFieldBoundsMaxAndTightness = glm::vec4(
                vfData->BoundsMax, std::clamp(cfg.VectorField.Tightness, 0.0f, 1.0f));
            p.VectorFieldScaleAndReserved = glm::vec4(glm::max(cfg.VectorField.BoundsScale, glm::vec3(1e-5f)), 0.0f);
            p.VectorFieldOffsetAndReserved = glm::vec4(cfg.VectorField.BoundsOffset, 0.0f);
            p.VectorFieldMeta = glm::uvec4(vfFlags, vfData->SizeX, vfData->SizeY, vfData->SizeZ);
        }
        return step;
    }

    Kite::RenderVFXEmitterBatch MakeGpuBatch(uint64_t poolKey, uint32_t cap, const glm::vec3& origin) {
        Kite::RenderVFXEmitterBatch b{};
        b.IsGpuIndirect = true;
        b.GpuPoolKey = poolKey;
        b.GpuPoolCapacity = cap;
        b.ParticleCount = 1u;
        b.GeometryMode = Kite::VFXGeometryMode::Billboard;
        b.BlendMode = Kite::VFXBlendMode::AlphaBlend;
        b.ShadingModel = Kite::VFXShadingModel::Unlit;
        b.NearFadeEnabled = false;
        b.BoundsMin = origin - glm::vec3(20.0f);
        b.BoundsMax = origin + glm::vec3(20.0f);
        b.HasValidBounds = true;
        b.Material.BaseColor = glm::vec4(1.0f);
        b.Material.BlendMode = Kite::VFXBlendMode::AlphaBlend;
        b.Material.ShadingModel = Kite::VFXShadingModel::Unlit;
        return b;
    }

    void AddOpaqueCube(Kite::RenderWorld& world,
                       uint32_t entityId,
                       const std::shared_ptr<Kite::RHI::RHIMesh>& mesh,
                       const std::shared_ptr<const Kite::RHI::RHIMeshView>& view,
                       const std::shared_ptr<Kite::RHI::RHIMaterial>& mat,
                       const glm::mat4& xform) {
        Kite::RenderMeshInstance inst{};
        inst.EntityID = entityId;
        inst.StableUUID = static_cast<uint64_t>(entityId);
        inst.WorldTransform = xform;
        inst.PrevWorldTransform = xform;
        inst.CastsShadows = false;

        Kite::RenderMeshRecord mRec{};
        mRec.NativeMesh = mesh;
        mRec.NativeView = view;

        Kite::RenderMaterialRecord mtRec{};
        mtRec.RHIMaterialAsset = mat;
        mtRec.MaterialUUID = 9101ull + entityId;
        mtRec.PatternMode = 3;
        mtRec.AlbedoColor = mat->GetDesc().BaseColor;
        mtRec.Roughness = mat->GetDesc().Roughness;
        mtRec.Metallic = mat->GetDesc().Metallic;
        world.EmplaceMeshInstance(inst, mRec, mtRec);
    }

    bool RunCpuTests() {
        using namespace Kite;
        std::cout << "[Suite] Running M39 Wave 2 CPU Tests (VectorField + Serialization + Cooker + VFS)...\n";
        bool ok = true;

        const uint64_t baselineVfBytes =
            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXVectorFields).CurrentBytes;

        // 1. AssetKind & AssetType round-trip
        ok &= Check(AssetDSL::StringToAssetKind("VectorField") == AssetKind::VectorField,
                    "AssetDSL::StringToAssetKind(\"VectorField\") failed");
        ok &= Check(AssetDSL::AssetKindToString(AssetKind::VectorField) == "VectorField",
                    "AssetDSL::AssetKindToString(AssetKind::VectorField) failed");
        ok &= Check(AssetTypeFromString("VectorField") == AssetType::VectorField,
                    "AssetTypeFromString(\"VectorField\") failed");
        ok &= Check(std::string_view(AssetTypeToString(AssetType::VectorField)) == "VectorField",
                    "AssetTypeToString(AssetType::VectorField) failed");

        // 2. .fga parsing, trilinear lookup, KTDC VFLD round-trip, Cooker, Strict-VFS load
        {
            ScopedTempDir tmpDir("KiteM39_VFLDCpuTest");
            ScopedVFSGuard vfsGuard;
            const std::string fgaText = BuildSyntheticFGA(4u, 4u, 4u, glm::vec3(-2.0f), glm::vec3(2.0f), true);
            const std::filesystem::path fgaPath = tmpDir.Path / "vfx/swirl.fga";
            const std::filesystem::path dslPath = tmpDir.Path / "vfx/swirl_vf.kiteasset";
            ok &= Check(WriteTextFileDisk(fgaPath, fgaText), "Failed writing temp .fga file");
            ok &= Check(WriteTextFileDisk(dslPath,
                                          "VectorField {\n"
                                          "    source: \"swirl.fga\"\n"
                                          "}\n"),
                        "Failed writing temp VectorField .kiteasset");
            ok &= Check(GetAssetTypeFromPath(dslPath) == AssetType::VectorField,
                        "GetAssetTypeFromPath(VectorField .kiteasset) failed");

            ParticleVectorFieldData parsed;
            std::string err;
            ok &= Check(ParticleVectorFieldData::ParseFGA(fgaText, parsed, &err) && parsed.IsValid(),
                        "ParseFGA failed: " + err);
            ok &= Check(parsed.SizeX == 4u && parsed.SizeY == 4u && parsed.SizeZ == 4u,
                        "Parsed FGA dimensions mismatch");

            const glm::vec3 centerSample = parsed.SampleTrilinear(glm::vec3(0.0f), false);
            ok &= Check(NearVec3(centerSample, glm::vec3(1.5f, 2.75f, -1.0f), 0.1f),
                        "Trilinear sample at center mismatch");
            const glm::vec3 oobZero = parsed.SampleTrilinear(glm::vec3(5.0f, 0.0f, 0.0f), false);
            ok &= Check(NearVec3(oobZero, glm::vec3(0.0f), 1e-5f),
                        "Out-of-bounds untiled vector field sample must be zero");
            const glm::vec3 oobTiled = parsed.SampleTrilinear(glm::vec3(4.0f, 0.0f, 0.0f), true);
            ok &= Check(glm::length(oobTiled) > 0.5f,
                        "Tiled vector field sample outside base bounds must wrap non-zero");

            ParticleVectorFieldData badData;
            ok &= Check(!ParticleVectorFieldData::ParseFGA("4,4,4\n0,0,0\n0,0,0\n1,2,3\n", badData),
                        "Malformed .fga must be rejected");

            std::array<uint8_t, 32> key{};
            key[0] = 0x39u;
            std::vector<uint8_t> ktdcBytes;
            ok &= Check(ParticleVectorFieldData::SerializeToKTDC(parsed, key, ktdcBytes, &err) && !ktdcBytes.empty(),
                        "SerializeToKTDC failed: " + err);
            ok &= Check(ktdcBytes.size() >= 8u && std::memcmp(ktdcBytes.data(), "KTDC", 4u) == 0,
                        "Serialized vector field missing KTDC header");

            ParticleVectorFieldData decoded;
            ok &= Check(ParticleVectorFieldData::DeserializeFromKTDC(ktdcBytes, decoded, &err) && decoded.IsValid(),
                        "DeserializeFromKTDC failed: " + err);
            ok &= Check(decoded.SizeX == parsed.SizeX && decoded.SizeY == parsed.SizeY && decoded.SizeZ == parsed.SizeZ &&
                        decoded.ContentHash == parsed.ContentHash &&
                        decoded.PackedRGBA16F == parsed.PackedRGBA16F,
                        "KTDC VFLD round-trip mismatch");

            std::vector<uint8_t> cookedBytes;
            const SHA256Digest pk = VectorFieldCooker::ComputeVectorFieldProductKey(
                1001ull, "vfx/swirl_vf.kiteasset", SHA256Hasher::ComputeString("swirl"), SHA256Digest{});
            ok &= Check(VectorFieldCooker::CookVectorFieldBinary(dslPath, pk, cookedBytes, err) && !cookedBytes.empty(),
                        "VectorFieldCooker::CookVectorFieldBinary failed: " + err);

            const std::filesystem::path pkgPath = tmpDir.Path / "test_vf.ktpk";
            PackageWriter pw;
            ok &= Check(pw.Begin(pkgPath) &&
                        pw.AddData("vfx/swirl.fga", ktdcBytes.data(), ktdcBytes.size(), 2001ull,
                                   static_cast<uint16_t>(AssetType::VectorField), false) &&
                        pw.Finish(),
                        "Failed building test .ktpk package");
            ok &= Check(FileSystem::MountPackage(pkgPath), "MountPackage failed");
            FileSystem::SetStrictPackageMode(true);

            ParticleVectorFieldData vfsLoaded;
            ok &= Check(ParticleVectorFieldData::LoadFromFile("vfx/swirl.fga", vfsLoaded, &err) && vfsLoaded.IsValid(),
                        "Strict-VFS LoadFromFile KTDC VFLD failed: " + err);
            ok &= Check(vfsLoaded.ContentHash == parsed.ContentHash,
                        "Strict-VFS loaded vector field hash mismatch");

            FileSystem::SetStrictPackageMode(false);
            FileSystem::UnmountPackage();

            // 3. Serialization + EnumerateVFXDependencies
            ParticleEffectDefinition def = CreateDefaultParticleEffect("Wave2Serialization");
            auto& em = def.Emitters[0];
            em.Resources.UseTexture = true;
            em.Resources.TexturePath = "vfx/flipbook.tga";
            em.Resources.UseFlowMap = true;
            em.Resources.FlowMapPath = "vfx/flipbook_flow.tga";
            em.Config.FlowMapStrength = 0.25f;
            em.Config.OffscreenResolution = VFXOffscreenResolution::Quarter;
            em.Config.ParticleLight.Enabled = true;
            em.Config.ParticleLight.MaxLightsPerEmitter = 8u;
            em.Config.ParticleLight.Range = 9.0f;
            em.Config.ParticleLight.Intensity = 4.5f;
            em.Config.VectorField.Enabled = true;
            em.Config.VectorField.VectorFieldPath = fgaPath.string();
            em.Config.VectorField.Intensity = 2.0f;
            em.Config.VectorField.Tightness = 0.5f;
            em.Config.VectorField.LocalSpace = true;
            em.Config.VectorField.Tiled = false;
            em.Config.VectorField.BoundsScale = glm::vec3(1.5f, 1.5f, 1.5f);
            em.Config.VectorField.BoundsOffset = glm::vec3(0.0f, 0.5f, 0.0f);

            const std::string yaml = ParticleEffectSerializer::Serialize(def);
            ParticleEffectDefinition rtDef;
            std::vector<VFXDiagnostic> diags;
            ok &= Check(ParticleEffectSerializer::Deserialize(yaml, rtDef, &diags) && rtDef == def,
                        "ParticleEffectSerializer Wave 2 round-trip mismatch");

            const auto deps = VFXAssetCodec::EnumerateVFXDependencies(rtDef);
            bool hasFlowDep = false, hasVfDep = false;
            for (const auto& d : deps) {
                if (d.Kind == VFXDependencyKind::FlowMap && d.Path == "vfx/flipbook_flow.tga") hasFlowDep = true;
                if (d.Kind == VFXDependencyKind::VectorField && d.Path == fgaPath.string()) hasVfDep = true;
            }
            ok &= Check(hasFlowDep && hasVfDep,
                        "VFXAssetCodec::EnumerateVFXDependencies missing FlowMap or VectorField dependency");

            // 4. RoutePolicy + CPU Vector Field Advection
            VFXRouteContext ctx{};
            ctx.GpuSimulationAvailable = true;
            ctx.SupportsGpuVectorField = true;
            rtDef.Emitters[0].RequestedRoute = VFXExecutionRoute::GPU;
            const VFXRouteResolution resGpu = VFXRoutePolicy::ResolveEmitter(rtDef.Emitters[0], &rtDef, ctx);
            ok &= Check(resGpu.ResolvedRoute == VFXExecutionRoute::GPU,
                        "VFXRoutePolicy should allow GPU route for 3D VectorField");
            ctx.SupportsGpuVectorField = false;
            const VFXRouteResolution resFallback = VFXRoutePolicy::ResolveEmitter(rtDef.Emitters[0], &rtDef, ctx);
            ok &= Check(resFallback.ResolvedRoute == VFXExecutionRoute::CPU &&
                        resFallback.DiagnosticCode == "VFX_ROUTE_VECTOR_FIELD_CPU_ONLY",
                        "VFXRoutePolicy fallback code mismatch when SupportsGpuVectorField=false");

            ParticleEmitterConfig advCfg;
            advCfg.MaxParticles = 16u;
            advCfg.EmissionRate = 0.0f;
            advCfg.Lifetime = { 5.0f, 5.0f };
            advCfg.InitialSpeed = { 0.0f, 0.0f };
            advCfg.GravityModifier = 0.0f;
            advCfg.Drag = 0.0f;
            advCfg.Shape.Type = ParticleEmitterShapeType::Point;
            advCfg.VectorField.Enabled = true;
            advCfg.VectorField.VectorFieldPath = fgaPath.string();
            advCfg.VectorField.Intensity = 1.0f;
            advCfg.VectorField.Tightness = 0.0f;
            advCfg.VectorField.LocalSpace = true;

            ParticleSystem cpuForce(advCfg);
            cpuForce.EmitBurst(1u);
            for (int t = 0; t < 10; ++t) cpuForce.Update(1.0f / 30.0f);
            ok &= Check(cpuForce.GetActiveParticleCount() == 1u &&
                        cpuForce.GetPool().GetPositions()[0].y > 0.05f &&
                        cpuForce.GetPool().GetVelocities()[0].y > 0.5f,
                        "CPU ParticleSystem Tightness=0.0 vector field force integration failed");

            advCfg.VectorField.Tightness = 1.0f;
            ParticleSystem cpuLock(advCfg);
            cpuLock.EmitBurst(1u);
            cpuLock.Update(1.0f / 30.0f);
            ok &= Check(NearVec3(cpuLock.GetPool().GetVelocities()[0], glm::vec3(1.5f, 2.75f, -1.0f), 0.1f),
                        "CPU ParticleSystem Tightness=1.0 vector field velocity lock failed");
        }

        ParticleVectorFieldData::ClearCache();
        const uint64_t afterVfBytes =
            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXVectorFields).CurrentBytes;
        ok &= Check(afterVfBytes == baselineVfBytes,
                    "MemoryDomain::VFXVectorFields leaked CPU bytes after ClearCache()");
        return ok;
    }

    bool RunBackendGpuTests(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        std::cout << "[Backend] Running M39 Wave 2 GPU Tests on " << tag << "...\n";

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
            return true;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                ImageTextureCache::Clear();
                ParticleVectorFieldData::ClearCache();
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } dGuard;

        const uint64_t baselinePoolBytes =
            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXPools).CurrentBytes;
        const uint64_t baselineVfBytes =
            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXVectorFields).CurrentBytes;
        bool ok = true;

        {
            RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed");
            }
            struct RendererGuard {
                RHI::RHIDevice* Dev;
                RHISceneRenderer* R;
                ~RendererGuard() {
                    if (Dev) Dev->WaitIdle();
                    if (R) R->Shutdown();
                }
            } rGuard{ &device, &renderer };

            constexpr uint32_t kW = 128u;
            constexpr uint32_t kH = 128u;
            auto makeColorRT = [](uint32_t w, uint32_t h, const char* name) {
                auto d = RHI::RHITextureDesc::RenderTarget2D(w, h, RHI::RHITextureFormat::RGBA8_UNORM, name);
                d.Usage = d.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
                return d;
            };
            RHI::RHITexture col, dep;
            if (!col.Init(makeColorRT(kW, kH, "M39C2_Col")) ||
                !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M39C2_Dep"))) {
                return Check(false, std::string(tag) + ": Failed creating RT textures");
            }

            auto makeViewTargets = [](RHI::RHITexture& c, RHI::RHITexture& d, uint32_t w, uint32_t h) {
                auto vt = std::make_shared<RHI::RHIViewTargets>();
                RHI::RHIViewTargetDesc vtDesc{};
                vtDesc.Width = w;
                vtDesc.Height = h;
                vtDesc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
                vtDesc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
                vtDesc.Samples = 1u;
                vtDesc.HistoryCount = 2u;
                vtDesc.OwnPrimary = false;
                vtDesc.EnableNormal = true;
                vtDesc.EnableVelocity = true;
                return vt->Configure(vtDesc, &c, &d) ? vt : nullptr;
            };
            auto viewTargets = makeViewTargets(col, dep, kW, kH);
            if (!viewTargets) {
                return Check(false, std::string(tag) + ": RHIViewTargets::Configure failed");
            }

            SceneRenderSettings baseSettings = Kite::TestSupport::MakeMinimalRenderSettings();
            baseSettings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            baseSettings.EnableParticles = true;
            baseSettings.EnableClusteredLighting = false;
            baseSettings.EnableBindlessMaterials = true;
            baseSettings.EnableShadows = false;
            baseSettings.EnableSkybox = false;
            baseSettings.EnableDecals = false;
            baseSettings.EnableVolumetricFog = false;
            baseSettings.EnableGTAO = false;
            baseSettings.EnableContactShadows = false;
            baseSettings.EnableBloom = false;
            baseSettings.EnableTAA = false;
            baseSettings.EnableFXAA = false;
            baseSettings.EnableToneMapping = false;

            auto readColor = [&](RHI::RHITexture& rt, uint32_t w, uint32_t h, std::vector<uint32_t>& outPx) {
                const auto lease = device.GetResources().AcquireNative(rt.GetNative());
                const auto st = lease
                    ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                    : std::nullopt;
                const RHI::RHIResourceLayout curLayout = st.has_value()
                    ? FromNRILayout(st->layout)
                    : RHI::RHIResourceLayout::ShaderResource;
                return ReadbackRGBA8(device, rt, curLayout, w, h, outPx);
            };

            // -----------------------------------------------------------------
            // Subtest A (C39-07): Half-Res / Quarter-Res Offscreen VFX + DRS + Silhouette
            // -----------------------------------------------------------------
            {
                PerspectiveCamera camOff;
                camOff.SetPerspective(60.0f, 1.0f, 0.1f, 200.0f);
                camOff.SetViewMatrix(
                    glm::lookAt(glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                    glm::vec3(0.0f, 0.0f, 10.0f));

                auto occluderMesh = RHI::RHIMesh::CreateCube(1.0f);
                RHI::RHIMaterialDesc occDesc{};
                occDesc.Name = "M39C2_SilhouetteBox";
                occDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
                occDesc.BaseColor = glm::vec4(0.0f, 0.0f, 0.05f, 1.0f);
                auto occMat = std::make_shared<RHI::RHIMaterial>(occDesc);
                auto occView = occluderMesh ? occluderMesh->CaptureView() : nullptr;

                auto buildOffscreenWorld = [&]() {
                    RenderWorld w{};
                    if (occluderMesh && occView) {
                        AddOpaqueCube(w, 801u, occluderMesh, occView, occMat,
                                      glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 6.0f)) *
                                      glm::scale(glm::mat4(1.0f), glm::vec3(1.4f, 6.0f, 0.5f)));
                    }

                    auto addSingleBillboard = [&](const glm::vec3& pos,
                                                  float scale,
                                                  const glm::vec4& color,
                                                  VFXRenderResolution res) {
                        const uint32_t hIdx = static_cast<uint32_t>(w.VFX.EmitterHeaders.size());
                        VFXEmitterHeader hdr{};
                        hdr.LocalToWorld = glm::mat4(1.0f);
                        w.VFX.EmitterHeaders.push_back(hdr);

                        const uint32_t pIdx = static_cast<uint32_t>(w.VFX.Particles.size());
                        VFXRenderParticle p{};
                        p.Position = pos;
                        p.ScaleX = scale;
                        p.ScaleY = scale;
                        p.ScaleZ = scale;
                        VFXPackQuatFrom2DRotation(0.0f, p.QuatSnorm16_XY, p.QuatSnorm16_ZW);
                        p.ColorRG_Half = glm::packHalf2x16(glm::vec2(color.r, color.g));
                        p.ColorBA_Half = glm::packHalf2x16(glm::vec2(color.b, color.a));
                        w.VFX.Particles.push_back(p);

                        RenderVFXEmitterBatch b{};
                        b.ParticleOffset = pIdx;
                        b.ParticleCount = 1u;
                        b.HeaderIndex = hIdx;
                        b.GeometryMode = VFXGeometryMode::Billboard;
                        b.BlendMode = VFXBlendMode::AlphaBlend;
                        b.ShadingModel = VFXShadingModel::Unlit;
                        b.RenderResolution = res;
                        b.NearFadeEnabled = false;
                        b.BoundsMin = pos - glm::vec3(scale);
                        b.BoundsMax = pos + glm::vec3(scale);
                        b.HasValidBounds = true;
                        b.Material.BaseColor = glm::vec4(1.0f);
                        b.Material.BlendMode = VFXBlendMode::AlphaBlend;
                        b.Material.ShadingModel = VFXShadingModel::Unlit;
                        w.VFX.Batches.push_back(std::move(b));
                    };

                    // Large bright green half-res quad behind silhouette box (spans center & both sides)
                    addSingleBillboard(glm::vec3(0.0f, 0.0f, 0.0f), 7.0f, glm::vec4(0.0f, 1.0f, 0.0f, 1.0f), VFXRenderResolution::Half);
                    // Bright orange quarter-res quad on left/right
                    addSingleBillboard(glm::vec3(-2.6f, 1.5f, 1.0f), 2.5f, glm::vec4(1.0f, 0.45f, 0.0f, 1.0f), VFXRenderResolution::Quarter);
                    // Full-res blue-violet quad in upper right
                    addSingleBillboard(glm::vec3(2.8f, 2.2f, 2.0f), 1.8f, glm::vec4(0.2f, 0.3f, 1.0f, 1.0f), VFXRenderResolution::Full);
                    return w;
                };

                const RenderWorld offWorld = buildOffscreenWorld();
                renderer.RenderWorldView(offWorld, camOff, &col, &dep, baseSettings, nullptr, viewTargets, true);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + " [C39-07]: Offscreen VFX render failed");
                ok &= Check(renderer.GetLastVFXOffscreenDrawCount() == 2u &&
                            renderer.GetLastVFXFullResDrawCount() == 1u,
                            std::string(tag) + " [C39-07]: Expected 2 offscreen + 1 full-res draws, got off=" +
                            std::to_string(renderer.GetLastVFXOffscreenDrawCount()) + " full=" +
                            std::to_string(renderer.GetLastVFXFullResDrawCount()));

                std::vector<uint32_t> offPixels;
                ok &= Check(readColor(col, kW, kH, offPixels) && offPixels.size() == kW * kH,
                            std::string(tag) + " [C39-07]: Readback failed");
                if (offPixels.size() == kW * kH) {
                    const uint32_t centerPx = offPixels[(kH / 2u) * kW + (kW / 2u)];
                    const uint8_t centerG = static_cast<uint8_t>((centerPx >> 8u) & 0xFFu);
                    uint8_t maxSideG = 0u;
                    for (uint32_t y = 40u; y < 88u; ++y) {
                        for (uint32_t x : { 24u, 28u, 100u, 104u }) {
                            const uint8_t g = static_cast<uint8_t>((offPixels[y * kW + x] >> 8u) & 0xFFu);
                            maxSideG = std::max(maxSideG, g);
                        }
                    }
                    ok &= Check(maxSideG >= 100u && centerG <= 30u,
                                std::string(tag) + " [C39-07]: Silhouette/bilateral upsample check failed (sideG=" +
                                std::to_string(maxSideG) + ", centerG=" + std::to_string(centerG) + ")");
                }

                // Dynamic Resolution Scaling (RenderScale sweep) + RT resize stability
                for (float scale : { 0.75f, 0.50f, 1.0f }) {
                    SceneRenderSettings drs = baseSettings;
                    drs.RenderScale = scale;
                    renderer.RenderWorldView(offWorld, camOff, &col, &dep, drs, nullptr, nullptr, true);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + " [C39-07]: DRS RenderScale=" + std::to_string(scale) + " failed");
                }
                {
                    RHI::RHITexture col2, dep2;
                    ok &= Check(col2.Init(makeColorRT(160u, 160u, "M39C2_Col160")) &&
                                dep2.Init(RHI::RHITextureDesc::DepthStencil2D(160u, 160u, RHI::RHITextureFormat::D32_FLOAT, "M39C2_Dep160")),
                                std::string(tag) + " [C39-07]: Failed creating 160x160 RTs");
                    auto vt160 = makeViewTargets(col2, dep2, 160u, 160u);
                    ok &= Check(vt160 != nullptr, std::string(tag) + " [C39-07]: 160x160 RHIViewTargets failed");
                    if (vt160) {
                        renderer.RenderWorldView(offWorld, camOff, &col2, &dep2, baseSettings, nullptr, vt160, true);
                        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                    std::string(tag) + " [C39-07]: 160x160 resized render failed");
                    }
                }
            }

            // -----------------------------------------------------------------
            // Subtest B (C39-08): Dual-Source Particle Lights (CPU + GPU) & 64-Light Cap
            // -----------------------------------------------------------------
            {
                Kite::JobSystem::Init(2);
                auto scene = std::make_shared<Scene>();
                PerspectiveCamera camLight;
                camLight.SetPerspective(60.0f, 1.0f, 0.1f, 200.0f);
                camLight.SetViewMatrix(
                    glm::lookAt(glm::vec3(0.0f, 6.0f, 12.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                    glm::vec3(0.0f, 6.0f, 12.0f));

                auto floorMesh = RHI::RHIMesh::CreatePlane(24.0f, 24.0f, 1u, 1u);
                RHI::RHIMaterialDesc floorMatDesc{};
                floorMatDesc.Name = "M39C2_LightReceiverPlane";
                floorMatDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
                floorMatDesc.BaseColor = glm::vec4(0.9f, 0.9f, 0.9f, 1.0f);
                floorMatDesc.Roughness = 0.85f;
                floorMatDesc.Metallic = 0.0f;
                auto floorMat = std::make_shared<RHI::RHIMaterial>(floorMatDesc);
                auto floorView = floorMesh ? floorMesh->CaptureView() : nullptr;

                SceneRenderSettings litSettings = baseSettings;
                litSettings.EnableClusteredLighting = true;

                // Render baseline plane with 0 lights (dark)
                std::vector<uint32_t> darkPixels;
                {
                    RenderWorld emptyLightWorld{};
                    if (floorMesh && floorView) {
                        AddOpaqueCube(emptyLightWorld, 901u, floorMesh, floorView, floorMat, glm::mat4(1.0f));
                    }
                    renderer.RenderWorldView(emptyLightWorld, camLight, &col, &dep, litSettings, nullptr, viewTargets, true);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + " [C39-08]: Baseline dark plane render failed");
                    ok &= Check(readColor(col, kW, kH, darkPixels), std::string(tag) + " [C39-08]: Baseline readback failed");
                }
                uint32_t baseLightCount = 999u;
                ok &= Check(renderer.InspectActiveClusterLightsForTest(baseLightCount) && baseLightCount == 0u,
                            std::string(tag) + " [C39-08]: Expected 0 baseline lights, got " + std::to_string(baseLightCount));

                // Verify clustered particle lights actually illuminate opaque plane geometry
                std::vector<uint32_t> litPixels;
                {
                    RenderWorld litPlaneWorld{};
                    if (floorMesh && floorView) {
                        AddOpaqueCube(litPlaneWorld, 902u, floorMesh, floorView, floorMat, glm::mat4(1.0f));
                    }
                    VFXGpuParticleLight pl{};
                    pl.PositionAndRange = glm::vec4(0.0f, 1.5f, 0.0f, 12.0f);
                    pl.ColorAndIntensity = glm::vec4(0.2f, 1.0f, 0.3f, 60.0f);
                    litPlaneWorld.VFX.CpuParticleLights.push_back(pl);
                    renderer.RenderWorldView(litPlaneWorld, camLight, &col, &dep, litSettings, nullptr, viewTargets, true);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + " [C39-08]: Lit plane render failed");
                    ok &= Check(readColor(col, kW, kH, litPixels), std::string(tag) + " [C39-08]: Lit plane readback failed");
                    auto computeMeanLuma = [](const std::vector<uint32_t>& px) {
                        if (px.empty()) return 0.0;
                        double sum = 0.0;
                        for (uint32_t p : px) {
                            const double r = static_cast<double>(p & 0xFFu) / 255.0;
                            const double g = static_cast<double>((p >> 8u) & 0xFFu) / 255.0;
                            const double b = static_cast<double>((p >> 16u) & 0xFFu) / 255.0;
                            sum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
                        }
                        return sum / static_cast<double>(px.size());
                    };
                    const double darkLuma = computeMeanLuma(darkPixels);
                    const double litLuma = computeMeanLuma(litPixels);
                    ok &= Check(litLuma > darkLuma + 0.05,
                                std::string(tag) + " [C39-08]: Particle light failed to illuminate opaque plane (dark=" +
                                std::to_string(darkLuma) + ", lit=" + std::to_string(litLuma) + ")");
                }

                // Dual-Source Particle Lights in Scene (CPU + GPU emitters)
                auto addLightEmitterEntity = [&](const std::string& name,
                                                 const glm::vec3& pos,
                                                 VFXExecutionRoute route,
                                                 uint32_t maxLights,
                                                 const glm::vec3& tint) {
                    auto ent = scene->CreateEntity(name);
                    ent.GetComponent<TransformComponent>().Translation = pos;
                    (void)ent.RecomputeWorldTransform();
                    auto def = CreateDefaultParticleEffect(name);
                    def.Seed = 3908u;
                    def.SignificancePolicy = VFXSignificancePolicy::AuthoritativeGameplay;
                    def.OffscreenPolicy = VFXOffscreenPolicy::PauseAndHold;
                    auto& em = def.Emitters[0];
                    em.Id = name + "-em";
                    em.RequestedRoute = route;
                    em.Config.MaxParticles = 32u;
                    em.Config.EmissionRate = 0.0f;
                    em.Config.Lifetime = { 5.0f, 5.0f };
                    em.Config.InitialSpeed = { 0.0f, 0.0f };
                    em.Config.GravityModifier = 0.0f;
                    em.Config.StartSize = { 0.25f, 0.25f };
                    em.Config.EndSize = { 0.25f, 0.25f };
                    em.Config.Bursts.push_back(ParticleBurst{ 0.0f, maxLights, maxLights, 1u, 0.0f });
                    em.Config.ParticleLight.Enabled = true;
                    em.Config.ParticleLight.Ratio = 1.0f;
                    em.Config.ParticleLight.MaxLightsPerEmitter = maxLights;
                    em.Config.ParticleLight.Range = 9.0f;
                    em.Config.ParticleLight.Intensity = 40.0f;
                    em.Config.ParticleLight.ColorTint = tint;
                    em.Config.ParticleLight.UseParticleColor = true;
                    auto& vc = ent.AddComponent<VFXComponent>();
                    vc.SetInlineDefinition(def);
                    vc.AutoPlay = true;
                    vc.Active = true;
                    vc.OffscreenPolicy = VFXOffscreenPolicy::PauseAndHold;
                    return ent;
                };

                auto cpuLightEnt = addLightEmitterEntity(
                    "CpuLightVFX", glm::vec3(-2.5f, 1.5f, 0.0f), VFXExecutionRoute::CPU, 3u, glm::vec3(0.2f, 1.0f, 0.3f));
                auto gpuLightEnt = addLightEmitterEntity(
                    "GpuLightVFX", glm::vec3( 2.5f, 1.5f, 0.0f), VFXExecutionRoute::GPU, 3u, glm::vec3(1.0f, 0.3f, 0.2f));

                scene->OnRuntimeStart(nullptr);
                Kite::VFXSignificanceObserver obs{};
                obs.Valid = true;
                obs.CameraPosition = camLight.GetPosition();
                scene->GetVFXSystem().SetSignificanceObserver(obs);

                for (int f = 0; f < 2; ++f) {
                    scene->ExecuteFixedTick(Timestep(1.0f / 30.0f), nullptr);
                    renderer.RenderScene(scene, camLight, &col, &dep, litSettings, nullptr, viewTargets);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + " [C39-08]: Dual-source scene frame failed");
                }
                uint32_t dualLightCount = 0u;
                std::vector<ClusteredLightRecord> activeLightRecs;
                const bool inspectOk = renderer.InspectActiveClusterLightsForTest(dualLightCount, &activeLightRecs);
                ok &= Check(inspectOk && dualLightCount == 6u && activeLightRecs.size() == 6u,
                            std::string(tag) + " [C39-08]: Expected 6 dual-source particle lights (3 CPU + 3 GPU), got " +
                            std::to_string(dualLightCount));
                uint32_t cpuSideLights = 0u;
                uint32_t gpuSideLights = 0u;
                for (const auto& rec : activeLightRecs) {
                    ok &= Check(rec.PositionAndRange.w > 1.0f && rec.DirectionAndIntensity.w > 1.0f,
                                std::string(tag) + " [C39-08]: Particle light record must have positive range & intensity");
                    if (std::abs(rec.PositionAndRange.x + 2.5f) < 1.0f) ++cpuSideLights;
                    if (std::abs(rec.PositionAndRange.x - 2.5f) < 1.0f) ++gpuSideLights;
                }
                ok &= Check(cpuSideLights == 3u && gpuSideLights == 3u,
                            std::string(tag) + " [C39-08]: Expected 3 lights near CPU (-2.5) and 3 near GPU (+2.5), got cpu=" +
                            std::to_string(cpuSideLights) + " gpu=" + std::to_string(gpuSideLights));

                // Stress 64-light global cap: 6 GPU + 2 CPU emitters * 16 lights each = 128 requested -> clamped <= 64
                for (int ci = 0; ci < 2; ++ci) {
                    (void)addLightEmitterEntity("CapCpu_" + std::to_string(ci), glm::vec3(0.0f, 1.5f, 0.0f),
                                                VFXExecutionRoute::CPU, 16u, glm::vec3(1.0f));
                }
                for (int gi = 0; gi < 6; ++gi) {
                    (void)addLightEmitterEntity("CapGpu_" + std::to_string(gi), glm::vec3(0.0f, 1.5f, 0.0f),
                                                VFXExecutionRoute::GPU, 16u, glm::vec3(1.0f));
                }
                for (int f = 0; f < 2; ++f) {
                    scene->ExecuteFixedTick(Timestep(1.0f / 30.0f), nullptr);
                    renderer.RenderScene(scene, camLight, &col, &dep, litSettings, nullptr, viewTargets);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + " [C39-08]: 64-cap scene render failed");
                }
                uint32_t cappedLights = 0u;
                std::vector<ClusteredLightRecord> capRecs;
                ok &= Check(renderer.InspectActiveClusterLightsForTest(cappedLights, &capRecs) &&
                            cappedLights == kVFXMaxParticleLightsPerFrame &&
                            capRecs.size() == kVFXMaxParticleLightsPerFrame,
                            std::string(tag) + " [C39-08]: Expected 64 capped particle lights, got " +
                            std::to_string(cappedLights));

                scene->OnRuntimeStop(nullptr);
                scene.reset();
                Kite::JobSystem::Shutdown();
            }

            // -----------------------------------------------------------------
            // Subtest C (C39-09 Part 1): Optical-Flow Motion-Vector Flipbooks
            // -----------------------------------------------------------------
            {
                ScopedTempDir flowDir(std::string("KiteM39_FlowTest_") + tag);
                ScopedVFSGuard flowVfsGuard;
                FileSystem::SetAssetDirectory(flowDir.Path);

                // 64x64 2x2 Flipbook: Frame 0 (top-left) has diagonal stripe, Frame 1 (top-right) shifted stripe
                std::vector<uint32_t> atlasPx(64u * 64u, 0xFF000000u);
                std::vector<uint32_t> flowPx(64u * 64u, 0xFF008080u); // zero flow (RG = 128,128)
                for (uint32_t y = 0u; y < 64u; ++y) {
                    for (uint32_t x = 0u; x < 64u; ++x) {
                        const bool cellX = (x >= 32u);
                        const bool cellY = (y < 32u);
                        const uint32_t lx = x % 32u;
                        const uint32_t ly = y % 32u;
                        if (!cellX && cellY && lx >= 8u && lx <= 14u && ly >= 8u && ly <= 24u) {
                            atlasPx[y * 64u + x] = 0xFF20E0FFu; // bright yellow/cyan vertical bar
                        } else if (cellX && cellY && lx >= 18u && lx <= 24u && ly >= 8u && ly <= 24u) {
                            atlasPx[y * 64u + x] = 0xFFFF8020u; // shifted bar
                        }
                        // Strong horizontal optical flow vector across entire cell
                        flowPx[y * 64u + x] = 0xFF0080F0u; // R=240 (~+0.88), G=128 (0.0)
                    }
                }
                const std::filesystem::path atlasTga = flowDir.Path / "flipbook_atlas.tga";
                const std::filesystem::path flowTga = flowDir.Path / "flipbook_flow.tga";
                ok &= Check(WriteUncompressedTGA32(atlasTga, 64u, 64u, atlasPx) &&
                            WriteUncompressedTGA32(flowTga, 64u, 64u, flowPx),
                            std::string(tag) + " [C39-09 Flow]: Failed writing TGA test textures");

                PerspectiveCamera camFlow;
                camFlow.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);
                camFlow.SetViewMatrix(
                    glm::lookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                    glm::vec3(0.0f, 0.0f, 5.0f));

                auto renderFlipbook = [&](bool enableFlow) {
                    RenderWorld w{};
                    VFXEmitterHeader hdr{};
                    hdr.LocalToWorld = glm::mat4(1.0f);
                    hdr.AtlasAndSoftParams = glm::vec4(2.0f, 2.0f, 2.0f, 0.5f);
                    w.VFX.EmitterHeaders.push_back(hdr);

                    VFXRenderParticle p{};
                    p.Position = glm::vec3(0.0f, 0.0f, 0.0f);
                    p.ScaleX = 4.0f;
                    p.ScaleY = 4.0f;
                    p.ScaleZ = 4.0f;
                    VFXPackQuatFrom2DRotation(0.0f, p.QuatSnorm16_XY, p.QuatSnorm16_ZW);
                    p.ColorRG_Half = glm::packHalf2x16(glm::vec2(1.0f, 1.0f));
                    p.ColorBA_Half = glm::packHalf2x16(glm::vec2(1.0f, 1.0f));
                    p.FlipbookFrames16 = 0u | (1u << 16u);
                    p.AgeAndSubBlend_Half2 = VFXPackHalf2(0.5f, 0.5f);
                    w.VFX.Particles.push_back(p);

                    RenderVFXEmitterBatch b{};
                    b.ParticleOffset = 0u;
                    b.ParticleCount = 1u;
                    b.HeaderIndex = 0u;
                    b.GeometryMode = VFXGeometryMode::Billboard;
                    b.BlendMode = VFXBlendMode::AlphaBlend;
                    b.ShadingModel = VFXShadingModel::Unlit;
                    b.SubFrameBlending = true;
                    b.NearFadeEnabled = false;
                    b.TextureCols = 2u;
                    b.TextureRows = 2u;
                    b.TexturePath = "flipbook_atlas.tga";
                    b.FlowMapPath = "flipbook_flow.tga";
                    b.UseTexture = true;
                    b.UseFlowMap = enableFlow;
                    b.FlowMapStrength = enableFlow ? 0.35f : 0.0f;
                    b.BoundsMin = glm::vec3(-5.0f);
                    b.BoundsMax = glm::vec3(5.0f);
                    b.HasValidBounds = true;
                    b.Material.BaseColor = glm::vec4(1.0f);
                    b.Material.BlendMode = VFXBlendMode::AlphaBlend;
                    b.Material.ShadingModel = VFXShadingModel::Unlit;
                    b.Material.TexturePath = b.TexturePath;
                    b.Material.FlowMapPath = b.FlowMapPath;
                    b.Material.UseTexture = true;
                    b.Material.UseFlowMap = enableFlow;
                    b.Material.FlowMapStrength = b.FlowMapStrength;
                    w.VFX.Batches.push_back(std::move(b));

                    std::vector<uint32_t> px;
                    renderer.RenderWorldView(w, camFlow, &col, &dep, baseSettings, nullptr, viewTargets, true);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + " [C39-09 Flow]: Render failed");
                    ok &= Check(readColor(col, kW, kH, px), std::string(tag) + " [C39-09 Flow]: Readback failed");
                    return px;
                };

                const std::vector<uint32_t> pxLinear = renderFlipbook(false);
                const std::vector<uint32_t> pxFlow = renderFlipbook(true);
                uint32_t diffPixels = 0u;
                for (size_t i = 0u; i < std::min(pxLinear.size(), pxFlow.size()); ++i) {
                    if (pxLinear[i] != pxFlow[i]) ++diffPixels;
                }
                ok &= Check(diffPixels > 20u,
                            std::string(tag) + " [C39-09 Flow]: FlowMap flipbook advection produced insufficient delta (diffPixels=" +
                            std::to_string(diffPixels) + ")");
                ImageTextureCache::Clear();
            }

            // -----------------------------------------------------------------
            // Subtest D (C39-09 Part 2): GPU 3D Vector Field Advection Parity & Multi-Field
            // -----------------------------------------------------------------
            {
                ScopedTempDir vfDir(std::string("KiteM39_GpuVFTest_") + tag);
                const std::filesystem::path vfPathA = vfDir.Path / "vf_a.fga";
                const std::filesystem::path vfPathB = vfDir.Path / "vf_b.fga";
                const std::filesystem::path vfKtdcA = vfDir.Path / "vf_a.kitevfield";
                const std::filesystem::path vfKtdcB = vfDir.Path / "vf_b.kitevfield";

                const std::string fgaA = BuildSyntheticFGA(4u, 4u, 4u, glm::vec3(-4.0f), glm::vec3(4.0f), true);
                const std::string fgaB = BuildSyntheticFGA(4u, 4u, 4u, glm::vec3(-4.0f), glm::vec3(4.0f), false);
                ok &= Check(WriteTextFileDisk(vfPathA, fgaA) && WriteTextFileDisk(vfPathB, fgaB),
                            std::string(tag) + " [C39-09 VFLD]: Failed writing FGA files");

                std::string cookErr;
                std::vector<uint8_t> ktdcBytesA, ktdcBytesB;
                const SHA256Digest pkA = VectorFieldCooker::ComputeVectorFieldProductKey(1ull, "vf_a.fga", SHA256Digest{}, SHA256Digest{});
                const SHA256Digest pkB = VectorFieldCooker::ComputeVectorFieldProductKey(2ull, "vf_b.fga", SHA256Digest{}, SHA256Digest{});
                ok &= Check(VectorFieldCooker::CookVectorFieldBinary(vfPathA, pkA, ktdcBytesA, cookErr) &&
                            VectorFieldCooker::CookVectorFieldBinary(vfPathB, pkB, ktdcBytesB, cookErr) &&
                            WriteBytesDisk(vfKtdcA, ktdcBytesA) && WriteBytesDisk(vfKtdcB, ktdcBytesB),
                            std::string(tag) + " [C39-09 VFLD]: Cooking KTDC VFLD binaries failed: " + cookErr);

                auto vfA = ParticleVectorFieldData::AcquireCached(vfKtdcA.string());
                auto vfB = ParticleVectorFieldData::AcquireCached(vfKtdcB.string());
                ok &= Check(vfA && vfA->IsValid() && vfB && vfB->IsValid(),
                            std::string(tag) + " [C39-09 VFLD]: AcquireCached cooked VFLD failed");

                PerspectiveCamera camVf;
                camVf.SetPerspective(60.0f, 1.0f, 0.1f, 200.0f);
                camVf.SetViewMatrix(
                    glm::lookAt(glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                    glm::vec3(0.0f, 0.0f, 10.0f));

                auto runVfParity = [&](float tightness, uint64_t poolKey, const char* caseTag) {
                    ParticleEmitterConfig cfg;
                    cfg.MaxParticles = 16u;
                    cfg.EmissionRate = 0.0f;
                    cfg.Lifetime = { 5.0f, 5.0f };
                    cfg.InitialSpeed = { 0.0f, 0.0f };
                    cfg.GravityModifier = 0.0f;
                    cfg.Drag = 0.0f;
                    cfg.StartSize = { 0.2f, 0.2f };
                    cfg.EndSize = { 0.2f, 0.2f };
                    cfg.Shape.Type = ParticleEmitterShapeType::Point;
                    cfg.Shape.Direction = glm::vec3(0.0f, 1.0f, 0.0f);
                    cfg.Modules.Forces = true;
                    cfg.Modules.Size = false;
                    cfg.Modules.Speed = false;
                    cfg.Modules.Color = false;
                    cfg.Modules.Alpha = false;
                    cfg.Modules.Rotation = false;
                    cfg.VectorField.Enabled = true;
                    cfg.VectorField.VectorFieldPath = vfKtdcA.string();
                    cfg.VectorField.Intensity = 1.25f;
                    cfg.VectorField.Tightness = tightness;
                    cfg.VectorField.LocalSpace = true;

                    constexpr float kDt = 1.0f / 30.0f;
                    constexpr uint32_t kTicks = 10u;
                    const glm::vec3 origin(0.0f, 0.0f, 0.0f);

                    ParticleSystem cpuSys(cfg);
                    cpuSys.SetDeterministicIdentity(777u, 99u);
                    cpuSys.EmitBurst(1u, origin);
                    for (uint32_t t = 0u; t < kTicks; ++t) {
                        cpuSys.Update(kDt, origin, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                    }

                    for (uint32_t t = 0u; t <= kTicks; ++t) {
                        RenderWorld w{};
                        VFXEmitterHeader h{};
                        h.LocalToWorld = glm::translate(glm::mat4(1.0f), origin);
                        w.VFX.EmitterHeaders.push_back(h);
                        w.VFX.Batches.push_back(MakeGpuBatch(poolKey, cfg.MaxParticles, origin));
                        const uint32_t spawns = (t == 0u) ? 1u : 0u;
                        const float dt = (t == 0u) ? 0.0f : kDt;
                        w.VFX.GpuEmitters.push_back(BuildGpuVectorFieldStep(
                            poolKey, cfg, vfA, static_cast<uint64_t>(t + 1u), dt, static_cast<float>(t) * kDt,
                            spawns, t == 0u, origin));
                        renderer.RenderWorldView(w, camVf, &col, &dep, baseSettings, nullptr, viewTargets, false);
                        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                    std::string(tag) + " [" + caseTag + "]: GPU VFLD render failed");
                    }

                    std::vector<VFXRenderParticle> gpuParticles;
                    ok &= Check(renderer.InspectVFXRenderParticlesForTest(poolKey, gpuParticles) && !gpuParticles.empty(),
                                std::string(tag) + " [" + caseTag + "]: GPU particle readback failed");
                    if (!gpuParticles.empty() && cpuSys.GetActiveParticleCount() > 0u) {
                        const glm::vec3 cpuPos = cpuSys.GetPool().GetPositions()[0];
                        const glm::vec3 cpuVel = cpuSys.GetPool().GetVelocities()[0];
                        ok &= Check(NearVec3(gpuParticles[0].Position, cpuPos, 0.05f) &&
                                    NearVec3(gpuParticles[0].Velocity, cpuVel, 0.05f),
                                    std::string(tag) + " [" + caseTag + "]: CPU/GPU VFLD parity mismatch (gpuPos=(" +
                                    std::to_string(gpuParticles[0].Position.x) + "," +
                                    std::to_string(gpuParticles[0].Position.y) + "," +
                                    std::to_string(gpuParticles[0].Position.z) + ") vs cpuPos=(" +
                                    std::to_string(cpuPos.x) + "," + std::to_string(cpuPos.y) + "," +
                                    std::to_string(cpuPos.z) + "))");
                    }
                    ok &= Check(renderer.GetLastVFXSimulationBarrierCount() <= 4u,
                                std::string(tag) + " [" + caseTag + "]: Non-ribbon simulation barriers > 4");
                };

                runVfParity(0.0f, 0x39C211ull, "VFLD_Force");
                runVfParity(1.0f, 0x39C212ull, "VFLD_Lock");

                // Multi-Field simultaneous dispatch in one frame (vfA on pool1, vfB on pool2)
                {
                    ParticleEmitterConfig cfgM;
                    cfgM.MaxParticles = 16u;
                    cfgM.EmissionRate = 0.0f;
                    cfgM.Lifetime = { 5.0f, 5.0f };
                    cfgM.InitialSpeed = { 0.0f, 0.0f };
                    cfgM.GravityModifier = 0.0f;
                    cfgM.Drag = 0.0f;
                    cfgM.Shape.Type = ParticleEmitterShapeType::Point;
                    cfgM.Modules.Forces = true;
                    cfgM.VectorField.Enabled = true;
                    cfgM.VectorField.Intensity = 1.0f;
                    cfgM.VectorField.Tightness = 1.0f;
                    cfgM.VectorField.LocalSpace = true;

                    constexpr uint64_t pool1 = 0x39C221ull;
                    constexpr uint64_t pool2 = 0x39C222ull;
                    for (uint32_t t = 0u; t <= 3u; ++t) {
                        RenderWorld w{};
                        VFXEmitterHeader h{};
                        w.VFX.EmitterHeaders.push_back(h);
                        w.VFX.EmitterHeaders.push_back(h);
                        auto b1 = MakeGpuBatch(pool1, cfgM.MaxParticles, glm::vec3(0.0f));
                        b1.HeaderIndex = 0u;
                        auto b2 = MakeGpuBatch(pool2, cfgM.MaxParticles, glm::vec3(0.0f));
                        b2.HeaderIndex = 1u;
                        w.VFX.Batches.push_back(b1);
                        w.VFX.Batches.push_back(b2);
                        const uint32_t sp = (t == 0u) ? 1u : 0u;
                        const float dt = (t == 0u) ? 0.0f : (1.0f / 30.0f);
                        auto st1 = BuildGpuVectorFieldStep(pool1, cfgM, vfA, t + 1ull, dt, t * dt, sp, t == 0u, glm::vec3(0.0f));
                        st1.BatchIndex = 0u;
                        auto st2 = BuildGpuVectorFieldStep(pool2, cfgM, vfB, t + 1ull, dt, t * dt, sp, t == 0u, glm::vec3(0.0f));
                        st2.BatchIndex = 1u;
                        w.VFX.GpuEmitters.push_back(st1);
                        w.VFX.GpuEmitters.push_back(st2);
                        renderer.RenderWorldView(w, camVf, &col, &dep, baseSettings, nullptr, viewTargets, false);
                        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                    std::string(tag) + " [C39-09 Multi-VFLD]: Render failed");
                    }
                    ok &= Check(renderer.GetLastVFXSimulationBarrierCount() <= 4u,
                                std::string(tag) + " [C39-09 Multi-VFLD]: Simulation barriers > 4");
                    std::vector<VFXRenderParticle> pA, pB;
                    ok &= Check(renderer.InspectVFXRenderParticlesForTest(pool1, pA) && !pA.empty() &&
                                renderer.InspectVFXRenderParticlesForTest(pool2, pB) && !pB.empty(),
                                std::string(tag) + " [C39-09 Multi-VFLD]: Readback failed");
                    if (!pA.empty() && !pB.empty()) {
                        ok &= Check(pA[0].Velocity.x > 0.5f && pB[0].Velocity.x < -3.0f,
                                    std::string(tag) + " [C39-09 Multi-VFLD]: Expected distinct vector field advection velocities (vxA=" +
                                    std::to_string(pA[0].Velocity.x) + ", vxB=" + std::to_string(pB[0].Velocity.x) + ")");
                    }
                }
            }
        }

        ParticleVectorFieldData::ClearCache();
        const uint64_t afterPoolBytes =
            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXPools).CurrentBytes;
        const uint64_t afterVfBytes =
            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXVectorFields).CurrentBytes;
        ok &= Check(afterPoolBytes == baselinePoolBytes,
                    std::string(tag) + ": MemoryDomain::VFXPools leaked bytes after shutdown");
        ok &= Check(afterVfBytes == baselineVfBytes,
                    std::string(tag) + ": MemoryDomain::VFXVectorFields leaked bytes after shutdown");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCpu = true;
    bool runGpu = true;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cpu-only") {
            runCpu = true;
            runGpu = false;
        } else if (arg == "--gpu-only") {
            runCpu = false;
            runGpu = true;
        }
    }

    bool ok = true;
    if (runCpu) {
        ok &= RunCpuTests();
    }
    if (runGpu) {
        ok &= RunBackendGpuTests(Kite::RHI::RHIType::Direct3D12);
        ok &= RunBackendGpuTests(Kite::RHI::RHIType::Vulkan);
    }
    return ok ? 0 : 1;
}
