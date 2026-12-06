#include <Kite/AssetDSL.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AssetTypes.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/CookGraph.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialFunction.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Package.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/TextureStreamingManager.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& prefix) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / prefix;
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    Kite::MaterialGraphPin MakePin(std::string name, Kite::MaterialValueType type,
                                   std::initializer_list<float> defVals = {}) {
        Kite::MaterialGraphPin p;
        p.Name = std::move(name);
        p.Type = type;
        if (defVals.size() > 0) {
            Kite::MaterialValue v;
            v.Type = type;
            v.Components.assign(defVals.begin(), defVals.end());
            p.Default = std::move(v);
        }
        return p;
    }

    Kite::MaterialValue MakeVal(Kite::MaterialValueType type, std::initializer_list<float> vals) {
        Kite::MaterialValue v{};
        v.Type = type;
        v.Components.assign(vals.begin(), vals.end());
        return v;
    }

    Kite::DecodedImage MakeSyntheticMipImage(uint32_t baseDim, uint8_t seedBias) {
        Kite::DecodedImage img{};
        img.Format = Kite::CookedPixelFormat::RGBA8_UNORM;
        img.SourceChannels = 4u;
        img.Options.GenerateMips = true;
        uint32_t w = baseDim;
        uint32_t h = baseDim;
        uint32_t mipIdx = 0u;
        while (true) {
            Kite::ImageMipData mip{};
            mip.Width = w;
            mip.Height = h;
            mip.Pixels.resize(static_cast<size_t>(w) * h * 4ull);
            for (uint32_t y = 0u; y < h; ++y) {
                for (uint32_t x = 0u; x < w; ++x) {
                    const size_t off = (static_cast<size_t>(y) * w + x) * 4ull;
                    mip.Pixels[off + 0u] = static_cast<uint8_t>((seedBias + mipIdx * 31u + x) & 0xFFu);
                    mip.Pixels[off + 1u] = static_cast<uint8_t>((seedBias + mipIdx * 17u + y) & 0xFFu);
                    mip.Pixels[off + 2u] = static_cast<uint8_t>((mipIdx * 53u + x + y) & 0xFFu);
                    mip.Pixels[off + 3u] = 255u;
                }
            }
            img.Mips.push_back(std::move(mip));
            if (w == 1u && h == 1u) {
                break;
            }
            w = (std::max)(1u, w / 2u);
            h = (std::max)(1u, h / 2u);
            ++mipIdx;
        }
        return img;
    }

    bool WriteSolidTGA(const std::filesystem::path& path, uint32_t width, uint32_t height,
                       uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255u) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        uint8_t header[18]{};
        header[2] = 2u;
        header[12] = static_cast<uint8_t>(width & 0xFFu);
        header[13] = static_cast<uint8_t>((width >> 8u) & 0xFFu);
        header[14] = static_cast<uint8_t>(height & 0xFFu);
        header[15] = static_cast<uint8_t>((height >> 8u) & 0xFFu);
        header[16] = 32u;
        header[17] = 8u;
        out.write(reinterpret_cast<const char*>(header), sizeof(header));
        const uint8_t bgra[4] = { b, g, r, a };
        for (uint32_t i = 0; i < width * height; ++i) {
            out.write(reinterpret_cast<const char*>(bgra), 4);
        }
        return out.good();
    }

    bool TestStoreOnlyKTPKMipStreamingAndBounds() {
        using namespace Kite;
        ScopedTempDir tmp("kite_m36_d2_ktpk_stream");

        const DecodedImage srcImg = MakeSyntheticMipImage(256u, 11u);
        std::vector<uint8_t> ktdcBytes;
        std::string texErr;
        if (!Check(CookedTextureCodec::Serialize(srcImg, SHA256Digest{}, ktdcBytes, &texErr),
                   "CookedTextureCodec::Serialize failed: " + texErr)) {
            return false;
        }

        const std::filesystem::path pkgPath = tmp.Root / "stream_pack.ktpk";
        {
            PackageWriter writer;
            if (!Check(writer.Begin(pkgPath), "PackageWriter::Begin failed: " + writer.GetLastError())) {
                return false;
            }
            if (!Check(writer.AddData("assets/Tex/StreamTest.kitetex",
                                      ktdcBytes.data(), ktdcBytes.size(),
                                      UUID(0x36D20010ull),
                                      static_cast<uint16_t>(AssetType::Texture),
                                      /*allowCompression=*/false),
                       "PackageWriter::AddData store-only .kitetex failed: " + writer.GetLastError())) {
                return false;
            }
            if (!Check(writer.Finish(), "PackageWriter::Finish failed: " + writer.GetLastError())) {
                return false;
            }
        }

        struct StrictVfsGuard {
            std::filesystem::path Pkg;
            bool PrevStrict = false;
            bool Mounted = false;
            explicit StrictVfsGuard(const std::filesystem::path& p)
                : Pkg(p), PrevStrict(FileSystem::IsStrictPackageMode()) {
                Mounted = FileSystem::MountPackage(Pkg);
                FileSystem::SetStrictPackageMode(true);
            }
            ~StrictVfsGuard() {
                FileSystem::SetStrictPackageMode(PrevStrict);
                if (Mounted) {
                    FileSystem::UnmountPackage();
                }
            }
        } vfsGuard(pkgPath);

        bool ok = true;
        ok &= Check(vfsGuard.Mounted, "FileSystem::MountPackage failed for store-only .ktpk");

        CookedTextureStreamHeader hdr{};
        ok &= Check(CookedTextureCodec::ReadStreamHeaderFromFile("assets/Tex/StreamTest.kitetex", hdr, &texErr),
                    "ReadStreamHeaderFromFile under Strict VFS failed: " + texErr);
        ok &= Check(hdr.Meta.Width == 256u && hdr.Meta.Height == 256u && hdr.Meta.MipCount == 9u,
                    "Unexpected TEX2 dimensions or mip count");
        ok &= Check(hdr.ResidentTailMip == 2u,
                    "Expected 64x64 resident tail at mip 2, got " + std::to_string(hdr.ResidentTailMip));
        ok &= Check(hdr.Valid && hdr.MipsSectionSize > 0ull, "TEX2 stream header must be valid with non-empty MIPS section");

        std::vector<uint8_t> mip0;
        ok &= Check(CookedTextureCodec::ReadMipSliceFromFile("assets/Tex/StreamTest.kitetex", hdr, 0u, mip0, &texErr),
                    "ReadMipSliceFromFile(mip 0) under Strict VFS failed: " + texErr);
        ok &= Check(mip0 == srcImg.Mips[0].Pixels, "Mip 0 bytes read via FileSystem::ReadFileRange do not match source");

        std::vector<uint8_t> mipTail;
        ok &= Check(CookedTextureCodec::ReadMipSliceFromFile("assets/Tex/StreamTest.kitetex", hdr, hdr.ResidentTailMip, mipTail, &texErr),
                    "ReadMipSliceFromFile(tail mip) under Strict VFS failed: " + texErr);
        ok &= Check(mipTail == srcImg.Mips[hdr.ResidentTailMip].Pixels, "Tail mip bytes mismatch");

        std::vector<uint8_t> outOfRangeSlice;
        ok &= Check(!CookedTextureCodec::ReadMipSliceFromFile("assets/Tex/StreamTest.kitetex", hdr, 99u, outOfRangeSlice, &texErr),
                    "Out-of-range mip index must fail cleanly");

        // Verify loose CRC32 corruption detection outside strict mode:
        // (a) corrupting META section fails ReadStreamHeaderFromFile CRC check;
        // (b) corrupting MIPS section fails CookedTextureCodec::Deserialize CRC check.
        FileSystem::SetStrictPackageMode(false);
        {
            const std::filesystem::path corruptMetaPath = tmp.Root / "corrupt_meta.kitetex";
            std::vector<uint8_t> corruptMeta = ktdcBytes;
            const size_t metaByteOff = sizeof(KTDCHeader) + 2ull * sizeof(KTDCSectionEntry) + 12ull;
            corruptMeta[metaByteOff] ^= 0x5Au;
            ok &= Check(FileSystem::WriteBinaryFileAtomically(corruptMetaPath, corruptMeta.data(), corruptMeta.size()),
                        "Write META-corrupted .kitetex fixture");
            CookedTextureStreamHeader badHdr{};
            std::string hdrErr;
            const bool hdrOk = CookedTextureCodec::ReadStreamHeaderFromFile(corruptMetaPath, badHdr, &hdrErr);
            ok &= Check(!hdrOk, "Corrupted .kitetex META section must fail ReadStreamHeaderFromFile CRC validation");
        }
        {
            std::vector<uint8_t> corruptMips = ktdcBytes;
            corruptMips[corruptMips.size() - 16ull] ^= 0x5Au;
            std::shared_ptr<DecodedImage> badImg;
            std::string decErr;
            const bool decOk = CookedTextureCodec::Deserialize(corruptMips, badImg, &decErr);
            ok &= Check(!decOk, "Corrupted .kitetex MIPS section must fail Deserialize CRC32 validation");
        }
        return ok;
    }

    bool TestViewportDebugDrawDefaultOff() {
        const Kite::ViewportDebugDrawSettings defaults{};
        const auto it = defaults.CustomChannels.find("TextureMipStreaming");
        bool ok = true;
        ok &= Check(it != defaults.CustomChannels.end(), "ViewportDebugDrawSettings missing TextureMipStreaming channel");
        if (it != defaults.CustomChannels.end()) {
            ok &= Check(!it->second, "TextureMipStreaming channel must be default-off");
        }
        ok &= Check(!defaults.IsChannelEnabled("TextureMipStreaming"),
                    "IsChannelEnabled(TextureMipStreaming) must be false by default");
        return ok;
    }

    Kite::MaterialGraphDocument BuildTestMasterWithSwitchAndFunc(const std::string& fnPath,
                                                                 const std::string& texPath) {
        using namespace Kite;
        MaterialGraphDocument doc = MaterialGraph::Create("M_M36D2Master");
        doc.Identity = 0x36D21001ull;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;
        doc.Parameters.push_back({ "Tint", MakeVal(MaterialValueType::Float3, { 0.8f, 0.7f, 0.6f }), false });

        // Keep PBRMasterOutput node (id=1), add Constant, StaticSwitch, MaterialFunctionCall, TextureParameter2D
        const uint64_t outId = doc.Nodes.front().ID;
        doc.Nodes.erase(doc.Nodes.begin() + 1, doc.Nodes.end());
        doc.Connections.clear();

        {
            MaterialGraphNode c{};
            c.ID = 2u;
            c.Type = "Constant";
            c.Properties.push_back({ "value", MakeVal(MaterialValueType::Float3, { 0.9f, 0.2f, 0.2f }) });
            c.Outputs = { MakePin("value", MaterialValueType::Float3) };
            doc.Nodes.push_back(std::move(c));
        }
        {
            MaterialGraphNode tp{};
            tp.ID = 3u;
            tp.Type = "TextureParameter2D";
            tp.Properties.push_back({ "parameterName", std::string("AlbedoTex") });
            tp.Properties.push_back({ "texturePath", texPath });
            tp.Properties.push_back({ "colorSpace", std::string("sRGB") });
            tp.Properties.push_back({ "sampler", std::string("LinearRepeat") });
            tp.Properties.push_back({ "fallback", std::string("White") });
            tp.Inputs = { MakePin("uv", MaterialValueType::Float2, { 0.5f, 0.5f }) };
            tp.Outputs = {
                MakePin("rgba", MaterialValueType::Float4),
                MakePin("rgb", MaterialValueType::Float3),
                MakePin("a", MaterialValueType::Float)
            };
            doc.Nodes.push_back(std::move(tp));
        }
        {
            MaterialGraphNode sw{};
            sw.ID = 4u;
            sw.Type = "StaticSwitch";
            sw.Properties.push_back({ "name", std::string("UseAlt") });
            sw.Properties.push_back({ "defaultValue", false });
            sw.Inputs = {
                MakePin("true", MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }),
                MakePin("false", MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f })
            };
            sw.Outputs = { MakePin("result", MaterialValueType::Float3) };
            doc.Nodes.push_back(std::move(sw));
        }
        {
            MaterialGraphNode fnCall{};
            fnCall.ID = 5u;
            fnCall.Type = "MaterialFunctionCall";
            fnCall.Properties.push_back({ "functionPath", fnPath });
            fnCall.Outputs = { MakePin("RoughOut", MaterialValueType::Float) };
            doc.Nodes.push_back(std::move(fnCall));
        }

        doc.Connections.push_back({ { 2u, "value" }, { 4u, "true" } });
        doc.Connections.push_back({ { 3u, "rgb" }, { 4u, "false" } });
        doc.Connections.push_back({ { 4u, "result" }, { outId, "BaseColor" } });
        doc.Connections.push_back({ { 5u, "RoughOut" }, { outId, "Roughness" } });
        return doc;
    }

    bool TestCookGraphPrewarmAndAssetLinter() {
        using namespace Kite;
        ScopedTempDir tmp("kite_m36_d2_cooker_lint");
        const std::filesystem::path assetDir = tmp.Root / "assets";
        std::error_code ec;
        std::filesystem::create_directories(assetDir / "materials", ec);
        std::filesystem::create_directories(assetDir / "functions", ec);
        std::filesystem::create_directories(assetDir / "textures", ec);

        bool ok = true;
        struct AssetDirGuard {
            std::filesystem::path Prev;
            explicit AssetDirGuard(const std::filesystem::path& dir) : Prev(FileSystem::GetAssetDirectory()) {
                FileSystem::SetAssetDirectory(dir);
            }
            ~AssetDirGuard() {
                FileSystem::SetAssetDirectory(Prev);
            }
        } assetDirGuard(assetDir);

        const std::filesystem::path projPath = tmp.Root / "M36Test.kiteproj";
        {
            auto proj = std::make_shared<Project>();
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            cfg.Name = "M36Test";
            cfg.StartScene = "Start.kitescene";
            cfg.AssetDirectory = "assets";
            cfg.DefaultCookProfile = "Development";
            cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
            ProjectSerializer serializer(proj);
            ok &= Check(serializer.Serialize(projPath), "Serialize M36Test.kiteproj");
        }

        ok &= Check(WriteSolidTGA(assetDir / "textures/albedo.tga", 8u, 8u, 220u, 200u, 180u),
                    "Write textures/albedo.tga");
        {
            std::string descText = "asset {\n  version: 1\n  type: \"Texture\"\n  source: \"textures/albedo.tga\"\n  Usage: \"Color\"\n}\n";
            std::string err;
            ok &= Check(FileSystem::WriteTextFileAtomically(assetDir / "textures/albedo.kiteasset", descText, &err),
                        "Write textures/albedo.kiteasset");
        }

        // Write custom MaterialFunction
        const std::filesystem::path fnPath = assetDir / "functions/MF_CustomRough.kiteasset";
        {
            MaterialFunctionDocument fn = MaterialFunctionCodec::Create("MF_CustomRough");
            fn.Identity = 0x36D22001ull;
            fn.Outputs = { { "RoughOut", MaterialValueType::Float } };
            MaterialGraphNode c{};
            c.ID = 1u;
            c.Type = "Constant";
            c.Properties.push_back({ "value", MakeVal(MaterialValueType::Float, { 0.42f }) });
            c.Outputs = { MakePin("value", MaterialValueType::Float) };
            MaterialGraphNode fo{};
            fo.ID = 2u;
            fo.Type = "FunctionOutput";
            fo.Properties.push_back({ "name", std::string("RoughOut") });
            fo.Inputs = { MakePin("value", MaterialValueType::Float) };
            fn.Nodes = { std::move(c), std::move(fo) };
            fn.Connections = { { { 1u, "value" }, { 2u, "value" } } };
            std::string fnSaveErr;
            const bool fnSaved = MaterialFunctionCodec::Save(fnPath, fn, &fnSaveErr);
            ok &= Check(fnSaved, "Save MF_CustomRough.kiteasset: " + fnSaveErr);
        }

        // Master graph referencing functions/MF_CustomRough.kiteasset & StaticSwitch UseAlt
        const std::filesystem::path masterPath = assetDir / "materials/M_Master.kiteasset";
        const MaterialGraphDocument masterDoc =
            BuildTestMasterWithSwitchAndFunc("functions/MF_CustomRough.kiteasset", "textures/albedo.tga");
        {
            MaterialGraphDiagnostic diag{};
            const bool savedMaster = MaterialGraph::Save(masterPath, masterDoc, &diag);
            ok &= Check(savedMaster, "Save M_Master.kiteasset (" + diag.Code + "): " + diag.Message);
        }

        // Parent -> ChildTrue & ChildFalse instances
        const std::filesystem::path parentPath = assetDir / "materials/MI_Parent.kiteasset";
        MaterialInstanceDocument parentInst = MaterialInstanceCodec::Create("MI_Parent", "materials/M_Master.kiteasset", masterDoc.Identity);
        parentInst.Identity = 0x36D23001ull;
        parentInst.ScalarOverrides["Tint"] = MakeVal(MaterialValueType::Float3, { 0.4f, 0.5f, 0.6f });
        ok &= Check(MaterialInstanceCodec::Save(parentPath, parentInst), "Save MI_Parent.kiteasset");

        const std::filesystem::path childTruePath = assetDir / "materials/MI_ChildTrue.kiteasset";
        MaterialInstanceDocument childTrue = MaterialInstanceCodec::Create("MI_ChildTrue", "materials/MI_Parent.kiteasset", parentInst.Identity);
        childTrue.Identity = 0x36D23002ull;
        childTrue.StaticSwitchOverrides["UseAlt"] = true;
        ok &= Check(MaterialInstanceCodec::Save(childTruePath, childTrue), "Save MI_ChildTrue.kiteasset");

        const std::filesystem::path childFalsePath = assetDir / "materials/MI_ChildFalse.kiteasset";
        MaterialInstanceDocument childFalse = MaterialInstanceCodec::Create("MI_ChildFalse", "materials/MI_Parent.kiteasset", parentInst.Identity);
        childFalse.Identity = 0x36D23003ull;
        childFalse.StaticSwitchOverrides["UseAlt"] = false;
        ok &= Check(MaterialInstanceCodec::Save(childFalsePath, childFalse), "Save MI_ChildFalse.kiteasset");

        // Startup scene referencing both child instances
        auto writeScene = [&]() -> bool {
            std::ostringstream oss;
            oss << "Scene: Start\nEntities:\n"
                << "  - Entity: 101\n"
                << "    TagComponent:\n      Tag: TrueMatEnt\n"
                << "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
                << "    MaterialComponent:\n      AssetPath: \"materials/MI_ChildTrue.kiteasset\"\n"
                << "  - Entity: 102\n"
                << "    TagComponent:\n      Tag: FalseMatEnt\n"
                << "    TransformComponent:\n      Translation: [2, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
                << "    MaterialComponent:\n      AssetPath: \"materials/MI_ChildFalse.kiteasset\"\n";
            std::string err;
            return FileSystem::WriteTextFileAtomically(assetDir / "Start.kitescene", oss.str(), &err);
        };
        ok &= Check(writeScene(), "Write Start.kitescene");

        // 3a. CookGraphBuilder transitive edge reachability
        {
            CookSnapshot snap{};
            CookGraph graph{};
            ok &= Check(CookGraphBuilder::BuildFromProject(projPath, snap, graph),
                        "CookGraphBuilder::BuildFromProject failed");
            auto isReachableSub = [&](std::string_view needle) {
                for (const auto& r : graph.ReachableRuntimeAssets) {
                    std::string lower = r;
                    std::transform(lower.begin(), lower.end(), lower.begin(),
                                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                    if (lower.find(needle) != std::string::npos) return true;
                }
                return false;
            };
            ok &= Check(isReachableSub("mi_childtrue.kiteasset"), "Child MaterialInstance missing from ReachableRuntimeAssets");
            ok &= Check(isReachableSub("mi_parent.kiteasset"), "Parent MaterialInstance missing from ReachableRuntimeAssets");
            ok &= Check(isReachableSub("m_master.kiteasset"), "Master Material missing from ReachableRuntimeAssets");
            ok &= Check(isReachableSub("mf_customrough.kiteasset"), "Transitive MaterialFunction missing from ReachableRuntimeAssets");
        }

        // 3b. ShaderPrewarmer StaticSwitch permutation prewarming & deduplication
        {
            RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
                std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

            ShaderPrewarmRequest req{};
            req.ShaderDirectory = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
            req.AssetDirectory = assetDir;
            req.TargetBackends = "dx12,vulkan";
            req.IncludeEngineShaders = false;
            req.MaterialGraphAssets = { masterPath };
            req.MaterialInstanceAssets = { childTruePath, childFalsePath, childTruePath };
            const ShaderPrewarmResult res = ShaderPrewarmer::Prewarm(req);
            ok &= Check(res.Success, "ShaderPrewarmer::Prewarm MaterialInstance failed: " + res.ErrorMessage);
            ok &= Check(res.MaterialGraphBlobsCompiled >= 2u,
                        "Expected prewarmed StaticSwitch MaterialGraph blobs >= 2, got " +
                        std::to_string(res.MaterialGraphBlobsCompiled));
            std::cout << "[INFO] M36 ShaderPrewarmer MaterialGraph+StaticSwitch blobs=" << res.MaterialGraphBlobsCompiled << "\n";
        }

        auto hasLintCode = [](const AssetLintReport& r, std::string_view code, CookGraphDiagnosticSeverity sev) {
            for (const auto& d : r.Diagnostics) {
                if (d.Code == code && d.Severity == sev) return true;
            }
            return false;
        };

        // 3c. Clean project AssetLinter pass
        {
            const AssetLintReport cleanRep = AssetLinter::LintProject(projPath);
            ok &= Check(cleanRep.Passed() && cleanRep.ErrorCount == 0u,
                        "Clean Material2 project failed AssetLinter:\n" + cleanRep.FormatText());
        }

        // 3d. M001: Broken parent / cycle MaterialInstance
        {
            MaterialInstanceDocument cyclicParent = MaterialInstanceCodec::Create("MI_Parent", "materials/MI_ChildTrue.kiteasset");
            ok &= Check(MaterialInstanceCodec::Save(parentPath, cyclicParent), "Write cyclic MI_Parent");
            const AssetLintReport rep = AssetLinter::LintProject(projPath);
            ok &= Check(!rep.Passed() && hasLintCode(rep, "M001", CookGraphDiagnosticSeverity::Error),
                        "Cyclic MaterialInstance chain must fail with M001:\n" + rep.FormatText());
            ok &= Check(MaterialInstanceCodec::Save(parentPath, parentInst), "Restore MI_Parent");
        }

        // 3e. M002: Override parameter type mismatch
        {
            MaterialInstanceDocument badType = childTrue;
            badType.ScalarOverrides["Tint"] = MakeVal(MaterialValueType::Float4, { 1.0f, 1.0f, 1.0f, 1.0f });
            ok &= Check(MaterialInstanceCodec::Save(childTruePath, badType), "Write mismatched-type MI_ChildTrue");
            const AssetLintReport rep = AssetLinter::LintProject(projPath);
            ok &= Check(!rep.Passed() && hasLintCode(rep, "M002", CookGraphDiagnosticSeverity::Error),
                        "Mismatched ScalarOverride type must fail with M002:\n" + rep.FormatText());
            ok &= Check(MaterialInstanceCodec::Save(childTruePath, childTrue), "Restore MI_ChildTrue");
        }

        // 3f. M003: Unknown StaticSwitch override
        {
            MaterialInstanceDocument badSwitch = childTrue;
            badSwitch.StaticSwitchOverrides["NonExistentSwitch_M36"] = true;
            ok &= Check(MaterialInstanceCodec::Save(childTruePath, badSwitch), "Write bad-StaticSwitch MI_ChildTrue");
            const AssetLintReport rep = AssetLinter::LintProject(projPath);
            ok &= Check(!rep.Passed() && hasLintCode(rep, "M003", CookGraphDiagnosticSeverity::Error),
                        "Unknown StaticSwitch override must fail with M003:\n" + rep.FormatText());
            ok &= Check(MaterialInstanceCodec::Save(childTruePath, childTrue), "Restore MI_ChildTrue");
        }

        // 3g. M004: TextureStreamingPool resident-tail budget overflow + corrupt .kitetex
        {
            const DecodedImage bigImg = MakeSyntheticMipImage(256u, 3u);
            std::vector<uint8_t> ktdc;
            std::string err;
            ok &= Check(CookedTextureCodec::Serialize(bigImg, SHA256Digest{}, ktdc, &err), "Serialize big.kitetex");
            const std::filesystem::path bigTexPath = assetDir / "textures/big.kitetex";
            ok &= Check(FileSystem::WriteBinaryFileAtomically(bigTexPath, ktdc.data(), ktdc.size()), "Write big.kitetex");

            AssetLintOptions tightOpts{};
            tightOpts.TextureStreamingPoolBudgetBytes = 64ull;
            const AssetLintReport budgetRep = AssetLinter::LintProject(projPath, tightOpts);
            ok &= Check(!budgetRep.Passed() && hasLintCode(budgetRep, "M004", CookGraphDiagnosticSeverity::Error),
                        "Resident-tail budget overflow must fail with M004:\n" + budgetRep.FormatText());

            std::vector<uint8_t> badHdr(32u, 0xFFu);
            ok &= Check(FileSystem::WriteBinaryFileAtomically(bigTexPath, badHdr.data(), badHdr.size()), "Write corrupt big.kitetex");
            const AssetLintReport corruptRep = AssetLinter::LintProject(projPath);
            ok &= Check(!corruptRep.Passed() && hasLintCode(corruptRep, "M004", CookGraphDiagnosticSeverity::Error),
                        "Corrupt .kitetex header must fail with M004:\n" + corruptRep.FormatText());
        }

        return ok;
    }

    bool RunBackendStreamingAndAsyncMaterialTests(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";

        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " init unavailable; skipping backend GPU checks.\n";
            return true;
        }
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init();
        }

        struct CleanupGuard {
            ~CleanupGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
                MemoryTelemetryRegistry::Get().Shutdown();
                Log::Shutdown();
            }
        } guard;

        ScopedTempDir tmp("kite_m36_d2_gpu_" + std::string(tag));
        bool ok = true;

        MemoryTelemetryRegistry::Get().ResetForTests();
        if (!RHI::RHIBindlessRegistry::Get().Init()) {
            return Check(false, std::string(tag) + ": RHIBindlessRegistry::Init failed");
        }

        RHISceneRenderer renderer;
        if (!renderer.Init(device, false)) {
            return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed");
        }

        // -----------------------------------------------------------------
        // Test 4: GPU Mip-Level TextureStreamingManager (C36-10)
        // -----------------------------------------------------------------
        {
            const std::filesystem::path texAPath = tmp.Root / "texA.kitetex";
            const std::filesystem::path texBPath = tmp.Root / "texB.kitetex";
            for (const auto& [p, seed] : { std::pair{ texAPath, uint8_t(7u) }, std::pair{ texBPath, uint8_t(41u) } }) {
                const DecodedImage img = MakeSyntheticMipImage(256u, seed);
                std::vector<uint8_t> ktdc;
                std::string serErr;
                ok &= Check(CookedTextureCodec::Serialize(img, SHA256Digest{}, ktdc, &serErr),
                            std::string(tag) + ": Serialize .kitetex failed: " + serErr);
                ok &= Check(FileSystem::WriteBinaryFileAtomically(p, ktdc.data(), ktdc.size()),
                            std::string(tag) + ": Write .kitetex to disk");
            }

            TextureStreamingManager streamer;
            ok &= Check(streamer.Init(16ull * 1024ull * 1024ull),
                        std::string(tag) + ": TextureStreamingManager::Init failed");

            RHI::BindlessResourceHandle hA{}, hB{};
            std::string regErr;
            const bool regA = streamer.RegisterCookedTexture(texAPath, hA, &regErr);
            ok &= Check(regA && hA.IsValid(),
                        std::string(tag) + ": RegisterCookedTexture(texA) failed: " + regErr);
            const bool regB = streamer.RegisterCookedTexture(texBPath, hB, &regErr);
            ok &= Check(regB && hB.IsValid(),
                        std::string(tag) + ": RegisterCookedTexture(texB) failed: " + regErr);

            uint32_t minMipA = 99u, tailMipA = 99u;
            ok &= Check(streamer.TryGetCurrentMinMip(texAPath, minMipA) && minMipA == 2u,
                        std::string(tag) + ": Initial texA min mip must be 64x64 tail (mip 2), got " + std::to_string(minMipA));
            ok &= Check(streamer.TryGetResidentTailMip(texAPath, tailMipA) && tailMipA == 2u,
                        std::string(tag) + ": Initial texA tail mip must be 2");

            const TextureStreamingStats regStats = streamer.GetStats();
            const MemoryDomainStats poolDomain = MemoryTelemetryRegistry::Get().GetDomainStats(regStats.TelemetryDomainId);
            ok &= Check(poolDomain.Name == "TextureStreamingPool" &&
                        poolDomain.Kind == MemoryDomainKind::PhysicalBacking &&
                        poolDomain.CurrentBytes == regStats.ResidentBytes &&
                        regStats.ResidentBytes > 0ull,
                        std::string(tag) + ": M24 TextureStreamingPool domain telemetry mismatch");

            const uint32_t closeMip = TextureStreamingManager::ComputeDesiredMipFromCamera(
                { 0.0f, 0.0f, 0.0f }, 1.0f, 1080u, { 0.0f, 0.0f, 1.0f }, 1.0f, 256u, 256u, 9u);
            const uint32_t farMip = TextureStreamingManager::ComputeDesiredMipFromCamera(
                { 0.0f, 0.0f, 0.0f }, 1.0f, 1080u, { 0.0f, 0.0f, 500.0f }, 1.0f, 256u, 256u, 9u);
            ok &= Check(closeMip == 0u && farMip >= 2u,
                        std::string(tag) + ": Camera-distance mip heuristic unexpected: close=" +
                        std::to_string(closeMip) + " far=" + std::to_string(farMip));

            const uint64_t bothTailsBytes = regStats.ResidentBytes;

            // Stream texA to mip 0 at frame 10 via enkiTS + SubmitAsync + RHICompletionToken
            ok &= Check(streamer.RequestDesiredMip(texAPath, 0u, 10u), "RequestDesiredMip texA");
            streamer.WaitForPendingWork(10u);
            ok &= Check(streamer.TryGetCurrentMinMip(texAPath, minMipA) && minMipA == 0u,
                        std::string(tag) + ": Expected texA streamed to mip 0, got " + std::to_string(minMipA));

            const TextureStreamingStats afterA = streamer.GetStats();
            ok &= Check(afterA.CompletedReads >= 2u && afterA.CompletedUploads >= 2u && afterA.MipSwaps >= 1u,
                        std::string(tag) + ": Expected completed reads/uploads/swaps after streaming texA");

            // Stream texB more recently (frame 20), then tighten budget to trigger LRU eviction of texA
            ok &= Check(streamer.RequestDesiredMip(texBPath, 0u, 20u), "RequestDesiredMip texB");
            streamer.WaitForPendingWork(20u);

            streamer.SetPoolBudgetBytes(bothTailsBytes + 4096ull);
            const TextureStreamingStats afterEvict = streamer.GetStats();
            uint32_t evictedMinA = 0u;
            ok &= Check(streamer.TryGetCurrentMinMip(texAPath, evictedMinA) && evictedMinA > 0u && evictedMinA <= tailMipA,
                        std::string(tag) + ": LRU eviction should coarsen texA without dropping below resident tail");
            ok &= Check(afterEvict.Evictions > 0u && afterEvict.ResidentBytes <= afterEvict.BudgetBytes,
                        std::string(tag) + ": Budget enforcement / LRU eviction stats mismatch");

            std::cout << "[INFO] " << tag << " TextureStreaming: Resident=" << afterEvict.ResidentBytes
                      << "B / Budget=" << afterEvict.BudgetBytes
                      << "B, Uploads=" << afterEvict.CompletedUploads
                      << ", Swaps=" << afterEvict.MipSwaps
                      << ", Evictions=" << afterEvict.Evictions << "\n";

            streamer.Shutdown();
        }

        // -----------------------------------------------------------------
        // Test 5: Async MaterialGraph Compile + Placeholder + Live-Edit Retention (C36-11)
        // -----------------------------------------------------------------
        {
            renderer.SetAsyncMaterialGraphCompilation(true);
            auto& cache = renderer.GetCustomProgramCache();
            cache.ResetAsyncMaterialCompileStats();

            const auto* stdBuiltin = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kStandardPBR);
            if (!Check(stdBuiltin != nullptr, std::string(tag) + ": Missing builtin M_StandardPBR")) {
                return false;
            }
            MaterialGraphDocument customDoc = *stdBuiltin;
            customDoc.Identity = 0x36D29001ull;
            customDoc.Name = "M_M36AsyncCompileValid";
            if (!customDoc.Nodes.empty()) {
                const uint64_t outId = customDoc.Nodes.front().ID;
                customDoc.Connections.erase(
                    std::remove_if(customDoc.Connections.begin(), customDoc.Connections.end(),
                                   [outId](const MaterialGraphConnection& conn) {
                                       return conn.To.NodeID == outId && conn.To.Pin == "BaseColor";
                                   }),
                    customDoc.Connections.end());
                MaterialGraphNode cNode{};
                cNode.ID = 777u;
                cNode.Type = "Constant";
                cNode.Properties.push_back({ "value", MakeVal(MaterialValueType::Float3, { 0.15f, 0.75f, 0.95f }) });
                cNode.Outputs = { MakePin("value", MaterialValueType::Float3) };
                customDoc.Nodes.push_back(std::move(cNode));
                customDoc.Connections.push_back({ { 777u, "value" }, { outId, "BaseColor" } });
            }

            const std::string asyncAssetPath = "materials/M_M36AsyncTest.kiteasset";
            cache.SetPublishedMaterialGraph(asyncAssetPath, customDoc);

            std::unordered_map<std::string, std::string> frameFp;
            const SelectedMaterialGraph selPlaceholder = cache.SelectMaterialGraph(asyncAssetPath, device, frameFp);
            const AsyncMaterialCompileStats stQueued = cache.GetAsyncMaterialCompileStats();
            ok &= Check(selPlaceholder.Generation != nullptr,
                        std::string(tag) + ": Async cold miss must return neutral placeholder generation immediately");
            ok &= Check(stQueued.QueuedCount >= 1u && stQueued.PlaceholderReturns >= 1u,
                        std::string(tag) + ": Async queued/placeholder telemetry counters must increment");

            renderer.WaitForPendingMaterialGraphCompiles();
            frameFp.clear();
            const SelectedMaterialGraph selReady = cache.SelectMaterialGraph(asyncAssetPath, device, frameFp);
            const AsyncMaterialCompileStats stReady = cache.GetAsyncMaterialCompileStats();
            ok &= Check(selReady.Generation != nullptr &&
                        selPlaceholder.Generation != nullptr &&
                        selReady.Generation->ID != selPlaceholder.Generation->ID,
                        std::string(tag) + ": Completed async compile must swap to real ready generation");
            ok &= Check(stReady.CompletedCount >= 1u && stReady.InFlightCount == 0u,
                        std::string(tag) + ": Async CompletedCount must increment and InFlightCount drain to 0");

            // Broken live edit must retain prior ReadyGeneration while incrementing FailedCount
            MaterialGraphDocument brokenDoc = customDoc;
            MaterialGraphNode badNode{};
            badNode.ID = 888u;
            badNode.Type = "NoSuchBrokenMaterialNode_M36";
            brokenDoc.Nodes.push_back(std::move(badNode));
            cache.SetPublishedMaterialGraph(asyncAssetPath, brokenDoc);

            frameFp.clear();
            (void)cache.SelectMaterialGraph(asyncAssetPath, device, frameFp);
            renderer.WaitForPendingMaterialGraphCompiles();
            frameFp.clear();
            const SelectedMaterialGraph selAfterErr = cache.SelectMaterialGraph(asyncAssetPath, device, frameFp);
            const AsyncMaterialCompileStats stAfterErr = cache.GetAsyncMaterialCompileStats();
            ok &= Check(stAfterErr.FailedCount >= 1u,
                        std::string(tag) + ": Invalid async live edit must increment FailedCount");
            ok &= Check(selAfterErr.Generation != nullptr &&
                        selReady.Generation != nullptr &&
                        selAfterErr.Generation->ID == selReady.Generation->ID,
                        std::string(tag) + ": Invalid live edit must retain prior ready generation");

            std::cout << "[INFO] " << tag << " AsyncMaterialCompile: Queued=" << stAfterErr.QueuedCount
                      << ", Completed=" << stAfterErr.CompletedCount
                      << ", Failed=" << stAfterErr.FailedCount
                      << ", Placeholders=" << stAfterErr.PlaceholderReturns << "\n";
        }

        renderer.Shutdown();
        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": RHIDevice reported GPU validation/device error during M36 Wave 3 tests");
        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= Check(TestStoreOnlyKTPKMipStreamingAndBounds(), "TestStoreOnlyKTPKMipStreamingAndBounds");
    ok &= Check(TestViewportDebugDrawDefaultOff(), "TestViewportDebugDrawDefaultOff");
    ok &= Check(TestCookGraphPrewarmAndAssetLinter(), "TestCookGraphPrewarmAndAssetLinter");
    ok &= Check(RunBackendStreamingAndAsyncMaterialTests(Kite::RHI::RHIType::Direct3D12),
                "RunBackendStreamingAndAsyncMaterialTests(D3D12)");
    ok &= Check(RunBackendStreamingAndAsyncMaterialTests(Kite::RHI::RHIType::Vulkan),
                "RunBackendStreamingAndAsyncMaterialTests(Vulkan)");

    if (!ok) {
        std::cerr << "[FAIL] KiteTextureStreamingAndMaterial2Tests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteTextureStreamingAndMaterial2Tests checks passed.\n";
    return 0;
}
