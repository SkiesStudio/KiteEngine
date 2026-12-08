#include <Kite/AssetSerializer.hpp>
#include <Kite/Path.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <unordered_map>
#include <glm/gtc/type_ptr.hpp>

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#include <ufbx.h>

namespace Kite {

    static std::string Trim(const std::string& str) {
        size_t first = str.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return "";
        size_t last = str.find_last_not_of(" \t\r\n");
        return str.substr(first, (last - first + 1));
    }

    static std::string SanitizeFilename(const std::string& name) {
        std::string result;
        result.reserve(name.size());
        for (char c : name) {
            if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || c == ' ') {
                result += '_';
            } else {
                result += c;
            }
        }
        std::string trimmed = Trim(result);
        return trimmed.empty() ? "Submesh" : trimmed;
    }

    std::filesystem::path AssetSerializer::GetCachePathFor(const std::filesystem::path& kiteTextPath) {
        auto parentDir = kiteTextPath.parent_path();
        auto cacheDir = parentDir / ".cache";
        std::error_code ec;
        if (!FileSystem::HasMountedPackage() && !std::filesystem::exists(cacheDir, ec)) {
            std::filesystem::create_directories(cacheDir, ec);
        }
        return cacheDir / (kiteTextPath.stem().string() + ".kitebin");
    }

    bool AssetSerializer::SaveToKiteText(const std::filesystem::path& path, const KiteMeshSource& mesh) {
        std::string ext = PathToUtf8(path.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (ext == ".kiteasset") {
            std::ostringstream file;
            file << "Mesh {\n";
            file << "    name: \"" << (mesh.Name.empty() ? path.stem().string() : mesh.Name) << "\"\n";
            file << "    bounds: [" << std::fixed << std::setprecision(3) << mesh.BoundingSize.x << ", " << mesh.BoundingSize.y << ", " << mesh.BoundingSize.z << "]\n";
            file << "    patternMode: " << mesh.PatternMode << "\n";
            file << "    tileScale: " << std::fixed << std::setprecision(2) << mesh.TileScale << "\n";
            file << "    colorPrimary: \"" << AssetDSL::FormatHexColor(mesh.ColorPrimary) << "\"\n";
            file << "    colorSecondary: \"" << AssetDSL::FormatHexColor(mesh.ColorSecondary) << "\"\n\n";

            file << "    vertices: [\n";
            for (size_t i = 0; i < mesh.Vertices.size(); ++i) {
                const auto& v = mesh.Vertices[i];
                file << "        [" << std::setprecision(4) << v.x << ", " << v.y << ", " << v.z << "]"
                     << (i + 1 < mesh.Vertices.size() ? "," : "") << "\n";
            }
            file << "    ]\n\n";

            if (mesh.Normals.size()==mesh.Vertices.size()) {
                file << "    normals: [\n";
                for (size_t i=0;i<mesh.Normals.size();++i) {
                    auto n=mesh.Normals[i];
                    file << "        [" << std::setprecision(9) << n.x << ", " << n.y << ", " << n.z << "]" << (i+1<mesh.Normals.size()?",":"") << "\n";
                }
                file << "    ]\n";
            }
            if (mesh.UVs.size()==mesh.Vertices.size()) {
                file << "    texcoords: [\n";
                for (size_t i=0;i<mesh.UVs.size();++i) {
                    auto uv=mesh.UVs[i];
                    file << "        [" << std::setprecision(9) << uv.x << ", " << uv.y << ", 0]" << (i+1<mesh.UVs.size()?",":"") << "\n";
                }
                file << "    ]\n";
            }
            file << "    indices: [\n";
            for (size_t i = 0; i + 2 < mesh.Indices.size(); i += 3) {
                file << "        [" << mesh.Indices[i] << ", " << mesh.Indices[i+1] << ", " << mesh.Indices[i+2] << "]"
                     << (i + 3 < mesh.Indices.size() ? "," : "") << "\n";
            }
            file << "    ]\n";
            file << "}\n";

            if (!FileSystem::WriteIdentifiedTextFile(path, file.str())) return false;

            // Automatically bake to binary cache
            std::filesystem::path cachePath = GetCachePathFor(path);
            SaveToKiteBinary(cachePath, mesh);
            return true;
        }

        std::ostringstream file;

        file << "# Kite Engine 3D Mesh Asset\n";
        file << "# AI-Friendly & Human-Readable Structured Text Format\n";
        file << "AssetType: Mesh\n";
        file << "Version: 1\n";
        file << "Name: " << mesh.Name << "\n\n";

        file << "Material:\n";
        file << "  PatternMode: " << mesh.PatternMode << "\n";
        file << "  TileScale: " << std::fixed << std::setprecision(2) << mesh.TileScale << "\n";
        file << "  ColorPrimary: ["
             << mesh.ColorPrimary.r << ", " << mesh.ColorPrimary.g << ", "
             << mesh.ColorPrimary.b << ", " << mesh.ColorPrimary.a << "]\n";
        file << "  ColorSecondary: ["
             << mesh.ColorSecondary.r << ", " << mesh.ColorSecondary.g << ", "
             << mesh.ColorSecondary.b << ", " << mesh.ColorSecondary.a << "]\n\n";

        file << "Bounds:\n";
        file << "  Size: ["
             << std::setprecision(3) << mesh.BoundingSize.x << ", "
             << mesh.BoundingSize.y << ", " << mesh.BoundingSize.z << "]\n";
        file << "  HalfExtent: ["
             << mesh.HalfExtent.x << ", "
             << mesh.HalfExtent.y << ", " << mesh.HalfExtent.z << "]\n\n";

        file << "# Vertex positions centered at origin [X, Y, Z]\n";
        file << "Vertices:\n";
        for (const auto& v : mesh.Vertices) {
            file << "  - ["
                 << std::setprecision(4) << v.x << ", "
                 << v.y << ", " << v.z << "]\n";
        }
        file << "\n";

        if (mesh.Normals.size()==mesh.Vertices.size()) {
            file << "Normals:\n";
            for (auto n:mesh.Normals) file << "  - [" << std::setprecision(9) << n.x << ", " << n.y << ", " << n.z << "]\n";
        }
        if (mesh.UVs.size()==mesh.Vertices.size()) {
            file << "UVs:\n";
            for (auto uv:mesh.UVs) file << "  - [" << std::setprecision(9) << uv.x << ", " << uv.y << "]\n";
        }
        file << "# Triangle indices (0-based) [v0, v1, v2]\n";
        file << "Triangles:\n";
        for (size_t i = 0; i + 2 < mesh.Indices.size(); i += 3) {
            file << "  - ["
                 << mesh.Indices[i] << ", "
                 << mesh.Indices[i + 1] << ", "
                 << mesh.Indices[i + 2] << "]\n";
        }

        KITE_INFO("AssetSerializer: Saved .kite text asset '{0}' ({1} vertices, {2} triangles)",
            path.filename().string(), mesh.Vertices.size(), mesh.Indices.size() / 3);

        return FileSystem::WriteIdentifiedTextFile(path, file.str());
    }

    bool AssetSerializer::LoadFromKiteText(const std::filesystem::path& path, KiteMeshSource& outMesh) {
        std::filesystem::path actualPath = path;
        if (!FileSystem::Exists(actualPath)) {
            if (actualPath.extension() == ".kitemesh" || actualPath.extension() == ".kite") {
                actualPath.replace_extension(".kiteasset");
            }
        }

        std::string content = FileSystem::ReadTextFile(actualPath);
        if (content.empty()) {
            KITE_ERROR("AssetSerializer: Failed to read mesh text file: '{0}'", path.string());
            return false;
        }

        // Check for pure unified .kiteasset Mesh block
        if (content.find("Mesh {") != std::string::npos || AssetDSL::PeekAssetKind(content) == AssetKind::Mesh) {
            AssetDocument doc;
            std::string err;
            if (AssetDSL::ParseSource(content, doc, &err) && doc.IsValid() && doc.Root) {
                outMesh = KiteMeshSource{};
                outMesh.Name = doc.Root->GetString("name", actualPath.stem().string());
                if (doc.Root->HasProperty("bounds")) {
                    outMesh.BoundingSize = doc.Root->GetVec3("bounds");
                    outMesh.HalfExtent = glm::max(outMesh.BoundingSize * 0.5f, glm::vec3(0.05f));
                }
                if (doc.Root->HasProperty("patternMode")) {
                    outMesh.PatternMode = doc.Root->GetInt("patternMode", 1);
                }
                if (doc.Root->HasProperty("tileScale")) {
                    outMesh.TileScale = doc.Root->GetFloat("tileScale", 8.0f);
                }
                if (doc.Root->HasProperty("colorPrimary")) {
                    outMesh.ColorPrimary = doc.Root->GetVec4("colorPrimary", glm::vec4(0.85f, 0.88f, 0.92f, 1.0f));
                }
                if (doc.Root->HasProperty("colorSecondary")) {
                    outMesh.ColorSecondary = doc.Root->GetVec4("colorSecondary", glm::vec4(0.65f, 0.70f, 0.76f, 1.0f));
                }
                if (doc.Root->HasProperty("vertices")) {
                    outMesh.Vertices = doc.Root->GetProperty("vertices")->AsVec3Array();
                }
                if (doc.Root->HasProperty("normals")) outMesh.Normals=doc.Root->GetProperty("normals")->AsVec3Array();
                if (doc.Root->HasProperty("texcoords")) {
                    for (auto uv:doc.Root->GetProperty("texcoords")->AsVec3Array()) outMesh.UVs.emplace_back(uv.x,uv.y);
                }
                if (doc.Root->HasProperty("indices")) {
                    auto tris = doc.Root->GetProperty("indices")->AsIVec3Array();
                    outMesh.Indices.reserve(tris.size() * 3);
                    for (const auto& tri : tris) {
                        outMesh.Indices.push_back(static_cast<u32>(tri.x));
                        outMesh.Indices.push_back(static_cast<u32>(tri.y));
                        outMesh.Indices.push_back(static_cast<u32>(tri.z));
                    }
                }

                if (outMesh.BoundingSize == glm::vec3(1.0f) && !outMesh.Vertices.empty()) {
                    glm::vec3 minV(1e9f), maxV(-1e9f);
                    for (const auto& v : outMesh.Vertices) {
                        minV = glm::min(minV, v);
                        maxV = glm::max(maxV, v);
                    }
                    outMesh.BoundingSize = glm::max(maxV - minV, glm::vec3(0.01f));
                    outMesh.HalfExtent = glm::max(outMesh.BoundingSize * 0.5f, glm::vec3(0.05f));
                }

                return !outMesh.Vertices.empty() || doc.Root->HasProperty("vertices");
            }
        }



        std::istringstream file(content);
        outMesh = KiteMeshSource{};
        outMesh.Name = path.stem().string();

        enum class Section { None, Material, Bounds, Vertices, Normals, UVs, Triangles };
        Section currentSection = Section::None;

        std::string line;
        while (std::getline(file, line)) {
            std::string trimmed = Trim(line);
            if (trimmed.empty() || trimmed[0] == '#') continue;

            if (trimmed.rfind("Name:", 0) == 0) {
                outMesh.Name = Trim(trimmed.substr(5));
            } else if (trimmed.rfind("Material:", 0) == 0) {
                currentSection = Section::Material;
            } else if (trimmed.rfind("Bounds:", 0) == 0) {
                currentSection = Section::Bounds;
            } else if (trimmed.rfind("Vertices:", 0) == 0) {
                currentSection = Section::Vertices;
            } else if (trimmed=="Normals:") {
                currentSection=Section::Normals;
            } else if (trimmed=="UVs:") {
                currentSection=Section::UVs;
            } else if (trimmed.rfind("Triangles:", 0) == 0) {
                currentSection = Section::Triangles;
            } else {
                switch (currentSection) {
                    case Section::Material: {
                        if (trimmed.rfind("PatternMode:", 0) == 0) {
                            outMesh.PatternMode = std::stoi(Trim(trimmed.substr(12)));
                        } else if (trimmed.rfind("TileScale:", 0) == 0) {
                            outMesh.TileScale = std::stof(Trim(trimmed.substr(10)));
                        } else if (trimmed.rfind("ColorPrimary:", 0) == 0) {
                            float r = 1, g = 1, b = 1, a = 1;
                            sscanf(trimmed.c_str(), "ColorPrimary: [ %f , %f , %f , %f ]", &r, &g, &b, &a);
                            outMesh.ColorPrimary = glm::vec4(r, g, b, a);
                        } else if (trimmed.rfind("ColorSecondary:", 0) == 0) {
                            float r = 0, g = 0, b = 0, a = 1;
                            sscanf(trimmed.c_str(), "ColorSecondary: [ %f , %f , %f , %f ]", &r, &g, &b, &a);
                            outMesh.ColorSecondary = glm::vec4(r, g, b, a);
                        }
                        break;
                    }
                    case Section::Bounds: {
                        if (trimmed.rfind("Size:", 0) == 0) {
                            float x = 1, y = 1, z = 1;
                            sscanf(trimmed.c_str(), "Size: [ %f , %f , %f ]", &x, &y, &z);
                            outMesh.BoundingSize = glm::vec3(x, y, z);
                        } else if (trimmed.rfind("HalfExtent:", 0) == 0) {
                            float x = 0.5f, y = 0.5f, z = 0.5f;
                            sscanf(trimmed.c_str(), "HalfExtent: [ %f , %f , %f ]", &x, &y, &z);
                            outMesh.HalfExtent = glm::vec3(x, y, z);
                        }
                        break;
                    }
                    case Section::Vertices: {
                        if (trimmed[0] == '-') {
                            float x = 0, y = 0, z = 0;
                            if (sscanf(trimmed.c_str(), "- [ %f , %f , %f ]", &x, &y, &z) == 3) {
                                outMesh.Vertices.push_back(glm::vec3(x, y, z));
                            }
                        }
                        break;
                    }
                    case Section::Normals: {
                        glm::vec3 n(0);
                        if (std::sscanf(trimmed.c_str(),"- [ %f , %f , %f ]",&n.x,&n.y,&n.z)==3) outMesh.Normals.push_back(n);
                        break;
                    }
                    case Section::UVs: {
                        glm::vec2 uv(0);
                        if (std::sscanf(trimmed.c_str(),"- [ %f , %f ]",&uv.x,&uv.y)==2) outMesh.UVs.push_back(uv);
                        break;
                    }
                    case Section::Triangles: {
                        if (trimmed[0] == '-') {
                            u32 i0 = 0, i1 = 0, i2 = 0;
                            if (sscanf(trimmed.c_str(), "- [ %u , %u , %u ]", &i0, &i1, &i2) == 3) {
                                outMesh.Indices.push_back(i0);
                                outMesh.Indices.push_back(i1);
                                outMesh.Indices.push_back(i2);
                            }
                        }
                        break;
                    }
                    default:
                        break;
                }
            }
        }

        if (outMesh.Vertices.empty() || outMesh.Indices.empty()) {
            KITE_WARN("AssetSerializer: .kite file '{0}' contains no vertices/indices", path.string());
            return false;
        }

        // Compute bounds if missing
        if (outMesh.BoundingSize.x <= 0.0f || outMesh.HalfExtent.x <= 0.0f) {
            glm::vec3 minB( 1e9f);
            glm::vec3 maxB(-1e9f);
            for (const auto& v : outMesh.Vertices) {
                minB = glm::min(minB, v);
                maxB = glm::max(maxB, v);
            }
            outMesh.BoundingSize = maxB - minB;
            outMesh.HalfExtent = glm::max(outMesh.BoundingSize * 0.5f, glm::vec3(0.05f));
        }

        KITE_INFO("AssetSerializer: Parsed .kite text '{0}' ({1} vertices, {2} triangles)",
            path.filename().string(), outMesh.Vertices.size(), outMesh.Indices.size() / 3);

        return true;
    }

    bool AssetSerializer::SerializeKiteBinaryToMemory(
        const KiteMeshSource& mesh,
        std::vector<uint8_t>& outBytes,
        const SHA256Digest& productKey,
        const std::vector<SectionedBinaryWriter::SectionInput>& extraOptionalSections) {
        outBytes.clear();

        const u32 vertexCount = static_cast<u32>(mesh.Vertices.size());
        const u32 indexCount = static_cast<u32>(mesh.Indices.size());
        const u32 normalCount = (mesh.Normals.size() == vertexCount) ? vertexCount : 0u;
        const u32 uvCount = (mesh.UVs.size() == vertexCount) ? vertexCount : 0u;

        std::vector<uint8_t> basePayload;
        auto appendBytes = [&](const void* src, size_t n) {
            if (n == 0) return;
            const auto* b = static_cast<const uint8_t*>(src);
            basePayload.insert(basePayload.end(), b, b + n);
        };
        auto appendVal = [&](const auto& v) {
            appendBytes(&v, sizeof(v));
        };

        const u32 nameLen = static_cast<u32>(mesh.Name.size());
        appendVal(nameLen);
        if (nameLen > 0) {
            appendBytes(mesh.Name.data(), nameLen);
        }
        appendVal(mesh.PatternMode);
        appendVal(mesh.TileScale);
        appendVal(mesh.ColorPrimary);
        appendVal(mesh.ColorSecondary);
        appendVal(mesh.BoundingSize);
        appendVal(mesh.HalfExtent);
        appendVal(vertexCount);
        appendVal(indexCount);
        if (vertexCount > 0) {
            appendBytes(mesh.Vertices.data(), static_cast<size_t>(vertexCount) * sizeof(glm::vec3));
        }
        if (indexCount > 0) {
            appendBytes(mesh.Indices.data(), static_cast<size_t>(indexCount) * sizeof(u32));
        }
        appendVal(normalCount);
        appendVal(uvCount);
        if (normalCount > 0) {
            appendBytes(mesh.Normals.data(), static_cast<size_t>(normalCount) * sizeof(glm::vec3));
        }
        if (uvCount > 0) {
            appendBytes(mesh.UVs.data(), static_cast<size_t>(uvCount) * sizeof(glm::vec2));
        }

        std::vector<SectionedBinaryWriter::SectionInput> sections;
        sections.reserve(1 + extraOptionalSections.size());
        SectionedBinaryWriter::SectionInput baseSec{};
        std::memcpy(baseSec.FourCC, "BASE", 4);
        baseSec.SchemaVersion = KITEBIN_BASE_SCHEMA_VERSION;
        baseSec.Flags = KTDC_SECTION_MANDATORY;
        baseSec.Data = std::move(basePayload);
        sections.push_back(std::move(baseSec));

        for (const auto& extra : extraOptionalSections) {
            SectionedBinaryWriter::SectionInput copy = extra;
            copy.Flags |= KTDC_SECTION_OPTIONAL_FALLBACK;
            sections.push_back(std::move(copy));
        }

        std::string err;
        if (!SectionedBinaryWriter::Serialize("MESH", productKey, sections, outBytes, 0, &err)) {
            KITE_ERROR("AssetSerializer: Failed serializing KTDC .kitebin v3: {0}", err);
            return false;
        }
        return true;
    }

    bool AssetSerializer::SerializeKiteBinaryWithDerived(
        const KiteMeshSource& mesh,
        std::vector<uint8_t>& outBytes,
        const SHA256Digest& productKey,
        const StaticMeshLODProfile& lodProfile,
        bool generateLODs,
        const StaticMeshletProfile& meshletProfile,
        bool generateMeshlets,
        const std::vector<SectionedBinaryWriter::SectionInput>& extraOptionalSections,
        StaticMeshLODChain* outBuiltChain,
        StaticMeshletData* outBuiltMeshlets,
        const StaticClusterDAGProfile& clusterDAGProfile,
        bool generateClusterDAG,
        StaticClusterDAGData* outBuiltClusterDAG,
        const VirtualGeometryPageProfile& vpagProfile,
        bool generateVirtualGeometryPages,
        VirtualGeometryPageData* outBuiltVPAG) {
        if (outBuiltChain) {
            *outBuiltChain = {};
        }
        if (outBuiltMeshlets) {
            *outBuiltMeshlets = {};
        }
        if (outBuiltClusterDAG) {
            *outBuiltClusterDAG = {};
        }
        if (outBuiltVPAG) {
            *outBuiltVPAG = {};
        }

        std::vector<SectionedBinaryWriter::SectionInput> combined = extraOptionalSections;
        const bool hasCallerLODS = std::any_of(combined.begin(), combined.end(), [](const auto& s) {
            return std::memcmp(s.FourCC, "LODS", 4) == 0;
        });
        const bool hasCallerMSHL = std::any_of(combined.begin(), combined.end(), [](const auto& s) {
            return std::memcmp(s.FourCC, "MSHL", 4) == 0;
        });
        const bool hasCallerCDAG = std::any_of(combined.begin(), combined.end(), [](const auto& s) {
            return std::memcmp(s.FourCC, "CDAG", 4) == 0;
        });
        const bool hasCallerVPAG = std::any_of(combined.begin(), combined.end(), [](const auto& s) {
            return std::memcmp(s.FourCC, "VPAG", 4) == 0;
        });

        if (generateLODs && !hasCallerLODS && !mesh.Vertices.empty() && !mesh.Indices.empty() && (mesh.Indices.size() % 3u) == 0) {
            StaticMeshLODBuildResult build = StaticMeshLODBuilder::Build(mesh, lodProfile);
            if (build.Success) {
                SectionedBinaryWriter::SectionInput lodSec{};
                std::string secErr;
                if (StaticMeshLODBuilder::MakeLODSectionInput(build.Chain, lodSec, &secErr)) {
                    combined.push_back(std::move(lodSec));
                    if (outBuiltChain) {
                        *outBuiltChain = std::move(build.Chain);
                    }
                } else {
                    KITE_WARN("AssetSerializer: Failed encoding LODS section for '{0}': {1}", mesh.Name, secErr);
                }
            } else if (!build.ErrorMessage.empty()) {
                KITE_WARN("AssetSerializer: LOD generation skipped for '{0}': {1}", mesh.Name, build.ErrorMessage);
            }
        }

        if (generateMeshlets && !hasCallerMSHL && mesh.Vertices.size() >= 3u && !mesh.Indices.empty() && (mesh.Indices.size() % 3u) == 0) {
            StaticMeshletBuildResult mBuild = StaticMeshletBuilder::Build(mesh, meshletProfile);
            if (mBuild.Success) {
                SectionedBinaryWriter::SectionInput mshlSec{};
                std::string secErr;
                if (StaticMeshletBuilder::MakeMeshletSectionInput(mBuild.Data, mshlSec, &secErr)) {
                    combined.push_back(std::move(mshlSec));
                    if (outBuiltMeshlets) {
                        *outBuiltMeshlets = std::move(mBuild.Data);
                    }
                } else {
                    KITE_WARN("AssetSerializer: Failed encoding MSHL section for '{0}': {1}", mesh.Name, secErr);
                }
            } else if (!mBuild.ErrorMessage.empty()) {
                KITE_WARN("AssetSerializer: Meshlet generation skipped for '{0}': {1}", mesh.Name, mBuild.ErrorMessage);
            }
        }

        if (generateClusterDAG && !hasCallerCDAG && mesh.Vertices.size() >= 3u && !mesh.Indices.empty() && (mesh.Indices.size() % 3u) == 0) {
            StaticClusterDAGBuildResult dagBuild = StaticClusterDAGBuilder::Build(mesh, clusterDAGProfile);
            if (dagBuild.Success) {
                SectionedBinaryWriter::SectionInput cdagSec{};
                std::string secErr;
                if (StaticClusterDAGBuilder::MakeClusterDAGSectionInput(dagBuild.Data, cdagSec, &secErr)) {
                    combined.push_back(std::move(cdagSec));
                    if (generateVirtualGeometryPages && !hasCallerVPAG &&
                        dagBuild.Data.SchemaVersion == kStaticClusterDAGSchemaVersion) {
                        VirtualGeometryPageBuildResult vpagBuild =
                            VirtualGeometryPageBuilder::Build(dagBuild.Data, vpagProfile);
                        if (vpagBuild.Success) {
                            SectionedBinaryWriter::SectionInput vpagSec{};
                            std::string vpagErr;
                            if (VirtualGeometryPageBuilder::MakeVPAGSectionInput(vpagBuild.Data, vpagSec, &vpagErr)) {
                                combined.push_back(std::move(vpagSec));
                                if (outBuiltVPAG) {
                                    *outBuiltVPAG = std::move(vpagBuild.Data);
                                }
                            } else {
                                KITE_WARN("AssetSerializer: Failed encoding VPAG section for '{0}': {1}",
                                          mesh.Name, vpagErr);
                            }
                        } else if (!vpagBuild.ErrorMessage.empty()) {
                            KITE_WARN("AssetSerializer: VPAG generation skipped for '{0}': {1}",
                                      mesh.Name, vpagBuild.ErrorMessage);
                        }
                    }
                    if (outBuiltClusterDAG) {
                        *outBuiltClusterDAG = std::move(dagBuild.Data);
                    }
                } else {
                    KITE_WARN("AssetSerializer: Failed encoding CDAG section for '{0}': {1}", mesh.Name, secErr);
                }
            } else if (!dagBuild.ErrorMessage.empty()) {
                KITE_WARN("AssetSerializer: ClusterDAG generation skipped for '{0}': {1}", mesh.Name, dagBuild.ErrorMessage);
            }
        }

        return SerializeKiteBinaryToMemory(mesh, outBytes, productKey, combined);
    }

    bool AssetSerializer::SerializeKiteBinaryWithLODs(
        const KiteMeshSource& mesh,
        std::vector<uint8_t>& outBytes,
        const SHA256Digest& productKey,
        const StaticMeshLODProfile& lodProfile,
        bool generateLODs,
        const std::vector<SectionedBinaryWriter::SectionInput>& extraOptionalSections,
        StaticMeshLODChain* outBuiltChain) {
        return SerializeKiteBinaryWithDerived(
            mesh, outBytes, productKey, lodProfile, generateLODs, {}, false,
            extraOptionalSections, outBuiltChain, nullptr);
    }

    bool AssetSerializer::DeserializeKiteBinaryFromMemory(
        std::span<const uint8_t> bytes,
        KiteMeshSource& outMesh,
        KiteBinaryLoadDiagnostics* outDiagnostics) {
        outMesh = KiteMeshSource{};
        if (outDiagnostics) *outDiagnostics = {};

        SectionedBinaryReader reader;
        std::string parseErr;
        if (!reader.Parse(bytes, "MESH", &parseErr)) {
            return false;
        }
        if (!reader.ValidateMandatorySections(&parseErr)) {
            return false;
        }

        std::span<const uint8_t> basePayload;
        std::string baseDiag;
        if (reader.ReadSection("BASE", KITEBIN_BASE_SCHEMA_VERSION, basePayload, &baseDiag) !=
            SectionedBinaryReader::SectionReadStatus::Ok) {
            return false;
        }

        const uint8_t* ptr = basePayload.data();
        size_t remaining = basePayload.size();

        if (remaining < sizeof(u32)) return false;
        u32 nameLen = 0;
        std::memcpy(&nameLen, ptr, sizeof(u32));
        ptr += sizeof(u32);
        remaining -= sizeof(u32);
        if (nameLen > remaining) return false;
        if (nameLen > 0) {
            outMesh.Name.assign(reinterpret_cast<const char*>(ptr), nameLen);
            ptr += nameLen;
            remaining -= nameLen;
        }

        struct HeaderProps {
            i32 PatternMode;
            f32 TileScale;
            glm::vec4 ColorPrimary;
            glm::vec4 ColorSecondary;
            glm::vec3 BoundingSize;
            glm::vec3 HalfExtent;
        };
        if (remaining < sizeof(HeaderProps) + sizeof(u32) * 2) return false;
        HeaderProps props{};
        std::memcpy(&props, ptr, sizeof(HeaderProps));
        outMesh.PatternMode = props.PatternMode;
        outMesh.TileScale = props.TileScale;
        outMesh.ColorPrimary = props.ColorPrimary;
        outMesh.ColorSecondary = props.ColorSecondary;
        outMesh.BoundingSize = props.BoundingSize;
        outMesh.HalfExtent = props.HalfExtent;
        ptr += sizeof(HeaderProps);
        remaining -= sizeof(HeaderProps);

        u32 vertexCount = 0;
        u32 indexCount = 0;
        std::memcpy(&vertexCount, ptr, sizeof(u32));
        std::memcpy(&indexCount, ptr + sizeof(u32), sizeof(u32));
        ptr += sizeof(u32) * 2;
        remaining -= sizeof(u32) * 2;

        if (vertexCount == 0 || indexCount == 0) return false;
        const size_t vertBytes = static_cast<size_t>(vertexCount) * sizeof(glm::vec3);
        const size_t idxBytes = static_cast<size_t>(indexCount) * sizeof(u32);
        if (vertBytes / sizeof(glm::vec3) != vertexCount || idxBytes / sizeof(u32) != indexCount) return false;
        if (remaining < vertBytes + idxBytes) return false;

        outMesh.Vertices.resize(vertexCount);
        std::memcpy(outMesh.Vertices.data(), ptr, vertBytes);
        ptr += vertBytes;
        outMesh.Indices.resize(indexCount);
        std::memcpy(outMesh.Indices.data(), ptr, idxBytes);
        ptr += idxBytes;
        remaining -= (vertBytes + idxBytes);

        if (remaining < sizeof(u32) * 2) return false;
        u32 normalCount = 0;
        u32 uvCount = 0;
        std::memcpy(&normalCount, ptr, sizeof(u32));
        std::memcpy(&uvCount, ptr + sizeof(u32), sizeof(u32));
        ptr += sizeof(u32) * 2;
        remaining -= sizeof(u32) * 2;

        if ((normalCount && normalCount != vertexCount) || (uvCount && uvCount != vertexCount)) {
            return false;
        }
        const size_t normalBytes = static_cast<size_t>(normalCount) * sizeof(glm::vec3);
        const size_t uvBytes = static_cast<size_t>(uvCount) * sizeof(glm::vec2);
        if (remaining < normalBytes + uvBytes) return false;

        outMesh.Normals.resize(normalCount);
        outMesh.UVs.resize(uvCount);
        if (normalBytes) std::memcpy(outMesh.Normals.data(), ptr, normalBytes);
        if (uvBytes) std::memcpy(outMesh.UVs.data(), ptr + normalBytes, uvBytes);

        // Check any optional M23 sections (LODS / MSHL / CDAG) so corrupt or mismatched ones fall back cleanly to BASE / discrete LOD.
        bool lodDecodedOk = false;
        bool mshlDecodedOk = false;
        bool mshlAttempted = false;
        std::string mshlFallbackReason;
        bool cdagDecodedOk = false;
        bool cdagAttempted = false;
        std::string cdagFallbackReason;
        bool vpagDecodedOk = false;
        bool vpagAttempted = false;
        std::string vpagFallbackReason;
        bool rtprDecodedOk = false;
        bool rtprAttempted = false;
        std::string rtprFallbackReason;
        for (const auto& sec : reader.Sections()) {
            if (std::memcmp(sec.SectionFourCC, "BASE", 4) == 0) continue;
            if ((sec.SectionFlags & KTDC_SECTION_OPTIONAL_FALLBACK) == 0) continue;

            std::span<const uint8_t> optPayload;
            std::string optDiag;
            uint32_t expectedOptSchema = KITEBIN_M23_OPTIONAL_SCHEMA_VERSION;
            if (std::memcmp(sec.SectionFourCC, "CDAG", 4) == 0 &&
                (sec.SectionSchemaVersion == kStaticClusterDAGSchemaVersionV1 ||
                 sec.SectionSchemaVersion == kStaticClusterDAGSchemaVersion)) {
                expectedOptSchema = sec.SectionSchemaVersion;
            } else if (std::memcmp(sec.SectionFourCC, "VPAG", 4) == 0) {
                expectedOptSchema = kVirtualGeometryPageSchemaVersion;
            } else if (std::memcmp(sec.SectionFourCC, "RTPR", 4) == 0) {
                expectedOptSchema = kStaticRTFallbackProxySchemaVersion;
            }
            const auto st = reader.ReadSection(
                sec.SectionFourCC, expectedOptSchema, optPayload, &optDiag);
            if (std::memcmp(sec.SectionFourCC, "LODS", 4) == 0) {
                if (st == SectionedBinaryReader::SectionReadStatus::Ok) {
                    StaticMeshLODChain decodedChain;
                    std::string lodErr;
                    const bool lodOk = StaticMeshLODBuilder::DeserializeLODSection(optPayload, decodedChain, &lodErr);
                    const bool baseMatch = lodOk &&
                        !decodedChain.Levels.empty() &&
                        decodedChain.Levels[0].Positions == outMesh.Vertices &&
                        decodedChain.Levels[0].Indices == outMesh.Indices &&
                        decodedChain.Levels[0].Normals == outMesh.Normals &&
                        decodedChain.Levels[0].UVs == outMesh.UVs;
                    if (baseMatch) {
                        outMesh.DerivedLODs = std::move(decodedChain);
                        lodDecodedOk = true;
                        continue;
                    }
                    optDiag = lodOk ? "LOD0 does not match BASE geometry" : lodErr;
                }
            } else if (std::memcmp(sec.SectionFourCC, "MSHL", 4) == 0) {
                mshlAttempted = true;
                if (st == SectionedBinaryReader::SectionReadStatus::Ok) {
                    StaticMeshletData decodedMeshlets;
                    std::string mshlErr;
                    const bool decOk = StaticMeshletBuilder::DeserializeMeshletSection(optPayload, decodedMeshlets, &mshlErr);
                    const bool srcMatch = decOk && StaticMeshletBuilder::Validate(decodedMeshlets, &outMesh, &mshlErr);
                    if (srcMatch) {
                        outMesh.DerivedMeshlets = std::move(decodedMeshlets);
                        mshlDecodedOk = true;
                        continue;
                    }
                    optDiag = mshlErr.empty() ? "MSHL does not match BASE geometry" : mshlErr;
                }
                mshlFallbackReason = optDiag;
            } else if (std::memcmp(sec.SectionFourCC, "CDAG", 4) == 0) {
                cdagAttempted = true;
                if (st == SectionedBinaryReader::SectionReadStatus::Ok) {
                    StaticClusterDAGData decodedDAG;
                    std::string cdagErr;
                    const bool decOk = StaticClusterDAGBuilder::DeserializeClusterDAGSection(optPayload, decodedDAG, &cdagErr);
                    const bool srcMatch = decOk && StaticClusterDAGBuilder::Validate(decodedDAG, &outMesh, &cdagErr);
                    if (srcMatch) {
                        outMesh.DerivedClusterDAG = std::move(decodedDAG);
                        cdagDecodedOk = true;
                        continue;
                    }
                    optDiag = cdagErr.empty() ? "CDAG does not match BASE geometry" : cdagErr;
                }
                cdagFallbackReason = optDiag;
            } else if (std::memcmp(sec.SectionFourCC, "VPAG", 4) == 0) {
                vpagAttempted = true;
                if (st == SectionedBinaryReader::SectionReadStatus::Ok) {
                    VirtualGeometryPageDirectory decodedDir;
                    std::string vpagErr;
                    bool dirOk = VirtualGeometryPageBuilder::ParseVPAGDirectory(optPayload, decodedDir, &vpagErr) &&
                                 (decodedDir.TotalVPAGSectionBytes == optPayload.size());
                    if (dirOk) {
                        for (uint32_t r = 0u; r < decodedDir.RootPageCount; ++r) {
                            const auto& rDesc = decodedDir.PageDescs[r];
                            std::vector<uint8_t> rootDecoded;
                            if (!VirtualGeometryPageBuilder::DecodePagePayload(
                                    decodedDir,
                                    r,
                                    optPayload.subspan(static_cast<size_t>(rDesc.FileByteOffset), rDesc.CompressedSize),
                                    rootDecoded,
                                    &vpagErr)) {
                                dirOk = false;
                                break;
                            }
                        }
                    }
                    if (dirOk && cdagDecodedOk &&
                        (decodedDir.TotalClusterCount != outMesh.DerivedClusterDAG.Nodes.size() ||
                         decodedDir.TotalGroupCount != outMesh.DerivedClusterDAG.Groups.size() ||
                         decodedDir.SourceGeometryHash != outMesh.DerivedClusterDAG.SourceGeometryHash)) {
                        dirOk = false;
                        vpagErr = "VPAG directory disagrees with CDAG section";
                    }
                    if (dirOk) {
                        outMesh.DerivedVirtualGeometryPages = std::move(decodedDir);
                        vpagDecodedOk = true;
                        continue;
                    }
                    optDiag = vpagErr.empty() ? "VPAG section validation failed" : vpagErr;
                }
                vpagFallbackReason = optDiag;
            } else if (std::memcmp(sec.SectionFourCC, "RTPR", 4) == 0) {
                rtprAttempted = true;
                if (st == SectionedBinaryReader::SectionReadStatus::Ok) {
                    StaticRTFallbackProxyData decodedProxy;
                    std::string rtprErr;
                    if (StaticRTFallbackProxyBuilder::DeserializeRTProxySection(optPayload, decodedProxy, &rtprErr) &&
                        StaticRTFallbackProxyBuilder::Validate(decodedProxy, &outMesh, &rtprErr)) {
                        outMesh.DerivedRTFallbackProxy = std::move(decodedProxy);
                        rtprDecodedOk = true;
                        continue;
                    }
                    optDiag = rtprErr.empty() ? "RTPR section validation failed" : rtprErr;
                }
                rtprFallbackReason = optDiag;
            } else if (st == SectionedBinaryReader::SectionReadStatus::Ok) {
                continue;
            }

            const std::string msg = "Optional KTDC section '" +
                std::string(sec.SectionFourCC, 4) + "' fallback to discrete LOD (" + optDiag + ")";
            KITE_WARN("AssetSerializer: {0}", msg);
            if (outDiagnostics) {
                outDiagnostics->UsedOptionalFallback = true;
                outDiagnostics->Warnings.push_back(msg);
            }
        }

        if (!lodDecodedOk) {
            outMesh.DerivedLODs = StaticMeshLODBuilder::BuildLOD0FallbackChain(outMesh);
        }

        if (outDiagnostics) {
            outDiagnostics->FormatVersion = KITEBIN_BASE_SCHEMA_VERSION;
            outDiagnostics->HasDerivedLODs = lodDecodedOk;
            outDiagnostics->DerivedLODCount = static_cast<uint32_t>(outMesh.DerivedLODs.Levels.size());
            outDiagnostics->HasDerivedMeshlets = mshlDecodedOk;
            outDiagnostics->DerivedMeshletCount = mshlDecodedOk ? static_cast<uint32_t>(outMesh.DerivedMeshlets.Meshlets.size()) : 0u;
            outDiagnostics->MeshletFallbackToDiscreteLOD = !mshlDecodedOk;
            if (!mshlDecodedOk) {
                outDiagnostics->MeshletFallbackReason = mshlAttempted
                    ? (mshlFallbackReason.empty() ? "MSHL section invalid; routed to discrete LOD" : mshlFallbackReason)
                    : "MSHL section absent; routed to discrete LOD";
            }
            outDiagnostics->HasDerivedClusterDAG = cdagDecodedOk;
            outDiagnostics->DerivedClusterDAGNodeCount = cdagDecodedOk ? static_cast<uint32_t>(outMesh.DerivedClusterDAG.Nodes.size()) : 0u;
            outDiagnostics->DerivedClusterDAGGroupCount = cdagDecodedOk ? static_cast<uint32_t>(outMesh.DerivedClusterDAG.Groups.size()) : 0u;
            outDiagnostics->DerivedClusterDAGLevelCount = cdagDecodedOk ? outMesh.DerivedClusterDAG.LevelCount : 0u;
            outDiagnostics->ClusterDAGFallbackToDiscreteLOD = !cdagDecodedOk;
            if (!cdagDecodedOk) {
                outDiagnostics->ClusterDAGFallbackReason = cdagAttempted
                    ? (cdagFallbackReason.empty() ? "CDAG section invalid; routed to discrete LOD" : cdagFallbackReason)
                    : "CDAG section absent; routed to discrete LOD";
            }
            outDiagnostics->HasDerivedVirtualGeometryPages = vpagDecodedOk;
            outDiagnostics->DerivedVPAGPageCount = vpagDecodedOk ? outMesh.DerivedVirtualGeometryPages.PageCount() : 0u;
            outDiagnostics->DerivedVPAGRootPageCount = vpagDecodedOk ? outMesh.DerivedVirtualGeometryPages.RootPageCount : 0u;
            outDiagnostics->DerivedVPAGStreamingPageCount = vpagDecodedOk ? outMesh.DerivedVirtualGeometryPages.StreamingPageCount : 0u;
            outDiagnostics->VirtualGeometryFallbackToNonStreaming = !vpagDecodedOk;
            if (!vpagDecodedOk) {
                outDiagnostics->VirtualGeometryFallbackReason = vpagAttempted
                    ? (vpagFallbackReason.empty() ? "VPAG section invalid; routed to non-streaming CDAG/LOD" : vpagFallbackReason)
                    : "VPAG section absent; routed to non-streaming CDAG/LOD";
            }
            outDiagnostics->HasDerivedRTFallbackProxy = rtprDecodedOk;
            outDiagnostics->DerivedRTFallbackProxyTriangleCount = rtprDecodedOk ? outMesh.DerivedRTFallbackProxy.TriangleCount() : 0u;
            outDiagnostics->RTProxyFallbackToBase = rtprAttempted && !rtprDecodedOk;
            if (rtprAttempted && !rtprDecodedOk) {
                outDiagnostics->RTProxyFallbackReason = rtprFallbackReason.empty()
                    ? "RTPR section invalid; using BASE mesh fallback"
                    : rtprFallbackReason;
            }
        }
        return true;
    }

    bool AssetSerializer::SaveToKiteBinary(const std::filesystem::path& binaryPath, const KiteMeshSource& mesh) {
        std::vector<uint8_t> bytes;
        if (!SerializeKiteBinaryWithDerived(mesh, bytes)) {
            return false;
        }
        if (!binaryPath.parent_path().empty()) {
            std::error_code ec;
            std::filesystem::create_directories(binaryPath.parent_path(), ec);
        }
        std::ofstream file(binaryPath, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) {
            KITE_ERROR("AssetSerializer: Failed to create binary cache '{0}'", binaryPath.string());
            return false;
        }
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        file.flush();
        if (!file.good()) {
            KITE_ERROR("AssetSerializer: Failed writing binary cache '{0}'", binaryPath.string());
            return false;
        }
        KITE_INFO("AssetSerializer: Baked KTDC v3 binary cache '{0}' ({1} bytes)",
            binaryPath.filename().string(), bytes.size());
        return true;
    }

    bool AssetSerializer::LoadFromKiteBinary(const std::filesystem::path& binaryPath,
                                             KiteMeshSource& outMesh,
                                             KiteBinaryLoadDiagnostics* outDiagnostics) {
        auto buffer = FileSystem::ReadBinaryFile(binaryPath);
        if (buffer.empty()) return false;
        return DeserializeKiteBinaryFromMemory(buffer, outMesh, outDiagnostics);
    }

    KiteLoadedMesh AssetSerializer::LoadMesh(const std::filesystem::path& kiteTextPath) {
        KiteLoadedMesh result;

        if (!FileSystem::Exists(kiteTextPath)) {
            KITE_ERROR("AssetSerializer: Asset path does not exist: '{0}'", kiteTextPath.string());
            return result;
        }

        std::filesystem::path cachePath = GetCachePathFor(kiteTextPath);
        bool needRebake = true;

        if (FileSystem::Exists(cachePath)) {
            std::error_code ec;
            auto textWriteTime = std::filesystem::last_write_time(kiteTextPath, ec);
            auto cacheWriteTime = std::filesystem::last_write_time(cachePath, ec);
            if (!ec && cacheWriteTime >= textWriteTime) {
                needRebake = false;
            } else if (FileSystem::HasMountedPackage()) {
                // In packaged VFS mode, cache is authoritative
                needRebake = false;
            }
        }

        KiteMeshSource source;
        if (!needRebake) {
            if (LoadFromKiteBinary(cachePath, source)) {
                result.LoadedFromCache = true;
            } else {
                needRebake = true;
            }
        }

        if (needRebake) {
            if (!LoadFromKiteText(kiteTextPath, source)) {
                return result;
            }
            if (!FileSystem::HasMountedPackage()) {
                if (SaveToKiteBinary(cachePath, source)) {
                    KiteMeshSource verified;
                    if (LoadFromKiteBinary(cachePath, verified)) {
                        source = std::move(verified);
                    }
                }
            }
            if (source.DerivedLODs.Levels.empty()) {
                source.DerivedLODs = StaticMeshLODBuilder::BuildLOD0FallbackChain(source);
            }
            result.LoadedFromCache = false;
        }

        result.SourceData = std::move(source);
        result.Success = true;

        KITE_INFO("AssetSerializer: Ready '{0}' via {1} ({2} vertices, {3} indices)",
            result.SourceData.Name, result.LoadedFromCache ? "BINARY CACHE (.kitebin)" : "TEXT RE-BAKE (.kite)",
            result.SourceData.Vertices.size(), result.SourceData.Indices.size());

        return result;
    }

    bool AssetSerializer::SavePackageManifest(const std::filesystem::path& manifestPath,
                                              const std::string& packageName,
                                              const std::vector<KitePackagePart>& parts,
                                              const glm::vec3& boundingSize,
                                              const glm::vec3& halfExtent) {
        std::ostringstream file;

        file << "# Kite Engine 3D Model Package\n";
        file << "# AI-Friendly & Human-Readable Structured Text Format\n";
        file << "AssetType: ModelPackage\n";
        file << "Version: 1\n";
        file << "Name: " << packageName << "\n\n";

        file << "Bounds:\n";
        file << "  Size: ["
             << std::setprecision(3) << boundingSize.x << ", "
             << boundingSize.y << ", " << boundingSize.z << "]\n";
        file << "  HalfExtent: ["
             << halfExtent.x << ", "
             << halfExtent.y << ", " << halfExtent.z << "]\n\n";

        file << "Parts:\n";
        for (const auto& part : parts) {
            file << "  - Name: " << part.Name << "\n";
            file << "    Path: " << part.RelativePath << "\n";
            file << "    Position: ["
                 << std::setprecision(4) << part.LocalTranslation.x << ", "
                 << part.LocalTranslation.y << ", " << part.LocalTranslation.z << "]\n";
            file << "    Rotation: ["
                 << part.LocalRotation.x << ", " << part.LocalRotation.y << ", "
                 << part.LocalRotation.z << ", " << part.LocalRotation.w << "]\n";
            file << "    Scale: ["
                 << part.LocalScale.x << ", " << part.LocalScale.y << ", " << part.LocalScale.z << "]\n";
        }

        if (!FileSystem::WriteIdentifiedTextFile(manifestPath,file.str())) return false;
        KITE_INFO("AssetSerializer: Saved multi-part package manifest '{0}' ({1} sub-parts)",
            manifestPath.filename().string(), parts.size());
        return true;
    }

    KiteLoadedPackage AssetSerializer::LoadPackage(const std::filesystem::path& kitePath) {
        KiteLoadedPackage pkg;
        std::ifstream file(kitePath);
        if (!file.is_open()) {
            KITE_ERROR("AssetSerializer: Failed to open package file '{0}'", kitePath.string());
            return pkg;
        }

        std::string line;
        bool isPackage = false;
        std::string pkgName = kitePath.stem().string();
        glm::vec3 boundingSize{ 1.0f };
        glm::vec3 halfExtent{ 0.5f };

        int headerLines = 0;
        while (std::getline(file, line) && headerLines++ < 20) {
            std::string trimmed = Trim(line);
            if (trimmed.rfind("AssetType:", 0) == 0) {
                std::string type = Trim(trimmed.substr(10));
                if (type == "ModelPackage") {
                    isPackage = true;
                }
                break;
            }
        }

        if (!isPackage) {
            auto singleMesh = LoadMesh(kitePath);
            if (singleMesh.Success) {
                pkg.Name = singleMesh.SourceData.Name;
                pkg.BoundingSize = singleMesh.SourceData.BoundingSize;
                pkg.HalfExtent = singleMesh.SourceData.HalfExtent;
                pkg.IsPackage = false;
                pkg.Success = true;

                KitePackagePart part;
                part.Name = pkg.Name;
                part.RelativePath = kitePath.filename().string();
                part.LoadedMesh = singleMesh;
                pkg.Parts.push_back(part);
            }
            return pkg;
        }

        file.clear();
        file.seekg(0);

        enum class Section { None, Bounds, Parts };
        Section currentSection = Section::None;

        KitePackagePart currentPart;
        bool hasCurrentPart = false;

        auto finalizeCurrentPart = [&]() {
            if (hasCurrentPart && !currentPart.RelativePath.empty()) {
                auto partFullPath = kitePath.parent_path() / currentPart.RelativePath;
                currentPart.LoadedMesh = LoadMesh(partFullPath);
                pkg.Parts.push_back(currentPart);
                currentPart = KitePackagePart{};
                hasCurrentPart = false;
            }
        };

        while (std::getline(file, line)) {
            std::string trimmed = Trim(line);
            if (trimmed.empty() || trimmed[0] == '#') continue;

            if (trimmed.rfind("Name:", 0) == 0 && currentSection != Section::Parts) {
                pkgName = Trim(trimmed.substr(5));
            } else if (trimmed == "Bounds:") {
                currentSection = Section::Bounds;
            } else if (trimmed == "Parts:") {
                currentSection = Section::Parts;
            } else if (currentSection == Section::Bounds) {
                if (trimmed.rfind("Size:", 0) == 0) {
                    auto b1 = trimmed.find('[');
                    auto b2 = trimmed.find(']');
                    if (b1 != std::string::npos && b2 != std::string::npos) {
                        std::string inside = trimmed.substr(b1 + 1, b2 - b1 - 1);
                        std::replace(inside.begin(), inside.end(), ',', ' ');
                        std::istringstream iss(inside);
                        iss >> boundingSize.x >> boundingSize.y >> boundingSize.z;
                    }
                } else if (trimmed.rfind("HalfExtent:", 0) == 0) {
                    auto b1 = trimmed.find('[');
                    auto b2 = trimmed.find(']');
                    if (b1 != std::string::npos && b2 != std::string::npos) {
                        std::string inside = trimmed.substr(b1 + 1, b2 - b1 - 1);
                        std::replace(inside.begin(), inside.end(), ',', ' ');
                        std::istringstream iss(inside);
                        iss >> halfExtent.x >> halfExtent.y >> halfExtent.z;
                    }
                }
            } else if (currentSection == Section::Parts) {
                if (trimmed.rfind("- Name:", 0) == 0) {
                    finalizeCurrentPart();
                    hasCurrentPart = true;
                    currentPart.Name = Trim(trimmed.substr(7));
                } else if (trimmed.rfind("Path:", 0) == 0) {
                    currentPart.RelativePath = Trim(trimmed.substr(5));
                } else if (trimmed.rfind("Position:", 0) == 0) {
                    auto b1 = trimmed.find('[');
                    auto b2 = trimmed.find(']');
                    if (b1 != std::string::npos && b2 != std::string::npos) {
                        std::string inside = trimmed.substr(b1 + 1, b2 - b1 - 1);
                        std::replace(inside.begin(), inside.end(), ',', ' ');
                        std::istringstream iss(inside);
                        iss >> currentPart.LocalTranslation.x >> currentPart.LocalTranslation.y >> currentPart.LocalTranslation.z;
                    }
                } else if (trimmed.rfind("Rotation:", 0) == 0) {
                    auto b1 = trimmed.find('[');
                    auto b2 = trimmed.find(']');
                    if (b1 != std::string::npos && b2 != std::string::npos) {
                        std::string inside = trimmed.substr(b1 + 1, b2 - b1 - 1);
                        std::replace(inside.begin(), inside.end(), ',', ' ');
                        std::istringstream iss(inside);
                        iss >> currentPart.LocalRotation.x >> currentPart.LocalRotation.y >> currentPart.LocalRotation.z >> currentPart.LocalRotation.w;
                    }
                } else if (trimmed.rfind("Scale:", 0) == 0) {
                    auto b1 = trimmed.find('[');
                    auto b2 = trimmed.find(']');
                    if (b1 != std::string::npos && b2 != std::string::npos) {
                        std::string inside = trimmed.substr(b1 + 1, b2 - b1 - 1);
                        std::replace(inside.begin(), inside.end(), ',', ' ');
                        std::istringstream iss(inside);
                        iss >> currentPart.LocalScale.x >> currentPart.LocalScale.y >> currentPart.LocalScale.z;
                    }
                }
            }
        }
        finalizeCurrentPart();

        pkg.Name = pkgName;
        pkg.BoundingSize = boundingSize;
        pkg.HalfExtent = halfExtent;
        pkg.IsPackage = true;
        pkg.Success = !pkg.Parts.empty();

        return pkg;
    }

    bool AssetSerializer::ExportMeshToKite(const std::filesystem::path& kiteTextPath,
                                           const std::string& name,
                                           const std::vector<glm::vec3>& vertices,
                                           const std::vector<u32>& indices,
                                           int patternMode,
                                           float tileScale,
                                           const glm::vec4& color1,
                                           const glm::vec4& color2,
                                           const std::vector<glm::vec3>& normals,
                                           const std::vector<glm::vec2>& uvs) {
        if (vertices.empty() || indices.empty()) return false;

        // Auto-center geometry
        glm::vec3 minB( 1e9f);
        glm::vec3 maxB(-1e9f);
        for (const auto& v : vertices) {
            minB = glm::min(minB, v);
            maxB = glm::max(maxB, v);
        }

        glm::vec3 center = (minB + maxB) * 0.5f;
        KiteMeshSource source;
        source.Name = name;
        source.PatternMode = patternMode;
        source.TileScale = tileScale;
        source.ColorPrimary = color1;
        source.ColorSecondary = color2;
        source.BoundingSize = maxB - minB;
        source.HalfExtent = glm::max(source.BoundingSize * 0.5f, glm::vec3(0.05f));

        source.Vertices.reserve(vertices.size());
        for (const auto& v : vertices) {
            source.Vertices.push_back(v - center);
        }
        source.Indices = indices;
        if (normals.size()==vertices.size()) source.Normals=normals;
        if (uvs.size()==vertices.size()) source.UVs=uvs;

        // Save text .kite
        if (!SaveToKiteText(kiteTextPath, source)) {
            return false;
        }

        // Bake binary cache .kitebin
        auto cachePath = GetCachePathFor(kiteTextPath);
        SaveToKiteBinary(cachePath, source);

        return true;
    }

    bool AssetSerializer::ConvertOBJToKite(const std::filesystem::path& objPath,
                                           const std::filesystem::path& outKitePath,
                                           bool splitSubmeshes,
                                           int patternMode,
                                           float tileScale,
                                           const glm::vec4& color1,
                                           const glm::vec4& color2) {
        std::ifstream file(objPath);
        if (!file.is_open()) {
            KITE_ERROR("AssetSerializer: Failed to open OBJ file '{0}'", objPath.string());
            return false;
        }

        struct ObjGroupData {
            std::string Name;
            std::vector<u32> Triangles;
        };

        std::vector<glm::vec3> objPositions,objNormals,temp_positions,normals;
        std::vector<glm::vec2> objUVs,uvs;
        std::unordered_map<std::string,u32> corners;
        bool allNormals=true,allUVs=true;
        auto resolveIndex=[](const std::string& text,size_t count)->int {
            if (text.empty()) return -1;
            int index=std::stoi(text);
            index=index>0?index-1:int(count)+index;
            return index>=0 && size_t(index)<count?index:-1;
        };
        std::vector<ObjGroupData> groups;
        groups.push_back({ objPath.stem().string(), {} });

        std::string line;
        while (std::getline(file, line)) {
            size_t firstNonSpace = line.find_first_not_of(" \t\r\n");
            if (firstNonSpace == std::string::npos) continue;
            if (line[firstNonSpace] == '#') continue;

            std::string sub = line.substr(firstNonSpace);
            if (sub.rfind("v ", 0) == 0) {
                std::istringstream s(sub.substr(2));
                glm::vec3 v(0.0f);
                s >> v.x >> v.y >> v.z;
                objPositions.push_back(v);
            } else if (sub.rfind("vt ",0)==0) {
                std::istringstream values(sub.substr(3)); glm::vec2 uv(0); values>>uv.x>>uv.y; objUVs.push_back(uv);
            } else if (sub.rfind("vn ",0)==0) {
                std::istringstream values(sub.substr(3)); glm::vec3 n(0); values>>n.x>>n.y>>n.z; objNormals.push_back(n);
            } else if (sub.rfind("o ", 0) == 0 || sub.rfind("g ", 0) == 0) {
                if (splitSubmeshes) {
                    std::string gName = Trim(sub.substr(2));
                    if (!groups.empty() && groups.back().Triangles.empty()) {
                        groups.back().Name = gName.empty() ? ("Part_" + std::to_string(groups.size())) : gName;
                    } else {
                        groups.push_back({ gName.empty() ? ("Part_" + std::to_string(groups.size() + 1)) : gName, {} });
                    }
                }
            } else if (sub.rfind("f ", 0) == 0) {
                std::istringstream s(sub.substr(2));
                std::string token;
                std::vector<u32> faceIdx;
                while (s >> token) {
                    if (token[0]=='#') break;
                    try {
                        size_t slash=token.find('/'),second=slash==std::string::npos?std::string::npos:token.find('/',slash+1);
                        int p=resolveIndex(token.substr(0,slash),objPositions.size());
                        int uv=slash==std::string::npos?-1:resolveIndex(token.substr(slash+1,second==std::string::npos?std::string::npos:second-slash-1),objUVs.size());
                        int n=second==std::string::npos?-1:resolveIndex(token.substr(second+1),objNormals.size());
                        if (p<0) continue;
                        std::string key=std::to_string(p)+"/"+std::to_string(uv)+"/"+std::to_string(n);
                        auto [it,inserted]=corners.emplace(key,static_cast<u32>(temp_positions.size()));
                        if (inserted) {
                            temp_positions.push_back(objPositions[p]);
                            normals.push_back(n>=0?objNormals[n]:glm::vec3(0));
                            uvs.push_back(uv>=0?objUVs[uv]:glm::vec2(0));
                            allNormals&=n>=0; allUVs&=uv>=0;
                        }
                        faceIdx.push_back(it->second);
                    } catch (...) {}
                }
                for (size_t i = 1; i + 1 < faceIdx.size(); ++i) {
                    groups.back().Triangles.push_back(faceIdx[0]);
                    groups.back().Triangles.push_back(faceIdx[i]);
                    groups.back().Triangles.push_back(faceIdx[i + 1]);
                }
            }
        }

        if (!allNormals) normals.clear();
        if (!allUVs) uvs.clear();

        std::vector<ObjGroupData> validGroups;
        for (auto& g : groups) {
            if (!g.Triangles.empty()) validGroups.push_back(std::move(g));
        }

        if (temp_positions.empty() || validGroups.empty()) {
            KITE_WARN("AssetSerializer: OBJ file '{0}' contains no valid geometry", objPath.string());
            return false;
        }

        if (splitSubmeshes && validGroups.size() > 1) {
            std::vector<KiteSubmeshSource> submeshes;
            std::unordered_map<std::string, int> nameCounts;
            glm::vec3 overallMin( 1e9f);
            glm::vec3 overallMax(-1e9f);

            for (const auto& g : validGroups) {
                std::string partName = SanitizeFilename(g.Name);
                if (nameCounts[partName]++ > 0) {
                    partName += "_" + std::to_string(nameCounts[partName]);
                }

                std::unordered_map<u32, u32> globalToLocal;
                std::vector<glm::vec3> localVertices;
                std::vector<u32> localIndices;

                glm::vec3 partMin( 1e9f);
                glm::vec3 partMax(-1e9f);

                for (u32 gIdx : g.Triangles) {
                    auto it = globalToLocal.find(gIdx);
                    if (it == globalToLocal.end()) {
                        u32 newIdx = static_cast<u32>(localVertices.size());
                        globalToLocal[gIdx] = newIdx;
                        glm::vec3 pos = temp_positions[gIdx];
                        localVertices.push_back(pos);
                        partMin = glm::min(partMin, pos);
                        partMax = glm::max(partMax, pos);
                        overallMin = glm::min(overallMin, pos);
                        overallMax = glm::max(overallMax, pos);
                        localIndices.push_back(newIdx);
                    } else {
                        localIndices.push_back(it->second);
                    }
                }

                if (localVertices.empty() || localIndices.empty()) continue;

                glm::vec3 partCenter = (partMin + partMax) * 0.5f;

                KiteSubmeshSource sub;
                sub.Name = partName;
                sub.LocalTranslation = partCenter;
                sub.BoundingSize = partMax - partMin;
                sub.HalfExtent = glm::max(sub.BoundingSize * 0.5f, glm::vec3(0.02f));
                sub.PatternMode = patternMode;
                sub.TileScale = tileScale;
                sub.ColorPrimary = color1;
                sub.ColorSecondary = color2;
                sub.Vertices.reserve(localVertices.size());
                for (const auto& v : localVertices) {
                    sub.Vertices.push_back(v - partCenter);
                }
                if (!normals.empty()) {
                    sub.Normals.resize(localVertices.size());
                    for (auto [global,local]:globalToLocal) sub.Normals[local]=normals[global];
                }
                if (!uvs.empty()) {
                    sub.UVs.resize(localVertices.size());
                    for (auto [global,local]:globalToLocal) sub.UVs[local]=uvs[global];
                }
                sub.Indices = std::move(localIndices);
                submeshes.push_back(std::move(sub));
            }

            if (submeshes.size() > 1) {
                auto partsFolder = outKitePath.parent_path() / outKitePath.stem();
                std::error_code ec;
                std::filesystem::create_directories(partsFolder, ec);

                std::vector<KitePackagePart> packageParts;
                packageParts.reserve(submeshes.size());

                for (const auto& sub : submeshes) {
                    auto partKitePath = partsFolder / (sub.Name + ".kiteasset");
                    ExportMeshToKite(partKitePath, sub.Name, sub.Vertices, sub.Indices, sub.PatternMode, sub.TileScale, sub.ColorPrimary, sub.ColorSecondary,sub.Normals,sub.UVs);

                    KitePackagePart p;
                    p.Name = sub.Name;
                    p.RelativePath = (outKitePath.stem() / (sub.Name + ".kiteasset")).generic_string();
                    p.LocalTranslation = sub.LocalTranslation;
                    packageParts.push_back(p);
                }

                glm::vec3 totalSize = overallMax - overallMin;
                glm::vec3 totalHalf = glm::max(totalSize * 0.5f, glm::vec3(0.05f));
                return SavePackageManifest(outKitePath, outKitePath.stem().string(), packageParts, totalSize, totalHalf);
            }
        }

        std::vector<u32> allIndices;
        for (const auto& g : validGroups) {
            allIndices.insert(allIndices.end(), g.Triangles.begin(), g.Triangles.end());
        }

        std::string modelName = objPath.stem().string();
        return ExportMeshToKite(outKitePath, modelName, temp_positions, allIndices, patternMode, tileScale, color1, color2,normals,uvs);
    }

    bool AssetSerializer::ConvertGLTFToKite(const std::filesystem::path& gltfPath,
                                            const std::filesystem::path& outKitePath,
                                            bool splitSubmeshes,
                                            int patternMode,
                                            float tileScale,
                                            const glm::vec4& color1,
                                            const glm::vec4& color2) {
        cgltf_options options{};
        cgltf_data* data = nullptr;
        cgltf_result result = cgltf_parse_file(&options, gltfPath.string().c_str(), &data);
        if (result != cgltf_result_success) {
            KITE_ERROR("AssetSerializer: Failed to parse glTF file '{0}'", gltfPath.string());
            return false;
        }

        result = cgltf_load_buffers(&options, data, gltfPath.string().c_str());
        if (result != cgltf_result_success) {
            KITE_ERROR("AssetSerializer: Failed to load glTF buffers for '{0}'", gltfPath.string());
            cgltf_free(data);
            return false;
        }

        struct RawPart {
            std::string Name;
            std::vector<glm::vec3> Vertices,Normals;
            std::vector<glm::vec2> UVs;
            bool AllNormals=true,HasUVs=false;
            std::vector<u32> Indices;
        };
        std::vector<RawPart> rawParts;

        if (data->nodes_count > 0) {
            for (size_t n = 0; n < data->nodes_count; ++n) {
                const auto* node = &data->nodes[n];
                if (!node->mesh) continue;

                cgltf_float world_mat[16];
                cgltf_node_transform_world(node, world_mat);
                glm::mat4 transform = glm::make_mat4(world_mat);

                std::string partName = node->name ? node->name : (node->mesh->name ? node->mesh->name : "Part");

                RawPart part;
                part.Name = SanitizeFilename(partName);

                const auto* mesh = node->mesh;
                for (size_t p = 0; p < mesh->primitives_count; ++p) {
                    const auto& prim = mesh->primitives[p];
                    if (prim.type != cgltf_primitive_type_triangles) continue;

                    u32 vertexOffset = static_cast<u32>(part.Vertices.size());

                    for (size_t a = 0; a < prim.attributes_count; ++a) {
                        if (prim.attributes[a].type == cgltf_attribute_type_position) {
                            cgltf_accessor* acc = prim.attributes[a].data;
                            part.Vertices.reserve(part.Vertices.size() + acc->count);
                            for (size_t i = 0; i < acc->count; ++i) {
                                float pos[3] = { 0.0f, 0.0f, 0.0f };
                                cgltf_accessor_read_float(acc, i, pos, 3);
                                glm::vec4 worldPos = transform * glm::vec4(pos[0], pos[1], pos[2], 1.0f);
                                part.Vertices.push_back(glm::vec3(worldPos));
                            }
                            break;
                        }
                    }

                    const cgltf_accessor* normals=nullptr;
                    const cgltf_accessor* uvs=nullptr;
                    for (size_t a=0;a<prim.attributes_count;++a) {
                        if (prim.attributes[a].type==cgltf_attribute_type_normal) normals=prim.attributes[a].data;
                        if (prim.attributes[a].type==cgltf_attribute_type_texcoord && prim.attributes[a].index==0) uvs=prim.attributes[a].data;
                    }
                    part.AllNormals&=normals!=nullptr; part.HasUVs|=uvs!=nullptr;
                    for (size_t i=0;i<part.Vertices.size()-vertexOffset;++i) {
                        float n[3]={0,1,0},uv[2]={0,0};
                        if (normals) cgltf_accessor_read_float(normals,i,n,3);
                        if (uvs) cgltf_accessor_read_float(uvs,i,uv,2);
                        auto transformedNormal=glm::transpose(glm::inverse(glm::mat3(transform)))*glm::vec3(n[0],n[1],n[2]);
                        part.Normals.push_back(glm::length(transformedNormal)>1e-6f?glm::normalize(transformedNormal):glm::vec3(0,1,0));
                        part.UVs.emplace_back(uv[0],uv[1]);
                    }

                    if (prim.indices) {
                        cgltf_accessor* idxAcc = prim.indices;
                        part.Indices.reserve(part.Indices.size() + idxAcc->count);
                        for (size_t i = 0; i < idxAcc->count; ++i) {
                            u32 idx = static_cast<u32>(cgltf_accessor_read_index(idxAcc, i));
                            part.Indices.push_back(vertexOffset + idx);
                        }
                    } else {
                        size_t vertCount = part.Vertices.size() - vertexOffset;
                        part.Indices.reserve(part.Indices.size() + vertCount);
                        for (size_t i = 0; i < vertCount; ++i) {
                            part.Indices.push_back(vertexOffset + static_cast<u32>(i));
                        }
                    }
                }

                if (glm::determinant(glm::mat3(transform))<0) {
                    for (size_t i=0;i+2<part.Indices.size();i+=3) std::swap(part.Indices[i+1],part.Indices[i+2]);
                }
                if (!part.AllNormals) part.Normals.clear();
                if (!part.HasUVs) part.UVs.clear();
                if (!part.Vertices.empty() && !part.Indices.empty()) {
                    rawParts.push_back(std::move(part));
                }
            }
        }

        if (rawParts.empty()) {
            for (size_t m = 0; m < data->meshes_count; ++m) {
                const auto& mesh = data->meshes[m];
                std::string partName = mesh.name ? mesh.name : ("Part_" + std::to_string(m + 1));
                RawPart part;
                part.Name = SanitizeFilename(partName);

                for (size_t p = 0; p < mesh.primitives_count; ++p) {
                    const auto& prim = mesh.primitives[p];
                    if (prim.type != cgltf_primitive_type_triangles) continue;

                    u32 vertexOffset = static_cast<u32>(part.Vertices.size());

                    for (size_t a = 0; a < prim.attributes_count; ++a) {
                        if (prim.attributes[a].type == cgltf_attribute_type_position) {
                            cgltf_accessor* acc = prim.attributes[a].data;
                            part.Vertices.reserve(part.Vertices.size() + acc->count);
                            for (size_t i = 0; i < acc->count; ++i) {
                                float pos[3] = { 0.0f, 0.0f, 0.0f };
                                cgltf_accessor_read_float(acc, i, pos, 3);
                                part.Vertices.push_back(glm::vec3(pos[0], pos[1], pos[2]));
                            }
                            break;
                        }
                    }

                    const cgltf_accessor* normals=nullptr;
                    const cgltf_accessor* uvs=nullptr;
                    for (size_t a=0;a<prim.attributes_count;++a) {
                        if (prim.attributes[a].type==cgltf_attribute_type_normal) normals=prim.attributes[a].data;
                        if (prim.attributes[a].type==cgltf_attribute_type_texcoord && prim.attributes[a].index==0) uvs=prim.attributes[a].data;
                    }
                    part.AllNormals&=normals!=nullptr; part.HasUVs|=uvs!=nullptr;
                    for (size_t i=0;i<part.Vertices.size()-vertexOffset;++i) {
                        float n[3]={0,1,0},uv[2]={0,0};
                        if (normals) cgltf_accessor_read_float(normals,i,n,3);
                        if (uvs) cgltf_accessor_read_float(uvs,i,uv,2);
                        auto transformedNormal=glm::vec3(n[0],n[1],n[2]);
                        part.Normals.push_back(glm::length(transformedNormal)>1e-6f?glm::normalize(transformedNormal):glm::vec3(0,1,0));
                        part.UVs.emplace_back(uv[0],uv[1]);
                    }

                    if (prim.indices) {
                        cgltf_accessor* idxAcc = prim.indices;
                        part.Indices.reserve(part.Indices.size() + idxAcc->count);
                        for (size_t i = 0; i < idxAcc->count; ++i) {
                            u32 idx = static_cast<u32>(cgltf_accessor_read_index(idxAcc, i));
                            part.Indices.push_back(vertexOffset + idx);
                        }
                    } else {
                        size_t vertCount = part.Vertices.size() - vertexOffset;
                        part.Indices.reserve(part.Indices.size() + vertCount);
                        for (size_t i = 0; i < vertCount; ++i) {
                            part.Indices.push_back(vertexOffset + static_cast<u32>(i));
                        }
                    }
                }

                if (!part.AllNormals) part.Normals.clear();
                if (!part.HasUVs) part.UVs.clear();
                if (!part.Vertices.empty() && !part.Indices.empty()) {
                    rawParts.push_back(std::move(part));
                }
            }
        }

        cgltf_free(data);

        if (rawParts.empty()) {
            KITE_WARN("AssetSerializer: glTF file '{0}' contains no triangle geometry", gltfPath.string());
            return false;
        }

        if (splitSubmeshes && rawParts.size() > 1) {
            std::unordered_map<std::string, int> nameCounts;
            glm::vec3 overallMin( 1e9f);
            glm::vec3 overallMax(-1e9f);
            std::vector<KiteSubmeshSource> submeshes;

            for (auto& raw : rawParts) {
                if (nameCounts[raw.Name]++ > 0) {
                    raw.Name += "_" + std::to_string(nameCounts[raw.Name]);
                }

                glm::vec3 partMin( 1e9f);
                glm::vec3 partMax(-1e9f);
                for (const auto& v : raw.Vertices) {
                    partMin = glm::min(partMin, v);
                    partMax = glm::max(partMax, v);
                    overallMin = glm::min(overallMin, v);
                    overallMax = glm::max(overallMax, v);
                }

                glm::vec3 partCenter = (partMin + partMax) * 0.5f;

                KiteSubmeshSource sub;
                sub.Name = raw.Name;
                sub.LocalTranslation = partCenter;
                sub.BoundingSize = partMax - partMin;
                sub.HalfExtent = glm::max(sub.BoundingSize * 0.5f, glm::vec3(0.02f));
                sub.PatternMode = patternMode;
                sub.TileScale = tileScale;
                sub.ColorPrimary = color1;
                sub.ColorSecondary = color2;
                sub.Vertices.reserve(raw.Vertices.size());
                for (const auto& v : raw.Vertices) {
                    sub.Vertices.push_back(v - partCenter);
                }
                sub.Normals=std::move(raw.Normals); sub.UVs=std::move(raw.UVs);
                sub.Indices = std::move(raw.Indices);
                submeshes.push_back(std::move(sub));
            }

            if (submeshes.size() > 1) {
                auto partsFolder = outKitePath.parent_path() / outKitePath.stem();
                std::error_code ec;
                std::filesystem::create_directories(partsFolder, ec);

                std::vector<KitePackagePart> packageParts;
                packageParts.reserve(submeshes.size());

                for (const auto& sub : submeshes) {
                    auto partKitePath = partsFolder / (sub.Name + ".kiteasset");
                    ExportMeshToKite(partKitePath, sub.Name, sub.Vertices, sub.Indices, sub.PatternMode, sub.TileScale, sub.ColorPrimary, sub.ColorSecondary,sub.Normals,sub.UVs);

                    KitePackagePart p;
                    p.Name = sub.Name;
                    p.RelativePath = (outKitePath.stem() / (sub.Name + ".kiteasset")).generic_string();
                    p.LocalTranslation = sub.LocalTranslation;
                    packageParts.push_back(p);
                }

                glm::vec3 totalSize = overallMax - overallMin;
                glm::vec3 totalHalf = glm::max(totalSize * 0.5f, glm::vec3(0.05f));
                return SavePackageManifest(outKitePath, outKitePath.stem().string(), packageParts, totalSize, totalHalf);
            }
        }

        std::vector<glm::vec3> allVertices,allNormals;
        std::vector<glm::vec2> allUVs;
        bool completeNormals=true,completeUVs=true;
        std::vector<u32> allIndices;
        for (const auto& part : rawParts) {
            u32 vOffset = static_cast<u32>(allVertices.size());
            allVertices.insert(allVertices.end(), part.Vertices.begin(), part.Vertices.end());
            completeNormals&=part.Normals.size()==part.Vertices.size(); completeUVs&=part.UVs.size()==part.Vertices.size();
            allNormals.insert(allNormals.end(),part.Normals.begin(),part.Normals.end());
            allUVs.insert(allUVs.end(),part.UVs.begin(),part.UVs.end());
            for (u32 idx : part.Indices) {
                allIndices.push_back(vOffset + idx);
            }
        }

        if (!completeNormals) allNormals.clear();
        if (!completeUVs) allUVs.clear();
        std::string modelName = gltfPath.stem().string();
        return ExportMeshToKite(outKitePath, modelName, allVertices, allIndices, patternMode, tileScale, color1, color2,allNormals,allUVs);
    }

    bool AssetSerializer::ConvertFBXToKite(const std::filesystem::path& fbxPath,
                                           const std::filesystem::path& outKitePath,
                                           bool splitSubmeshes,
                                           int patternMode,
                                           float tileScale,
                                           const glm::vec4& color1,
                                           const glm::vec4& color2) {
        ufbx_load_opts opts{};
        opts.target_axes = ufbx_axes_right_handed_y_up;
        opts.target_unit_meters = 1.0f;
        ufbx_error error;
        ufbx_scene* scene = ufbx_load_file(fbxPath.string().c_str(), &opts, &error);
        if (!scene) {
            KITE_ERROR("AssetSerializer: Failed to load FBX '{0}': {1}", fbxPath.string(), error.description.data);
            return false;
        }

        struct RawPart {
            std::string Name;
            std::vector<glm::vec3> Vertices,Normals;
            std::vector<glm::vec2> UVs;
            std::vector<u32> Indices;
        };
        std::vector<RawPart> rawParts;

        if (scene->nodes.count > 0) {
            for (size_t i = 0; i < scene->nodes.count; ++i) {
                ufbx_node* node = scene->nodes.data[i];
                if (!node || !node->mesh || node->mesh->num_triangles == 0) continue;

                ufbx_mesh* mesh = node->mesh;
                std::string partName = node->name.length > 0 ? SanitizeFilename(node->name.data)
                                     : (mesh->name.length > 0 ? SanitizeFilename(mesh->name.data) : "Part");

                RawPart part;
                part.Name = partName;
                ufbx_matrix normalMatrix{};
                normalMatrix=ufbx_matrix_for_normals(&node->geometry_to_world);
                const bool hasNormals = mesh->vertex_normal.exists;
                const bool hasUVs = mesh->vertex_uv.exists;
                const bool flipWinding = ufbx_matrix_determinant(&node->geometry_to_world) < 0;

                struct WeldedCornerKey {
                    uint32_t Px, Py, Pz;
                    uint32_t Nx, Ny, Nz;
                    uint32_t Ux, Uy;
                    bool operator==(const WeldedCornerKey& o) const = default;
                };
                struct WeldedCornerHash {
                    size_t operator()(const WeldedCornerKey& k) const noexcept {
                        uint64_t h = 14695981039346656037ull;
                        auto mix = [&](uint32_t v) {
                            h ^= static_cast<uint64_t>(v);
                            h *= 1099511628211ull;
                        };
                        mix(k.Px); mix(k.Py); mix(k.Pz);
                        mix(k.Nx); mix(k.Ny); mix(k.Nz);
                        mix(k.Ux); mix(k.Uy);
                        return static_cast<size_t>(h);
                    }
                };
                auto fbits = [](float v) -> uint32_t {
                    if (v == 0.0f) v = 0.0f; // normalize -0.0f
                    uint32_t u = 0u;
                    std::memcpy(&u, &v, sizeof(u));
                    return u;
                };
                std::unordered_map<WeldedCornerKey, u32, WeldedCornerHash> cornerRemap;
                cornerRemap.reserve(mesh->num_triangles * 2u);

                std::vector<uint32_t> triangleCorners(mesh->max_face_triangles*3);
                for (size_t f=0;f<mesh->faces.count;++f) {
                    size_t triangles=ufbx_triangulate_face(triangleCorners.data(),triangleCorners.size(),mesh,mesh->faces.data[f]);
                    for (size_t i=0;i<triangles*3;++i) {
                        auto corner=triangleCorners[i];
                        auto position=ufbx_get_vertex_vec3(&mesh->vertex_position,corner);
                        position=ufbx_transform_position(&node->geometry_to_world,position);
                        const glm::vec3 pos(float(position.x),float(position.y),float(position.z));
                        glm::vec3 nrm(0.0f, 1.0f, 0.0f);
                        if (hasNormals) {
                            auto normal=ufbx_get_vertex_vec3(&mesh->vertex_normal,corner);
                            normal=ufbx_transform_direction(&normalMatrix,normal);
                            if (flipWinding) { normal.x=-normal.x; normal.y=-normal.y; normal.z=-normal.z; }
                            auto n=glm::vec3(float(normal.x),float(normal.y),float(normal.z));
                            nrm = glm::length(n)>1e-6f?glm::normalize(n):glm::vec3(0,1,0);
                        }
                        glm::vec2 uv(0.0f, 0.0f);
                        if (hasUVs) {
                            auto u=ufbx_get_vertex_vec2(&mesh->vertex_uv,corner);
                            uv = glm::vec2(float(u.x),float(u.y));
                        }
                        const WeldedCornerKey key{
                            fbits(pos.x), fbits(pos.y), fbits(pos.z),
                            hasNormals ? fbits(nrm.x) : 0u, hasNormals ? fbits(nrm.y) : 0u, hasNormals ? fbits(nrm.z) : 0u,
                            hasUVs ? fbits(uv.x) : 0u, hasUVs ? fbits(uv.y) : 0u
                        };
                        auto [it, inserted] = cornerRemap.emplace(key, static_cast<u32>(part.Vertices.size()));
                        if (inserted) {
                            part.Vertices.push_back(pos);
                            if (hasNormals) part.Normals.push_back(nrm);
                            if (hasUVs) part.UVs.push_back(uv);
                        }
                        part.Indices.push_back(it->second);
                    }
                }

                if (ufbx_matrix_determinant(&node->geometry_to_world)<0) {
                    for (size_t i=0;i+2<part.Indices.size();i+=3) std::swap(part.Indices[i+1],part.Indices[i+2]);
                }
                if (!part.Vertices.empty() && !part.Indices.empty()) {
                    rawParts.push_back(std::move(part));
                }
            }
        }

        if (rawParts.empty()) {
            for (size_t m = 0; m < scene->meshes.count; ++m) {
                ufbx_mesh* mesh = scene->meshes.data[m];
                if (!mesh || mesh->num_triangles == 0) continue;

                std::string partName = mesh->name.length > 0 ? SanitizeFilename(mesh->name.data) : ("Part_" + std::to_string(m + 1));
                RawPart part;
                part.Name = partName;
                ufbx_matrix normalMatrix{};
                std::vector<uint32_t> triangleCorners(mesh->max_face_triangles*3);
                for (size_t f=0;f<mesh->faces.count;++f) {
                    size_t triangles=ufbx_triangulate_face(triangleCorners.data(),triangleCorners.size(),mesh,mesh->faces.data[f]);
                    for (size_t i=0;i<triangles*3;++i) {
                        auto corner=triangleCorners[i];
                        auto position=ufbx_get_vertex_vec3(&mesh->vertex_position,corner);
                        part.Vertices.emplace_back(float(position.x),float(position.y),float(position.z));
                        if (mesh->vertex_normal.exists) {
                            auto normal=ufbx_get_vertex_vec3(&mesh->vertex_normal,corner);
                            auto n=glm::vec3(float(normal.x),float(normal.y),float(normal.z));
                            part.Normals.push_back(glm::length(n)>1e-6f?glm::normalize(n):glm::vec3(0,1,0));
                        }
                        if (mesh->vertex_uv.exists) {
                            auto uv=ufbx_get_vertex_vec2(&mesh->vertex_uv,corner);
                            part.UVs.emplace_back(float(uv.x),float(uv.y));
                        }
                        part.Indices.push_back(static_cast<u32>(part.Indices.size()));
                    }
                }

                if (!part.Vertices.empty() && !part.Indices.empty()) {
                    rawParts.push_back(std::move(part));
                }
            }
        }

        ufbx_free_scene(scene);

        if (rawParts.empty()) {
            KITE_WARN("AssetSerializer: FBX file '{0}' contains no triangle geometry", fbxPath.string());
            return false;
        }

        if (splitSubmeshes && rawParts.size() > 1) {
            std::unordered_map<std::string, int> nameCounts;
            glm::vec3 overallMin( 1e9f);
            glm::vec3 overallMax(-1e9f);
            std::vector<KiteSubmeshSource> submeshes;

            for (auto& raw : rawParts) {
                if (nameCounts[raw.Name]++ > 0) {
                    raw.Name += "_" + std::to_string(nameCounts[raw.Name]);
                }

                glm::vec3 partMin( 1e9f);
                glm::vec3 partMax(-1e9f);
                for (const auto& v : raw.Vertices) {
                    partMin = glm::min(partMin, v);
                    partMax = glm::max(partMax, v);
                    overallMin = glm::min(overallMin, v);
                    overallMax = glm::max(overallMax, v);
                }

                glm::vec3 partCenter = (partMin + partMax) * 0.5f;

                KiteSubmeshSource sub;
                sub.Name = raw.Name;
                sub.LocalTranslation = partCenter;
                sub.BoundingSize = partMax - partMin;
                sub.HalfExtent = glm::max(sub.BoundingSize * 0.5f, glm::vec3(0.02f));
                sub.PatternMode = patternMode;
                sub.TileScale = tileScale;
                sub.ColorPrimary = color1;
                sub.ColorSecondary = color2;
                sub.Vertices.reserve(raw.Vertices.size());
                for (const auto& v : raw.Vertices) {
                    sub.Vertices.push_back(v - partCenter);
                }
                sub.Normals=std::move(raw.Normals); sub.UVs=std::move(raw.UVs);
                sub.Indices = std::move(raw.Indices);
                submeshes.push_back(std::move(sub));
            }

            if (submeshes.size() > 1) {
                auto partsFolder = outKitePath.parent_path() / outKitePath.stem();
                std::error_code ec;
                std::filesystem::create_directories(partsFolder, ec);

                std::vector<KitePackagePart> packageParts;
                packageParts.reserve(submeshes.size());

                for (const auto& sub : submeshes) {
                    auto partKitePath = partsFolder / (sub.Name + ".kiteasset");
                    ExportMeshToKite(partKitePath, sub.Name, sub.Vertices, sub.Indices, sub.PatternMode, sub.TileScale, sub.ColorPrimary, sub.ColorSecondary,sub.Normals,sub.UVs);

                    KitePackagePart p;
                    p.Name = sub.Name;
                    p.RelativePath = (outKitePath.stem() / (sub.Name + ".kiteasset")).generic_string();
                    p.LocalTranslation = sub.LocalTranslation;
                    packageParts.push_back(p);
                }

                glm::vec3 totalSize = overallMax - overallMin;
                glm::vec3 totalHalf = glm::max(totalSize * 0.5f, glm::vec3(0.05f));
                return SavePackageManifest(outKitePath, outKitePath.stem().string(), packageParts, totalSize, totalHalf);
            }
        }

        std::vector<glm::vec3> allVertices,allNormals;
        std::vector<glm::vec2> allUVs;
        bool completeNormals=true,completeUVs=true;
        std::vector<u32> allIndices;
        for (const auto& part : rawParts) {
            u32 vOffset = static_cast<u32>(allVertices.size());
            allVertices.insert(allVertices.end(), part.Vertices.begin(), part.Vertices.end());
            completeNormals&=part.Normals.size()==part.Vertices.size(); completeUVs&=part.UVs.size()==part.Vertices.size();
            allNormals.insert(allNormals.end(),part.Normals.begin(),part.Normals.end());
            allUVs.insert(allUVs.end(),part.UVs.begin(),part.UVs.end());
            for (u32 idx : part.Indices) {
                allIndices.push_back(vOffset + idx);
            }
        }

        if (!completeNormals) allNormals.clear();
        if (!completeUVs) allUVs.clear();
        std::string modelName = fbxPath.stem().string();
        return ExportMeshToKite(outKitePath, modelName, allVertices, allIndices, patternMode, tileScale, color1, color2,allNormals,allUVs);
    }

    bool AssetSerializer::AutoConvertModel(const std::filesystem::path& modelPath,
                                           const std::filesystem::path& outKitePath,
                                           bool splitSubmeshes,
                                           int patternMode,
                                           float tileScale,
                                           const glm::vec4& color1,
                                           const glm::vec4& color2) {
        std::string ext = modelPath.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });

        if (ext == ".obj") {
            return ConvertOBJToKite(modelPath, outKitePath, splitSubmeshes, patternMode, tileScale, color1, color2);
        }
        if (ext == ".gltf" || ext == ".glb") {
            return ConvertGLTFToKite(modelPath, outKitePath, splitSubmeshes, patternMode, tileScale, color1, color2);
        }
        if (ext == ".fbx") {
            return ConvertFBXToKite(modelPath, outKitePath, splitSubmeshes, patternMode, tileScale, color1, color2);
        }

        KITE_ERROR("AssetSerializer: Unsupported model format '{0}'", ext);
        return false;
    }

    AssetSerializer::AssetCompileResult AssetSerializer::CompileAssetDirectory(const std::filesystem::path& assetDirectory, bool forceRebakeAll) {
        AssetCompileResult result;
        if (!std::filesystem::exists(assetDirectory)) {
            KITE_WARN("AssetSerializer: Asset directory '{0}' does not exist", PathToUtf8(assetDirectory));
            return result;
        }

        std::error_code ec;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(assetDirectory, ec)) {
            if (ec) break;
            if (!entry.is_regular_file()) continue;

            auto path = entry.path();
            auto ext = path.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });

            if (ext == ".kite" || ext == ".kitemesh" ||
                (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(path)) == AssetKind::Mesh)) {
                // Check if package manifest
                std::ifstream testFile(path);
                const std::string header((std::istreambuf_iterator<char>(testFile)), {});
                const bool isPackage = header.starts_with("Package:") ||
                                       header.find("\nPackage:") != std::string::npos ||
                                       header.find("AssetType: ModelPackage") != std::string::npos;

                if (isPackage) {
                    auto pkg = LoadPackage(path);
                    if (pkg.Success) {
                        result.RecompiledCount++;
                    } else {
                        result.FailedCount++;
                    }
                } else {
                    std::filesystem::path cachePath = GetCachePathFor(path);
                    bool needRebake = forceRebakeAll;

                    if (!needRebake) {
                        if (!std::filesystem::exists(cachePath, ec)) {
                            needRebake = true;
                        } else {
                            auto textWriteTime = std::filesystem::last_write_time(path, ec);
                            auto cacheWriteTime = std::filesystem::last_write_time(cachePath, ec);
                            if (ec || textWriteTime > cacheWriteTime) {
                                needRebake = true;
                            }
                        }
                    }

                    if (needRebake) {
                        KiteMeshSource source;
                        if (LoadFromKiteText(path, source)) {
                            if (SaveToKiteBinary(cachePath, source)) {
                                result.RecompiledCount++;
                            } else {
                                result.FailedCount++;
                            }
                        } else {
                            result.FailedCount++;
                        }
                    } else {
                        result.UpToDateCount++;
                    }
                }
            }
        }

        KITE_INFO("AssetSerializer: Compilation scan completed for '{0}' (Recompiled: {1}, Up-to-date: {2}, Failed: {3})",
            PathToUtf8(assetDirectory), result.RecompiledCount, result.UpToDateCount, result.FailedCount);

        return result;
    }

    bool AssetSerializer::ConvertKiteToOBJ(const std::filesystem::path& kitePath,
                                           const std::filesystem::path& outObjPath) {
        if (!std::filesystem::exists(kitePath)) {
            KITE_ERROR("AssetSerializer: Cannot export to OBJ, file does not exist: '{0}'", kitePath.string());
            return false;
        }

        std::filesystem::path targetObjPath = outObjPath.empty()
            ? (kitePath.parent_path() / (kitePath.stem().string() + ".obj"))
            : outObjPath;
        std::filesystem::path targetMtlPath = targetObjPath.parent_path() / (targetObjPath.stem().string() + ".mtl");

        std::string ext = kitePath.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);

        KiteLoadedPackage pkg;
        if (ext == ".kitebin") {
            KiteMeshSource source;
            if (!LoadFromKiteBinary(kitePath, source)) {
                KITE_ERROR("AssetSerializer: Failed to read binary cache '{0}'", kitePath.string());
                return false;
            }
            pkg.Name = source.Name;
            pkg.BoundingSize = source.BoundingSize;
            pkg.HalfExtent = source.HalfExtent;
            pkg.IsPackage = false;
            pkg.Success = true;

            KitePackagePart part;
            part.Name = source.Name;
            part.RelativePath = kitePath.filename().string();
            part.LoadedMesh.SourceData = source;
            part.LoadedMesh.Success = true;
            pkg.Parts.push_back(part);
        } else {
            pkg = LoadPackage(kitePath);
            if (!pkg.Success || pkg.Parts.empty()) {
                KITE_ERROR("AssetSerializer: Failed to load .kite package or mesh '{0}'", kitePath.string());
                return false;
            }
        }

        // Export Wavefront Material Library (.mtl)
        std::ofstream mtlFile(targetMtlPath);
        if (mtlFile.is_open()) {
            mtlFile << "# Wavefront MTL Material Library generated by KiteEngine\n";
            mtlFile << "# Source: " << kitePath.filename().string() << "\n\n";
            mtlFile << std::fixed << std::setprecision(4);

            for (size_t pIdx = 0; pIdx < pkg.Parts.size(); ++pIdx) {
                const auto& part = pkg.Parts[pIdx];
                const auto& src = part.LoadedMesh.SourceData;
                std::string safePartName = SanitizeFilename(part.Name.empty() ? ("Part_" + std::to_string(pIdx)) : part.Name);
                std::string matName = "Material_" + safePartName;

                mtlFile << "newmtl " << matName << "\n";
                mtlFile << "Ns 32.0000\n";
                mtlFile << "Ka 0.2000 0.2000 0.2000\n";
                mtlFile << "Kd " << src.ColorPrimary.r << " " << src.ColorPrimary.g << " " << src.ColorPrimary.b << "\n";
                mtlFile << "Ks 0.5000 0.5000 0.5000\n";
                mtlFile << "d " << src.ColorPrimary.a << "\n";
                mtlFile << "illum 2\n\n";
            }
            mtlFile.close();
        }

        // Export Wavefront OBJ (.obj)
        std::ofstream objFile(targetObjPath);
        if (!objFile.is_open()) {
            KITE_ERROR("AssetSerializer: Failed to create OBJ file: '{0}'", targetObjPath.string());
            return false;
        }

        objFile << "# Wavefront OBJ exported by KiteEngine\n";
        objFile << "# Model: " << pkg.Name << "\n";
        objFile << "# Source: " << kitePath.filename().string() << "\n";
        objFile << "mtllib " << targetMtlPath.filename().string() << "\n\n";
        objFile << std::fixed << std::setprecision(6);

        u32 globalVertexOffset = 0;
        size_t totalExportedFaces = 0;
        size_t totalExportedVerts = 0;

        for (size_t pIdx = 0; pIdx < pkg.Parts.size(); ++pIdx) {
            const auto& part = pkg.Parts[pIdx];
            const auto& src = part.LoadedMesh.SourceData;

            if (src.Vertices.empty() || src.Indices.empty()) {
                continue;
            }

            std::string safePartName = SanitizeFilename(part.Name.empty() ? ("Part_" + std::to_string(pIdx)) : part.Name);
            std::string matName = "Material_" + safePartName;

            glm::mat4 partTransform(1.0f);
            if (pkg.IsPackage) {
                partTransform = glm::translate(glm::mat4(1.0f), part.LocalTranslation)
                              * glm::mat4_cast(part.LocalRotation)
                              * glm::scale(glm::mat4(1.0f), part.LocalScale);
            }

            std::vector<glm::vec3> transformedVerts;
            transformedVerts.reserve(src.Vertices.size());
            for (const auto& v : src.Vertices) {
                transformedVerts.push_back(glm::vec3(partTransform * glm::vec4(v, 1.0f)));
            }

            // Compute smooth per-vertex normals
            std::vector<glm::vec3> normals(transformedVerts.size(), glm::vec3(0.0f));
            for (size_t i = 0; i + 2 < src.Indices.size(); i += 3) {
                u32 i0 = src.Indices[i];
                u32 i1 = src.Indices[i + 1];
                u32 i2 = src.Indices[i + 2];
                if (i0 < transformedVerts.size() && i1 < transformedVerts.size() && i2 < transformedVerts.size()) {
                    glm::vec3 e1 = transformedVerts[i1] - transformedVerts[i0];
                    glm::vec3 e2 = transformedVerts[i2] - transformedVerts[i0];
                    glm::vec3 fn = glm::cross(e1, e2);
                    normals[i0] += fn;
                    normals[i1] += fn;
                    normals[i2] += fn;
                }
            }
            for (auto& n : normals) {
                float len = glm::length(n);
                if (len > 1e-6f) n /= len;
                else n = glm::vec3(0.0f, 1.0f, 0.0f);
            }

            objFile << "o " << safePartName << "\n";
            objFile << "g " << safePartName << "\n";
            objFile << "usemtl " << matName << "\n";
            objFile << "s 1\n";

            // Positions
            for (const auto& v : transformedVerts) {
                objFile << "v " << v.x << " " << v.y << " " << v.z << "\n";
            }

            // Normals
            for (const auto& n : normals) {
                objFile << "vn " << n.x << " " << n.y << " " << n.z << "\n";
            }

            // Faces (1-based indices in Wavefront OBJ format)
            for (size_t i = 0; i + 2 < src.Indices.size(); i += 3) {
                u32 i0 = src.Indices[i] + globalVertexOffset + 1;
                u32 i1 = src.Indices[i + 1] + globalVertexOffset + 1;
                u32 i2 = src.Indices[i + 2] + globalVertexOffset + 1;
                objFile << "f " << i0 << "//" << i0 << " " << i1 << "//" << i1 << " " << i2 << "//" << i2 << "\n";
            }
            objFile << "\n";

            globalVertexOffset += static_cast<u32>(transformedVerts.size());
            totalExportedVerts += transformedVerts.size();
            totalExportedFaces += src.Indices.size() / 3;
        }

        objFile.close();

        KITE_INFO("AssetSerializer: Exported '{0}' to Wavefront OBJ '{1}' ({2} parts, {3} vertices, {4} faces)",
            kitePath.filename().string(), targetObjPath.filename().string(), pkg.Parts.size(), totalExportedVerts, totalExportedFaces);

        return totalExportedVerts > 0;
    }

    bool AssetSerializer::ConvertKitePackagePartsToOBJ(const std::filesystem::path& manifestPath,
                                                       const std::filesystem::path& outDir) {
        if (!std::filesystem::exists(manifestPath)) return false;
        auto pkg = LoadPackage(manifestPath);
        if (!pkg.Success || pkg.Parts.empty()) return false;

        std::filesystem::path targetDir = outDir.empty()
            ? (manifestPath.parent_path() / (manifestPath.stem().string() + "_obj_parts"))
            : outDir;
        std::error_code ec;
        std::filesystem::create_directories(targetDir, ec);

        size_t exportedCount = 0;
        for (size_t i = 0; i < pkg.Parts.size(); ++i) {
            const auto& part = pkg.Parts[i];
            const auto& src = part.LoadedMesh.SourceData;
            if (src.Vertices.empty() || src.Indices.empty()) continue;

            std::string safeName = SanitizeFilename(part.Name.empty() ? ("Part_" + std::to_string(i)) : part.Name);
            auto outPartObj = targetDir / (safeName + ".obj");
            auto outPartMtl = targetDir / (safeName + ".mtl");

            std::ofstream mtl(outPartMtl);
            if (mtl.is_open()) {
                mtl << "# Wavefront MTL Material Library generated by KiteEngine\n";
                mtl << std::fixed << std::setprecision(4);
                mtl << "newmtl Material_" << safeName << "\n";
                mtl << "Ns 32.0000\n";
                mtl << "Ka 0.2000 0.2000 0.2000\n";
                mtl << "Kd " << src.ColorPrimary.r << " " << src.ColorPrimary.g << " " << src.ColorPrimary.b << "\n";
                mtl << "Ks 0.5000 0.5000 0.5000\n";
                mtl << "d " << src.ColorPrimary.a << "\n";
                mtl << "illum 2\n";
                mtl.close();
            }

            std::ofstream obj(outPartObj);
            if (obj.is_open()) {
                obj << "# Wavefront OBJ exported by KiteEngine\n";
                obj << "mtllib " << outPartMtl.filename().string() << "\n\n";
                obj << "o " << safeName << "\n";
                obj << "g " << safeName << "\n";
                obj << "usemtl Material_" << safeName << "\n";
                obj << "s 1\n";
                obj << std::fixed << std::setprecision(6);

                // Compute normals
                std::vector<glm::vec3> normals(src.Vertices.size(), glm::vec3(0.0f));
                for (size_t f = 0; f + 2 < src.Indices.size(); f += 3) {
                    u32 i0 = src.Indices[f];
                    u32 i1 = src.Indices[f + 1];
                    u32 i2 = src.Indices[f + 2];
                    if (i0 < src.Vertices.size() && i1 < src.Vertices.size() && i2 < src.Vertices.size()) {
                        glm::vec3 fn = glm::cross(src.Vertices[i1] - src.Vertices[i0],
                                                  src.Vertices[i2] - src.Vertices[i0]);
                        normals[i0] += fn;
                        normals[i1] += fn;
                        normals[i2] += fn;
                    }
                }
                for (auto& n : normals) {
                    float len = glm::length(n);
                    if (len > 1e-6f) n /= len;
                    else n = glm::vec3(0.0f, 1.0f, 0.0f);
                }

                for (const auto& v : src.Vertices) {
                    obj << "v " << v.x << " " << v.y << " " << v.z << "\n";
                }
                for (const auto& n : normals) {
                    obj << "vn " << n.x << " " << n.y << " " << n.z << "\n";
                }
                for (size_t f = 0; f + 2 < src.Indices.size(); f += 3) {
                    u32 i0 = src.Indices[f] + 1;
                    u32 i1 = src.Indices[f + 1] + 1;
                    u32 i2 = src.Indices[f + 2] + 1;
                    obj << "f " << i0 << "//" << i0 << " " << i1 << "//" << i1 << " " << i2 << "//" << i2 << "\n";
                }
                obj.close();
                exportedCount++;
            }
        }

        KITE_INFO("AssetSerializer: Exported {0} separate subparts to directory '{1}'", exportedCount, targetDir.string());
        return exportedCount > 0;
    }

    namespace {
        std::string ToLowerASCII(std::string_view sv) {
            std::string out(sv);
            for (char& c : out) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        }

        const char* CombineModeToDSLString(PhysicsMaterialCombineMode mode) {
            switch (mode) {
                case PhysicsMaterialCombineMode::Average:  return "Average";
                case PhysicsMaterialCombineMode::Min:      return "Min";
                case PhysicsMaterialCombineMode::Max:      return "Max";
                case PhysicsMaterialCombineMode::Multiply: return "Multiply";
                default:                                   return "Average";
            }
        }

        bool TryParseCombineMode(std::string_view text, PhysicsMaterialCombineMode& outMode) {
            const std::string lower = ToLowerASCII(Trim(std::string(text)));
            if (lower == "average" || lower == "0") {
                outMode = PhysicsMaterialCombineMode::Average;
                return true;
            }
            if (lower == "min" || lower == "minimum" || lower == "1") {
                outMode = PhysicsMaterialCombineMode::Min;
                return true;
            }
            if (lower == "max" || lower == "maximum" || lower == "2") {
                outMode = PhysicsMaterialCombineMode::Max;
                return true;
            }
            if (lower == "multiply" || lower == "mul" || lower == "3") {
                outMode = PhysicsMaterialCombineMode::Multiply;
                return true;
            }
            return false;
        }

        bool ApplyPhysicsMaterialProperty(const std::string& keyLower,
                                          const AssetProperty* prop,
                                          std::string_view rawFallback,
                                          KitePhysicsMaterialAsset& outMaterial) {
            auto asString = [&]() -> std::string {
                return prop ? prop->AsString() : Trim(std::string(rawFallback));
            };
            auto asFloat = [&](float def) -> float {
                if (prop) return prop->AsFloat(def);
                try { return std::stof(Trim(std::string(rawFallback))); } catch (...) { return def; }
            };

            if (keyLower == "name") {
                const std::string val = asString();
                if (!val.empty()) outMaterial.Name = val;
                return true;
            }
            if (keyLower == "friction") {
                const float v = asFloat(outMaterial.Friction);
                if (std::isfinite(v)) {
                    outMaterial.Friction = std::max(0.0f, v);
                    return true;
                }
                return false;
            }
            if (keyLower == "restitution") {
                const float v = asFloat(outMaterial.Restitution);
                if (std::isfinite(v)) {
                    outMaterial.Restitution = std::clamp(v, 0.0f, 1.0f);
                    return true;
                }
                return false;
            }
            if (keyLower == "density") {
                const float v = asFloat(outMaterial.Density);
                if (std::isfinite(v) && v > 0.0f) {
                    outMaterial.Density = v;
                    return true;
                }
                return false;
            }
            if (keyLower == "surfacetag" || keyLower == "surface_tag") {
                const std::string val = asString();
                outMaterial.SurfaceTag = val.empty() ? "Default" : val;
                return true;
            }
            if (keyLower == "frictioncombine" || keyLower == "friction_combine") {
                return TryParseCombineMode(asString(), outMaterial.FrictionCombine);
            }
            if (keyLower == "restitutioncombine" || keyLower == "restitution_combine") {
                return TryParseCombineMode(asString(), outMaterial.RestitutionCombine);
            }
            return false;
        }
    } // namespace

    std::string AssetSerializer::SerializePhysicsMaterial(const KitePhysicsMaterialAsset& material) {
        auto root = std::make_shared<AssetBlock>();
        root->Type = "PhysicsMaterial";
        root->SetString("name", material.Name.empty() ? "PhysicsMaterial" : material.Name);
        root->SetFloat("friction", std::max(0.0f, std::isfinite(material.Friction) ? material.Friction : 0.5f));
        root->SetFloat("restitution", std::clamp(std::isfinite(material.Restitution) ? material.Restitution : 0.0f, 0.0f, 1.0f));
        root->SetFloat("density", (std::isfinite(material.Density) && material.Density > 0.0f) ? material.Density : 1000.0f);
        root->SetString("surfaceTag", material.SurfaceTag.empty() ? "Default" : material.SurfaceTag);
        root->SetString("frictionCombine", CombineModeToDSLString(material.FrictionCombine));
        root->SetString("restitutionCombine", CombineModeToDSLString(material.RestitutionCombine));

        AssetDocument doc;
        doc.Kind = AssetKind::PhysicsMaterial;
        doc.Root = root;
        return AssetDSL::SerializeDocument(doc);
    }

    bool AssetSerializer::DeserializePhysicsMaterial(std::string_view source,
                                                     KitePhysicsMaterialAsset& outMaterial,
                                                     std::string* outError) {
        const AssetKind peeked = AssetDSL::PeekAssetKind(source);
        if (peeked != AssetKind::Unknown && peeked != AssetKind::PhysicsMaterial) {
            if (outError) {
                *outError = "AssetSerializer::DeserializePhysicsMaterial encountered unexpected AssetKind";
            }
            return false;
        }

        AssetDocument doc;
        std::string parseError;
        if (AssetDSL::ParseSource(source, doc, &parseError)) {
            if (doc.Kind != AssetKind::PhysicsMaterial || !doc.Root) {
                if (outError) {
                    *outError = "AssetSerializer::DeserializePhysicsMaterial expected PhysicsMaterial DSL root";
                }
                return false;
            }
            for (const auto& prop : doc.Root->Properties) {
                ApplyPhysicsMaterialProperty(ToLowerASCII(prop.Key), &prop, {}, outMaterial);
            }
            if (outMaterial.SurfaceTag.empty()) {
                outMaterial.SurfaceTag = "Default";
            }
            return true;
        }

        // Fallback for legacy indentation-based .physmat assets (no braces).
        std::istringstream fin{ std::string(source) };
        std::string line;
        bool sawHeader = false;
        bool foundKey = false;
        while (std::getline(fin, line)) {
            const std::string trimmed = Trim(line);
            if (trimmed.empty() || trimmed[0] == '#' || trimmed.rfind("//", 0) == 0) continue;
            if (ToLowerASCII(trimmed) == "physicsmaterial:") {
                sawHeader = true;
                continue;
            }
            const size_t colonPos = trimmed.find(':');
            if (colonPos == std::string::npos) continue;
            const std::string keyLower = ToLowerASCII(Trim(trimmed.substr(0, colonPos)));
            std::string val = Trim(trimmed.substr(colonPos + 1));
            if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
                val = val.substr(1, val.size() - 2);
            }
            if (ApplyPhysicsMaterialProperty(keyLower, nullptr, val, outMaterial)) {
                foundKey = true;
            }
        }
        if (sawHeader || foundKey) {
            if (outMaterial.SurfaceTag.empty()) {
                outMaterial.SurfaceTag = "Default";
            }
            return foundKey;
        }

        if (outError) {
            *outError = parseError.empty() ? "Failed to parse PhysicsMaterial asset" : parseError;
        }
        return false;
    }

    bool AssetSerializer::SavePhysicsMaterial(const std::filesystem::path& path,
                                              const KitePhysicsMaterialAsset& material,
                                              std::string* outError) {
        const std::string serialized = SerializePhysicsMaterial(material);
        if (!FileSystem::WriteTextFile(path, serialized)) {
            if (outError) {
                *outError = "Failed to write PhysicsMaterial file: " + PathToUtf8(path);
            }
            return false;
        }
        return true;
    }

    bool AssetSerializer::LoadPhysicsMaterial(const std::filesystem::path& path,
                                              KitePhysicsMaterialAsset& outMaterial,
                                              std::string* outError) {
        std::filesystem::path actualPath = path;
        if (!FileSystem::Exists(actualPath) && actualPath.extension() == ".physmat") {
            actualPath.replace_extension(".kiteasset");
        }
        const std::string content = FileSystem::ReadTextFile(actualPath);
        if (content.empty()) {
            if (outError) {
                *outError = "PhysicsMaterial file not found or empty: " + PathToUtf8(actualPath);
            }
            return false;
        }
        outMaterial.Name = PathToUtf8(actualPath.stem());
        return DeserializePhysicsMaterial(content, outMaterial, outError);
    }

    namespace {
        std::string RagdollShapeToDSLString(RagdollBoneShapeKind kind) {
            switch (kind) {
                case RagdollBoneShapeKind::Box:     return "Box";
                case RagdollBoneShapeKind::Sphere:  return "Sphere";
                case RagdollBoneShapeKind::Capsule:
                default:                            return "Capsule";
            }
        }

        RagdollBoneShapeKind RagdollShapeFromDSLString(std::string_view str) {
            const std::string lower = ToLowerASCII(str);
            if (lower == "box") return RagdollBoneShapeKind::Box;
            if (lower == "sphere") return RagdollBoneShapeKind::Sphere;
            return RagdollBoneShapeKind::Capsule;
        }
    }

    std::string AssetSerializer::SerializePhysicsRagdoll(const KitePhysicsRagdollAsset& ragdoll) {
        auto root = std::make_shared<AssetBlock>();
        root->Type = "PhysicsRagdoll";
        root->SetString("name", ragdoll.Name.empty() ? "PhysicsRagdoll" : ragdoll.Name);
        if (!ragdoll.SkeletonPath.empty()) {
            root->SetString("skeleton", ragdoll.SkeletonPath);
        }
        root->SetFloat("linearDamping", std::max(0.0f, std::isfinite(ragdoll.LinearDamping) ? ragdoll.LinearDamping : 0.08f));
        root->SetFloat("angularDamping", std::max(0.0f, std::isfinite(ragdoll.AngularDamping) ? ragdoll.AngularDamping : 0.12f));

        for (const auto& bone : ragdoll.Bones) {
            if (bone.BoneName.empty()) continue;
            auto bBlock = std::make_shared<AssetBlock>();
            bBlock->Type = "Bone";
            bBlock->SetString("name", bone.BoneName);
            if (!bone.ParentBoneName.empty()) {
                bBlock->SetString("parent", bone.ParentBoneName);
            }
            bBlock->SetString("shape", RagdollShapeToDSLString(bone.Shape));
            bBlock->SetVec3("halfExtents", bone.HalfExtents);
            bBlock->SetFloat("radius", bone.Radius);
            bBlock->SetFloat("halfHeight", bone.HalfHeight);
            bBlock->SetVec3("localOffset", bone.LocalOffset);
            bBlock->SetVec4("localRotation", glm::vec4(bone.LocalRotation.x, bone.LocalRotation.y, bone.LocalRotation.z, bone.LocalRotation.w));
            bBlock->SetFloat("mass", bone.Mass);
            bBlock->SetFloat("friction", bone.Friction);
            bBlock->SetFloat("restitution", bone.Restitution);
            if (!bone.SurfaceTag.empty()) bBlock->SetString("surfaceTag", bone.SurfaceTag);
            if (!bone.PhysicsMaterialPath.empty()) bBlock->SetString("physicsMaterial", bone.PhysicsMaterialPath);
            bBlock->SetFloat("twistMinDeg", bone.TwistMinDeg);
            bBlock->SetFloat("twistMaxDeg", bone.TwistMaxDeg);
            bBlock->SetFloat("normalHalfConeDeg", bone.NormalHalfConeDeg);
            bBlock->SetFloat("planeHalfConeDeg", bone.PlaneHalfConeDeg);
            bBlock->SetVec3("twistAxis", bone.ConstraintTwistAxis);
            bBlock->SetVec3("planeAxis", bone.ConstraintPlaneAxis);
            root->Children.push_back(std::move(bBlock));
        }

        AssetDocument doc;
        doc.Kind = AssetKind::PhysicsRagdoll;
        doc.Root = root;
        return AssetDSL::SerializeDocument(doc);
    }

    bool AssetSerializer::DeserializePhysicsRagdoll(std::string_view source,
                                                    KitePhysicsRagdollAsset& outRagdoll,
                                                    std::string* outError) {
        AssetDocument doc;
        std::string parseError;
        if (!AssetDSL::ParseSource(source, doc, &parseError) || doc.Kind != AssetKind::PhysicsRagdoll || !doc.Root) {
            if (outError) {
                *outError = parseError.empty() ? "AssetSerializer::DeserializePhysicsRagdoll expected PhysicsRagdoll DSL root" : parseError;
            }
            return false;
        }

        outRagdoll = {};
        outRagdoll.Name = doc.Root->GetString("name", outRagdoll.Name);
        outRagdoll.SkeletonPath = doc.Root->GetString("skeleton", "");
        outRagdoll.LinearDamping = std::max(0.0f, doc.Root->GetFloat("linearDamping", outRagdoll.LinearDamping));
        outRagdoll.AngularDamping = std::max(0.0f, doc.Root->GetFloat("angularDamping", outRagdoll.AngularDamping));

        for (const auto& child : doc.Root->Children) {
            if (!child || ToLowerASCII(child->Type) != "bone") continue;
            KitePhysicsRagdollBoneAsset b{};
            b.BoneName = child->GetString("name", "");
            if (b.BoneName.empty()) continue;
            b.ParentBoneName = child->GetString("parent", "");
            b.Shape = RagdollShapeFromDSLString(child->GetString("shape", "Capsule"));
            b.HalfExtents = glm::max(child->GetVec3("halfExtents", b.HalfExtents), glm::vec3(0.01f));
            b.Radius = std::max(0.01f, child->GetFloat("radius", b.Radius));
            b.HalfHeight = std::max(0.01f, child->GetFloat("halfHeight", b.HalfHeight));
            b.LocalOffset = child->GetVec3("localOffset", b.LocalOffset);
            const glm::vec4 rotXYZW = child->GetVec4("localRotation", glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
            glm::quat q(rotXYZW.w, rotXYZW.x, rotXYZW.y, rotXYZW.z);
            const float lenSq = glm::dot(q, q);
            b.LocalRotation = (std::isfinite(lenSq) && lenSq > 1e-8f) ? glm::normalize(q) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            b.Mass = std::max(0.05f, child->GetFloat("mass", b.Mass));
            b.Friction = std::max(0.0f, child->GetFloat("friction", b.Friction));
            b.Restitution = std::clamp(child->GetFloat("restitution", b.Restitution), 0.0f, 1.0f);
            b.SurfaceTag = child->GetString("surfaceTag", "Default");
            b.PhysicsMaterialPath = child->GetString("physicsMaterial", "");
            b.TwistMinDeg = child->GetFloat("twistMinDeg", b.TwistMinDeg);
            b.TwistMaxDeg = std::max(b.TwistMinDeg, child->GetFloat("twistMaxDeg", b.TwistMaxDeg));
            b.NormalHalfConeDeg = std::clamp(child->GetFloat("normalHalfConeDeg", b.NormalHalfConeDeg), 0.0f, 180.0f);
            b.PlaneHalfConeDeg = std::clamp(child->GetFloat("planeHalfConeDeg", b.PlaneHalfConeDeg), 0.0f, 180.0f);
            b.ConstraintTwistAxis = child->GetVec3("twistAxis", b.ConstraintTwistAxis);
            b.ConstraintPlaneAxis = child->GetVec3("planeAxis", b.ConstraintPlaneAxis);
            outRagdoll.Bones.push_back(std::move(b));
        }

        return true;
    }

    bool AssetSerializer::SavePhysicsRagdoll(const std::filesystem::path& path,
                                             const KitePhysicsRagdollAsset& ragdoll,
                                             std::string* outError) {
        const std::string serialized = SerializePhysicsRagdoll(ragdoll);
        if (!FileSystem::WriteTextFile(path, serialized)) {
            if (outError) {
                *outError = "Failed to write PhysicsRagdoll file: " + PathToUtf8(path);
            }
            return false;
        }
        return true;
    }

    bool AssetSerializer::LoadPhysicsRagdoll(const std::filesystem::path& path,
                                             KitePhysicsRagdollAsset& outRagdoll,
                                             std::string* outError) {
        const std::string content = FileSystem::ReadTextFile(path);
        if (content.empty()) {
            if (outError) {
                *outError = "PhysicsRagdoll file not found or empty: " + PathToUtf8(path);
            }
            return false;
        }
        outRagdoll.Name = PathToUtf8(path.stem());
        return DeserializePhysicsRagdoll(content, outRagdoll, outError);
    }

}
