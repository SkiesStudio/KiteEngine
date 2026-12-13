#include <Kite/AssetLinter.hpp>
#include <set>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/ColorGradingLUT.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/IESProfile.hpp>
#include <Kite/MaterialFunction.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/NavigationGeometryAdapter.hpp>
#include <Kite/Navigation/NavMeshSerializer.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/FoliageCooker.hpp>
#include <Kite/FoliageSpeciesAsset.hpp>
#include <Kite/SplineCooker.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/TextureDescriptor.hpp>
#include <Kite/WorldPartition.hpp>
#include <Kite/WorldPartitionContainer.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/VirtualShadowMapData.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <sstream>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace Kite::Detail {
    void ValidateNaniteLandscapeAndSplatAssets(
        const CookSnapshot& snapshot,
        const CookGraph& graph,
        const ProjectCookProfileConfig& profile,
        bool isShippingProfile,
        std::vector<CookGraphDiagnostic>& outDiagnostics);
    void ValidateM38AnimationAssets(
        const CookSnapshot& snapshot,
        const CookGraph& graph,
        bool isShippingProfile,
        std::vector<CookGraphDiagnostic>& outDiagnostics);
    void ValidateM39VFXAssets(
        const CookSnapshot& snapshot,
        const CookGraph& graph,
        bool isShippingProfile,
        std::vector<CookGraphDiagnostic>& outDiagnostics);
    void ValidateM46AtmosphereAssets(
        const CookSnapshot& snapshot,
        const CookGraph& graph,
        bool isShippingProfile,
        std::vector<CookGraphDiagnostic>& outDiagnostics);
    void ValidateM47RayTracingAssets(
        const CookSnapshot& snapshot,
        const CookGraph& graph,
        const AssetLintOptions& options,
        bool isShippingProfile,
        std::vector<CookGraphDiagnostic>& outDiagnostics);
    void ValidateM48WaterAssets(
        const CookSnapshot& snapshot,
        const CookGraph& graph,
        const AssetLintOptions& options,
        bool isShippingProfile,
        std::vector<CookGraphDiagnostic>& outDiagnostics);
    void ValidateM49TerrainClipmapAssets(
        const CookSnapshot& snapshot,
        const CookGraph& graph,
        const AssetLintOptions& options,
        bool isShippingProfile,
        std::vector<CookGraphDiagnostic>& outDiagnostics);
    bool ValidateWorldSource(const std::string&,const std::string&,std::set<uint64_t>&,std::vector<CookGraphDiagnostic>&);
    void ValidateWorldShaders(const AssetLintOptions&,std::vector<CookGraphDiagnostic>&);
    void ValidateM51MaterialAssets(
        const CookSnapshot& snapshot,
        const CookGraph& graph,
        const AssetLintOptions& options,
        bool isShippingProfile,
        std::vector<CookGraphDiagnostic>& outDiagnostics);
}

namespace Kite {

    namespace {

        std::string ToLowerAscii(std::string_view sv) {
            std::string out(sv);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        std::string NormalizeLookupKey(std::string_view raw) {
            std::string s(raw);
            for (char& ch : s) {
                if (ch == '\\') ch = '/';
            }
            while (s.rfind("./", 0) == 0) s.erase(0, 2);
            while (!s.empty() && s.front() == '/') s.erase(0, 1);
            s = ToLowerAscii(s);
            if (s.rfind("assets/", 0) == 0) s.erase(0, 7);
            return s;
        }

        bool IsImageExtension(const std::string& extLower) {
            return extLower == ".png" || extLower == ".jpg" || extLower == ".jpeg" ||
                   extLower == ".tga" || extLower == ".bmp" || extLower == ".hdr" ||
                   extLower == ".psd" || extLower == ".gif" || extLower == ".pic";
        }

        bool IsValidDescriptorType(const std::string& type) {
            const std::string lower = ToLowerAscii(type);
            return lower == "color" || lower == "normalmap" || lower == "data" || lower == "cubemaphdr";
        }

        bool IsValidDescriptorCompression(const std::string& comp) {
            if (comp.empty()) return true;
            const std::string lower = ToLowerAscii(comp);
            return lower == "bc1" || lower == "bc3" || lower == "bc4" || lower == "bc5" ||
                   lower == "bc7" || lower == "rgba8" || lower == "rgba16f" ||
                   lower == "none" || lower == "uncompressed" || lower == "auto";
        }

        std::string EscapeJsonString(std::string_view s) {
            std::string out;
            out.reserve(s.size() + 8);
            for (unsigned char c : s) {
                switch (c) {
                    case '"':  out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (c < 0x20) {
                            char buf[8];
                            snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                            out += buf;
                        } else {
                            out += static_cast<char>(c);
                        }
                        break;
                }
            }
            return out;
        }

        const std::vector<std::string>& FindProvenance(const CookGraph& graph,
                                                       const std::string& normKey,
                                                       const std::vector<std::string>& fallback) {
            auto it = graph.ProvenanceByAsset.find(normKey);
            if (it != graph.ProvenanceByAsset.end() && !it->second.empty()) {
                return it->second;
            }
            return fallback;
        }

        std::string TrimCopy(std::string_view sv) {
            const size_t first = sv.find_first_not_of(" \t\r\n");
            if (first == std::string_view::npos) return {};
            const size_t last = sv.find_last_not_of(" \t\r\n");
            return std::string(sv.substr(first, last - first + 1));
        }

        std::string StripQuotesCopy(std::string_view sv) {
            std::string s = TrimCopy(sv);
            if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
                return s.substr(1, s.size() - 2);
            }
            return s;
        }

        bool IsVirtualPhysicsRef(const std::string& ref) {
            return ref.rfind("builtin://", 0) == 0 ||
                   ref.rfind("inline:", 0) == 0 ||
                   ref.rfind("package:", 0) == 0 ||
                   ref.rfind("rt://", 0) == 0;
        }

        bool TryNormalizePhysicsAssetPath(const std::string& raw,
                                          const std::filesystem::path& ownerDirRel,
                                          std::string& outNormKey) {
            outNormKey.clear();
            std::string clean = StripQuotesCopy(raw);
            if (clean.empty() || IsVirtualPhysicsRef(clean)) return false;
            for (char& c : clean) {
                if (c == '\\') c = '/';
            }
            if (clean.rfind("assets/", 0) == 0 || clean.rfind("Assets/", 0) == 0) {
                clean.erase(0, 7);
            }
            std::filesystem::path combined = (!ownerDirRel.empty() && clean.find('/') == std::string::npos)
                ? (ownerDirRel / PathFromUtf8(clean))
                : PathFromUtf8(clean);
            combined = combined.lexically_normal();
            std::string norm = ToLowerAscii(PathToUtf8(combined));
            for (char& c : norm) {
                if (c == '\\') c = '/';
            }
            while (norm.rfind("./", 0) == 0) norm.erase(0, 2);
            while (!norm.empty() && norm.front() == '/') norm.erase(0, 1);
            outNormKey = std::move(norm);
            return !outNormKey.empty();
        }

        bool TryParseFloatStrict(std::string_view raw, float& outVal) {
            std::string s = StripQuotesCopy(raw);
            if (s.empty()) return false;
            try {
                size_t consumed = 0;
                const float v = std::stof(s, &consumed);
                if (consumed != s.size()) return false;
                outVal = v;
                return std::isfinite(v);
            } catch (...) {
                return false;
            }
        }

        bool TryParseVecFloatsStrict(std::string_view raw, size_t expectedCount, float* outVals) {
            std::string s = StripQuotesCopy(raw);
            if (s.size() >= 2 && s.front() == '[' && s.back() == ']') {
                s = s.substr(1, s.size() - 2);
            }
            for (char& ch : s) {
                if (ch == ',') ch = ' ';
            }
            std::stringstream ss(s);
            std::string item;
            size_t count = 0;
            bool allFinite = true;
            while (ss >> item) {
                if (count >= expectedCount) return false;
                float v = 0.0f;
                if (!TryParseFloatStrict(item, v)) {
                    allFinite = false;
                }
                outVals[count++] = v;
            }
            return count == expectedCount && allFinite;
        }

        bool TryParseU64Strict(std::string_view raw, uint64_t& outVal) {
            std::string s = StripQuotesCopy(raw);
            if (s.empty() || s[0] == '-') return false;
            try {
                size_t consumed = 0;
                const uint64_t v = std::stoull(s, &consumed);
                if (consumed != s.size()) return false;
                outVal = v;
                return true;
            } catch (...) {
                return false;
            }
        }

        bool MatchKeySuffix(std::string_view key, std::string_view suffix, std::string& outPrefix) {
            if (key == suffix) {
                outPrefix.clear();
                return true;
            }
            if (key.size() > suffix.size() + 1) {
                const size_t sepPos = key.size() - suffix.size() - 1;
                const char sep = key[sepPos];
                if ((sep == '.' || sep == '_') &&
                    key.compare(sepPos + 1, suffix.size(), suffix) == 0) {
                    outPrefix = std::string(key.substr(0, sepPos));
                    return true;
                }
            }
            return false;
        }

        bool IsJointComponentName(std::string_view name) {
            return name == "FixedJoint3D" || name == "HingeJoint3D" ||
                   name == "SliderJoint3D" || name == "DistanceJoint3D" ||
                   name == "ConeTwistJoint3D" || name == "SixDOFJoint3D";
        }

        struct LintColliderShapeData {
            std::string FieldPrefix = "CollisionShape3D";
            std::string ShapeType = "Box";
            bool HasHalfExtent = false;
            glm::vec3 HalfExtent{ 0.5f };
            bool HasRadius = false;
            float Radius = 0.5f;
            bool HasHalfHeight = false;
            float HalfHeight = 0.5f;
            bool HasDensity = false;
            float Density = 1000.0f;
            bool HasFriction = false;
            float Friction = 0.5f;
            bool HasRestitution = false;
            float Restitution = 0.0f;
            std::vector<std::pair<std::string, std::string>> BadNumericFields;
            std::string PhysicsMaterialPath;
            uint64_t PhysicsMaterialAsset = 0;
            bool HasBadMaterialAsset = false;
        };

        struct LintJointData {
            std::string ComponentName;
            uint64_t ConnectedEntityUUID = 0;
            bool HasBadConnectedUUID = false;
        };

        struct LintPhysicsHolder {
            std::string SourcePath;
            std::filesystem::path SourceDirRel;
            std::string NodeLabel;
            uint64_t SelfUUID = 0;
            uint64_t ParentUUID = 0;
            bool EditorOnly = false;
            bool HasRigidBody = false;
            std::string MotionType = "Dynamic";
            bool HasMotionType = false;
            bool IsDynamicLegacy = true;
            bool AutoMassFromDensity = false;
            bool HasMass = false;
            float Mass = 1.0f;
            bool HasLinearDamping = false;
            float LinearDamping = 0.05f;
            bool HasAngularDamping = false;
            float AngularDamping = 0.05f;
            std::vector<std::pair<std::string, std::string>> BadBodyNumericFields;
            bool HasNonFiniteTransform = false;
            std::string BadTransformField;
            glm::vec3 TransformScale{ 1.0f };
            std::string MeshRef;
            std::vector<LintColliderShapeData> Shapes;
            std::vector<LintJointData> Joints;
            std::vector<std::string> Provenance;
        };

        bool LoadMeshSourceForLint(const std::filesystem::path& meshPath, KiteMeshSource& outMesh) {
            std::string ext = ToLowerAscii(PathToUtf8(meshPath.extension()));
            if (ext == ".kitebin") {
                return AssetSerializer::LoadFromKiteBinary(meshPath, outMesh) && !outMesh.Vertices.empty();
            }
            if (AssetSerializer::LoadFromKiteText(meshPath, outMesh) && !outMesh.Vertices.empty()) {
                return true;
            }
            const auto pkg = AssetSerializer::LoadPackage(meshPath);
            if (pkg.Success && !pkg.Parts.empty()) {
                outMesh = {};
                for (const auto& part : pkg.Parts) {
                    const auto& src = part.LoadedMesh.SourceData;
                    const uint32_t baseV = static_cast<uint32_t>(outMesh.Vertices.size());
                    for (const glm::vec3& v : src.Vertices) {
                        outMesh.Vertices.push_back(part.LocalTranslation + part.LocalRotation * (v * part.LocalScale));
                    }
                    for (const uint32_t idx : src.Indices) {
                        outMesh.Indices.push_back(baseV + idx);
                    }
                }
                if (!outMesh.Vertices.empty()) return true;
            }
            return false;
        }

        uint32_t CountValidTrianglesForLint(const KiteMeshSource& mesh) {
            if (mesh.Vertices.size() < 3 || mesh.Indices.size() < 3) return 0u;
            uint32_t validTris = 0u;
            for (size_t i = 0; i + 2 < mesh.Indices.size(); i += 3) {
                const uint32_t i0 = mesh.Indices[i];
                const uint32_t i1 = mesh.Indices[i + 1];
                const uint32_t i2 = mesh.Indices[i + 2];
                if (i0 >= mesh.Vertices.size() || i1 >= mesh.Vertices.size() || i2 >= mesh.Vertices.size()) continue;
                if (i0 == i1 || i1 == i2 || i0 == i2) continue;
                const glm::vec3& v0 = mesh.Vertices[i0];
                const glm::vec3& v1 = mesh.Vertices[i1];
                const glm::vec3& v2 = mesh.Vertices[i2];
                auto finiteV = [](const glm::vec3& v) {
                    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
                };
                if (!finiteV(v0) || !finiteV(v1) || !finiteV(v2)) continue;
                if (glm::length(glm::cross(v1 - v0, v2 - v0)) > 1e-8f) {
                    ++validTris;
                }
            }
            return validTris;
        }

        bool HasValidConvexHullGeometryForLint(const KiteMeshSource& mesh) {
            std::vector<glm::vec3> distinct;
            glm::vec3 minB(1e30f), maxB(-1e30f);
            for (const glm::vec3& v : mesh.Vertices) {
                if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) continue;
                bool dup = false;
                for (const glm::vec3& existing : distinct) {
                    const glm::vec3 d = v - existing;
                    if (glm::dot(d, d) <= 1e-10f) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    distinct.push_back(v);
                    minB = glm::min(minB, v);
                    maxB = glm::max(maxB, v);
                    if (distinct.size() >= 4u) {
                        const glm::vec3 ext = maxB - minB;
                        if (std::max({ ext.x, ext.y, ext.z }) > 1e-5f) {
                            return true;
                        }
                    }
                }
            }
            return false;
        }

        void ParseColliderLineKV(const std::string& key,
                                 const std::string& val,
                                 LintColliderShapeData& shape) {
            if (key == "ShapeType") {
                shape.ShapeType = val;
            } else if (key == "HalfExtent") {
                shape.HasHalfExtent = true;
                float v[3]{};
                if (!TryParseVecFloatsStrict(val, 3, v)) {
                    shape.BadNumericFields.emplace_back("HalfExtent", val);
                } else {
                    shape.HalfExtent = { v[0], v[1], v[2] };
                }
            } else if (key == "Offset") {
                float v[3]{};
                if (!TryParseVecFloatsStrict(val, 3, v)) {
                    shape.BadNumericFields.emplace_back("Offset", val);
                }
            } else if (key == "Rotation") {
                float v[4]{};
                if (!TryParseVecFloatsStrict(val, 4, v)) {
                    shape.BadNumericFields.emplace_back("Rotation", val);
                }
            } else if (key == "Radius") {
                shape.HasRadius = true;
                if (!TryParseFloatStrict(val, shape.Radius)) {
                    shape.BadNumericFields.emplace_back("Radius", val);
                }
            } else if (key == "HalfHeight") {
                shape.HasHalfHeight = true;
                if (!TryParseFloatStrict(val, shape.HalfHeight)) {
                    shape.BadNumericFields.emplace_back("HalfHeight", val);
                }
            } else if (key == "Density") {
                shape.HasDensity = true;
                if (!TryParseFloatStrict(val, shape.Density)) {
                    shape.BadNumericFields.emplace_back("Density", val);
                }
            } else if (key == "Friction") {
                shape.HasFriction = true;
                if (!TryParseFloatStrict(val, shape.Friction)) {
                    shape.BadNumericFields.emplace_back("Friction", val);
                }
            } else if (key == "Restitution") {
                shape.HasRestitution = true;
                if (!TryParseFloatStrict(val, shape.Restitution)) {
                    shape.BadNumericFields.emplace_back("Restitution", val);
                }
            } else if (key == "PhysicsMaterialPath") {
                shape.PhysicsMaterialPath = val;
            } else if (key == "PhysicsMaterialAsset") {
                uint64_t id = 0;
                if (!TryParseU64Strict(val, id)) {
                    shape.HasBadMaterialAsset = true;
                } else {
                    shape.PhysicsMaterialAsset = id;
                }
            }
        }

        void ValidatePhysicsHolders(const std::vector<LintPhysicsHolder>& holders,
                                    const CookSnapshot& snapshot,
                                    const std::unordered_set<uint64_t>& validNonEditorUUIDs,
                                    std::vector<CookGraphDiagnostic>& outDiagnostics) {
            std::unordered_map<uint64_t, const LintPhysicsHolder*> byUUID;
            for (const auto& h : holders) {
                if (h.SelfUUID != 0) {
                    byUUID[h.SelfUUID] = &h;
                }
            }

            auto resolveOwningRigidBody = [&](const LintPhysicsHolder& holder) -> const LintPhysicsHolder* {
                if (holder.HasRigidBody) return &holder;
                uint64_t curParent = holder.ParentUUID;
                std::unordered_set<uint64_t> visited;
                while (curParent != 0 && visited.insert(curParent).second) {
                    const auto it = byUUID.find(curParent);
                    if (it == byUUID.end()) break;
                    if (it->second->HasRigidBody) return it->second;
                    curParent = it->second->ParentUUID;
                }
                return nullptr;
            };

            auto checkMaterialAsset = [&](const std::filesystem::path& ownerDirRel,
                                          const std::string& sourcePath,
                                          const std::string& fieldPrefix,
                                          const std::string& matPath,
                                          uint64_t matUUID,
                                          bool badUuidToken,
                                          const std::vector<std::string>& prov) {
                if (!matPath.empty()) {
                    if (IsVirtualPhysicsRef(matPath)) return;
                    std::string normKey;
                    const CookSnapshotFile* matFile = nullptr;
                    if (TryNormalizePhysicsAssetPath(matPath, ownerDirRel, normKey)) {
                        if (const auto it = snapshot.FileIndexByKey.find(normKey); it != snapshot.FileIndexByKey.end()) {
                            matFile = &snapshot.Files[it->second];
                        } else {
                            std::string directKey;
                            if (TryNormalizePhysicsAssetPath(matPath, {}, directKey)) {
                                if (const auto it2 = snapshot.FileIndexByKey.find(directKey); it2 != snapshot.FileIndexByKey.end()) {
                                    matFile = &snapshot.Files[it2->second];
                                }
                            }
                        }
                    }
                    if (!matFile) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning, "P003",
                            sourcePath, fieldPrefix + ".PhysicsMaterialPath", matPath,
                            "Referenced PhysicsMaterial '" + matPath + "' could not be resolved; runtime defaults will be used",
                            prov
                        });
                        return;
                    }
                    PhysicsMaterial parsedMat;
                    const std::string matText = FileSystem::ReadTextFile(matFile->AbsolutePath);
                    if (matText.empty() || !PhysicsMaterial::Deserialize(matText, parsedMat) ||
                        !std::isfinite(parsedMat.Friction) || parsedMat.Friction < 0.0f ||
                        !std::isfinite(parsedMat.Restitution) || parsedMat.Restitution < 0.0f || parsedMat.Restitution > 1.0f ||
                        !std::isfinite(parsedMat.Density) || parsedMat.Density <= 0.0f) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning, "P003",
                            sourcePath, fieldPrefix + ".PhysicsMaterialPath", matPath,
                            "PhysicsMaterial '" + matPath + "' is invalid or contains out-of-range physical properties",
                            prov
                        });
                    }
                    return;
                }
                if (badUuidToken) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning, "P003",
                        sourcePath, fieldPrefix + ".PhysicsMaterialAsset", "",
                        "Malformed PhysicsMaterialAsset UUID",
                        prov
                    });
                    return;
                }
                if (matUUID != 0) {
                    const auto it = snapshot.FileIndexByUUID.find(matUUID);
                    if (it == snapshot.FileIndexByUUID.end()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning, "P003",
                            sourcePath, fieldPrefix + ".PhysicsMaterialAsset", std::to_string(matUUID),
                            "PhysicsMaterialAsset UUID " + std::to_string(matUUID) + " could not be resolved in project",
                            prov
                        });
                        return;
                    }
                    PhysicsMaterial parsedMat;
                    const std::string matText = FileSystem::ReadTextFile(snapshot.Files[it->second].AbsolutePath);
                    if (matText.empty() || !PhysicsMaterial::Deserialize(matText, parsedMat) ||
                        !std::isfinite(parsedMat.Friction) || parsedMat.Friction < 0.0f ||
                        !std::isfinite(parsedMat.Restitution) || parsedMat.Restitution < 0.0f || parsedMat.Restitution > 1.0f ||
                        !std::isfinite(parsedMat.Density) || parsedMat.Density <= 0.0f) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning, "P003",
                            sourcePath, fieldPrefix + ".PhysicsMaterialAsset", std::to_string(matUUID),
                            "PhysicsMaterialAsset '" + snapshot.Files[it->second].RelativePath + "' is invalid",
                            prov
                        });
                    }
                }
            };

            for (const auto& holder : holders) {
                if (holder.EditorOnly) continue;

                const LintPhysicsHolder* owningRb = resolveOwningRigidBody(holder);
                const bool rbIsStatic = (owningRb != nullptr) &&
                    (ToLowerAscii(owningRb->MotionType) == "static" ||
                     (!owningRb->HasMotionType && !owningRb->IsDynamicLegacy));

                if (holder.HasNonFiniteTransform) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "P002",
                        holder.SourcePath, holder.NodeLabel + ".TransformComponent." + holder.BadTransformField,
                        holder.BadTransformField,
                        "Entity with physics components has non-finite transform values",
                        holder.Provenance
                    });
                }
                if (holder.HasRigidBody || !holder.Shapes.empty()) {
                    if (!std::isfinite(holder.TransformScale.x) || !std::isfinite(holder.TransformScale.y) ||
                        !std::isfinite(holder.TransformScale.z) ||
                        std::abs(holder.TransformScale.x) <= 1e-6f ||
                        std::abs(holder.TransformScale.y) <= 1e-6f ||
                        std::abs(holder.TransformScale.z) <= 1e-6f) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, holder.NodeLabel + ".TransformComponent.Scale", "",
                            "Degenerate zero or non-finite transform scale on physics entity",
                            holder.Provenance
                        });
                    }
                }

                if (holder.HasRigidBody) {
                    for (const auto& [fieldName, badVal] : holder.BadBodyNumericFields) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, holder.NodeLabel + ".RigidBody3D." + fieldName, badVal,
                            "Non-finite or invalid numeric value '" + badVal + "' on RigidBody3D." + fieldName,
                            holder.Provenance
                        });
                    }
                    const std::string mtLower = ToLowerAscii(holder.MotionType);
                    const bool selfIsStatic = (mtLower == "static") || (!holder.HasMotionType && !holder.IsDynamicLegacy);
                    if (!selfIsStatic && !holder.AutoMassFromDensity && holder.HasMass &&
                        (!std::isfinite(holder.Mass) || holder.Mass <= 0.0f)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, holder.NodeLabel + ".RigidBody3D.Mass", std::to_string(holder.Mass),
                            "Dynamic/Kinematic RigidBody3D requires positive finite Mass when AutoMassFromDensity is false",
                            holder.Provenance
                        });
                    }
                    if ((holder.HasLinearDamping && holder.LinearDamping < 0.0f) ||
                        (holder.HasAngularDamping && holder.AngularDamping < 0.0f)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, holder.NodeLabel + ".RigidBody3D.Damping", "",
                            "RigidBody3D damping values must be >= 0",
                            holder.Provenance
                        });
                    }
                }

                for (const auto& shape : holder.Shapes) {
                    const std::string stLower = ToLowerAscii(shape.ShapeType);
                    const std::string fullPrefix = holder.NodeLabel + "." + shape.FieldPrefix;

                    // P001: MeshShape on Dynamic / Kinematic RigidBody3D
                    if (stLower == "mesh" && owningRb != nullptr && !rbIsStatic) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P001",
                            holder.SourcePath, fullPrefix + ".ShapeType", "Mesh",
                            "Mesh collider is forbidden on Dynamic/Kinematic RigidBody3D (Static motion only)",
                            holder.Provenance
                        });
                    }

                    // P002: Non-finite or degenerate collider dimensions
                    for (const auto& [fieldName, badVal] : shape.BadNumericFields) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, fullPrefix + "." + fieldName, badVal,
                            "Non-finite or invalid numeric value '" + badVal + "' on collider property " + fieldName,
                            holder.Provenance
                        });
                    }
                    if (stLower == "box" && shape.HasHalfExtent &&
                        (shape.HalfExtent.x <= 0.0f || shape.HalfExtent.y <= 0.0f || shape.HalfExtent.z <= 0.0f)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, fullPrefix + ".HalfExtent", "",
                            "Box collider HalfExtent components must be strictly > 0",
                            holder.Provenance
                        });
                    } else if (stLower == "sphere" && shape.HasRadius && shape.Radius <= 0.0f) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, fullPrefix + ".Radius", std::to_string(shape.Radius),
                            "Sphere collider Radius must be strictly > 0",
                            holder.Provenance
                        });
                    } else if ((stLower == "capsule" || stLower == "cylinder" || stLower == "cone") &&
                               ((shape.HasRadius && shape.Radius <= 0.0f) ||
                                (shape.HasHalfHeight && shape.HalfHeight <= 0.0f))) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, fullPrefix, "",
                            shape.ShapeType + " collider Radius and HalfHeight must be strictly > 0",
                            holder.Provenance
                        });
                    } else if (stLower == "plane" && shape.HasHalfExtent && shape.HalfExtent.x <= 0.0f) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, fullPrefix + ".HalfExtent", "",
                            "Plane collider HalfExtent.x must be strictly > 0",
                            holder.Provenance
                        });
                    }
                    if (shape.HasDensity && shape.Density <= 0.0f) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, fullPrefix + ".Density", std::to_string(shape.Density),
                            "Collider Density must be strictly > 0",
                            holder.Provenance
                        });
                    }
                    if (shape.HasFriction && shape.Friction < 0.0f) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, fullPrefix + ".Friction", std::to_string(shape.Friction),
                            "Collider Friction must be >= 0",
                            holder.Provenance
                        });
                    }
                    if (shape.HasRestitution && (shape.Restitution < 0.0f || shape.Restitution > 1.0f)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "P002",
                            holder.SourcePath, fullPrefix + ".Restitution", std::to_string(shape.Restitution),
                            "Collider Restitution must be in [0, 1]",
                            holder.Provenance
                        });
                    }

                    // P003: Missing or invalid PhysicsMaterial
                    checkMaterialAsset(holder.SourceDirRel, holder.SourcePath, fullPrefix,
                                       shape.PhysicsMaterialPath, shape.PhysicsMaterialAsset,
                                       shape.HasBadMaterialAsset, holder.Provenance);

                    // P005: Degenerate triangle/vertex data on Mesh / ConvexHull colliders
                    if ((stLower == "mesh" || stLower == "convexhull") && !holder.MeshRef.empty()) {
                        std::string normMeshKey;
                        const CookSnapshotFile* meshFile = nullptr;
                        if (TryNormalizePhysicsAssetPath(holder.MeshRef, holder.SourceDirRel, normMeshKey)) {
                            if (const auto it = snapshot.FileIndexByKey.find(normMeshKey); it != snapshot.FileIndexByKey.end()) {
                                meshFile = &snapshot.Files[it->second];
                            } else {
                                std::string directMeshKey;
                                if (TryNormalizePhysicsAssetPath(holder.MeshRef, {}, directMeshKey)) {
                                    if (const auto it2 = snapshot.FileIndexByKey.find(directMeshKey); it2 != snapshot.FileIndexByKey.end()) {
                                        meshFile = &snapshot.Files[it2->second];
                                    }
                                }
                            }
                        }
                        if (meshFile) {
                            const std::string mExt = ToLowerAscii(PathToUtf8(meshFile->AbsolutePath.extension()));
                            const bool isLintableMesh =
                                (mExt == ".kitebin" ||
                                 (mExt == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(meshFile->AbsolutePath)) == AssetKind::Mesh));
                            if (isLintableMesh) {
                                KiteMeshSource meshSrc;
                                if (!LoadMeshSourceForLint(meshFile->AbsolutePath, meshSrc)) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Warning, "P005",
                                        holder.SourcePath, fullPrefix + ".MeshInstance3D", holder.MeshRef,
                                        "Physics collider mesh '" + holder.MeshRef + "' could not be parsed for collision validation",
                                        holder.Provenance
                                    });
                                } else if (stLower == "mesh" && CountValidTrianglesForLint(meshSrc) == 0u) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Warning, "P005",
                                        holder.SourcePath, fullPrefix + ".MeshInstance3D", holder.MeshRef,
                                        "Mesh collider source '" + holder.MeshRef + "' contains zero valid non-degenerate triangles",
                                        holder.Provenance
                                    });
                                } else if (stLower == "convexhull" && !HasValidConvexHullGeometryForLint(meshSrc)) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Warning, "P005",
                                        holder.SourcePath, fullPrefix + ".MeshInstance3D", holder.MeshRef,
                                        "ConvexHull collider source '" + holder.MeshRef + "' lacks 4 valid distinct vertices",
                                        holder.Provenance
                                    });
                                }
                            }
                        }
                    }
                }

                // P004: Joint missing target / EditorOnly target / self-reference
                for (const auto& joint : holder.Joints) {
                    const std::string fieldPath = holder.NodeLabel + "." + joint.ComponentName + ".ConnectedEntityUUID";
                    if (joint.HasBadConnectedUUID) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning, "P004",
                            holder.SourcePath, fieldPath, "",
                            "Joint ConnectedEntityUUID is malformed",
                            holder.Provenance
                        });
                    } else if (joint.ConnectedEntityUUID != 0) {
                        if (holder.SelfUUID != 0 && joint.ConnectedEntityUUID == holder.SelfUUID) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Warning, "P004",
                                holder.SourcePath, fieldPath, std::to_string(joint.ConnectedEntityUUID),
                                "Joint ConnectedEntityUUID references itself",
                                holder.Provenance
                            });
                        } else if (!validNonEditorUUIDs.contains(joint.ConnectedEntityUUID)) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Warning, "P004",
                                holder.SourcePath, fieldPath, std::to_string(joint.ConnectedEntityUUID),
                                "Joint ConnectedEntityUUID target " + std::to_string(joint.ConnectedEntityUUID) +
                                    " is missing or marked EditorOnly",
                                holder.Provenance
                            });
                        }
                    }
                }
            }
        }

        void ValidatePhysicsAssets(const CookSnapshot& snapshot,
                                   const CookGraph& graph,
                                   std::vector<CookGraphDiagnostic>& outDiagnostics) {
            for (const auto& relPath : graph.ReachableRuntimeAssets) {
                const std::string normKey = NormalizeLookupKey(relPath);
                const auto idxIt = snapshot.FileIndexByKey.find(normKey);
                if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;

                const CookSnapshotFile& file = snapshot.Files[idxIt->second];
                const std::string extLower = ToLowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension()));
                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();
                const std::vector<std::string> fallbackProv = { file.RelativePath };
                const std::vector<std::string>& prov = FindProvenance(graph, normKey, fallbackProv);

                if (extLower == ".kitescene") {
                    const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                    SceneData sceneData;
                    sceneData.SetPassiveOnlyDocument(true);
                    if (!SceneDataDocument::Deserialize(text, sceneData)) continue;

                    auto& registry = sceneData.GetRegistry();
                    std::unordered_map<uint64_t, bool> directEditorOnly;
                    std::unordered_map<uint64_t, uint64_t> parentMap;

                    for (auto entHandle : registry.view<IDComponent>()) {
                        const uint64_t eid = static_cast<uint64_t>(registry.get<IDComponent>(entHandle).ID);
                        if (registry.all_of<HierarchyComponent>(entHandle)) {
                            const auto p = registry.get<HierarchyComponent>(entHandle).Parent;
                            if (p != entt::null && registry.valid(p) && registry.all_of<IDComponent>(p)) {
                                parentMap[eid] = static_cast<uint64_t>(registry.get<IDComponent>(p).ID);
                            }
                        }
                        Entity ent{ entHandle, &sceneData };
                        bool ed = false;
                        if (const auto* passive = sceneData.GetPassiveSections(ent)) {
                            for (const auto& sec : *passive) {
                                if (sec.SectionName == "EntityStateComponent") {
                                    for (const auto& line : sec.Lines) {
                                        std::string k, v;
                                        if (CodecYaml::TrySplitKeyValue(line, k, v) && TrimCopy(k) == "EditorOnly") {
                                            const std::string clean = ToLowerAscii(StripQuotesCopy(v));
                                            ed = (clean == "true" || clean == "1");
                                        }
                                    }
                                }
                            }
                        }
                        directEditorOnly[eid] = ed;
                    }

                    std::unordered_map<uint64_t, bool> effectiveEdOnly;
                    std::function<bool(uint64_t, int)> isEdOnly = [&](uint64_t eid, int depth) -> bool {
                        if (const auto it = effectiveEdOnly.find(eid); it != effectiveEdOnly.end()) return it->second;
                        if (depth > 256) return directEditorOnly[eid];
                        bool res = directEditorOnly[eid];
                        if (!res) {
                            if (const auto pIt = parentMap.find(eid); pIt != parentMap.end() && pIt->second != 0) {
                                res = isEdOnly(pIt->second, depth + 1);
                            }
                        }
                        effectiveEdOnly[eid] = res;
                        return res;
                    };

                    std::unordered_set<uint64_t> validNonEditorUUIDs;
                    std::vector<LintPhysicsHolder> holders;

                    for (auto entHandle : registry.view<IDComponent>()) {
                        Entity ent{ entHandle, &sceneData };
                        const uint64_t eid = static_cast<uint64_t>(ent.GetUUID());
                        const bool edOnly = isEdOnly(eid, 0);
                        if (!edOnly && eid != 0) validNonEditorUUIDs.insert(eid);

                        LintPhysicsHolder holder;
                        holder.SourcePath = file.RelativePath;
                        holder.SourceDirRel = dirRel;
                        holder.NodeLabel = "Entity[" + std::to_string(eid) + "]";
                        holder.SelfUUID = eid;
                        if (const auto pIt = parentMap.find(eid); pIt != parentMap.end()) holder.ParentUUID = pIt->second;
                        holder.EditorOnly = edOnly;
                        holder.Provenance = prov;
                        if (registry.all_of<TransformComponent>(entHandle)) {
                            const auto& tc = registry.get<TransformComponent>(entHandle);
                            if (!std::isfinite(tc.Translation.x) || !std::isfinite(tc.Translation.y) || !std::isfinite(tc.Translation.z)) {
                                holder.HasNonFiniteTransform = true;
                                holder.BadTransformField = "Translation";
                            } else if (!std::isfinite(tc.Rotation.w) || !std::isfinite(tc.Rotation.x) ||
                                       !std::isfinite(tc.Rotation.y) || !std::isfinite(tc.Rotation.z)) {
                                holder.HasNonFiniteTransform = true;
                                holder.BadTransformField = "Rotation";
                            }
                            holder.TransformScale = tc.Scale;
                        }

                        const auto* passive = sceneData.GetPassiveSections(ent);
                        if (!passive) {
                            holders.push_back(std::move(holder));
                            continue;
                        }

                        for (const auto& sec : *passive) {
                            if (sec.SectionName == "TransformComponent") {
                                for (const auto& line : sec.Lines) {
                                    std::string k, v;
                                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                    if (k == "Scale") {
                                        float sv[3]{ 1.0f, 1.0f, 1.0f };
                                        if (!TryParseVecFloatsStrict(v, 3, sv)) {
                                            holder.HasNonFiniteTransform = true;
                                            holder.BadTransformField = "Scale";
                                        } else {
                                            holder.TransformScale = { sv[0], sv[1], sv[2] };
                                        }
                                    } else if (k == "Translation") {
                                        float tv[3]{};
                                        if (!TryParseVecFloatsStrict(v, 3, tv)) {
                                            holder.HasNonFiniteTransform = true;
                                            holder.BadTransformField = "Translation";
                                        }
                                    } else if (k == "Rotation") {
                                        float qv[4]{};
                                        if (!TryParseVecFloatsStrict(v, 4, qv)) {
                                            holder.HasNonFiniteTransform = true;
                                            holder.BadTransformField = "Rotation";
                                        }
                                    }
                                }
                            } else if (sec.SectionName == "MeshInstance3D") {
                                for (const auto& line : sec.Lines) {
                                    std::string k, v;
                                    if (CodecYaml::TrySplitKeyValue(line, k, v) &&
                                        (k == "AssetPath" || k == "MeshPath") && !StripQuotesCopy(v).empty()) {
                                        holder.MeshRef = StripQuotesCopy(v);
                                    }
                                }
                            } else if (sec.SectionName == "RigidBody3D") {
                                holder.HasRigidBody = true;
                                for (const auto& line : sec.Lines) {
                                    std::string k, v;
                                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                    v = StripQuotesCopy(v);
                                    if (k == "MotionType") {
                                        holder.MotionType = v;
                                        holder.HasMotionType = true;
                                    } else if (k == "IsDynamic") {
                                        const std::string lowerV = ToLowerAscii(v);
                                        holder.IsDynamicLegacy = (lowerV == "true" || lowerV == "1");
                                    } else if (k == "AutoMassFromDensity") {
                                        const std::string lowerV = ToLowerAscii(v);
                                        holder.AutoMassFromDensity = (lowerV == "true" || lowerV == "1");
                                    } else if (k == "Mass") {
                                        holder.HasMass = true;
                                        if (!TryParseFloatStrict(v, holder.Mass)) {
                                            holder.BadBodyNumericFields.emplace_back("Mass", v);
                                        }
                                    } else if (k == "LinearDamping") {
                                        holder.HasLinearDamping = true;
                                        if (!TryParseFloatStrict(v, holder.LinearDamping)) {
                                            holder.BadBodyNumericFields.emplace_back("LinearDamping", v);
                                        }
                                    } else if (k == "AngularDamping") {
                                        holder.HasAngularDamping = true;
                                        if (!TryParseFloatStrict(v, holder.AngularDamping)) {
                                            holder.BadBodyNumericFields.emplace_back("AngularDamping", v);
                                        }
                                    } else if (k == "GravityFactor" || k == "MaxLinearVelocity" || k == "MaxAngularVelocity") {
                                        float fv = 0.0f;
                                        if (!TryParseFloatStrict(v, fv)) {
                                            holder.BadBodyNumericFields.emplace_back(k, v);
                                        }
                                    } else if (k == "CenterOfMassOffset") {
                                        float vv[3]{};
                                        if (!TryParseVecFloatsStrict(v, 3, vv)) {
                                            holder.BadBodyNumericFields.emplace_back(k, v);
                                        }
                                    }
                                }
                            } else if (sec.SectionName == "CollisionShape3D" || sec.SectionName == "CollisionShape") {
                                LintColliderShapeData cs;
                                cs.FieldPrefix = sec.SectionName;
                                for (const auto& line : sec.Lines) {
                                    std::string k, v;
                                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                    ParseColliderLineKV(k, StripQuotesCopy(v), cs);
                                }
                                holder.Shapes.push_back(std::move(cs));
                            } else if (sec.SectionName == "CompoundCollider3D") {
                                std::map<std::string, LintColliderShapeData> subShapes;
                                for (const auto& line : sec.Lines) {
                                    std::string k, v;
                                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                    v = StripQuotesCopy(v);
                                    const size_t sep = k.find_last_of("._");
                                    if (sep == std::string::npos) continue;
                                    const std::string pfx = k.substr(0, sep);
                                    const std::string field = k.substr(sep + 1);
                                    auto& sub = subShapes[pfx];
                                    sub.FieldPrefix = "CompoundCollider3D." + pfx;
                                    ParseColliderLineKV(field, v, sub);
                                }
                                for (auto& [pfx, sub] : subShapes) {
                                    (void)pfx;
                                    holder.Shapes.push_back(std::move(sub));
                                }
                            } else if (IsJointComponentName(sec.SectionName)) {
                                LintJointData joint;
                                joint.ComponentName = sec.SectionName;
                                for (const auto& line : sec.Lines) {
                                    std::string k, v;
                                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                    if (k == "ConnectedEntityUUID") {
                                        if (!TryParseU64Strict(v, joint.ConnectedEntityUUID)) {
                                            joint.HasBadConnectedUUID = true;
                                        }
                                    }
                                }
                                holder.Joints.push_back(std::move(joint));
                            }
                        }
                        holders.push_back(std::move(holder));
                    }

                    ValidatePhysicsHolders(holders, snapshot, validNonEditorUUIDs, outDiagnostics);
                } else if (extLower == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(file.AbsolutePath) == AssetKind::Prefab) {
                    const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                    AssetDocument dsl;
                    if (!AssetDSL::ParseSource(text, dsl) || !dsl.Root || dsl.Kind != AssetKind::Prefab) continue;

                    std::unordered_map<uint64_t, bool> directEdOnly;
                    std::unordered_map<uint64_t, uint64_t> parentMap;
                    std::unordered_map<uint64_t, const AssetBlock*> nodeBlocks;
                    for (const auto& child : dsl.Root->Children) {
                        if (!child || (child->Type != "Node" && child->Type != "AddedNode")) continue;
                        const uint64_t nid = child->GetUInt64("nodeUUID", 0);
                        const uint64_t pid = child->GetUInt64("parentUUID", 0);
                        parentMap[nid] = pid;
                        nodeBlocks[nid] = child.get();
                        bool ed = false;
                        for (const auto& cBlk : child->Children) {
                            if (!cBlk || cBlk->Type != "Component") continue;
                            std::string cName = cBlk->GetString("type", "");
                            if (cName.empty()) cName = cBlk->GetString("name", "");
                            if (cName == "EntityStateComponent") {
                                for (const auto& pBlk : cBlk->Children) {
                                    if (pBlk && pBlk->Type == "Property" && pBlk->GetString("path") == "EditorOnly") {
                                        ed = pBlk->GetBool("value", false);
                                    }
                                }
                            }
                        }
                        directEdOnly[nid] = ed;
                    }

                    std::unordered_map<uint64_t, bool> effectiveEdOnly;
                    std::function<bool(uint64_t, int)> isEdOnly = [&](uint64_t nid, int depth) -> bool {
                        if (const auto it = effectiveEdOnly.find(nid); it != effectiveEdOnly.end()) return it->second;
                        if (depth > 256) return directEdOnly[nid];
                        bool res = directEdOnly[nid];
                        if (!res) {
                            if (const auto pIt = parentMap.find(nid); pIt != parentMap.end() && pIt->second != 0 && pIt->second != nid) {
                                res = isEdOnly(pIt->second, depth + 1);
                            }
                        }
                        effectiveEdOnly[nid] = res;
                        return res;
                    };

                    std::unordered_set<uint64_t> validNonEditorUUIDs;
                    std::vector<LintPhysicsHolder> holders;
                    for (const auto& [nid, blk] : nodeBlocks) {
                        const bool ed = isEdOnly(nid, 0);
                        if (!ed && nid != 0) validNonEditorUUIDs.insert(nid);

                        LintPhysicsHolder holder;
                        holder.SourcePath = file.RelativePath;
                        holder.SourceDirRel = dirRel;
                        holder.NodeLabel = "PrefabNode[" + std::to_string(nid) + "]";
                        holder.SelfUUID = nid;
                        holder.ParentUUID = parentMap[nid];
                        holder.EditorOnly = ed;
                        holder.Provenance = prov;

                        for (const auto& cBlk : blk->Children) {
                            if (!cBlk || cBlk->Type != "Component") continue;
                            std::string cName = cBlk->GetString("type", "");
                            if (cName.empty()) cName = cBlk->GetString("name", "");
                            if (cName.empty()) continue;

                            if (cName == "MeshInstance3D") {
                                for (const auto& pBlk : cBlk->Children) {
                                    if (!pBlk || pBlk->Type != "Property") continue;
                                    const std::string pp = pBlk->GetString("path");
                                    const std::string pv = StripQuotesCopy(pBlk->GetString("value", ""));
                                    if ((pp == "AssetPath" || pp == "MeshPath") && !pv.empty()) holder.MeshRef = pv;
                                }
                            } else if (cName == "RigidBody3D") {
                                holder.HasRigidBody = true;
                                for (const auto& pBlk : cBlk->Children) {
                                    if (!pBlk || pBlk->Type != "Property") continue;
                                    const std::string pp = pBlk->GetString("path");
                                    const std::string pv = StripQuotesCopy(pBlk->GetString("value", ""));
                                    if (pp == "MotionType") {
                                        holder.MotionType = pv;
                                        holder.HasMotionType = true;
                                    } else if (pp == "IsDynamic") {
                                        holder.IsDynamicLegacy = pBlk->GetBool("value", true);
                                    } else if (pp == "AutoMassFromDensity") {
                                        holder.AutoMassFromDensity = pBlk->GetBool("value", false);
                                    } else if (pp == "Mass") {
                                        holder.HasMass = true;
                                        if (!TryParseFloatStrict(pv, holder.Mass)) {
                                            holder.BadBodyNumericFields.emplace_back("Mass", pv);
                                        }
                                    } else if (pp == "LinearDamping") {
                                        holder.HasLinearDamping = true;
                                        if (!TryParseFloatStrict(pv, holder.LinearDamping)) {
                                            holder.BadBodyNumericFields.emplace_back("LinearDamping", pv);
                                        }
                                    } else if (pp == "AngularDamping") {
                                        holder.HasAngularDamping = true;
                                        if (!TryParseFloatStrict(pv, holder.AngularDamping)) {
                                            holder.BadBodyNumericFields.emplace_back("AngularDamping", pv);
                                        }
                                    }
                                }
                            } else if (cName == "CollisionShape3D" || cName == "CollisionShape") {
                                LintColliderShapeData cs;
                                cs.FieldPrefix = cName;
                                for (const auto& pBlk : cBlk->Children) {
                                    if (!pBlk || pBlk->Type != "Property") continue;
                                    ParseColliderLineKV(pBlk->GetString("path"), StripQuotesCopy(pBlk->GetString("value", "")), cs);
                                }
                                holder.Shapes.push_back(std::move(cs));
                            } else if (cName == "CompoundCollider3D") {
                                std::map<std::string, LintColliderShapeData> subShapes;
                                for (const auto& pBlk : cBlk->Children) {
                                    if (!pBlk || pBlk->Type != "Property") continue;
                                    const std::string pp = pBlk->GetString("path");
                                    const size_t sep = pp.find_last_of("._");
                                    if (sep == std::string::npos) continue;
                                    const std::string pfx = pp.substr(0, sep);
                                    const std::string field = pp.substr(sep + 1);
                                    auto& sub = subShapes[pfx];
                                    sub.FieldPrefix = "CompoundCollider3D." + pfx;
                                    ParseColliderLineKV(field, StripQuotesCopy(pBlk->GetString("value", "")), sub);
                                }
                                for (auto& [pfx, sub] : subShapes) {
                                    (void)pfx;
                                    holder.Shapes.push_back(std::move(sub));
                                }
                            } else if (IsJointComponentName(cName)) {
                                LintJointData joint;
                                joint.ComponentName = cName;
                                for (const auto& pBlk : cBlk->Children) {
                                    if (!pBlk || pBlk->Type != "Property") continue;
                                    if (pBlk->GetString("path") == "ConnectedEntityUUID") {
                                        const std::string pv = StripQuotesCopy(pBlk->GetString("value", ""));
                                        if (!TryParseU64Strict(pv, joint.ConnectedEntityUUID)) {
                                            joint.HasBadConnectedUUID = true;
                                        }
                                    }
                                }
                                holder.Joints.push_back(std::move(joint));
                            }
                        }
                        holders.push_back(std::move(holder));
                    }

                    ValidatePhysicsHolders(holders, snapshot, validNonEditorUUIDs, outDiagnostics);
                }
            }
        }

        struct NaniteMeshGeometryStats {
            uint32_t TotalTriangles = 0u;
            uint32_t ValidTriangles = 0u;
            uint32_t ZeroAreaTriangles = 0u;
            uint32_t OutOfBoundsTriangles = 0u;
            uint32_t NonFiniteTriangles = 0u;
            uint32_t NonManifoldEdgeCount = 0u;
            bool HasTrailingIndices = false;
        };

        NaniteMeshGeometryStats InspectStaticMeshForNanite(const KiteMeshSource& mesh) {
            NaniteMeshGeometryStats stats{};
            stats.HasTrailingIndices = (mesh.Indices.size() % 3u) != 0u;
            stats.TotalTriangles = static_cast<uint32_t>(mesh.Indices.size() / 3u);
            if (mesh.Vertices.empty() || stats.TotalTriangles == 0u) {
                return stats;
            }

            std::unordered_map<uint64_t, uint32_t> edgeCounts;
            edgeCounts.reserve(stats.TotalTriangles * 2u);

            auto isFiniteVec3 = [](const glm::vec3& v) {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            };
            auto addUndirectedEdge = [&](uint32_t a, uint32_t b) {
                const uint32_t lo = (a < b) ? a : b;
                const uint32_t hi = (a < b) ? b : a;
                const uint64_t key = (static_cast<uint64_t>(lo) << 32u) | static_cast<uint64_t>(hi);
                ++edgeCounts[key];
            };

            for (size_t i = 0; i + 2 < mesh.Indices.size(); i += 3u) {
                const uint32_t i0 = mesh.Indices[i];
                const uint32_t i1 = mesh.Indices[i + 1];
                const uint32_t i2 = mesh.Indices[i + 2];
                if (i0 >= mesh.Vertices.size() || i1 >= mesh.Vertices.size() || i2 >= mesh.Vertices.size()) {
                    ++stats.OutOfBoundsTriangles;
                    continue;
                }
                if (i0 == i1 || i1 == i2 || i0 == i2) {
                    ++stats.ZeroAreaTriangles;
                    continue;
                }
                const glm::vec3& v0 = mesh.Vertices[i0];
                const glm::vec3& v1 = mesh.Vertices[i1];
                const glm::vec3& v2 = mesh.Vertices[i2];
                if (!isFiniteVec3(v0) || !isFiniteVec3(v1) || !isFiniteVec3(v2)) {
                    ++stats.NonFiniteTriangles;
                    continue;
                }
                const float areaLen = glm::length(glm::cross(v1 - v0, v2 - v0));
                if (!std::isfinite(areaLen) || areaLen <= 1e-8f) {
                    ++stats.ZeroAreaTriangles;
                    continue;
                }
                ++stats.ValidTriangles;
                addUndirectedEdge(i0, i1);
                addUndirectedEdge(i1, i2);
                addUndirectedEdge(i2, i0);
            }

            for (const auto& [edgeKey, triCount] : edgeCounts) {
                (void)edgeKey;
                if (triCount > 2u) {
                    ++stats.NonManifoldEdgeCount;
                }
            }
            return stats;
        }

        std::string BuildG001FailureMessage(const std::string& relPath, const NaniteMeshGeometryStats& stats) {
            std::ostringstream oss;
            oss << "Static mesh '" << relPath << "' failed Nanite geometry validation (";
            bool first = true;
            auto appendClause = [&](const std::string& clause) {
                if (!first) oss << ", ";
                oss << clause;
                first = false;
            };
            if (stats.TotalTriangles == 0u || stats.ValidTriangles == 0u) {
                appendClause("no valid triangles");
            }
            if (stats.HasTrailingIndices) {
                appendClause("trailing non-multiple-of-3 indices");
            }
            if (stats.NonManifoldEdgeCount > 0u) {
                appendClause(std::to_string(stats.NonManifoldEdgeCount) + " non-manifold edges (>2 incident triangles)");
            }
            if (stats.ZeroAreaTriangles > 0u) {
                appendClause(std::to_string(stats.ZeroAreaTriangles) + " zero-area/degenerate triangles");
            }
            if (stats.OutOfBoundsTriangles > 0u) {
                appendClause(std::to_string(stats.OutOfBoundsTriangles) + " out-of-bounds triangles");
            }
            if (stats.NonFiniteTriangles > 0u) {
                appendClause(std::to_string(stats.NonFiniteTriangles) + " triangles with NaN/Inf vertices");
            }
            oss << ")";
            return oss.str();
        }

        void ValidateNaniteGeometryAndMaterials(const CookSnapshot& snapshot,
                                                 const CookGraph& graph,
                                                 const ProjectCookProfileConfig& profile,
                                                 const std::string& resolvedProfileName,
                                                 bool profileValid,
                                                 const std::string& projRelName,
                                                 const AssetLintOptions& options,
                                                 std::vector<CookGraphDiagnostic>& outDiagnostics) {
            constexpr uint32_t kMinNanitePagePoolBudgetMB = 32u;
            constexpr uint32_t kMaxNanitePagePoolBudgetMB = 4096u;
            constexpr uint64_t kSlotBytes = kVirtualGeometryPhysicalSlotBytes;

            if (profileValid &&
                (profile.NanitePagePoolBudgetMB < kMinNanitePagePoolBudgetMB ||
                 profile.NanitePagePoolBudgetMB > kMaxNanitePagePoolBudgetMB)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "G003",
                    projRelName,
                    "CookProfiles." + resolvedProfileName + ".NanitePagePoolBudgetMB",
                    std::to_string(profile.NanitePagePoolBudgetMB),
                    "Nanite FixedSlotPagePool budget (" + std::to_string(profile.NanitePagePoolBudgetMB) +
                        " MB) in CookProfile '" + resolvedProfileName + "' must be in [" +
                        std::to_string(kMinNanitePagePoolBudgetMB) + ".." +
                        std::to_string(kMaxNanitePagePoolBudgetMB) + "] MB (128 KB physical slots)",
                    { projRelName }
                });
            }

            // Determine whether any material is exclusively referenced by ParticleEmitter / VFXComponent.
            std::unordered_map<std::string, uint32_t> totalMaterialRefs;
            std::unordered_map<std::string, uint32_t> particleMaterialRefs;
            for (const auto& edge : graph.Edges) {
                if (edge.Requirement == AssetEdgeRequirement::EditorOnly) continue;
                if (edge.TargetKind != CookTargetKind::Material &&
                    edge.TargetKind != CookTargetKind::MaterialGraph) {
                    continue;
                }
                const std::string targetNorm = NormalizeLookupKey(edge.TargetPath);
                if (targetNorm.empty()) continue;
                ++totalMaterialRefs[targetNorm];

                bool isParticleEdge = (edge.SourceFieldOrNode.find("VFXComponent") != std::string::npos);
                if (!isParticleEdge) {
                    const std::string srcNorm = NormalizeLookupKey(edge.SourcePath);
                    if (const auto srcIt = snapshot.FileIndexByKey.find(srcNorm);
                        srcIt != snapshot.FileIndexByKey.end() && srcIt->second < snapshot.Files.size()) {
                        const CookSnapshotFile& srcFile = snapshot.Files[srcIt->second];
                        const std::string srcExt = ToLowerAscii(PathToUtf8(PathFromUtf8(srcFile.RelativePath).extension()));
                        if (srcExt == ".kiteasset" &&
                            AssetDSL::PeekAssetKindFromFile(srcFile.AbsolutePath) == AssetKind::ParticleEmitter) {
                            isParticleEdge = true;
                        }
                    }
                }
                if (isParticleEdge) {
                    ++particleMaterialRefs[targetNorm];
                }
            }

            uint64_t totalMandatoryRootSlotBytes = 0ull;
            uint64_t totalEstimatedPagePoolBytes = 0ull;
            uint32_t reachableStaticMeshCount = 0u;

            for (const auto& relPath : graph.ReachableRuntimeAssets) {
                const std::string normKey = NormalizeLookupKey(relPath);
                const auto idxIt = snapshot.FileIndexByKey.find(normKey);
                if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) {
                    continue;
                }
                const CookSnapshotFile& file = snapshot.Files[idxIt->second];
                const std::string extLower = ToLowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension()));
                const std::vector<std::string> fallbackProv = { file.RelativePath };
                const std::vector<std::string>& prov = FindProvenance(graph, normKey, fallbackProv);

                if (extLower == ".kitebin") {
                    ++reachableStaticMeshCount;
                    const std::vector<uint8_t> rawBytes = FileSystem::ReadBinaryFile(file.AbsolutePath);
                    const bool hasRawCDAG = !rawBytes.empty() &&
                        SectionedBinaryReader::HasSectionInBuffer(rawBytes, "CDAG", "MESH");

                    KiteMeshSource mesh;
                    KiteBinaryLoadDiagnostics binDiag;
                    if (!AssetSerializer::LoadFromKiteBinary(file.AbsolutePath, mesh, &binDiag) || mesh.Vertices.empty()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "G001",
                            file.RelativePath,
                            "StaticMesh",
                            file.RelativePath,
                            "Failed decoding cooked static mesh binary '" + file.RelativePath + "'",
                            prov
                        });
                        continue;
                    }

                    const NaniteMeshGeometryStats stats = InspectStaticMeshForNanite(mesh);
                    if (stats.TotalTriangles == 0u || stats.ValidTriangles == 0u ||
                        stats.HasTrailingIndices || stats.NonManifoldEdgeCount > 0u ||
                        stats.ZeroAreaTriangles > 0u || stats.OutOfBoundsTriangles > 0u ||
                        stats.NonFiniteTriangles > 0u) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "G001",
                            file.RelativePath,
                            "StaticMesh",
                            file.RelativePath,
                            BuildG001FailureMessage(file.RelativePath, stats),
                            prov
                        });
                    }

                    if (hasRawCDAG) {
                        std::string dagErr;
                        if (!binDiag.HasDerivedClusterDAG) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error,
                                "G001",
                                file.RelativePath,
                                "CDAG",
                                file.RelativePath,
                                "KTDC CDAG section in '" + file.RelativePath + "' failed decode/validation: " +
                                    binDiag.ClusterDAGFallbackReason,
                                prov
                            });
                        } else if (!StaticClusterDAGBuilder::Validate(mesh.DerivedClusterDAG, &mesh, &dagErr)) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error,
                                "G001",
                                file.RelativePath,
                                "CDAG",
                                file.RelativePath,
                                "KTDC CDAG section in '" + file.RelativePath + "' is invalid: " + dagErr,
                                prov
                            });
                        }
                    }

                    const bool hasValidCDAGv2 = binDiag.HasDerivedClusterDAG &&
                        !binDiag.ClusterDAGFallbackToDiscreteLOD &&
                        mesh.DerivedClusterDAG.SchemaVersion >= kStaticClusterDAGSchemaVersion;
                    const bool hasValidVPAG = binDiag.HasDerivedVirtualGeometryPages &&
                        !binDiag.VirtualGeometryFallbackToNonStreaming &&
                        !mesh.DerivedVirtualGeometryPages.Empty();

                    if (stats.ValidTriangles >= options.NaniteStreamingWarningTriangleThreshold &&
                        (!hasValidCDAGv2 || !hasValidVPAG)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning,
                            "G002",
                            file.RelativePath,
                            "VirtualGeometry",
                            std::to_string(stats.ValidTriangles) + " tris",
                            "Oversized static mesh '" + file.RelativePath + "' (" + std::to_string(stats.ValidTriangles) +
                                " triangles >= threshold " + std::to_string(options.NaniteStreamingWarningTriangleThreshold) +
                                ") lacks valid ClusterDAG v2 / VPAG streaming pages",
                            prov
                        });
                    }

                    if (hasValidVPAG) {
                        totalMandatoryRootSlotBytes += static_cast<uint64_t>(mesh.DerivedVirtualGeometryPages.RootPageCount) * kSlotBytes;
                        totalEstimatedPagePoolBytes += static_cast<uint64_t>(mesh.DerivedVirtualGeometryPages.PageCount()) * kSlotBytes;
                    } else if (stats.ValidTriangles > 0u) {
                        totalMandatoryRootSlotBytes += kSlotBytes;
                        const uint64_t estPages = 1ull +
                            (static_cast<uint64_t>(stats.ValidTriangles) * 24ull + kVirtualGeometryDefaultTargetPageBytes - 1ull) /
                            kVirtualGeometryDefaultTargetPageBytes;
                        totalEstimatedPagePoolBytes += estPages * kSlotBytes;
                    }
                    continue;
                }

                const bool isStaticMeshFile =
                    (extLower == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(file.AbsolutePath)) == AssetKind::Mesh);
                if (isStaticMeshFile) {
                    ++reachableStaticMeshCount;
                    KiteMeshSource singleMesh;
                    uint64_t totalValidTris = 0ull;
                    bool loadedAny = false;
                    if (AssetSerializer::LoadFromKiteText(file.AbsolutePath, singleMesh) && !singleMesh.Vertices.empty()) {
                        loadedAny = true;
                        const NaniteMeshGeometryStats stats = InspectStaticMeshForNanite(singleMesh);
                        if (stats.TotalTriangles == 0u || stats.ValidTriangles == 0u ||
                            stats.HasTrailingIndices || stats.NonManifoldEdgeCount > 0u ||
                            stats.ZeroAreaTriangles > 0u || stats.OutOfBoundsTriangles > 0u ||
                            stats.NonFiniteTriangles > 0u) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error,
                                "G001",
                                file.RelativePath,
                                "StaticMesh",
                                file.RelativePath,
                                BuildG001FailureMessage(file.RelativePath, stats),
                                prov
                            });
                        }
                        totalValidTris = stats.ValidTriangles;
                    } else {
                        const auto pkg = AssetSerializer::LoadPackage(file.AbsolutePath);
                        if (pkg.Success && !pkg.Parts.empty()) {
                            loadedAny = true;
                            for (const auto& part : pkg.Parts) {
                                const NaniteMeshGeometryStats stats = InspectStaticMeshForNanite(part.LoadedMesh.SourceData);
                                if (stats.TotalTriangles == 0u || stats.ValidTriangles == 0u ||
                                    stats.HasTrailingIndices || stats.NonManifoldEdgeCount > 0u ||
                                    stats.ZeroAreaTriangles > 0u || stats.OutOfBoundsTriangles > 0u ||
                                    stats.NonFiniteTriangles > 0u) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Error,
                                        "G001",
                                        file.RelativePath,
                                        part.Name.empty() ? "StaticMesh" : ("Part:" + part.Name),
                                        file.RelativePath,
                                        BuildG001FailureMessage(file.RelativePath, stats),
                                        prov
                                    });
                                }
                                totalValidTris += stats.ValidTriangles;
                            }
                        }
                    }

                    if (!loadedAny) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "G001",
                            file.RelativePath,
                            "StaticMesh",
                            file.RelativePath,
                            "Failed loading static mesh source '" + file.RelativePath + "' for Nanite validation",
                            prov
                        });
                        continue;
                    }

                    if (profileValid &&
                        totalValidTris >= options.NaniteStreamingWarningTriangleThreshold &&
                        (!profile.GenerateVirtualGeometryPages || !profile.GenerateMeshlets)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning,
                            "G002",
                            file.RelativePath,
                            "CookProfiles." + resolvedProfileName + ".GenerateVirtualGeometryPages",
                            std::to_string(totalValidTris) + " tris",
                            "Oversized static mesh '" + file.RelativePath + "' (" + std::to_string(totalValidTris) +
                                " triangles >= threshold " + std::to_string(options.NaniteStreamingWarningTriangleThreshold) +
                                ") will cook without Nanite VPAG streaming pages under profile '" + resolvedProfileName + "'",
                            prov
                        });
                    }

                    if (totalValidTris > 0u &&
                        (!profileValid || (profile.GenerateVirtualGeometryPages && profile.GenerateMeshlets))) {
                        totalMandatoryRootSlotBytes += kSlotBytes;
                        const uint64_t estPages = 1ull +
                            (totalValidTris * 24ull + kVirtualGeometryDefaultTargetPageBytes - 1ull) /
                            kVirtualGeometryDefaultTargetPageBytes;
                        totalEstimatedPagePoolBytes += estPages * kSlotBytes;
                    }
                    continue;
                }

                if (extLower == ".kiteasset" &&
                    AssetDSL::PeekAssetKindFromFile(file.AbsolutePath) == AssetKind::Material) {
                    const auto totIt = totalMaterialRefs.find(normKey);
                    const auto ptIt = particleMaterialRefs.find(normKey);
                    if (totIt != totalMaterialRefs.end() && ptIt != particleMaterialRefs.end() &&
                        totIt->second > 0u && totIt->second == ptIt->second) {
                        continue;
                    }

                    const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                    AssetDocument assetDoc;
                    std::string parseErr;
                    if (!AssetDSL::ParseSource(text, assetDoc, &parseErr) || !assetDoc.Root ||
                        ToLowerAscii(assetDoc.Root->GetString("type", "")) != "graph") {
                        continue;
                    }

                    MaterialGraphDocument graphDoc;
                    MaterialGraphDiagnostic mgErr;
                    if (!MaterialGraph::Parse(text, graphDoc, &mgErr)) {
                        continue;
                    }

                    MaterialGraphBindlessEligibility computeElig{};
                    MaterialGraphHLSL::EvaluateBindlessComputeEligibility(graphDoc, computeElig, &mgErr);
                    if (!mgErr.Code.empty()) {
                        continue;
                    }

                    if (!computeElig.Eligible) {
                        std::string reason = computeElig.Reason;
                        if (graphDoc.SurfaceType == "Transparent") {
                            MaterialGraphBindlessEligibility bindlessElig{};
                            MaterialGraphHLSL::EvaluateBindlessEligibility(graphDoc, bindlessElig, &mgErr);
                            if (!mgErr.Code.empty()) {
                                continue;
                            }
                            if (bindlessElig.Eligible) {
                                // Intentionally Transparent surface uses ForwardTransparency cleanly.
                                continue;
                            }
                            reason = bindlessElig.Reason;
                        }

                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning,
                            "G004",
                            file.RelativePath,
                            "MaterialGraph",
                            "VisBufferForwardFallback",
                            "MaterialGraph '" + file.RelativePath +
                                "' is ineligible for VisBuffer compute resolve and will fall back to Forward pass (" +
                                reason + ")",
                            prov
                        });
                    }
                }
            }

            if (profileValid &&
                profile.NanitePagePoolBudgetMB >= kMinNanitePagePoolBudgetMB &&
                profile.NanitePagePoolBudgetMB <= kMaxNanitePagePoolBudgetMB &&
                reachableStaticMeshCount > 0u) {
                const uint64_t budgetBytes = static_cast<uint64_t>(profile.NanitePagePoolBudgetMB) * 1024ull * 1024ull;
                if (totalMandatoryRootSlotBytes > budgetBytes) {
                    const uint64_t rootMB = (totalMandatoryRootSlotBytes + (1024ull * 1024ull) - 1ull) / (1024ull * 1024ull);
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "G003",
                        projRelName,
                        "CookProfiles." + resolvedProfileName + ".NanitePagePoolBudgetMB",
                        std::to_string(profile.NanitePagePoolBudgetMB),
                        "Nanite FixedSlotPagePool budget (" + std::to_string(profile.NanitePagePoolBudgetMB) +
                            " MB) cannot hold always-resident Root Pages (~" + std::to_string(rootMB) +
                            " MB across " + std::to_string(reachableStaticMeshCount) + " static meshes)",
                        { projRelName }
                    });
                } else if (totalEstimatedPagePoolBytes > budgetBytes) {
                    const uint64_t estMB = (totalEstimatedPagePoolBytes + (1024ull * 1024ull) - 1ull) / (1024ull * 1024ull);
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "G003",
                        projRelName,
                        "CookProfiles." + resolvedProfileName + ".NanitePagePoolBudgetMB",
                        std::to_string(profile.NanitePagePoolBudgetMB),
                        "Nanite FixedSlotPagePool budget (" + std::to_string(profile.NanitePagePoolBudgetMB) +
                            " MB) is under-provisioned for full static geometry working set (~" + std::to_string(estMB) +
                            " MB across " + std::to_string(reachableStaticMeshCount) + " static meshes); streaming thrashing may occur",
                        { projRelName }
                    });
                }
            }
        }

        void ValidateVSMAndSkeletalNanite(const CookSnapshot& snapshot,
                                          const CookGraph& graph,
                                          const ProjectCookProfileConfig& profile,
                                          const std::string& resolvedProfileName,
                                          bool profileValid,
                                          const std::string& projRelName,
                                          std::vector<CookGraphDiagnostic>& outDiagnostics) {
            constexpr uint32_t kMinVSMBudgetMB = 16u;
            constexpr uint32_t kMaxVSMBudgetMB = 256u;
            constexpr uint32_t kRecommendedMinVSMBudgetMB = 64u;
            constexpr uint32_t kMinSkeletalArenaBudgetMB = 8u;
            constexpr uint32_t kMaxSkeletalArenaBudgetMB = 512u;
            constexpr uint64_t kDeformedArenaFrameSlots = 3ull;

            // Rule G005: Virtual Shadow Map physical page pool budget range & adequacy.
            if (profileValid) {
                if (profile.VSMPhysicalPoolBudgetMB < kMinVSMBudgetMB ||
                    profile.VSMPhysicalPoolBudgetMB > kMaxVSMBudgetMB) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "G005",
                        projRelName,
                        "CookProfiles." + resolvedProfileName + ".VSMPhysicalPoolBudgetMB",
                        std::to_string(profile.VSMPhysicalPoolBudgetMB),
                        "VSM PhysicalPoolBudgetMB (" + std::to_string(profile.VSMPhysicalPoolBudgetMB) +
                            " MB) in CookProfile '" + resolvedProfileName + "' must be in [" +
                            std::to_string(kMinVSMBudgetMB) + ".." +
                            std::to_string(kMaxVSMBudgetMB) + "] MB",
                        { projRelName }
                    });
                } else if (profile.VSMPhysicalPoolBudgetMB < kRecommendedMinVSMBudgetMB) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "G005",
                        projRelName,
                        "CookProfiles." + resolvedProfileName + ".VSMPhysicalPoolBudgetMB",
                        std::to_string(profile.VSMPhysicalPoolBudgetMB),
                        "VSM PhysicalPoolBudgetMB (" + std::to_string(profile.VSMPhysicalPoolBudgetMB) +
                            " MB) in CookProfile '" + resolvedProfileName +
                            "' is below 64 MB (< 1,024 physical 128x128 pages) and may thrash under 16K clipmaps + local lights",
                        { projRelName }
                    });
                }
            }

            // Rule G006: Skeletal deformed arena budget & opt-in SCLU section checks.
            if (profileValid &&
                (profile.SkeletalDeformedArenaBudgetMB < kMinSkeletalArenaBudgetMB ||
                 profile.SkeletalDeformedArenaBudgetMB > kMaxSkeletalArenaBudgetMB)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "G006",
                    projRelName,
                    "CookProfiles." + resolvedProfileName + ".SkeletalDeformedArenaBudgetMB",
                    std::to_string(profile.SkeletalDeformedArenaBudgetMB),
                    "SkeletalDeformedArenaBudgetMB (" + std::to_string(profile.SkeletalDeformedArenaBudgetMB) +
                        " MB) in CookProfile '" + resolvedProfileName + "' must be in [" +
                        std::to_string(kMinSkeletalArenaBudgetMB) + ".." +
                        std::to_string(kMaxSkeletalArenaBudgetMB) + "] MB",
                    { projRelName }
                });
            }

            struct OptInSkeletalRef {
                std::filesystem::path SourceDirRel;
                std::string NodeLabel;
                std::string AssetRef;
                std::vector<std::string> Provenance;
            };
            std::vector<OptInSkeletalRef> optInRefs;

            for (const auto& relPath : graph.ReachableRuntimeAssets) {
                const std::string normKey = NormalizeLookupKey(relPath);
                const auto idxIt = snapshot.FileIndexByKey.find(normKey);
                if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) {
                    continue;
                }
                const CookSnapshotFile& file = snapshot.Files[idxIt->second];
                const std::string extLower = ToLowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension()));
                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();
                const std::vector<std::string> fallbackProv = { file.RelativePath };
                const std::vector<std::string>& prov = FindProvenance(graph, normKey, fallbackProv);

                if (extLower == ".kitescene") {
                    const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                    SceneData sceneData;
                    sceneData.SetPassiveOnlyDocument(true);
                    if (!SceneDataDocument::Deserialize(text, sceneData)) {
                        continue;
                    }
                    auto& registry = sceneData.GetRegistry();
                    std::unordered_map<uint64_t, bool> directEdOnly;
                    std::unordered_map<uint64_t, uint64_t> parentMap;
                    for (auto entHandle : registry.view<IDComponent>()) {
                        const uint64_t eid = static_cast<uint64_t>(registry.get<IDComponent>(entHandle).ID);
                        if (registry.all_of<HierarchyComponent>(entHandle)) {
                            const auto p = registry.get<HierarchyComponent>(entHandle).Parent;
                            if (p != entt::null && registry.valid(p) && registry.all_of<IDComponent>(p)) {
                                parentMap[eid] = static_cast<uint64_t>(registry.get<IDComponent>(p).ID);
                            }
                        }
                        Entity ent{ entHandle, &sceneData };
                        bool ed = false;
                        if (const auto* passive = sceneData.GetPassiveSections(ent)) {
                            for (const auto& sec : *passive) {
                                if (sec.SectionName == "EntityStateComponent") {
                                    for (const auto& line : sec.Lines) {
                                        std::string k, v;
                                        if (CodecYaml::TrySplitKeyValue(line, k, v) && TrimCopy(k) == "EditorOnly") {
                                            const std::string clean = ToLowerAscii(StripQuotesCopy(v));
                                            ed = (clean == "true" || clean == "1");
                                        }
                                    }
                                }
                            }
                        }
                        directEdOnly[eid] = ed;
                    }
                    std::unordered_map<uint64_t, bool> effectiveEdOnly;
                    std::function<bool(uint64_t, int)> isEdOnly = [&](uint64_t eid, int depth) -> bool {
                        if (const auto it = effectiveEdOnly.find(eid); it != effectiveEdOnly.end()) return it->second;
                        if (depth > 256) return directEdOnly[eid];
                        bool res = directEdOnly[eid];
                        if (!res) {
                            if (const auto pIt = parentMap.find(eid); pIt != parentMap.end() && pIt->second != 0) {
                                res = isEdOnly(pIt->second, depth + 1);
                            }
                        }
                        effectiveEdOnly[eid] = res;
                        return res;
                    };

                    for (auto entHandle : registry.view<IDComponent>()) {
                        Entity ent{ entHandle, &sceneData };
                        const uint64_t eid = static_cast<uint64_t>(ent.GetUUID());
                        if (isEdOnly(eid, 0)) continue;
                        const auto* passive = sceneData.GetPassiveSections(ent);
                        if (!passive) continue;
                        for (const auto& sec : *passive) {
                            if (sec.SectionName != "SkeletalMeshComponent") continue;
                            std::string assetPath;
                            bool naniteDeform = false;
                            for (const auto& line : sec.Lines) {
                                std::string k, v;
                                if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                k = TrimCopy(k);
                                const std::string clean = StripQuotesCopy(v);
                                if (k == "AssetPath") {
                                    assetPath = clean;
                                } else if (k == "EnableNaniteDeformation") {
                                    const std::string lower = ToLowerAscii(clean);
                                    naniteDeform = (lower == "true" || lower == "1");
                                }
                            }
                            if (naniteDeform && !assetPath.empty()) {
                                optInRefs.push_back(OptInSkeletalRef{
                                    dirRel,
                                    "Entity[" + std::to_string(eid) + "]",
                                    assetPath,
                                    prov
                                });
                            }
                        }
                    }
                } else if (extLower == ".kiteasset" &&
                           AssetDSL::PeekAssetKindFromFile(file.AbsolutePath) == AssetKind::Prefab) {
                    const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                    AssetDocument dsl;
                    if (!AssetDSL::ParseSource(text, dsl) || !dsl.Root || dsl.Kind != AssetKind::Prefab) {
                        continue;
                    }
                    std::unordered_map<uint64_t, bool> directEdOnly;
                    std::unordered_map<uint64_t, uint64_t> parentMap;
                    std::unordered_map<uint64_t, const AssetBlock*> nodeBlocks;
                    for (const auto& child : dsl.Root->Children) {
                        if (!child || (child->Type != "Node" && child->Type != "AddedNode")) continue;
                        const uint64_t nid = child->GetUInt64("nodeUUID", 0);
                        const uint64_t pid = child->GetUInt64("parentUUID", 0);
                        parentMap[nid] = pid;
                        nodeBlocks[nid] = child.get();
                        bool ed = false;
                        for (const auto& cBlk : child->Children) {
                            if (!cBlk || cBlk->Type != "Component") continue;
                            std::string cName = cBlk->GetString("type", "");
                            if (cName.empty()) cName = cBlk->GetString("name", "");
                            if (cName == "EntityStateComponent") {
                                for (const auto& pBlk : cBlk->Children) {
                                    if (pBlk && pBlk->Type == "Property" && pBlk->GetString("path") == "EditorOnly") {
                                        ed = pBlk->GetBool("value", false);
                                    }
                                }
                            }
                        }
                        directEdOnly[nid] = ed;
                    }
                    std::unordered_map<uint64_t, bool> effectiveEdOnly;
                    std::function<bool(uint64_t, int)> isEdOnly = [&](uint64_t nid, int depth) -> bool {
                        if (const auto it = effectiveEdOnly.find(nid); it != effectiveEdOnly.end()) return it->second;
                        if (depth > 256) return directEdOnly[nid];
                        bool res = directEdOnly[nid];
                        if (!res) {
                            if (const auto pIt = parentMap.find(nid); pIt != parentMap.end() && pIt->second != 0 && pIt->second != nid) {
                                res = isEdOnly(pIt->second, depth + 1);
                            }
                        }
                        effectiveEdOnly[nid] = res;
                        return res;
                    };
                    for (const auto& [nid, blk] : nodeBlocks) {
                        if (isEdOnly(nid, 0)) continue;
                        for (const auto& cBlk : blk->Children) {
                            if (!cBlk || cBlk->Type != "Component") continue;
                            std::string cName = cBlk->GetString("type", "");
                            if (cName.empty()) cName = cBlk->GetString("name", "");
                            if (cName != "SkeletalMeshComponent") continue;
                            std::string assetPath;
                            bool naniteDeform = false;
                            for (const auto& pBlk : cBlk->Children) {
                                if (!pBlk || pBlk->Type != "Property") continue;
                                const std::string pName = pBlk->GetString("path");
                                if (pName == "AssetPath") {
                                    assetPath = pBlk->GetString("value", "");
                                } else if (pName == "EnableNaniteDeformation") {
                                    naniteDeform = pBlk->GetBool("value", false);
                                }
                            }
                            if (naniteDeform && !assetPath.empty()) {
                                optInRefs.push_back(OptInSkeletalRef{
                                    dirRel,
                                    "PrefabNode[" + std::to_string(nid) + "]",
                                    assetPath,
                                    prov
                                });
                            }
                        }
                    }
                }
            }

            if (optInRefs.empty()) {
                return;
            }

            auto resolveFile = [&](const std::string& rawRef, const std::filesystem::path& ownerDirRel) -> const CookSnapshotFile* {
                if (rawRef.empty()) return nullptr;
                if (!ownerDirRel.empty()) {
                    const std::string relNorm = NormalizeLookupKey(
                        PathToUtf8((ownerDirRel / PathFromUtf8(rawRef)).lexically_normal()));
                    if (const auto it = snapshot.FileIndexByKey.find(relNorm);
                        it != snapshot.FileIndexByKey.end() && it->second < snapshot.Files.size()) {
                        return &snapshot.Files[it->second];
                    }
                }
                const std::string directNorm = NormalizeLookupKey(rawRef);
                if (const auto it = snapshot.FileIndexByKey.find(directNorm);
                    it != snapshot.FileIndexByKey.end() && it->second < snapshot.Files.size()) {
                    return &snapshot.Files[it->second];
                }
                return nullptr;
            };

            struct SkelGeomCacheEntry {
                bool HasValidSCLU = false;
                uint64_t SingleSlotBytes = 0ull;
            };
            std::unordered_map<std::string, SkelGeomCacheEntry> skelGeomCache;

            auto alignUp64 = [](uint64_t v, uint64_t a) -> uint64_t {
                return (v + a - 1ull) & ~(a - 1ull);
            };

            uint64_t totalSingleSlotBytes = 0ull;
            uint32_t validOptInInstances = 0u;

            for (const auto& inst : optInRefs) {
                const CookSnapshotFile* targetFile = resolveFile(inst.AssetRef, inst.SourceDirRel);
                if (!targetFile) {
                    continue;
                }
                const std::string targetExt = ToLowerAscii(PathToUtf8(PathFromUtf8(targetFile->RelativePath).extension()));
                const CookSnapshotFile* geomFile = nullptr;
                if (targetExt == ".skelgeom") {
                    geomFile = targetFile;
                } else if (targetExt == ".kiteasset" &&
                           AssetDSL::PeekAssetKindFromFile(targetFile->AbsolutePath) == AssetKind::SkeletalMesh) {
                    SkeletalMeshDefinition meshDef;
                    if (AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(targetFile->AbsolutePath), meshDef) &&
                        !meshDef.GeometryRef.empty()) {
                        geomFile = resolveFile(
                            meshDef.GeometryRef,
                            PathFromUtf8(targetFile->RelativePath).parent_path());
                    }
                }
                if (!geomFile) {
                    continue;
                }

                const std::string geomKey = NormalizeLookupKey(geomFile->RelativePath);
                auto [cacheIt, inserted] = skelGeomCache.try_emplace(geomKey);
                if (inserted) {
                    const std::vector<uint8_t> rawBytes = FileSystem::ReadBinaryFile(geomFile->AbsolutePath);
                    SectionedBinaryReader reader;
                    std::span<const uint8_t> scluPayload;
                    SkeletalClusterData clusterData;
                    if (!rawBytes.empty() &&
                        SectionedBinaryReader::HasSectionInBuffer(rawBytes, kSkeletalClusterSectionFourCC, "SKLG") &&
                        reader.Parse(rawBytes, "SKLG") &&
                        reader.ReadSection(kSkeletalClusterSectionFourCC, kSkeletalClusterSchemaVersion, scluPayload) ==
                            SectionedBinaryReader::SectionReadStatus::Ok &&
                        SkeletalClusterBuilder::DeserializeSCLUSection(scluPayload, clusterData) &&
                        clusterData.IsValid()) {
                        cacheIt->second.HasValidSCLU = true;
                        const uint64_t vertBytes = alignUp64(static_cast<uint64_t>(clusterData.SourceVertexCount) * 64ull, 64ull);
                        const uint64_t prevPosBytes = alignUp64(static_cast<uint64_t>(clusterData.SourceVertexCount) * 16ull, 64ull);
                        const uint64_t cbvhPayload =
                            64ull +
                            alignUp64(static_cast<uint64_t>(clusterData.BVHNodes.size()) * 256ull, 64ull) +
                            alignUp64(static_cast<uint64_t>(clusterData.BVHClusterIndices.size()) * 4ull, 16ull) +
                            alignUp64(static_cast<uint64_t>(clusterData.Clusters.size()) * 96ull, 16ull) +
                            alignUp64(static_cast<uint64_t>(clusterData.Clusters.size()) * 4ull, 16ull) +
                            alignUp64(static_cast<uint64_t>(clusterData.ClusterLocalTriangles.size()) * 4ull, 64ull);
                        cacheIt->second.SingleSlotBytes = vertBytes + prevPosBytes + alignUp64(cbvhPayload, 64ull);
                    }
                }

                if (!cacheIt->second.HasValidSCLU) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "G006",
                        geomFile->RelativePath,
                        inst.NodeLabel + ".SkeletalMeshComponent",
                        inst.AssetRef,
                        "Opt-in Skeletal Nanite mesh '" + geomFile->RelativePath +
                            "' is missing a valid cooked SCLU cluster section and will fall back to space6 skinning at runtime",
                        inst.Provenance
                    });
                } else {
                    totalSingleSlotBytes += cacheIt->second.SingleSlotBytes;
                    ++validOptInInstances;
                }
            }

            if (profileValid &&
                profile.SkeletalDeformedArenaBudgetMB >= kMinSkeletalArenaBudgetMB &&
                profile.SkeletalDeformedArenaBudgetMB <= kMaxSkeletalArenaBudgetMB &&
                validOptInInstances > 0u) {
                const uint64_t estThreeSlotBytes = kDeformedArenaFrameSlots * totalSingleSlotBytes;
                const uint64_t budgetBytes = static_cast<uint64_t>(profile.SkeletalDeformedArenaBudgetMB) * 1024ull * 1024ull;
                if (estThreeSlotBytes > budgetBytes) {
                    const uint64_t estMB = (estThreeSlotBytes + (1024ull * 1024ull) - 1ull) / (1024ull * 1024ull);
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "G006",
                        projRelName,
                        "CookProfiles." + resolvedProfileName + ".SkeletalDeformedArenaBudgetMB",
                        std::to_string(profile.SkeletalDeformedArenaBudgetMB),
                        "SkeletalDeformedArenaBudgetMB (" + std::to_string(profile.SkeletalDeformedArenaBudgetMB) +
                            " MB) for 3-slot ComputeSkinningArena is exceeded by estimated opt-in working set (~" +
                            std::to_string(estMB) + " MB across " + std::to_string(validOptInInstances) +
                            " opt-in instances); excess rigs will fall back to space6 skinning",
                        { projRelName }
                    });
                }
            }
        }


        void ValidateNavigationAssets(const CookSnapshot& snapshot,
                                      const CookGraph& graph,
                                      bool isShippingProfile,
                                      std::vector<CookGraphDiagnostic>& outDiagnostics) {
            for (const auto& relPath : graph.ReachableRuntimeAssets) {
                const std::string extLower = ToLowerAscii(PathToUtf8(PathFromUtf8(relPath).extension()));
                if (extLower != ".kitescene") {
                    continue;
                }
                const std::string normKey = NormalizeLookupKey(relPath);
                const auto idxIt = snapshot.FileIndexByKey.find(normKey);
                if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) {
                    continue;
                }
                const CookSnapshotFile& sceneFile = snapshot.Files[idxIt->second];
                const std::vector<std::string> fallbackProv = { sceneFile.RelativePath };
                const std::vector<std::string>& prov = FindProvenance(graph, normKey, fallbackProv);

                ExtractedSceneNavigation extracted;
                std::string extErr;
                if (!NavigationGeometryAdapter::ExtractFromSceneFile(sceneFile.AbsolutePath, extracted, &extErr)) {
                    continue;
                }
                if (extracted.Volumes.empty() &&
                    extracted.ReferencedAgentTypeIds.empty() &&
                    !extracted.HasTerrainPluginComponents) {
                    continue;
                }

                std::unordered_set<uint32_t> configuredAgents;
                for (const auto& vol : extracted.Volumes) {
                    for (const auto& prof : vol.AgentProfiles) {
                        configuredAgents.insert(prof.AgentTypeId);
                    }
                }

                std::vector<uint32_t> sortedRefs(extracted.ReferencedAgentTypeIds.begin(),
                                                 extracted.ReferencedAgentTypeIds.end());
                std::sort(sortedRefs.begin(), sortedRefs.end());
                for (const uint32_t agentTypeId : sortedRefs) {
                    if (!configuredAgents.contains(agentTypeId)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning,
                            "N004",
                            sceneFile.RelativePath,
                            "NavAgentComponent.AgentTypeId",
                            std::to_string(agentTypeId),
                            "NavAgentComponent references unconfigured NavAgentProfile AgentTypeId " + std::to_string(agentTypeId),
                            prov
                        });
                    }
                }

                if (extracted.Volumes.empty() && !extracted.ReferencedAgentTypeIds.empty() && isShippingProfile) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "N001",
                        sceneFile.RelativePath,
                        "NavAgentComponent",
                        "",
                        "Shipping scene uses NavAgentComponent without any active NavMeshVolumeComponent",
                        prov
                    });
                }

                for (const auto& vol : extracted.Volumes) {
                    const std::string fieldPrefix = "NavMeshVolume[" + std::to_string(vol.VolumeEntityUUID) + "]";
                    std::filesystem::path navDiskPath;
                    const CookSnapshotFile* snapNavFile = nullptr;

                    if (!vol.BakedAssetPath.empty()) {
                        const std::string navNorm = NormalizeLookupKey(vol.BakedAssetPath);
                        if (const auto nit = snapshot.FileIndexByKey.find(navNorm);
                            nit != snapshot.FileIndexByKey.end() && nit->second < snapshot.Files.size()) {
                            snapNavFile = &snapshot.Files[nit->second];
                            navDiskPath = snapNavFile->AbsolutePath;
                        } else {
                            std::error_code ec;
                            const std::filesystem::path relToScene = (sceneFile.AbsolutePath.parent_path() / PathFromUtf8(vol.BakedAssetPath)).lexically_normal();
                            const std::filesystem::path relToAsset = (snapshot.AssetDirectory / PathFromUtf8(vol.BakedAssetPath)).lexically_normal();
                            if (std::filesystem::is_regular_file(relToScene, ec)) navDiskPath = relToScene;
                            else if (std::filesystem::is_regular_file(relToAsset, ec)) navDiskPath = relToAsset;
                        }
                    }
                    if (navDiskPath.empty() && vol.BakedAssetUUID != 0ull) {
                        if (const auto uit = snapshot.FileIndexByUUID.find(vol.BakedAssetUUID);
                            uit != snapshot.FileIndexByUUID.end() && uit->second < snapshot.Files.size()) {
                            snapNavFile = &snapshot.Files[uit->second];
                            navDiskPath = snapNavFile->AbsolutePath;
                        }
                    }

                    std::vector<uint8_t> navBytes;
                    if (!navDiskPath.empty()) {
                        navBytes = FileSystem::ReadBinaryFile(navDiskPath);
                    }

                    if (navBytes.empty()) {
                        if (isShippingProfile || !vol.BakedAssetPath.empty() || !extracted.ReferencedAgentTypeIds.empty()) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error,
                                "N001",
                                sceneFile.RelativePath,
                                fieldPrefix + ".BakedAssetPath",
                                vol.BakedAssetPath,
                                "Missing or empty baked .kitenav asset '" + vol.BakedAssetPath + "' for NavMeshVolumeComponent",
                                prov
                            });
                        }
                        continue;
                    }

                    Navigation::NavMeshAssetData assetData;
                    std::string deserErr;
                    if (!Navigation::NavMeshSerializer::DeserializeFromKTDC(navBytes, assetData, &deserErr)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "N001",
                            sceneFile.RelativePath,
                            fieldPrefix + ".BakedAssetPath",
                            vol.BakedAssetPath,
                            "Corrupt or unreadable .kitenav asset '" + vol.BakedAssetPath + "': " + deserErr,
                            prov
                        });
                        continue;
                    }

                    if (extracted.HasTerrainPluginComponents &&
                        (assetData.Meta.Flags & Navigation::kNavMetaFlag_HasExternalProviders) == 0u) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "N001",
                            sceneFile.RelativePath,
                            fieldPrefix + ".BakedAssetPath",
                            vol.BakedAssetPath,
                            "Scene contains Terrain plugin component(s) but baked .kitenav lacks external provider geometry (HasExternalProviders == 0)",
                            prov
                        });
                    }

                    // N002: Split-hash check excludes ExternalProviderHash so plugin-backed Terrain scenes get zero false N002
                    if (assetData.Meta.SceneGeometryHash != vol.Geometry.SceneGeometryHash ||
                        assetData.Meta.ConfigAndLinksHash != vol.Geometry.ConfigAndLinksHash) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning,
                            "N002",
                            sceneFile.RelativePath,
                            fieldPrefix + ".BakedAssetPath",
                            vol.BakedAssetPath,
                            "Baked .kitenav split hashes (SceneGeometryHash/ConfigAndLinksHash) are stale relative to current scene/prefab geometry",
                            prov
                        });
                    }

                    if (!vol.Geometry.OffMeshLinks.empty()) {
                        Navigation::NavigationWorld tmpWorld;
                        Navigation::NavVolumeMountDesc md{};
                        md.VolumeId = vol.VolumeEntityUUID;
                        md.Priority = vol.Priority;
                        md.BoundsMin = vol.BoundsMin;
                        md.BoundsMax = vol.BoundsMax;
                        std::string mErr;
                        if (tmpWorld.MountVolume(md, assetData, &mErr)) {
                            const uint32_t probeAgentId = !vol.AgentProfiles.empty() ? vol.AgentProfiles[0].AgentTypeId : 0u;
                            const float probeRadius = !vol.AgentProfiles.empty() ? vol.AgentProfiles[0].Radius : 0.4f;
                            for (size_t li = 0; li < vol.Geometry.OffMeshLinks.size(); ++li) {
                                const auto& link = vol.Geometry.OffMeshLinks[li];
                                uint32_t agentId = probeAgentId;
                                float agentRad = probeRadius;
                                for (const auto& p : vol.AgentProfiles) {
                                    if (p.AgentTypeId < 32u && (link.AgentTypeMask & (1u << p.AgentTypeId)) != 0u) {
                                        agentId = p.AgentTypeId;
                                        agentRad = p.Radius;
                                        break;
                                    }
                                }
                                const float maxDist = std::max(0.25f, link.Radius) + agentRad;
                                const glm::vec3 extents{ maxDist, 2.5f, maxDist };
                                const Navigation::NavPointSample sSample = tmpWorld.FindNearestPoint(
                                    agentId, link.Start, Navigation::NavQueryFilter{}, extents);
                                const Navigation::NavPointSample eSample = tmpWorld.FindNearestPoint(
                                    agentId, link.End, Navigation::NavQueryFilter{}, extents);
                                auto withinXZ = [maxDist](const glm::vec3& a, const glm::vec3& b) {
                                    const float dx = a.x - b.x;
                                    const float dz = a.z - b.z;
                                    return (dx * dx + dz * dz) <= (maxDist * maxDist + 1e-3f);
                                };
                                if (!sSample.Valid || !eSample.Valid ||
                                    !withinXZ(link.Start, sSample.Position) ||
                                    !withinXZ(link.End, eSample.Position)) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Warning,
                                        "N003",
                                        sceneFile.RelativePath,
                                        "NavLink[" + std::to_string(li) + "]",
                                        vol.BakedAssetPath,
                                        "NavLink endpoint fails projection onto walkable NavMesh within link radius",
                                        prov
                                    });
                                }
                            }
                        }
                    }
                }
            }
        }

        void ValidateTerrainAndSplineAssets(const CookSnapshot& snapshot,
                                            const CookGraph& graph,
                                            const ProjectCookProfileConfig& profile,
                                            bool isShippingProfile,
                                            std::vector<CookGraphDiagnostic>& outDiagnostics) {
            auto resolveSnapshotOrAssetDisk = [&](const std::string& rawRef,
                                                  const std::filesystem::path& sceneAbsPath,
                                                  uint64_t* outUuid = nullptr) -> std::filesystem::path {
                if (rawRef.empty() || IsVirtualPhysicsRef(rawRef)) return {};
                const std::string key = NormalizeLookupKey(rawRef);
                if (const auto it = snapshot.FileIndexByKey.find(key);
                    it != snapshot.FileIndexByKey.end() && it->second < snapshot.Files.size()) {
                    if (outUuid) *outUuid = static_cast<uint64_t>(snapshot.Files[it->second].EmbeddedUUID);
                    return snapshot.Files[it->second].AbsolutePath;
                }
                std::error_code ec;
                const std::filesystem::path pAsset = (snapshot.AssetDirectory / PathFromUtf8(rawRef)).lexically_normal();
                if (std::filesystem::is_regular_file(pAsset, ec)) {
                    if (outUuid) FileSystem::ReadFileIdentity(pAsset, *outUuid);
                    return pAsset;
                }
                const std::filesystem::path pScene = (sceneAbsPath.parent_path() / PathFromUtf8(rawRef)).lexically_normal();
                if (std::filesystem::is_regular_file(pScene, ec)) {
                    if (outUuid) FileSystem::ReadFileIdentity(pScene, *outUuid);
                    return pScene;
                }
                return {};
            };

            const SHA256Digest profileHash = DerivedCacheStore::ComputeCookProfileHash(profile);

            for (const auto& relPath : graph.ReachableRuntimeAssets) {
                const std::string extLower = ToLowerAscii(PathToUtf8(PathFromUtf8(relPath).extension()));
                if (extLower != ".kitescene") continue;
                const std::string normKey = NormalizeLookupKey(relPath);
                const auto idxIt = snapshot.FileIndexByKey.find(normKey);
                if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;

                const CookSnapshotFile& sceneFile = snapshot.Files[idxIt->second];
                const std::vector<std::string> fallbackProv = { sceneFile.RelativePath };
                const std::vector<std::string>& prov = FindProvenance(graph, normKey, fallbackProv);

                const std::string sceneText = FileSystem::ReadTextFile(sceneFile.AbsolutePath);
                SceneData sceneData;
                sceneData.SetPassiveOnlyDocument(true);
                if (!SceneDataDocument::Deserialize(sceneText, sceneData)) continue;

                auto& reg = sceneData.GetRegistry();
                for (auto ent : reg.view<IDComponent>()) {
                    const uint64_t entUuid = static_cast<uint64_t>(reg.get<IDComponent>(ent).ID);
                    const auto* passive = sceneData.GetPassiveSections(Entity{ ent, &sceneData });
                    if (!passive) continue;

                    bool editorOnly = false;
                    for (const auto& sec : *passive) {
                        if (sec.SectionName == "EntityStateComponent") {
                            for (const auto& line : sec.Lines) {
                                std::string k, v;
                                if (CodecYaml::TrySplitKeyValue(line, k, v) && k == "EditorOnly") {
                                    const std::string lv = ToLowerAscii(v);
                                    if (lv == "true" || lv == "1") editorOnly = true;
                                }
                            }
                        }
                    }
                    if (editorOnly) continue;

                    const std::string entLabel = "Entity[" + std::to_string(entUuid) + "]";

                    // W004: Float32 far-origin precision risk check (>10 km without UseDoubleTranslation)
                    if (const auto* tc = reg.try_get<TransformComponent>(ent)) {
                        const glm::dvec3 p = tc->GetLocalTranslationD();
                        const double maxAbs = std::max({ std::abs(p.x), std::abs(p.y), std::abs(p.z) });
                        if (maxAbs > 10000.0 && !tc->UseDoubleTranslation) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Warning,
                                "W004",
                                sceneFile.RelativePath,
                                entLabel + ".TransformComponent",
                                "",
                                "Entity placed >10 km from origin without double-precision TranslationD enabled (Float32 precision loss risk)",
                                prov
                            });
                        }
                    }

                    // W006: Streaming source radius scale diagnostic
                    if (const auto* wsrc = reg.try_get<WorldStreamingSourceComponent>(ent)) {
                        if (wsrc->Enabled && (!std::isfinite(wsrc->RadiusScale) || wsrc->RadiusScale <= 0.0f)) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Warning,
                                "W006",
                                sceneFile.RelativePath,
                                entLabel + ".WorldStreamingSourceComponent",
                                "",
                                "WorldStreamingSourceComponent is enabled with non-positive or invalid RadiusScale",
                                prov
                            });
                        }
                    }

                    for (const auto& sec : *passive) {
                        std::string payloadHex;
                        for (const auto& line : sec.Lines) {
                            std::string k, v;
                            if (CodecYaml::TrySplitKeyValue(line, k, v) && k == "Payload") {
                                payloadHex = StripQuotesCopy(v);
                                break;
                            }
                        }

                        if (sec.SectionName == kTerrainPluginPassiveSection) {
                            std::string payloadText;
                            ParsedPassiveTerrainV2 parsed{};
                            const bool decodedOk = !payloadHex.empty() &&
                                TerrainCooker::HexDecode(payloadHex, payloadText) &&
                                TerrainCooker::ParsePassiveTerrainV2Payload(payloadText, parsed);

                            if (!decodedOk) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "T001",
                                    sceneFile.RelativePath,
                                    entLabel + ".kite.terrain/Terrain",
                                    "",
                                    "Corrupt or unparseable kite.terrain/Terrain component payload",
                                    prov
                                });
                                continue;
                            }
                            if (parsed.IsLegacyV1) continue;

                            // W006: Streaming ring & large non-streaming tile diagnostics
                            if (parsed.EnableStreaming) {
                                if (parsed.StreamInRadius < 16.0f || parsed.StreamOutRadius <= parsed.StreamInRadius) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Warning,
                                        "W006",
                                        sceneFile.RelativePath,
                                        entLabel + ".StreamingRing",
                                        "",
                                        "Terrain streaming ring invalid: StreamOutRadius must exceed StreamInRadius (>= 16m)",
                                        prov
                                    });
                                }
                                if (parsed.StreamMaxConcurrentLoads == 0u || parsed.StreamMaxConcurrentLoads > 16u ||
                                    parsed.StreamRamBudgetBytes < 16ull * 1024ull * 1024ull) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Warning,
                                        "W006",
                                        sceneFile.RelativePath,
                                        entLabel + ".StreamingBudget",
                                        "",
                                        "Terrain streaming RAM budget or concurrency out of recommended range",
                                        prov
                                    });
                                }
                            } else if (parsed.Width >= 2049u || parsed.Depth >= 2049u) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning,
                                    "W006",
                                    sceneFile.RelativePath,
                                    entLabel + ".EnableStreaming",
                                    "",
                                    "Large terrain (>= 2049 vertices) has streaming disabled; enable streaming or multi-tile WorldPartition",
                                    prov
                                });
                            }

                            if (isShippingProfile && parsed.DataPath.empty()) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "T001",
                                    sceneFile.RelativePath,
                                    entLabel + ".DataPath",
                                    "",
                                    "Shipping scene references kite.terrain/Terrain with empty .kiteterrain DataPath",
                                    prov
                                });
                            }

                            ParsedTerrainKtdc ktdc{};
                            bool ktdcValid = false;
                            std::filesystem::path ktdcDisk;
                            uint64_t ktdcUuid = 0u;
                            if (!parsed.DataPath.empty()) {
                                ktdcDisk = resolveSnapshotOrAssetDisk(parsed.DataPath, sceneFile.AbsolutePath, &ktdcUuid);
                                if (ktdcDisk.empty()) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Error,
                                        "T001",
                                        sceneFile.RelativePath,
                                        entLabel + ".DataPath",
                                        parsed.DataPath,
                                        "Missing .kiteterrain container '" + parsed.DataPath + "' referenced by scene",
                                        prov
                                    });
                                } else {
                                    const auto ktdcBytes = FileSystem::ReadBinaryFile(ktdcDisk);
                                    std::string kErr;
                                    ktdcValid = !ktdcBytes.empty() && TerrainCooker::ParseKtdcTerrain(ktdcBytes, ktdc, &kErr);
                                    if (!ktdcValid) {
                                        bool containerHeaderOk = false;
                                        if (!ktdcBytes.empty()) {
                                            (void)TerrainCooker::InspectKtdcContainerValidity(ktdcBytes, containerHeaderOk, nullptr);
                                        }
                                        if (containerHeaderOk) {
                                            outDiagnostics.push_back(CookGraphDiagnostic{
                                                CookGraphDiagnosticSeverity::Error,
                                                "W001",
                                                sceneFile.RelativePath,
                                                entLabel + ".DataPath",
                                                parsed.DataPath,
                                                "KTDC TERR container '" + parsed.DataPath +
                                                    "' has corrupt chunk directory or compressed chunk payload: " + kErr,
                                                prov
                                            });
                                        } else {
                                            outDiagnostics.push_back(CookGraphDiagnostic{
                                                CookGraphDiagnosticSeverity::Error,
                                                "T001",
                                                sceneFile.RelativePath,
                                                entLabel + ".DataPath",
                                                parsed.DataPath,
                                                "Corrupt .kiteterrain KTDC container '" + parsed.DataPath + "': " + kErr,
                                                prov
                                            });
                                        }
                                    }
                                }
                            }

                            // T002: MaterialPath and Texture2DArray layer compatibility
                            const std::string& matRef = (ktdcValid && !ktdc.MaterialPath.empty())
                                ? ktdc.MaterialPath : parsed.MaterialPath;
                            if (!matRef.empty() && !IsVirtualPhysicsRef(matRef) &&
                                resolveSnapshotOrAssetDisk(matRef, sceneFile.AbsolutePath).empty()) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "T002",
                                    sceneFile.RelativePath,
                                    entLabel + ".MaterialPath",
                                    matRef,
                                    "Terrain MaterialPath '" + matRef + "' not found in project assets",
                                    prov
                                });
                            }

                            const auto& activeLayers = ktdcValid ? ktdc.Layers : parsed.Layers;
                            struct ChannelRef {
                                uint32_t W = 0u, H = 0u;
                                bool Hdr = false;
                                bool Set = false;
                            };
                            ChannelRef refs[3]{};
                            const char* const chanNames[3]{ "AlbedoPath", "NormalPath", "ORMPath" };

                            for (size_t li = 0; li < activeLayers.size(); ++li) {
                                const std::string* paths[3]{
                                    &activeLayers[li].AlbedoPath,
                                    &activeLayers[li].NormalPath,
                                    &activeLayers[li].ORMPath
                                };
                                for (int c = 0; c < 3; ++c) {
                                    const std::string& texRef = *paths[c];
                                    if (texRef.empty() || IsVirtualPhysicsRef(texRef)) continue;
                                    std::filesystem::path texDisk = resolveSnapshotOrAssetDisk(texRef, sceneFile.AbsolutePath);
                                    const std::string field = entLabel + ".Layers[" + std::to_string(li) + "]." + chanNames[c];
                                    if (texDisk.empty()) {
                                        outDiagnostics.push_back(CookGraphDiagnostic{
                                            CookGraphDiagnosticSeverity::Error,
                                            "T002",
                                            sceneFile.RelativePath,
                                            field,
                                            texRef,
                                            "Missing Terrain layer texture '" + texRef + "'",
                                            prov
                                        });
                                        continue;
                                    }
                                    if (ToLowerAscii(PathToUtf8(texDisk.extension())) == ".kiteasset") {
                                        TextureDescriptor td{};
                                        if (TextureDescriptor::Deserialize(FileSystem::ReadTextFile(texDisk), td) && !td.Source.empty()) {
                                            texDisk = resolveSnapshotOrAssetDisk(td.Source, texDisk);
                                        }
                                    }
                                    if (texDisk.empty()) {
                                        outDiagnostics.push_back(CookGraphDiagnostic{
                                            CookGraphDiagnosticSeverity::Error,
                                            "T002",
                                            sceneFile.RelativePath,
                                            field,
                                            texRef,
                                            "Terrain layer TextureDescriptor points to missing source image for '" + texRef + "'",
                                            prov
                                        });
                                        continue;
                                    }
                                    const auto imgBytes = FileSystem::ReadBinaryFile(texDisk);
                                    ImageInfo info{};
                                    std::string pErr;
                                    if (imgBytes.empty() || !ProbeImageInfo(imgBytes, info, &pErr)) {
                                        outDiagnostics.push_back(CookGraphDiagnostic{
                                            CookGraphDiagnosticSeverity::Error,
                                            "T002",
                                            sceneFile.RelativePath,
                                            field,
                                            texRef,
                                            "Unreadable Terrain layer texture '" + texRef + "': " + pErr,
                                            prov
                                        });
                                        continue;
                                    }
                                    if (!refs[c].Set) {
                                        refs[c] = ChannelRef{ info.Width, info.Height, info.HDR, true };
                                    } else if (refs[c].W != info.Width || refs[c].H != info.Height || refs[c].Hdr != info.HDR) {
                                        outDiagnostics.push_back(CookGraphDiagnostic{
                                            CookGraphDiagnosticSeverity::Error,
                                            "T002",
                                            sceneFile.RelativePath,
                                            field,
                                            texRef,
                                            "Terrain layer texture '" + texRef + "' dimensions/format (" +
                                                std::to_string(info.Width) + "x" + std::to_string(info.Height) +
                                                ") mismatch Texture2DArray slice 0 (" +
                                                std::to_string(refs[c].W) + "x" + std::to_string(refs[c].H) + ")",
                                            prov
                                        });
                                    }
                                }
                            }

                            // T004: Pre-cooked KTDC PHYS heightfield staleness check
                            if (ktdcValid && !ktdcDisk.empty()) {
                                bool hashOk = false;
                                const SHA256Digest ktdcHash = SHA256Hasher::ComputeFile(ktdcDisk, &hashOk);
                                if (hashOk) {
                                    const SHA256Digest expectedKey = TerrainCooker::ComputeTerrainPhysicsProductKey(
                                        ktdcUuid, NormalizeLookupKey(parsed.DataPath), ktdcHash, profileHash);
                                    std::error_code pEc;
                                    std::filesystem::path sidecarPhys = ktdcDisk;
                                    sidecarPhys.replace_extension(".kitephys");
                                    std::filesystem::path appPhys = ktdcDisk;
                                    appPhys += ".kitephys";
                                    std::filesystem::path foundSidecar;
                                    if (std::filesystem::is_regular_file(sidecarPhys, pEc)) foundSidecar = sidecarPhys;
                                    else if (std::filesystem::is_regular_file(appPhys, pEc)) foundSidecar = appPhys;

                                    if (!foundSidecar.empty()) {
                                        const auto physBytes = FileSystem::ReadBinaryFile(foundSidecar);
                                        SectionedBinaryReader physReader;
                                        if (physBytes.empty() || !physReader.Parse(physBytes, "PHYS") ||
                                            physReader.ProductKey() != expectedKey) {
                                            outDiagnostics.push_back(CookGraphDiagnostic{
                                                CookGraphDiagnosticSeverity::Warning,
                                                "T004",
                                                sceneFile.RelativePath,
                                                entLabel + ".PreCookedPhysics",
                                                PathToUtf8(foundSidecar.filename()),
                                                "Pre-cooked KTDC PHYS heightfield blob is stale relative to '" + parsed.DataPath + "'",
                                                prov
                                            });
                                        }
                                    } else if (isShippingProfile) {
                                        const std::filesystem::path cacheRoot = DerivedCacheStore::DefaultCacheRootForProject(snapshot.ProjectPath);
                                        if (std::filesystem::is_directory(cacheRoot, pEc)) {
                                            DerivedCacheStore cache(cacheRoot);
                                            std::vector<uint8_t> cachedPhys;
                                            bool wasCorrupt = false;
                                            if (!cache.TryGet(expectedKey, "PHYS", cachedPhys, &wasCorrupt)) {
                                                outDiagnostics.push_back(CookGraphDiagnostic{
                                                    CookGraphDiagnosticSeverity::Warning,
                                                    "T004",
                                                    sceneFile.RelativePath,
                                                    entLabel + ".PreCookedPhysics",
                                                    parsed.DataPath,
                                                    "Pre-cooked KTDC PHYS heightfield cache entry is missing or stale relative to '" + parsed.DataPath + "'",
                                                    prov
                                                });
                                            }
                                        }
                                    }
                                }

                                // W003: Distant HLOD staleness check (embedded HLOD section vs sidecar/cache .kitehlod)
                                const SHA256Digest expectedHlodKey = TerrainCooker::ComputeTerrainHlodProductKey(
                                    ktdcUuid, NormalizeLookupKey(parsed.DataPath), ktdc.LayrAndHeightHash, profileHash);
                                if (ktdc.HasHlodSection && ktdc.EmbeddedHlodSourceHash != ktdc.LayrAndHeightHash) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Warning,
                                        "W003",
                                        sceneFile.RelativePath,
                                        entLabel + ".DistantHLOD",
                                        parsed.DataPath,
                                        "Embedded 4x4 Distant HLOD hash is stale relative to KTDC TERR LAYR+CHKH stack '" + parsed.DataPath + "'",
                                        prov
                                    });
                                } else {
                                    std::error_code hEc;
                                    std::filesystem::path sidecarHlod = ktdcDisk;
                                    sidecarHlod.replace_extension(".kitehlod");
                                    std::filesystem::path appHlod = ktdcDisk;
                                    appHlod += ".kitehlod";
                                    std::filesystem::path foundSidecarHlod;
                                    if (std::filesystem::is_regular_file(sidecarHlod, hEc)) foundSidecarHlod = sidecarHlod;
                                    else if (std::filesystem::is_regular_file(appHlod, hEc)) foundSidecarHlod = appHlod;

                                    if (!foundSidecarHlod.empty()) {
                                        const auto hlodBytes = FileSystem::ReadBinaryFile(foundSidecarHlod);
                                        SectionedBinaryReader hlodReader;
                                        std::span<const uint8_t> secHlod;
                                        bool sidecarFresh = !hlodBytes.empty() &&
                                            hlodReader.Parse(hlodBytes, "HLOD") &&
                                            hlodReader.ReadSection("HLOD", 1u, secHlod) == SectionedBinaryReader::SectionReadStatus::Ok &&
                                            secHlod.size() >= 48u;
                                        if (sidecarFresh) {
                                            SHA256Digest sidecarHash{};
                                            std::memcpy(sidecarHash.Bytes.data(), secHlod.data() + 8u, 32u);
                                            sidecarFresh = (sidecarHash == ktdc.LayrAndHeightHash);
                                        }
                                        if (!sidecarFresh) {
                                            outDiagnostics.push_back(CookGraphDiagnostic{
                                                CookGraphDiagnosticSeverity::Warning,
                                                "W003",
                                                sceneFile.RelativePath,
                                                entLabel + ".DistantHLOD",
                                                PathToUtf8(foundSidecarHlod.filename()),
                                                "Sidecar .kitehlod distant HLOD is stale relative to '" + parsed.DataPath + "'",
                                                prov
                                            });
                                        }
                                    } else if (isShippingProfile && !ktdc.HasHlodSection) {
                                        const std::filesystem::path cacheRoot = DerivedCacheStore::DefaultCacheRootForProject(snapshot.ProjectPath);
                                        if (std::filesystem::is_directory(cacheRoot, hEc)) {
                                            DerivedCacheStore cache(cacheRoot);
                                            std::vector<uint8_t> cachedHlod;
                                            bool wasCorrupt = false;
                                            if (!cache.TryGet(expectedHlodKey, "HLOD", cachedHlod, &wasCorrupt)) {
                                                outDiagnostics.push_back(CookGraphDiagnostic{
                                                    CookGraphDiagnosticSeverity::Warning,
                                                    "W003",
                                                    sceneFile.RelativePath,
                                                    entLabel + ".DistantHLOD",
                                                    parsed.DataPath,
                                                    "Pre-cooked Distant HLOD cache entry is missing or stale relative to '" + parsed.DataPath + "'",
                                                    prov
                                                });
                                            }
                                        }
                                    }
                                }
                            }
                        } else if (sec.SectionName == kSplinePluginPassiveSection) {
                            std::string payloadText;
                            ParsedPassiveSpline parsedSpline{};
                            const bool decodedOk = !payloadHex.empty() &&
                                TerrainCooker::HexDecode(payloadHex, payloadText) &&
                                SplineCooker::ParsePassiveSplinePayload(payloadText, parsedSpline);

                            std::string invalidReason;
                            bool hasBadTag = decodedOk && (parsedSpline.DefaultSurfaceTagId == 0xFFFFFFFFu);
                            if (decodedOk && !hasBadTag) {
                                for (const auto& cp : parsedSpline.ControlPoints) {
                                    if (cp.SurfaceTagId == 0xFFFFFFFFu) {
                                        hasBadTag = true;
                                        break;
                                    }
                                }
                            }
                            if (!decodedOk) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning,
                                    "T003",
                                    sceneFile.RelativePath,
                                    entLabel + ".kite.spline/Spline",
                                    "",
                                    "Corrupt or unparseable kite.spline/Spline payload",
                                    prov
                                });
                            } else if (SplineCooker::HasDegenerateOrSelfIntersectingSegments(parsedSpline, &invalidReason)) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning,
                                    "T003",
                                    sceneFile.RelativePath,
                                    entLabel + ".ControlPoints",
                                    "",
                                    invalidReason,
                                    prov
                                });
                            } else if (hasBadTag) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning,
                                    "T003",
                                    sceneFile.RelativePath,
                                    entLabel + ".SurfaceTagId",
                                    "",
                                    "Spline references invalid SurfaceTag sentinel ID (0xFFFFFFFF)",
                                    prov
                                });
                            }
                        } else if (sec.SectionName == "KitePlugin_6b6974652e73706c696e652f5761746572526962626f6e") {
                            std::string payloadText;
                            std::string matPath;
                            bool parsedOk = false;
                            if (!payloadHex.empty() && TerrainCooker::HexDecode(payloadHex, payloadText)) {
                                std::istringstream win(payloadText);
                                win.imbue(std::locale::classic());
                                std::string tag, tokMat;
                                uint64_t u64Skip = 0u;
                                float fSkip = 0.0f;
                                if ((win >> tag) && tag == "waterribbon-native-v1" &&
                                    (win >> u64Skip >> fSkip >> fSkip >> fSkip >> fSkip >> fSkip >> fSkip >> fSkip >> tokMat) &&
                                    TerrainCooker::DecodeHexToken(tokMat, matPath)) {
                                    parsedOk = true;
                                }
                            }
                            if (parsedOk && !matPath.empty() && !IsVirtualPhysicsRef(matPath)) {
                                const std::filesystem::path matDisk = resolveSnapshotOrAssetDisk(matPath, sceneFile.AbsolutePath);
                                std::string w002Reason;
                                if (matDisk.empty()) {
                                    w002Reason = "WaterRibbon material graph '" + matPath + "' not found in project assets";
                                } else {
                                    const std::string matText = FileSystem::ReadTextFile(matDisk);
                                    MaterialGraphDocument gDoc{};
                                    MaterialGraphDiagnostic mgDiag{};
                                    if (!MaterialGraph::Parse(matText, gDoc, &mgDiag)) {
                                        w002Reason = "WaterRibbon material graph '" + matPath + "' failed parse: " + mgDiag.Message;
                                    } else {
                                        MaterialGraphBindlessEligibility elig{};
                                        MaterialHLSLSource hlsl{};
                                        if (!MaterialGraphHLSL::EvaluateBindlessEligibility(gDoc, elig, &mgDiag) || !elig.Eligible) {
                                            w002Reason = "WaterRibbon material graph '" + matPath + "' exceeds descriptor/bindless limits: " +
                                                         (!mgDiag.Message.empty() ? mgDiag.Message : elig.Reason);
                                        } else if (!MaterialGraphHLSL::Lower(gDoc, hlsl, &mgDiag)) {
                                            w002Reason = "WaterRibbon material graph '" + matPath + "' failed HLSL lowering: " + mgDiag.Message;
                                        } else if (hlsl.SurfaceFunction.find("KiteSampleEngineWind") == std::string::npos) {
                                            w002Reason = "WaterRibbon material graph '" + matPath + "' must reference WaterRibbonSurface/SceneWind (KiteSampleEngineWind)";
                                        }
                                    }
                                }
                                if (!w002Reason.empty()) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Error,
                                        "W002",
                                        sceneFile.RelativePath,
                                        entLabel + ".MaterialPath",
                                        matPath,
                                        w002Reason,
                                        prov
                                    });
                                }
                            }
                        } else if (sec.SectionName == "KitePlugin_6b6974652e666f6c696167652f466f6c69616765566f6c756d65") {
                            std::string payloadText;
                            ParsedPassiveFoliageVolume parsed{};
                            const bool decodedOk = !payloadHex.empty() &&
                                TerrainCooker::HexDecode(payloadHex, payloadText) &&
                                FoliageCooker::ParsePassiveFoliageVolumePayload(payloadText, parsed);

                            if (!decodedOk) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "F001",
                                    sceneFile.RelativePath,
                                    entLabel + ".kite.foliage/FoliageVolume",
                                    "",
                                    "Corrupt or unparseable kite.foliage/FoliageVolume component payload",
                                    prov
                                });
                                continue;
                            }

                            if (parsed.DataPath.empty()) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "F001",
                                    sceneFile.RelativePath,
                                    entLabel + ".DataPath",
                                    "",
                                    "kite.foliage/FoliageVolume references empty .kitefoliagecells DataPath",
                                    prov
                                });
                                continue;
                            }

                            const std::filesystem::path dataDisk = resolveSnapshotOrAssetDisk(parsed.DataPath, sceneFile.AbsolutePath);
                            if (dataDisk.empty()) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "F001",
                                    sceneFile.RelativePath,
                                    entLabel + ".DataPath",
                                    parsed.DataPath,
                                    "Missing .kitefoliagecells container '" + parsed.DataPath + "'",
                                    prov
                                });
                            } else {
                                const auto bytes = FileSystem::ReadBinaryFile(dataDisk);
                                ParsedFoliageKtdc ktdc{};
                                std::string ktdcErr;
                                if (!FoliageCooker::ParseFoliageKtdc(bytes, ktdc, &ktdcErr)) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Error,
                                        "F001",
                                        sceneFile.RelativePath,
                                        entLabel + ".DataPath",
                                        parsed.DataPath,
                                        "Invalid .kitefoliagecells container '" + parsed.DataPath + "': " + ktdcErr,
                                        prov
                                    });
                                }
                            }
                        }
                    }
                }
            }

            // W005: Validate KTDC WPAR (.kitecell) containers & referenced terrain/foliage tile paths
            for (const auto& cellFile : snapshot.Files) {
                const std::string extLower = ToLowerAscii(PathToUtf8(PathFromUtf8(cellFile.RelativePath).extension()));
                if (extLower != ".kitecell") continue;

                const std::vector<std::string> cellFallbackProv = { cellFile.RelativePath };
                const std::vector<std::string>& cellProv = FindProvenance(graph, cellFile.NormalizedPath, cellFallbackProv);

                const auto cellBytes = FileSystem::ReadBinaryFile(cellFile.AbsolutePath);
                WorldPartitionCellPayload cellPayload{};
                std::string cellErr;
                if (cellBytes.empty() || !WorldPartitionContainer::DeserializeCell(cellBytes, cellPayload, &cellErr)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "W005",
                        cellFile.RelativePath,
                        "WorldPartitionCell",
                        cellFile.RelativePath,
                        "Corrupt KTDC WPAR .kitecell container '" + cellFile.RelativePath + "': " + cellErr,
                        cellProv
                    });
                    continue;
                }

                for (const auto& ref : cellPayload.TerrainTilePaths) {
                    if (!ref.empty() && resolveSnapshotOrAssetDisk(ref, cellFile.AbsolutePath).empty()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning,
                            "W005",
                            cellFile.RelativePath,
                            "WorldPartitionCell.TerrainTilePaths",
                            ref,
                            "WorldPartition cell '" + cellFile.RelativePath + "' references missing terrain tile '" + ref + "'",
                            cellProv
                        });
                    }
                }
                for (const auto& ref : cellPayload.FoliageCellPaths) {
                    if (!ref.empty() && resolveSnapshotOrAssetDisk(ref, cellFile.AbsolutePath).empty()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning,
                            "W005",
                            cellFile.RelativePath,
                            "WorldPartitionCell.FoliageCellPaths",
                            ref,
                            "WorldPartition cell '" + cellFile.RelativePath + "' references missing foliage cell '" + ref + "'",
                            cellProv
                        });
                    }
                }
            }

            // Validate FoliageSpecies (.kiteasset) descriptors (F001-F006)
            for (const auto& spFile : snapshot.Files) {
                const std::string extLower = ToLowerAscii(PathToUtf8(PathFromUtf8(spFile.RelativePath).extension()));
                const bool isSpeciesFile =
                    (extLower == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(spFile.AbsolutePath)) == AssetKind::FoliageSpecies);
                if (!isSpeciesFile) continue;

                const std::vector<std::string> spFallbackProv = { spFile.RelativePath };
                const std::vector<std::string>& spProv = FindProvenance(graph, spFile.NormalizedPath, spFallbackProv);

                FoliageSpeciesAsset sp{};
                if (!FoliageSpeciesAsset::Load(spFile.AbsolutePath, sp)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "F001",
                        spFile.RelativePath,
                        "FoliageSpeciesAsset",
                        spFile.RelativePath,
                        "Failed to parse FoliageSpecies descriptor",
                        spProv
                    });
                    continue;
                }

                // F001: Missing mesh/material reference
                if (sp.MaterialPath.empty() || resolveSnapshotOrAssetDisk(sp.MaterialPath, spFile.AbsolutePath).empty()) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "F001",
                        spFile.RelativePath,
                        "MaterialPath",
                        sp.MaterialPath,
                        "Foliage species references missing MaterialPath '" + sp.MaterialPath + "'",
                        spProv
                    });
                }
                if (sp.MeshPaths[0].empty() || resolveSnapshotOrAssetDisk(sp.MeshPaths[0], spFile.AbsolutePath).empty()) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "F001",
                        spFile.RelativePath,
                        "MeshPaths[0]",
                        sp.MeshPaths[0],
                        "Foliage species references missing LOD0 MeshPaths[0] '" + sp.MeshPaths[0] + "'",
                        spProv
                    });
                }

                // F002: Non-monotonic LOD distances or CullDistance <= 0
                bool invalidLod = (sp.CullDistance <= 0.0f) || (sp.LODCount == 0u) || (sp.LODCount > 4u);
                if (!invalidLod && sp.LODCount > 1u) {
                    for (uint32_t li = 1u; li < sp.LODCount; ++li) {
                        if (!(sp.LODDistances[li] > sp.LODDistances[li - 1u])) {
                            invalidLod = true;
                            break;
                        }
                    }
                }
                if (invalidLod) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "F002",
                        spFile.RelativePath,
                        "LODDistances",
                        sp.Name,
                        "Foliage species has non-monotonic LOD distances, invalid LODCount, or CullDistance <= 0",
                        spProv
                    });
                }

                // F003 (Warning): High-density grass/shrub species with ShadowPolicy::Full or EnableTrunkCollider
                if (sp.DensityPerSqM >= 1.0f &&
                    (sp.ShadowPolicy == FoliageSpeciesShadowPolicy::Full || sp.EnableTrunkCollider)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "F003",
                        spFile.RelativePath,
                        "ShadowPolicy",
                        sp.Name,
                        "High-density foliage species (DensityPerSqM >= 1.0) enables Full shadows or TrunkCollider",
                        spProv
                    });
                }

                // F004 (Warning): Missing DynamicFellingPrefabPath on destructible species or missing impostor on LODCount >= 3
                if (sp.Destructible && sp.DynamicFellingPrefabPath.empty()) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "F004",
                        spFile.RelativePath,
                        "DynamicFellingPrefabPath",
                        sp.Name,
                        "Destructible foliage species has empty DynamicFellingPrefabPath",
                        spProv
                    });
                }
                if (sp.LODCount >= 3u && sp.ImpostorAlbedoPath.empty()) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "F004",
                        spFile.RelativePath,
                        "ImpostorAlbedoPath",
                        sp.Name,
                        "Foliage species with LODCount >= 3 has empty ImpostorAlbedoPath",
                        spProv
                    });
                }

                // F005 (Warning): Excessive procedural grass ring radius or density budget
                if (sp.IsProceduralOnly && (sp.ProceduralRingRadius > 160.0f || sp.DensityPerSqM > 64.0f)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "F005",
                        spFile.RelativePath,
                        "ProceduralRingRadius",
                        sp.Name,
                        "Procedural foliage species exceeds recommended ring radius (>160m) or density (>64/sqm)",
                        spProv
                    });
                }

                // F006 (Error): Inverted scatter bounds or all-zero 8-channel splat mask
                float splatSum = 0.0f;
                for (float w : sp.SplatLayerWeights) splatSum += std::max(0.0f, w);
                if (sp.MinScale > sp.MaxScale || sp.MinSlopeDeg > sp.MaxSlopeDeg ||
                    sp.MinHeight > sp.MaxHeight || splatSum <= 1e-4f) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "F006",
                        spFile.RelativePath,
                        "ScatterBounds",
                        sp.Name,
                        "Foliage species has inverted scale/slope/height bounds or all-zero splat mask weights",
                        spProv
                    });
                }

                // F007 (Warning): Octahedral impostor atlas consistency & missing referenced .kitetex
                const uint32_t impPresent =
                    (!sp.ImpostorAlbedoPath.empty() ? 1u : 0u) +
                    (!sp.ImpostorNormalPath.empty() ? 1u : 0u) +
                    (!sp.ImpostorDepthPath.empty() ? 1u : 0u);
                if (impPresent > 0u && impPresent < 3u) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "F007",
                        spFile.RelativePath,
                        "ImpostorPaths",
                        sp.Name,
                        "Partial octahedral impostor texture set; Albedo, Normal, and Depth paths must all be populated",
                        spProv
                    });
                }
                const std::array<std::pair<const char*, const std::string*>, 3> impChecks = {{
                    { "ImpostorAlbedoPath", &sp.ImpostorAlbedoPath },
                    { "ImpostorNormalPath", &sp.ImpostorNormalPath },
                    { "ImpostorDepthPath", &sp.ImpostorDepthPath }
                }};
                for (const auto& [fieldName, refPtr] : impChecks) {
                    if (!refPtr->empty() &&
                        resolveSnapshotOrAssetDisk(*refPtr, spFile.AbsolutePath).empty()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning,
                            "F007",
                            spFile.RelativePath,
                            fieldName,
                            *refPtr,
                            "Referenced foliage impostor texture '" + *refPtr + "' not found in project snapshot",
                            spProv
                        });
                    }
                }
            }
        }

        void ValidateM36MaterialAssets(const CookSnapshot& snapshot,
                                       const CookGraph& graph,
                                       const AssetLintOptions& options,
                                       bool isShippingProfile,
                                       std::vector<CookGraphDiagnostic>& outDiagnostics) {
            (void)isShippingProfile;
            std::unordered_set<std::string> reachableSet;
            reachableSet.reserve(graph.ReachableRuntimeAssets.size());
            for (const auto& rp : graph.ReachableRuntimeAssets) {
                reachableSet.insert(ToLowerAscii(rp));
            }
            auto isReachable = [&](const std::string& normPath) -> bool {
                return reachableSet.empty() || reachableSet.count(normPath) > 0;
            };
            auto fileExtLower = [](const CookSnapshotFile& f) -> std::string {
                return ToLowerAscii(PathToUtf8(PathFromUtf8(f.RelativePath).extension()));
            };
            auto isMaterialAssetExt = [](std::string_view ext) -> bool {
                return ext == ".kiteasset";
            };

            auto findSnapshotFileByRef = [&](std::string_view rawRef,
                                             const std::filesystem::path& ownerDirRel,
                                             UUID uuid = 0) -> const CookSnapshotFile* {
                if (!rawRef.empty()) {
                    std::string clean(rawRef);
                    std::replace(clean.begin(), clean.end(), '\\', '/');
                    std::string lower = ToLowerAscii(clean);
                    if (const auto it = snapshot.FileIndexByKey.find(lower); it != snapshot.FileIndexByKey.end()) {
                        return &snapshot.Files[it->second];
                    }
                    if (!ownerDirRel.empty()) {
                        const std::string joined = ToLowerAscii((ownerDirRel / PathFromUtf8(clean)).lexically_normal().generic_string());
                        if (const auto it = snapshot.FileIndexByKey.find(joined); it != snapshot.FileIndexByKey.end()) {
                            return &snapshot.Files[it->second];
                        }
                    }
                }
                if (uuid != 0) {
                    for (const auto& candidate : snapshot.Files) {
                        if (candidate.EmbeddedUUID == uuid) {
                            return &candidate;
                        }
                    }
                }
                return nullptr;
            };

            auto fnLookup = [&](std::string_view fnPath,
                                MaterialFunctionDocument& outFnDoc,
                                MaterialGraphDiagnostic* outErr) -> bool {
                if (MaterialFunctionRegistry::IsBuiltinPath(fnPath)) {
                    return MaterialFunctionRegistry::DefaultLookup(fnPath, outFnDoc, outErr);
                }
                if (const auto* f = findSnapshotFileByRef(fnPath, {})) {
                    return MaterialFunctionCodec::Load(f->AbsolutePath, outFnDoc, outErr);
                }
                return MaterialFunctionRegistry::DefaultLookup(fnPath, outFnDoc, outErr);
            };

            // M001 / M002 / M003: Reachable Material, MaterialFunction, and MaterialInstance checks
            struct ScopedLintAssetDir {
                std::filesystem::path Prev;
                bool Active = false;
                explicit ScopedLintAssetDir(const std::filesystem::path& next) : Prev(FileSystem::GetAssetDirectory()) {
                    if (!next.empty()) {
                        FileSystem::SetAssetDirectory(next);
                        Active = true;
                    }
                }
                ~ScopedLintAssetDir() {
                    if (Active) FileSystem::SetAssetDirectory(Prev);
                }
            } lintAssetDirGuard(snapshot.AssetDirectory);

            for (const auto& file : snapshot.Files) {
                if (isMaterialAssetExt(fileExtLower(file)) && isReachable(file.NormalizedPath)) {
                    const auto provIt = graph.ProvenanceByAsset.find(file.NormalizedPath);
                    const std::vector<std::string> prov = (provIt != graph.ProvenanceByAsset.end())
                        ? provIt->second : std::vector<std::string>{ file.RelativePath };
                    const std::filesystem::path ownerDirRel = PathFromUtf8(file.RelativePath).parent_path();
                    const AssetKind kind = AssetDSL::PeekAssetKindFromFile(file.AbsolutePath);

                    if (kind == AssetKind::Material) {
                        const std::string src = FileSystem::ReadTextFile(file.AbsolutePath);
                        AssetDocument assetDoc;
                        if (!AssetDSL::ParseSource(src, assetDoc, nullptr) || !assetDoc.Root) {
                            continue;
                        }
                        if (ToLowerAscii(assetDoc.Root->GetString("type", "")) == "graph") {
                            MaterialGraphDocument graphDoc;
                            MaterialGraphDiagnostic mgErr;
                            if (MaterialGraph::Parse(src, graphDoc, &mgErr)) {
                                MaterialGraphDocument expandedDoc;
                                std::vector<std::string> refFns;
                                if (!MaterialGraphFunctionInliner::ExpandDocument(graphDoc, expandedDoc, refFns, fnLookup, &mgErr)) {
                                    outDiagnostics.push_back(CookGraphDiagnostic{
                                        CookGraphDiagnosticSeverity::Error,
                                        "M001",
                                        file.RelativePath,
                                        mgErr.Field.empty() ? "MaterialFunctionCall" : mgErr.Field,
                                        file.RelativePath,
                                        mgErr.Message,
                                        prov
                                    });
                                } else {
                                    MaterialHLSLSource hlsl;
                                    if (MaterialGraphHLSL::Lower(expandedDoc, hlsl, &mgErr)) {
                                        // M003: validate fixed-slot / root descriptor DWORD budget (<= 64 DWORDs)
                                        const uint32_t estimatedRootDwords = 12u + static_cast<uint32_t>(hlsl.Textures.size()) * 2u;
                                        if (!hlsl.UsesBindlessSpace9 && estimatedRootDwords > 64u) {
                                            outDiagnostics.push_back(CookGraphDiagnostic{
                                                CookGraphDiagnosticSeverity::Error,
                                                "M003",
                                                file.RelativePath,
                                                "RootSignature",
                                                file.RelativePath,
                                                "MaterialGraph root signature estimate (" + std::to_string(estimatedRootDwords) +
                                                " DWORDs) exceeds 64-DWORD D3D12 limit",
                                                prov
                                            });
                                        }
                                    }
                                }
                            }
                        }
                    } else if (kind == AssetKind::MaterialFunction) {
                        MaterialFunctionDocument fnDoc;
                        MaterialGraphDiagnostic fnErr;
                        if (!MaterialFunctionCodec::Load(file.AbsolutePath, fnDoc, &fnErr)) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error,
                                "M001",
                                file.RelativePath,
                                "MaterialFunction",
                                file.RelativePath,
                                fnErr.Message,
                                prov
                            });
                        } else {
                            // Build temporary single-call wrapper graph to detect cyclic/missing/deep function chains
                            MaterialGraphDocument probe;
                            probe.Identity = fnDoc.Identity ? fnDoc.Identity : 1ull;
                            probe.Name = "LintProbe_" + fnDoc.Name;
                            MaterialGraphNode callNode;
                            callNode.ID = 100u;
                            callNode.Type = "MaterialFunctionCall";
                            callNode.Properties.push_back(MaterialNodeProperty{ "functionPath", file.RelativePath });
                            probe.Nodes.push_back(std::move(callNode));
                            MaterialGraphDocument expanded;
                            std::vector<std::string> refs;
                            if (!MaterialGraphFunctionInliner::ExpandDocument(probe, expanded, refs, fnLookup, &fnErr)) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "M001",
                                    file.RelativePath,
                                    "MaterialFunctionCall",
                                    file.RelativePath,
                                    fnErr.Message,
                                    prov
                                });
                            }
                        }
                    } else if (kind == AssetKind::MaterialInstance) {
                        MaterialInstanceDocument inst;
                        MaterialGraphDiagnostic instErr;
                        if (!MaterialInstanceCodec::Load(file.AbsolutePath, inst, &instErr)) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error,
                                "M001",
                                file.RelativePath,
                                "MaterialInstance",
                                file.RelativePath,
                                instErr.Message,
                                prov
                            });
                            continue;
                        }

                        auto instLookup = [&](std::string_view assetPath, UUID assetUUID) -> MaterialInstanceLoadedAsset {
                            MaterialInstanceLoadedAsset loaded;
                            if (const auto* builtin = BuiltinMasterMaterials::FindBuiltin(assetPath)) {
                                loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                                loaded.CanonicalPath = std::string(assetPath);
                                loaded.IdentityUUID = builtin->Identity;
                                loaded.Graph = *builtin;
                                return loaded;
                            }
                            const CookSnapshotFile* f = findSnapshotFileByRef(assetPath, ownerDirRel, assetUUID);
                            if (!f) {
                                loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Missing;
                                return loaded;
                            }
                            loaded.CanonicalPath = f->RelativePath;
                            loaded.IdentityUUID = f->EmbeddedUUID;
                            const AssetKind ak = AssetDSL::PeekAssetKindFromFile(f->AbsolutePath);
                            const std::string text = FileSystem::ReadTextFile(f->AbsolutePath);
                            if (ak == AssetKind::MaterialInstance) {
                                loaded.AssetKind = MaterialInstanceCodec::Parse(text, loaded.Instance, nullptr)
                                    ? MaterialInstanceLoadedAsset::Kind::Instance
                                    : MaterialInstanceLoadedAsset::Kind::Invalid;
                            } else if (ak == AssetKind::Material) {
                                loaded.AssetKind = MaterialGraph::Parse(text, loaded.Graph, nullptr)
                                    ? MaterialInstanceLoadedAsset::Kind::Graph
                                    : MaterialInstanceLoadedAsset::Kind::Invalid;
                            } else {
                                loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                            }
                            return loaded;
                        };

                        ResolvedMaterialInstance resolved;
                        if (!MaterialInstanceResolver::Resolve(inst, file.RelativePath, instLookup, resolved, &instErr)) {
                            const char* mCode = (instErr.Code == "MG_INSTANCE_TYPE_MISMATCH" ||
                                                 instErr.Code == "MG_INSTANCE_COLORSPACE_MISMATCH" ||
                                                 instErr.Code == "MG_INSTANCE_PARAM_UNKNOWN")
                                ? "M002"
                                : ((instErr.Code == "MG_INSTANCE_SWITCH_UNKNOWN") ? "M003" : "M001");
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error,
                                mCode,
                                file.RelativePath,
                                instErr.Field.empty() ? "ParentMaterial" : instErr.Field,
                                inst.ParentMaterialPath,
                                instErr.Code + ": " + instErr.Message,
                                prov
                            });
                            continue;
                        }

                        // M002: Verify scalar/vector, texture, and color-space overrides match master schema
                        for (const auto& [paramName, val] : inst.ScalarOverrides) {
                            const MaterialGraphParameter* masterParam = nullptr;
                            for (const auto& mp : resolved.EffectiveMasterGraph.Parameters) {
                                if (mp.Name == paramName) {
                                    masterParam = &mp;
                                    break;
                                }
                            }
                            if (!masterParam) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "M002",
                                    file.RelativePath,
                                    paramName,
                                    resolved.RootMasterPath,
                                    "MaterialInstance override '" + paramName + "' does not exist in master graph parameters",
                                    prov
                                });
                            } else if (masterParam->Default.Type != val.Type) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "M002",
                                    file.RelativePath,
                                    paramName,
                                    resolved.RootMasterPath,
                                    "MaterialInstance override '" + paramName + "' has mismatched value type vs master parameter",
                                    prov
                                });
                            }
                        }

                        MaterialHLSLSource masterHlsl;
                        MaterialGraphDiagnostic hlslErr;
                        const bool hlslOk = MaterialGraphHLSL::Lower(resolved.EffectiveMasterGraph, masterHlsl, &hlslErr);
                        for (const auto& [slotKey, texPath] : inst.TextureOverrides) {
                            const MaterialHLSLTexture* matchedSlot = nullptr;
                            if (hlslOk) {
                                for (const auto& ht : masterHlsl.Textures) {
                                    if (ht.ParameterName == slotKey || ht.SlotName == slotKey || ht.TextureSymbol == slotKey) {
                                        matchedSlot = &ht;
                                        break;
                                    }
                                }
                            }
                            if (!matchedSlot) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "M002",
                                    file.RelativePath,
                                    slotKey,
                                    texPath,
                                    "MaterialInstance texture override '" + slotKey + "' does not match any TextureParameter2D/slot in master graph",
                                    prov
                                });
                            } else if (const auto* texDescFile = findSnapshotFileByRef(texPath, ownerDirRel)) {
                                if (fileExtLower(*texDescFile) == ".kiteasset" &&
                                    AssetDSL::PeekAssetKindFromFile(texDescFile->AbsolutePath) == AssetKind::Texture) {
                                    TextureDescriptor td;
                                    if (TextureDescriptor::Deserialize(FileSystem::ReadTextFile(texDescFile->AbsolutePath), td)) {
                                        const std::string csLower = ToLowerAscii(matchedSlot->ColorSpace);
                                        const bool slotExpectsLinearOrNormal = (csLower == "normal" || csLower == "linear" || csLower == "data");
                                        const bool texIsLinearOrNormal = (td.Type == "NormalMap" || td.Type == "Data");
                                        const bool slotExpectsSRGB = (csLower == "srgb" || csLower == "color_srgb" || csLower.empty());
                                        const bool texIsSRGB = (td.Type == "Color" || td.Type == "Color_sRGB" || td.Type == "UI");
                                        if ((slotExpectsLinearOrNormal && texIsSRGB) || (slotExpectsSRGB && texIsLinearOrNormal)) {
                                            outDiagnostics.push_back(CookGraphDiagnostic{
                                                CookGraphDiagnosticSeverity::Error,
                                                "M002",
                                                file.RelativePath,
                                                slotKey,
                                                texPath,
                                                "Color-space mismatch: slot '" + slotKey + "' expects '" + matchedSlot->ColorSpace +
                                                "' but texture descriptor has type '" + td.Type + "'",
                                                prov
                                            });
                                        }
                                    }
                                }
                            }
                        }

                        // M003: Unknown StaticSwitch override
                        for (const auto& [swName, swVal] : inst.StaticSwitchOverrides) {
                            (void)swVal;
                            bool foundSwitch = false;
                            for (const auto& node : resolved.EffectiveMasterGraph.Nodes) {
                                if (node.Type == "StaticSwitch") {
                                    for (const auto& prop : node.Properties) {
                                        const std::string propLower = ToLowerAscii(prop.Name);
                                        if (propLower == "parametername" || propLower == "name") {
                                            if (const auto* s = std::get_if<std::string>(&prop.Value); s && *s == swName) {
                                                foundSwitch = true;
                                                break;
                                            }
                                        }
                                    }
                                    if (foundSwitch) {
                                        break;
                                    }
                                }
                            }
                            if (!foundSwitch) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "M003",
                                    file.RelativePath,
                                    swName,
                                    resolved.RootMasterPath,
                                    "MaterialInstance StaticSwitch '" + swName + "' does not exist in master graph",
                                    prov
                                });
                            }
                        }
                    }
                }
            }

            // M004: Cooked .kitetex mip-tail, BCn compliance, and TextureStreamingPool resident-tail budget
            uint64_t totalTailBytes = 0ull;
            for (const auto& file : snapshot.Files) {
                if (fileExtLower(file) != ".kitetex") {
                    continue;
                }
                CookedTextureStreamHeader texHdr{};
                std::string texErr;
                if (!CookedTextureCodec::ReadStreamHeaderFromFile(file.AbsolutePath, texHdr, &texErr) || texHdr.Mips.empty()) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "M004",
                        file.RelativePath,
                        "CookedTexture",
                        file.RelativePath,
                        texErr.empty() ? "Corrupt or unreadable .kitetex header" : texErr,
                        { file.RelativePath }
                    });
                    continue;
                }
                const bool isLookupTex = (texHdr.Meta.Flags & (KITETEX_FLAG_VOLUME_3D | KITETEX_FLAG_IES_LUT)) != 0u;
                if (isLookupTex) {
                    continue;
                }
                const auto& coarsest = texHdr.Mips.back();
                if ((std::max)(coarsest.Width, coarsest.Height) > 64u) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "M004",
                        file.RelativePath,
                        "MipTail",
                        file.RelativePath,
                        "Cooked .kitetex '" + file.RelativePath + "' lacks a <= 64x64 resident mip tail (coarsest is " +
                        std::to_string(coarsest.Width) + "x" + std::to_string(coarsest.Height) + ")",
                        { file.RelativePath }
                    });
                }
                const auto cookedFmt = static_cast<CookedPixelFormat>(texHdr.Meta.Format);
                if (!IsBlockCompressedFormat(cookedFmt) &&
                    (std::max)(texHdr.Meta.Width, texHdr.Meta.Height) > 64u) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "M004",
                        file.RelativePath,
                        "PixelFormat",
                        CookedPixelFormatToString(cookedFmt),
                        "2D cooked texture '" + file.RelativePath + "' (>64px) is not BCn compressed (" +
                        CookedPixelFormatToString(cookedFmt) + ")",
                        { file.RelativePath }
                    });
                }
                for (uint32_t m = texHdr.ResidentTailMip; m < texHdr.Mips.size(); ++m) {
                    totalTailBytes += texHdr.Mips[m].SizeBytes;
                }
            }
            if (totalTailBytes > options.TextureStreamingPoolBudgetBytes) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "M004",
                    "TextureStreamingPool",
                    "BudgetBytes",
                    "TextureStreamingPool",
                    "Total resident mip-tail bytes (" + std::to_string(totalTailBytes) +
                    ") exceed TextureStreamingPool budget (" + std::to_string(options.TextureStreamingPoolBudgetBytes) + ")",
                    {}
                });
            }
        }

        // L001-L004: Open-World Lighting, IES/Cookies, 32x32x32 3D LUTs, DDGI Cascade Budget, M37 Shaders
        void ValidateM37LightingAndColorAssets(const CookSnapshot& snapshot,
                                               const CookGraph& graph,
                                               const AssetLintOptions& options,
                                               bool isShippingProfile,
                                               std::vector<CookGraphDiagnostic>& outDiagnostics) {
            auto fileExtLower = [](const CookSnapshotFile& f) -> std::string {
                return ToLowerAscii(PathToUtf8(PathFromUtf8(f.RelativePath).extension()));
            };
            auto resolveSnapshotFile = [&](std::string_view rawRef,
                                           const std::filesystem::path& ownerDirRel) -> const CookSnapshotFile* {
                if (rawRef.empty()) return nullptr;
                const std::string cleanStr = StripQuotesCopy(rawRef);
                if (cleanStr.empty() || IsVirtualPhysicsRef(cleanStr)) return nullptr;
                const std::string norm = NormalizeLookupKey(cleanStr);
                if (const auto it = snapshot.FileIndexByKey.find(norm); it != snapshot.FileIndexByKey.end()) {
                    return &snapshot.Files[it->second];
                }
                if (!ownerDirRel.empty()) {
                    std::string joinedKey;
                    if (TryNormalizePhysicsAssetPath(cleanStr, ownerDirRel, joinedKey)) {
                        if (const auto it = snapshot.FileIndexByKey.find(joinedKey); it != snapshot.FileIndexByKey.end()) {
                            return &snapshot.Files[it->second];
                        }
                    }
                }
                return nullptr;
            };

            auto validateIESTarget = [&](const std::string& rawRef,
                                         const std::string& sourcePath,
                                         const std::string& fieldPath,
                                         const std::filesystem::path& ownerDirRel,
                                         const std::vector<std::string>& prov) {
                const std::string clean = StripQuotesCopy(rawRef);
                if (clean.empty() || IsVirtualPhysicsRef(clean)) return;
                const CookSnapshotFile* f = resolveSnapshotFile(clean, ownerDirRel);
                if (!f) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        isShippingProfile ? CookGraphDiagnosticSeverity::Error : CookGraphDiagnosticSeverity::Warning,
                        "L001",
                        sourcePath,
                        fieldPath,
                        clean,
                        "Referenced IES photometric profile '" + clean + "' does not exist",
                        prov
                    });
                    return;
                }
                const std::string ext = fileExtLower(*f);
                if (ext == ".kitetex") {
                    const auto bytes = FileSystem::ReadBinaryFile(f->AbsolutePath);
                    std::shared_ptr<DecodedImage> img;
                    std::string deserErr;
                    if (bytes.empty() || !CookedTextureCodec::Deserialize(bytes, img, &deserErr) || !img ||
                        img->IsVolume3D || img->EffectiveFormat() != CookedPixelFormat::RGBA16_FLOAT || img->Mips.empty()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "L001",
                            sourcePath,
                            fieldPath,
                            f->RelativePath,
                            "Corrupt or invalid cooked IES LUT '" + f->RelativePath + "'",
                            prov
                        });
                    }
                    return;
                }
                const std::string text = FileSystem::ReadTextFile(f->AbsolutePath);
                IESProfileData ies{};
                std::string iesErr;
                if (text.empty() || !ParseIESProfileText(text, ies, &iesErr)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "L001",
                        sourcePath,
                        fieldPath,
                        f->RelativePath,
                        "Corrupt or invalid IES photometric profile '" + f->RelativePath + "'" +
                            (iesErr.empty() ? std::string{} : (": " + iesErr)),
                        prov
                    });
                }
            };

            auto validateCookieTarget = [&](const std::string& rawRef,
                                            const std::string& sourcePath,
                                            const std::string& fieldPath,
                                            const std::filesystem::path& ownerDirRel,
                                            const std::vector<std::string>& prov) {
                const std::string clean = StripQuotesCopy(rawRef);
                if (clean.empty() || IsVirtualPhysicsRef(clean)) return;
                const CookSnapshotFile* f = resolveSnapshotFile(clean, ownerDirRel);
                if (!f) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        isShippingProfile ? CookGraphDiagnosticSeverity::Error : CookGraphDiagnosticSeverity::Warning,
                        "L001",
                        sourcePath,
                        fieldPath,
                        clean,
                        "Referenced Light Cookie texture '" + clean + "' does not exist",
                        prov
                    });
                    return;
                }
                const std::string ext = fileExtLower(*f);
                if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(f->AbsolutePath) == AssetKind::Texture) {
                    TextureDescriptor td;
                    if (!TextureDescriptor::Deserialize(FileSystem::ReadTextFile(f->AbsolutePath), td) || td.Source.empty()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "L001",
                            sourcePath,
                            fieldPath,
                            f->RelativePath,
                            "Invalid Light Cookie TextureDescriptor '" + f->RelativePath + "'",
                            prov
                        });
                        return;
                    }
                    const CookSnapshotFile* srcFile = resolveSnapshotFile(td.Source, PathFromUtf8(f->RelativePath).parent_path());
                    if (!srcFile) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "L001",
                            sourcePath,
                            fieldPath,
                            f->RelativePath,
                            "Light Cookie TextureDescriptor source '" + td.Source + "' is missing",
                            prov
                        });
                        return;
                    }
                    const auto imgBytes = FileSystem::ReadBinaryFile(srcFile->AbsolutePath);
                    ImageInfo info{};
                    std::string probeErr;
                    if (imgBytes.empty() || !ProbeImageInfo(imgBytes, info, &probeErr) || info.Width == 0u || info.Height == 0u) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "L001",
                            sourcePath,
                            fieldPath,
                            srcFile->RelativePath,
                            "Corrupt Light Cookie image '" + srcFile->RelativePath + "'",
                            prov
                        });
                    }
                    return;
                }
                if (ext == ".kitetex") {
                    CookedTextureStreamHeader texHdr{};
                    std::string texErr;
                    if (!CookedTextureCodec::ReadStreamHeaderFromFile(f->AbsolutePath, texHdr, &texErr) ||
                        texHdr.Mips.empty() || (texHdr.Meta.Flags & KITETEX_FLAG_VOLUME_3D) != 0u) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "L001",
                            sourcePath,
                            fieldPath,
                            f->RelativePath,
                            "Corrupt or invalid cooked Light Cookie texture '" + f->RelativePath + "'",
                            prov
                        });
                    }
                    return;
                }
                const auto imgBytes = FileSystem::ReadBinaryFile(f->AbsolutePath);
                ImageInfo info{};
                std::string probeErr;
                if (imgBytes.empty() || !ProbeImageInfo(imgBytes, info, &probeErr) || info.Width == 0u || info.Height == 0u) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "L001",
                        sourcePath,
                        fieldPath,
                        f->RelativePath,
                        "Corrupt or unreadable Light Cookie texture '" + f->RelativePath + "'" +
                            (probeErr.empty() ? std::string{} : (": " + probeErr)),
                        prov
                    });
                }
            };

            auto parseIVec3 = [](std::string_view raw, glm::ivec3& outVal) -> bool {
                float fvals[3]{};
                if (!TryParseVecFloatsStrict(raw, 3u, fvals)) return false;
                outVal = glm::ivec3(
                    static_cast<int>(std::llround(fvals[0])),
                    static_cast<int>(std::llround(fvals[1])),
                    static_cast<int>(std::llround(fvals[2])));
                return true;
            };

            // Scan reachable scenes (respecting EditorOnly hierarchy propagation) for L001 and L003
            std::unordered_set<std::string> validatedLightPairs;
            for (const auto& relPath : graph.ReachableRuntimeAssets) {
                const std::string normKey = NormalizeLookupKey(relPath);
                const auto idxIt = snapshot.FileIndexByKey.find(normKey);
                if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
                const CookSnapshotFile& file = snapshot.Files[idxIt->second];
                const std::string extLower = fileExtLower(file);
                if (extLower != ".kitescene") continue;

                const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                SceneData sceneData;
                sceneData.SetPassiveOnlyDocument(true);
                if (!SceneDataDocument::Deserialize(text, sceneData)) continue;

                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();
                const std::vector<std::string> fallbackProv = { file.RelativePath };
                const std::vector<std::string>& prov = FindProvenance(graph, normKey, fallbackProv);

                auto& registry = sceneData.GetRegistry();
                std::unordered_map<uint64_t, bool> directEditorOnly;
                std::unordered_map<uint64_t, uint64_t> parentMap;
                for (auto entHandle : registry.view<IDComponent>()) {
                    const uint64_t eid = static_cast<uint64_t>(registry.get<IDComponent>(entHandle).ID);
                    if (registry.all_of<HierarchyComponent>(entHandle)) {
                        const auto p = registry.get<HierarchyComponent>(entHandle).Parent;
                        if (p != entt::null && registry.valid(p) && registry.all_of<IDComponent>(p)) {
                            parentMap[eid] = static_cast<uint64_t>(registry.get<IDComponent>(p).ID);
                        }
                    }
                    bool edOnly = false;
                    if (const auto* passive = sceneData.GetPassiveSections(Entity{ entHandle, &sceneData })) {
                        for (const auto& sec : *passive) {
                            if (sec.SectionName == "EntityStateComponent") {
                                for (const auto& line : sec.Lines) {
                                    std::string k, v;
                                    if (CodecYaml::TrySplitKeyValue(line, k, v) && k == "EditorOnly") {
                                        const std::string vl = ToLowerAscii(StripQuotesCopy(v));
                                        edOnly = (vl == "true" || vl == "1");
                                    }
                                }
                            }
                        }
                    }
                    directEditorOnly[eid] = edOnly;
                }
                std::unordered_map<uint64_t, bool> effectiveEditorOnly;
                std::function<bool(uint64_t, int)> isEffectiveEditorOnly = [&](uint64_t eid, int depth) -> bool {
                    if (const auto it = effectiveEditorOnly.find(eid); it != effectiveEditorOnly.end()) return it->second;
                    if (depth > 256) return directEditorOnly[eid];
                    bool res = directEditorOnly[eid];
                    if (!res) {
                        if (const auto pIt = parentMap.find(eid); pIt != parentMap.end() && pIt->second != 0) {
                            res = isEffectiveEditorOnly(pIt->second, depth + 1);
                        }
                    }
                    effectiveEditorOnly[eid] = res;
                    return res;
                };

                for (auto entHandle : registry.view<IDComponent>()) {
                    Entity ent{ entHandle, &sceneData };
                    const uint64_t eid = static_cast<uint64_t>(ent.GetUUID());
                    if (isEffectiveEditorOnly(eid, 0)) continue;
                    const auto* passive = sceneData.GetPassiveSections(ent);
                    if (!passive) continue;
                    const std::string entLabel = "Entity[" + std::to_string(eid) + "]";

                    for (const auto& sec : *passive) {
                        if (sec.SectionName == "DirectionalLightComponent" ||
                            sec.SectionName == "PointLightComponent" ||
                            sec.SectionName == "SpotLightComponent" ||
                            sec.SectionName == "RectLightComponent") {
                            for (const auto& line : sec.Lines) {
                                std::string k, v;
                                if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                v = StripQuotesCopy(v);
                                if (v.empty()) continue;
                                const std::string fieldPath = entLabel + "." + sec.SectionName + "." + k;
                                if (k == "IESProfilePath" && (sec.SectionName == "PointLightComponent" || sec.SectionName == "SpotLightComponent")) {
                                    validatedLightPairs.insert(file.RelativePath + "|" + fieldPath);
                                    validateIESTarget(v, file.RelativePath, fieldPath, dirRel, prov);
                                } else if (k == "CookieTexturePath" && (sec.SectionName == "DirectionalLightComponent" ||
                                           sec.SectionName == "SpotLightComponent" || sec.SectionName == "RectLightComponent")) {
                                    validatedLightPairs.insert(file.RelativePath + "|" + fieldPath);
                                    validateCookieTarget(v, file.RelativePath, fieldPath, dirRel, prov);
                                }
                            }
                        } else if (sec.SectionName == "DDGIProbeGridComponent") {
                            bool enabled = true;
                            glm::ivec3 gridDims{ 16, 8, 16 };
                            glm::vec3 gridSpacing{ 2.0f, 2.0f, 2.0f };
                            int cascadeCount = 3;
                            float cascadeScale = 3.0f;
                            float cascadeBlend = 0.15f;
                            int maxProbesPerFrame = 8;
                            bool badDims = false, badSpacing = false, badScale = false, badCount = false, badBlend = false;

                            for (const auto& line : sec.Lines) {
                                std::string k, v;
                                if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                v = StripQuotesCopy(v);
                                if (k == "Enabled") {
                                    const std::string vl = ToLowerAscii(v);
                                    enabled = (vl == "true" || vl == "1");
                                } else if (k == "GridDimensions") {
                                    if (!parseIVec3(v, gridDims)) badDims = true;
                                } else if (k == "GridSpacing") {
                                    float svals[3]{};
                                    if (!TryParseVecFloatsStrict(v, 3u, svals)) badSpacing = true;
                                    else gridSpacing = glm::vec3(svals[0], svals[1], svals[2]);
                                } else if (k == "CascadeCount") {
                                    float fVal = 0.0f;
                                    if (!TryParseFloatStrict(v, fVal)) badCount = true;
                                    else cascadeCount = static_cast<int>(std::llround(fVal));
                                } else if (k == "CascadeSpacingScale") {
                                    if (!TryParseFloatStrict(v, cascadeScale)) badScale = true;
                                } else if (k == "CascadeBlendFraction") {
                                    if (!TryParseFloatStrict(v, cascadeBlend)) badBlend = true;
                                } else if (k == "MaxProbesPerFrame") {
                                    float fVal = 0.0f;
                                    if (TryParseFloatStrict(v, fVal)) {
                                        maxProbesPerFrame = (std::max)(1, static_cast<int>(std::llround(fVal)));
                                    }
                                }
                            }
                            if (!enabled) continue;

                            const std::string nodePath = entLabel + ".DDGIProbeGridComponent";
                            if (badCount || cascadeCount < 1 || cascadeCount > static_cast<int>(RHI::RHIViewTargets::MaxDDGICascades)) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning,
                                    "L003",
                                    file.RelativePath,
                                    nodePath + ".CascadeCount",
                                    std::to_string(cascadeCount),
                                    "DDGI CascadeCount (" + std::to_string(cascadeCount) + ") must be in [1, 3]",
                                    prov
                                });
                            }
                            if (badDims || gridDims.x < 2 || gridDims.y < 2 || gridDims.z < 2 ||
                                gridDims.x > 64 || gridDims.y > 64 || gridDims.z > 64) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning,
                                    "L003",
                                    file.RelativePath,
                                    nodePath + ".GridDimensions",
                                    "",
                                    "DDGI GridDimensions per axis must be in [2, 64]",
                                    prov
                                });
                            }
                            if (badSpacing ||
                                !std::isfinite(gridSpacing.x) || !std::isfinite(gridSpacing.y) || !std::isfinite(gridSpacing.z) ||
                                gridSpacing.x < 0.25f || gridSpacing.y < 0.25f || gridSpacing.z < 0.25f ||
                                gridSpacing.x > 100.0f || gridSpacing.y > 100.0f || gridSpacing.z > 100.0f) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning,
                                    "L003",
                                    file.RelativePath,
                                    nodePath + ".GridSpacing",
                                    "",
                                    "DDGI GridSpacing per axis must be finite and in [0.25m, 100.0m]",
                                    prov
                                });
                            }
                            if (cascadeCount > 1 && (badScale || !std::isfinite(cascadeScale) || cascadeScale < 1.5f || cascadeScale > 8.0f)) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning,
                                    "L003",
                                    file.RelativePath,
                                    nodePath + ".CascadeSpacingScale",
                                    std::to_string(cascadeScale),
                                    "DDGI CascadeSpacingScale (" + std::to_string(cascadeScale) + ") must be in [1.5, 8.0]",
                                    prov
                                });
                            }
                            if (badBlend || !std::isfinite(cascadeBlend) || cascadeBlend < 0.01f || cascadeBlend > 0.5f) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning,
                                    "L003",
                                    file.RelativePath,
                                    nodePath + ".CascadeBlendFraction",
                                    std::to_string(cascadeBlend),
                                    "DDGI CascadeBlendFraction must be in [0.01, 0.5]",
                                    prov
                                });
                            }

                            const uint32_t clampedCascades = static_cast<uint32_t>(std::clamp(cascadeCount, 1, 3));
                            const glm::ivec3 safeDims = glm::clamp(gridDims, glm::ivec3(2), glm::ivec3(64));
                            const uint64_t probesPerCascade = static_cast<uint64_t>(safeDims.x) * safeDims.y * safeDims.z;
                            const uint64_t totalProbes = probesPerCascade * clampedCascades;
                            const auto atlasExtent = RHI::RHIViewTargets::ComputeDDGIAtlasExtent(
                                static_cast<uint32_t>(safeDims.x),
                                static_cast<uint32_t>(safeDims.y),
                                static_cast<uint32_t>(safeDims.z),
                                clampedCascades);
                            uint64_t totalLogicalBytes = 0ull;
                            if (atlasExtent.Valid) {
                                const uint64_t irradBytes = static_cast<uint64_t>(atlasExtent.IrradianceWidth) * atlasExtent.IrradianceHeight * 8ull;
                                const uint64_t distBytes = static_cast<uint64_t>(atlasExtent.DistanceWidth) * atlasExtent.DistanceHeight * 8ull;
                                const uint32_t clampedBatch = std::clamp(static_cast<uint32_t>(maxProbesPerFrame), 1u, 32u);
                                const uint32_t capCols = (std::min)(6u, clampedBatch);
                                const uint32_t capRows = (clampedBatch + capCols - 1u) / capCols;
                                const uint64_t capW = static_cast<uint64_t>(capCols) * 6u * 16u;
                                const uint64_t capH = static_cast<uint64_t>(capRows) * 16u;
                                const uint64_t scratchBytes = capW * capH * 12ull;
                                totalLogicalBytes = irradBytes + distBytes + scratchBytes;
                            }
                            if (!atlasExtent.Valid ||
                                totalProbes > RHI::RHIViewTargets::MaxDDGIProbes ||
                                totalLogicalBytes > options.DDGICascadeAtlasBudgetBytes) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning,
                                    "L003",
                                    file.RelativePath,
                                    nodePath + ".DDGICascadeAtlas",
                                    std::to_string(totalLogicalBytes),
                                    "DDGICascadeAtlas VRAM/probe budget exceeded (probes=" + std::to_string(totalProbes) +
                                        ", bytes=" + std::to_string(totalLogicalBytes) + ", budget=" +
                                        std::to_string(options.DDGICascadeAtlasBudgetBytes) + ")",
                                    prov
                                });
                            }
                        }
                    }
                }
            }

            // Cover non-scene edges (e.g. Prefabs) carrying IESProfilePath / CookieTexturePath
            for (const auto& edge : graph.Edges) {
                if (edge.Requirement == AssetEdgeRequirement::EditorOnly) continue;
                const std::string key = edge.SourcePath + "|" + edge.SourceFieldOrNode;
                if (validatedLightPairs.contains(key)) continue;
                const std::filesystem::path ownerDirRel = PathFromUtf8(edge.SourcePath).parent_path();
                const std::vector<std::string> prov = FindProvenance(
                    graph, NormalizeLookupKey(edge.SourcePath), { edge.SourcePath });
                if (edge.SourceFieldOrNode.ends_with(".IESProfilePath")) {
                    validateIESTarget(edge.TargetPath, edge.SourcePath, edge.SourceFieldOrNode, ownerDirRel, prov);
                } else if (edge.SourceFieldOrNode.ends_with(".CookieTexturePath")) {
                    validateCookieTarget(edge.TargetPath, edge.SourcePath, edge.SourceFieldOrNode, ownerDirRel, prov);
                }
            }

            // L002: Validate configured ColorLUTPath (must be valid 32x32x32 .cube or 32x32x32 3D .kitetex)
            auto validateColorLUTFile = [&](const std::string& rawRef,
                                            const std::string& sourcePath,
                                            const std::string& fieldPath,
                                            const std::vector<std::string>& prov) {
                const std::string clean = StripQuotesCopy(rawRef);
                if (clean.empty() || IsVirtualPhysicsRef(clean)) return;
                const CookSnapshotFile* f = resolveSnapshotFile(clean, {});
                if (!f) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "L002",
                        sourcePath,
                        fieldPath,
                        clean,
                        "Configured 3D Color Grading LUT '" + clean + "' could not be resolved in project",
                        prov
                    });
                    return;
                }
                const std::string ext = fileExtLower(*f);
                if (ext == ".cube") {
                    const std::string cubeText = FileSystem::ReadTextFile(f->AbsolutePath);
                    ColorGradingLUTData lut{};
                    std::string lutErr;
                    if (cubeText.empty() || !ParseCubeLUTText(cubeText, lut, &lutErr)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "L002",
                            sourcePath,
                            fieldPath,
                            f->RelativePath,
                            "Invalid 3D Color Grading LUT '" + f->RelativePath + "'" +
                                (lutErr.empty() ? std::string{} : (": " + lutErr)),
                            prov
                        });
                    } else if (lut.Size != kCanonicalColorLUTSize) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "L002",
                            sourcePath,
                            fieldPath,
                            f->RelativePath,
                            "3D Color Grading LUT '" + f->RelativePath + "' has size " +
                                std::to_string(lut.Size) + "^3 (expected canonical 32x32x32)",
                            prov
                        });
                    }
                    return;
                }
                if (ext == ".kitetex") {
                    const auto bytes = FileSystem::ReadBinaryFile(f->AbsolutePath);
                    std::shared_ptr<DecodedImage> img;
                    std::string deserErr;
                    if (bytes.empty() || !CookedTextureCodec::Deserialize(bytes, img, &deserErr) || !img ||
                        !img->IsVolume3D || img->EffectiveFormat() != CookedPixelFormat::RGBA16_FLOAT ||
                        img->Mips.empty() ||
                        img->Mips[0].Width != kCanonicalColorLUTSize ||
                        img->Mips[0].Height != kCanonicalColorLUTSize ||
                        img->Mips[0].Depth != kCanonicalColorLUTSize) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "L002",
                            sourcePath,
                            fieldPath,
                            f->RelativePath,
                            "Cooked 3D Color Grading LUT '" + f->RelativePath + "' is invalid or not 32x32x32 RGBA16_FLOAT",
                            prov
                        });
                    }
                    return;
                }
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "L002",
                    sourcePath,
                    fieldPath,
                    f->RelativePath,
                    "Unsupported 3D Color Grading LUT format '" + ext + "' (expected 32x32x32 .cube or .kitetex)",
                    prov
                });
            };

            std::unordered_set<std::string> checkedLutFiles;
            if (!snapshot.Config.RenderSettings.ColorLUTPath.empty()) {
                const std::string projName = snapshot.ProjectPath.filename().empty()
                    ? PathToUtf8(snapshot.ProjectPath)
                    : PathToUtf8(snapshot.ProjectPath.filename());
                const std::string lutNorm = NormalizeLookupKey(snapshot.Config.RenderSettings.ColorLUTPath);
                checkedLutFiles.insert(lutNorm);
                validateColorLUTFile(
                    snapshot.Config.RenderSettings.ColorLUTPath,
                    projName,
                    "RenderSettings.ColorLUTPath",
                    { projName });
            }
            for (const auto& relPath : graph.ReachableRuntimeAssets) {
                const std::string normKey = NormalizeLookupKey(relPath);
                if (checkedLutFiles.contains(normKey)) continue;
                const auto idxIt = snapshot.FileIndexByKey.find(normKey);
                if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
                const CookSnapshotFile& f = snapshot.Files[idxIt->second];
                if (fileExtLower(f) == ".cube") {
                    checkedLutFiles.insert(normKey);
                    validateColorLUTFile(f.RelativePath, f.RelativePath, "ColorLUT3D", FindProvenance(graph, normKey, { f.RelativePath }));
                }
            }
            for (const auto& f : snapshot.Files) {
                if (fileExtLower(f) != ".kitetex") continue;
                CookedTextureStreamHeader hdr{};
                if (CookedTextureCodec::ReadStreamHeaderFromFile(f.AbsolutePath, hdr, nullptr) &&
                    (hdr.Meta.Flags & KITETEX_FLAG_VOLUME_3D) != 0u &&
                    !checkedLutFiles.contains(f.NormalizedPath)) {
                    checkedLutFiles.insert(f.NormalizedPath);
                    validateColorLUTFile(f.RelativePath, f.RelativePath, "ColorLUT3D", { f.RelativePath });
                }
            }

            // L004: Physical Atmosphere, Volumetric Cloud, or Post-Process shader prewarm missing or >64-DWORD violation
            if (options.ValidateM37ShaderPrewarm) {
                std::filesystem::path shaderDir = options.ShaderDirectory;
                std::error_code ec;
                if (shaderDir.empty()) {
                    static const std::filesystem::path kShaderProbes[] = {
                        "Engine/Resources/Shaders",
                        "../../Engine/Resources/Shaders",
                        "../../../Engine/Resources/Shaders",
                        "Resources/Shaders"
                    };
                    for (const auto& probe : kShaderProbes) {
                        if (std::filesystem::is_directory(probe, ec)) {
                            shaderDir = probe;
                            break;
                        }
                    }
                }
                if (!options.ShaderDirectory.empty() && !std::filesystem::is_directory(options.ShaderDirectory, ec)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "L004",
                        PathToUtf8(options.ShaderDirectory),
                        "ShaderPrewarmer",
                        "missing_shader",
                        "Configured ShaderDirectory does not exist: " + PathToUtf8(options.ShaderDirectory),
                        {}
                    });
                } else if (!shaderDir.empty()) {
                    std::vector<M37ShaderAuditIssue> issues;
                    const std::unordered_set<std::string>* prewarmPtr = options.PrewarmedShaderVirtualPaths.empty()
                        ? nullptr : &options.PrewarmedShaderVirtualPaths;
                    if (!ShaderPrewarmer::AuditM37Shaders(shaderDir, issues, prewarmPtr)) {
                        for (const auto& issue : issues) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error,
                                "L004",
                                issue.Filename,
                                issue.EntryPoint,
                                issue.ReasonCode,
                                issue.Message,
                                {}
                            });
                        }
                    }
                }
            }
        }

    } // namespace

    bool AssetLinter::ResolveProfile(const ProjectConfig& config,
                                     std::string_view requestedName,
                                     ProjectCookProfileConfig& outProfile,
                                     std::string& outResolvedName) {
        std::string target = requestedName.empty()
            ? (config.DefaultCookProfile.empty() ? std::string("Development") : config.DefaultCookProfile)
            : std::string(requestedName);

        std::string lower = ToLowerAscii(target);
        if (lower == "dev") {
            target = "Development";
            lower = "development";
        } else if (lower == "ship") {
            target = "Shipping";
            lower = "shipping";
        }

        for (const auto& p : config.CookProfiles) {
            if (ToLowerAscii(p.Name) == lower) {
                outProfile = p;
                outResolvedName = p.Name;
                return true;
            }
        }
        return false;
    }

    std::string AssetLintReport::FormatText() const {
        std::ostringstream out;
        out << "KiteCooker lint " << (Passed() ? "PASS" : "FAIL")
            << " [" << (ProfileName.empty() ? "Default" : ProfileName) << "]: "
            << ErrorCount << " errors, " << WarningCount << " warnings ("
            << ReachableAssetCount << " reachable, "
            << ExcludedEditorOnlyAssetCount << " editor-only excluded)\n";

        for (const auto& d : Diagnostics) {
            out << "  [" << (d.Severity == CookGraphDiagnosticSeverity::Error ? "ERROR" : "WARN") << "] "
                << d.Code << " " << d.SourcePath;
            if (!d.FieldOrNode.empty()) out << " (" << d.FieldOrNode << ")";
            if (!d.TargetPath.empty()) out << " -> " << d.TargetPath;
            out << ": " << d.Message << "\n";
            if (!d.ProvenanceChain.empty()) {
                out << "    provenance: ";
                for (size_t i = 0; i < d.ProvenanceChain.size(); ++i) {
                    if (i > 0) out << " -> ";
                    out << d.ProvenanceChain[i];
                }
                out << "\n";
            }
        }
        return out.str();
    }

    std::string AssetLintReport::FormatJsonV1() const {
        std::ostringstream out;
        out << "{\"schemaVersion\":" << SchemaVersion
            << ",\"profile\":\"" << EscapeJsonString(ProfileName) << "\""
            << ",\"status\":\"" << (Passed() ? "pass" : "fail") << "\""
            << ",\"exitCode\":" << static_cast<int>(ExitCode)
            << ",\"warningsAsErrors\":" << (WarningsAsErrors ? "true" : "false")
            << ",\"errorCount\":" << ErrorCount
            << ",\"warningCount\":" << WarningCount
            << ",\"reachableAssetCount\":" << ReachableAssetCount
            << ",\"excludedEditorOnlyAssetCount\":" << ExcludedEditorOnlyAssetCount
            << ",\"prunedEditorOnlyEntityCount\":" << PrunedEditorOnlyEntityCount
            << ",\"diagnostics\":[";
        for (size_t i = 0; i < Diagnostics.size(); ++i) {
            const auto& d = Diagnostics[i];
            if (i > 0) out << ",";
            out << "{\"severity\":\"" << (d.Severity == CookGraphDiagnosticSeverity::Error ? "error" : "warning") << "\""
                << ",\"code\":\"" << EscapeJsonString(d.Code) << "\""
                << ",\"sourcePath\":\"" << EscapeJsonString(d.SourcePath) << "\""
                << ",\"fieldOrNode\":\"" << EscapeJsonString(d.FieldOrNode) << "\""
                << ",\"targetPath\":\"" << EscapeJsonString(d.TargetPath) << "\""
                << ",\"message\":\"" << EscapeJsonString(d.Message) << "\""
                << ",\"provenance\":[";
            for (size_t j = 0; j < d.ProvenanceChain.size(); ++j) {
                if (j > 0) out << ",";
                out << "\"" << EscapeJsonString(d.ProvenanceChain[j]) << "\"";
            }
            out << "]}";
        }
        out << "]}";
        return out.str();
    }

    AssetLintReport AssetLinter::LintSnapshot(const CookSnapshot& snapshot,
                                              const CookGraph& graph,
                                              const AssetLintOptions& options) {
        AssetLintReport report;
        report.SchemaVersion = 1;
        report.ProjectPath = PathToUtf8(snapshot.ProjectPath);
        report.WarningsAsErrors = options.WarningsAsErrors;
        report.ReachableAssetCount = graph.ReachableRuntimeAssets.size();
        report.ExcludedEditorOnlyAssetCount = graph.EditorOnlyExcludedAssets.size();
        report.PrunedEditorOnlyEntityCount = graph.PrunedEditorOnlyEntityCount;
        report.Diagnostics = graph.Diagnostics;

        ProjectCookProfileConfig profile{};
        std::string resolvedProfileName;
        bool profileValid = ResolveProfile(snapshot.Config, options.ProfileName, profile, resolvedProfileName);
        report.ProfileName = profileValid
            ? resolvedProfileName
            : (options.ProfileName.empty()
                   ? (snapshot.Config.DefaultCookProfile.empty() ? std::string("Development") : snapshot.Config.DefaultCookProfile)
                   : options.ProfileName);

        const std::string projRelName = snapshot.ProjectPath.filename().empty()
            ? PathToUtf8(snapshot.ProjectPath)
            : PathToUtf8(snapshot.ProjectPath.filename());

        if (!profileValid) {
            report.Diagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error,
                "LINT_INVALID_PROFILE",
                projRelName,
                "CookProfiles",
                report.ProfileName,
                "Requested cook profile '" + report.ProfileName + "' is not defined in ProjectConfig",
                { projRelName }
            });
        } else {
            if (profile.MaxTextureResolution == 0) {
                profileValid = false;
                report.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "LINT_INVALID_PROFILE",
                    projRelName,
                    "CookProfiles." + resolvedProfileName + ".MaxTextureResolution",
                    resolvedProfileName,
                    "Cook profile '" + resolvedProfileName + "' has MaxTextureResolution == 0",
                    { projRelName }
                });
            }
            const std::string compPolicyLower = ToLowerAscii(profile.TextureCompressionPolicy);
            if (compPolicyLower != "bcn" && compPolicyLower != "uncompressed") {
                profileValid = false;
                report.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "LINT_INVALID_PROFILE",
                    projRelName,
                    "CookProfiles." + resolvedProfileName + ".TextureCompressionPolicy",
                    profile.TextureCompressionPolicy,
                    "Unsupported TextureCompressionPolicy '" + profile.TextureCompressionPolicy + "' (expected BCn or Uncompressed)",
                    { projRelName }
                });
            }
            if (profile.CompressionLevel < 0 || profile.CompressionLevel > 12) {
                profileValid = false;
                report.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "LINT_INVALID_PROFILE",
                    projRelName,
                    "CookProfiles." + resolvedProfileName + ".CompressionLevel",
                    std::to_string(profile.CompressionLevel),
                    "CompressionLevel must be in [0..12]",
                    { projRelName }
                });
            }
        }

        if (graph.EntryRoots.empty()) {
            bool hasMissingEntryErr = false;
            for (const auto& d : report.Diagnostics) {
                if (d.Severity == CookGraphDiagnosticSeverity::Error &&
                    (d.Code == "LINT_MISSING_REQUIRED" || d.Code == "LINT_INVALID_PROJECT" || d.Code == "LINT_PATH_ESCAPE")) {
                    hasMissingEntryErr = true;
                    break;
                }
            }
            if (!hasMissingEntryErr) {
                report.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning,
                    "LINT_NO_ENTRY_ROOTS",
                    projRelName,
                    "StartScene",
                    "",
                    "Project defines no StartScene, IncludedScenes, or DynamicAssetRoots",
                    { projRelName }
                });
            }
        }

        for (const auto& edge : graph.Edges) {
            if (edge.Requirement != AssetEdgeRequirement::OptionalWithFallback) continue;
            if (edge.TargetKind == CookTargetKind::PhysicsMaterial ||
                edge.TargetKind == CookTargetKind::NavMesh) {
                continue; // Reported with physics P003 or navigation rules N001-N004
            }
            if (edge.SourceFieldOrNode.ends_with(".IESProfilePath") ||
                edge.SourceFieldOrNode.ends_with(".CookieTexturePath") ||
                edge.SourceFieldOrNode == "RenderSettings.ColorLUTPath") {
                continue; // Reported authoritatively by L001 / L002
            }
            if (edge.TargetPath.empty() || edge.TargetPath.rfind("rt://", 0) == 0 ||
                edge.TargetPath.rfind("builtin://", 0) == 0 || edge.TargetPath.rfind("inline:", 0) == 0) {
                continue;
            }
            const std::string targetNorm = NormalizeLookupKey(edge.TargetPath);
            if (!snapshot.FileIndexByKey.contains(targetNorm)) {
                const std::string srcNorm = NormalizeLookupKey(edge.SourcePath);
                std::vector<std::string> prov = FindProvenance(graph, srcNorm, { edge.SourcePath });
                prov.push_back(edge.TargetPath);
                report.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning,
                    "LINT_MISSING_OPTIONAL_REF",
                    edge.SourcePath,
                    edge.SourceFieldOrNode,
                    edge.TargetPath,
                    "Optional target '" + edge.TargetPath + "' is missing; runtime fallback will be used",
                    std::move(prov)
                });
            }
        }

        if (options.ValidateTextures && profileValid) {
            for (const auto& relPath : graph.ReachableRuntimeAssets) {
                const std::string normKey = NormalizeLookupKey(relPath);
                const auto idxIt = snapshot.FileIndexByKey.find(normKey);
                if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) {
                    continue;
                }
                const CookSnapshotFile& file = snapshot.Files[idxIt->second];
                const std::string extLower = ToLowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension()));
                const std::vector<std::string> fallbackProv = { file.RelativePath };
                const std::vector<std::string>& prov = FindProvenance(graph, normKey, fallbackProv);

                if (extLower == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(file.AbsolutePath) == AssetKind::Texture) {
                    const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                    TextureDescriptor desc;
                    if (!TextureDescriptor::Deserialize(text, desc)) {
                        report.Diagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_INVALID_PROFILE_TEXTURE",
                            file.RelativePath,
                            "TextureDescriptor",
                            file.RelativePath,
                            "Failed to deserialize TextureDescriptor '" + file.RelativePath + "'",
                            prov
                        });
                        continue;
                    }
                    if (!IsValidDescriptorType(desc.Type)) {
                        report.Diagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_INVALID_PROFILE_TEXTURE",
                            file.RelativePath,
                            "type",
                            desc.Type,
                            "Unsupported TextureDescriptor type '" + desc.Type + "'",
                            prov
                        });
                    }
                    if (!IsValidDescriptorCompression(desc.Compression)) {
                        report.Diagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_INVALID_PROFILE_TEXTURE",
                            file.RelativePath,
                            "compression",
                            desc.Compression,
                            "Unsupported TextureDescriptor compression '" + desc.Compression + "'",
                            prov
                        });
                    }
                    if (desc.MaxResolution == 0) {
                        report.Diagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_INVALID_PROFILE_TEXTURE",
                            file.RelativePath,
                            "maxResolution",
                            "0",
                            "TextureDescriptor maxResolution must be greater than 0",
                            prov
                        });
                    }
                    continue;
                }

                if (IsImageExtension(extLower)) {
                    const auto bytes = FileSystem::ReadBinaryFile(file.AbsolutePath);
                    ImageInfo info;
                    std::string probeErr;
                    if (!ProbeImageInfo(bytes, info, &probeErr)) {
                        report.Diagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_INVALID_PROFILE_TEXTURE",
                            file.RelativePath,
                            "ImageHeader",
                            file.RelativePath,
                            "Corrupt or unreadable image '" + file.RelativePath + "': " + probeErr,
                            prov
                        });
                        continue;
                    }

                    if (info.Width > profile.MaxTextureResolution || info.Height > profile.MaxTextureResolution) {
                        if (profile.RejectOversizedTextures) {
                            report.Diagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error,
                                "LINT_INVALID_PROFILE_TEXTURE",
                                file.RelativePath,
                                "Resolution",
                                std::to_string(info.Width) + "x" + std::to_string(info.Height),
                                "Texture '" + file.RelativePath + "' (" + std::to_string(info.Width) + "x" +
                                std::to_string(info.Height) + ") exceeds profile '" + resolvedProfileName +
                                "' MaxTextureResolution (" + std::to_string(profile.MaxTextureResolution) +
                                ") with RejectOversizedTextures=true",
                                prov
                            });
                        } else {
                            report.Diagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Warning,
                                "LINT_OVERSIZED_TEXTURE_WILL_DOWNSCALE",
                                file.RelativePath,
                                "Resolution",
                                std::to_string(info.Width) + "x" + std::to_string(info.Height),
                                "Texture '" + file.RelativePath + "' (" + std::to_string(info.Width) + "x" +
                                std::to_string(info.Height) + ") exceeds profile '" + resolvedProfileName +
                                "' MaxTextureResolution (" + std::to_string(profile.MaxTextureResolution) +
                                "); will downscale during cook",
                                prov
                            });
                        }
                    }
                }
            }
        }

        ValidatePhysicsAssets(snapshot, graph, report.Diagnostics);
        const bool isShippingProfile = (ToLowerAscii(report.ProfileName) == "shipping");
        ValidateNavigationAssets(snapshot, graph, isShippingProfile, report.Diagnostics);
        ValidateTerrainAndSplineAssets(snapshot, graph, profile, isShippingProfile, report.Diagnostics);

        if (options.ValidateNaniteGeometry) {
            ValidateNaniteGeometryAndMaterials(
                snapshot, graph, profile, resolvedProfileName, profileValid, projRelName, options, report.Diagnostics);
            ValidateVSMAndSkeletalNanite(
                snapshot, graph, profile, resolvedProfileName, profileValid, projRelName, report.Diagnostics);
            Detail::ValidateNaniteLandscapeAndSplatAssets(
                snapshot, graph, profile, isShippingProfile, report.Diagnostics);
        }
        ValidateM36MaterialAssets(snapshot, graph, options, isShippingProfile, report.Diagnostics);
        if (options.ValidateLightingAndColorAssets) {
            ValidateM37LightingAndColorAssets(snapshot, graph, options, isShippingProfile, report.Diagnostics);
        }
        Detail::ValidateM38AnimationAssets(snapshot, graph, isShippingProfile, report.Diagnostics);
        Detail::ValidateM39VFXAssets(snapshot, graph, isShippingProfile, report.Diagnostics);
        Detail::ValidateM46AtmosphereAssets(snapshot, graph, isShippingProfile, report.Diagnostics);
        Detail::ValidateM47RayTracingAssets(snapshot, graph, options, isShippingProfile, report.Diagnostics);
        Detail::ValidateM48WaterAssets(snapshot, graph, options, isShippingProfile, report.Diagnostics);
        Detail::ValidateM49TerrainClipmapAssets(snapshot, graph, options, isShippingProfile, report.Diagnostics);
        Detail::ValidateM51MaterialAssets(snapshot, graph, options, isShippingProfile, report.Diagnostics);
        std::set<uint64_t> worldIds;
        bool hasWorld = false;
        for (auto& path : graph.ReachableRuntimeAssets) {
            if (!ToLowerAscii(path).ends_with(".kitescene")) continue;
            auto it = snapshot.FileIndexByKey.find(NormalizeLookupKey(path));
            if (it != snapshot.FileIndexByKey.end() && it->second < snapshot.Files.size())
                hasWorld |= Detail::ValidateWorldSource(path,FileSystem::ReadTextFile(snapshot.Files[it->second].AbsolutePath),
                                                        worldIds,report.Diagnostics);
        }
        if (hasWorld && isShippingProfile && options.ValidateM37ShaderPrewarm)
            Detail::ValidateWorldShaders(options,report.Diagnostics);

        std::sort(report.Diagnostics.begin(), report.Diagnostics.end(),
                  [](const CookGraphDiagnostic& a, const CookGraphDiagnostic& b) {
                      if (a.Severity != b.Severity) {
                          return static_cast<int>(a.Severity) > static_cast<int>(b.Severity);
                      }
                      if (a.SourcePath != b.SourcePath) return a.SourcePath < b.SourcePath;
                      if (a.FieldOrNode != b.FieldOrNode) return a.FieldOrNode < b.FieldOrNode;
                      if (a.Code != b.Code) return a.Code < b.Code;
                      if (a.TargetPath != b.TargetPath) return a.TargetPath < b.TargetPath;
                      return a.Message < b.Message;
                  });
        report.Diagnostics.erase(
            std::unique(report.Diagnostics.begin(), report.Diagnostics.end()),
            report.Diagnostics.end());

        report.ErrorCount = 0;
        report.WarningCount = 0;
        for (const auto& d : report.Diagnostics) {
            if (d.Severity == CookGraphDiagnosticSeverity::Error) {
                report.ErrorCount++;
            } else {
                report.WarningCount++;
            }
        }

        const bool failed = report.ErrorCount > 0 || (options.WarningsAsErrors && report.WarningCount > 0);
        report.ExitCode = failed ? LintExitCode::LintFailed : LintExitCode::Pass;
        return report;
    }

    AssetLintReport AssetLinter::LintProject(const std::filesystem::path& projectPath,
                                             const AssetLintOptions& options,
                                             CookSnapshot* outSnapshot,
                                             CookGraph* outGraph) {
        try {
            AssetLintReport earlyReport;
            earlyReport.SchemaVersion = 1;
            earlyReport.ProjectPath = PathToUtf8(projectPath);
            earlyReport.ProfileName = options.ProfileName;
            earlyReport.WarningsAsErrors = options.WarningsAsErrors;

            std::error_code ec;
            if (projectPath.empty() || !std::filesystem::is_regular_file(projectPath, ec)) {
                earlyReport.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "LINT_MISSING_PROJECT",
                    PathToUtf8(projectPath),
                    "Project",
                    PathToUtf8(projectPath),
                    "Project file does not exist: " + PathToUtf8(projectPath),
                    {}
                });
                earlyReport.ErrorCount = 1;
                earlyReport.ExitCode = LintExitCode::CliOrProjectError;
                return earlyReport;
            }

            CookSnapshot snapshot;
            const bool captured = CookGraphBuilder::CaptureSnapshot(projectPath, snapshot, options.GraphOptions);
            if (!captured) {
                earlyReport.Diagnostics = snapshot.CaptureDiagnostics;
                earlyReport.ErrorCount = 0;
                earlyReport.WarningCount = 0;
                bool isProjectLoadFailure = false;
                for (const auto& d : earlyReport.Diagnostics) {
                    if (d.Severity == CookGraphDiagnosticSeverity::Error) {
                        earlyReport.ErrorCount++;
                        if (d.Code == "LINT_INVALID_PROJECT") {
                            isProjectLoadFailure = true;
                        }
                    } else {
                        earlyReport.WarningCount++;
                    }
                }
                earlyReport.ExitCode = isProjectLoadFailure
                    ? LintExitCode::CliOrProjectError
                    : LintExitCode::LintFailed;
                if (outSnapshot) *outSnapshot = std::move(snapshot);
                if (outGraph) {
                    outGraph->Diagnostics = earlyReport.Diagnostics;
                }
                return earlyReport;
            }

            CookGraph graph;
            CookGraphBuilder::BuildGraph(snapshot, graph, options.GraphOptions);
            AssetLintReport report = LintSnapshot(snapshot, graph, options);

            if (outSnapshot) *outSnapshot = std::move(snapshot);
            if (outGraph) *outGraph = std::move(graph);
            return report;
        } catch (const std::exception& ex) {
            AssetLintReport ioReport;
            ioReport.SchemaVersion = 1;
            ioReport.ProjectPath = PathToUtf8(projectPath);
            ioReport.ProfileName = options.ProfileName;
            ioReport.WarningsAsErrors = options.WarningsAsErrors;
            ioReport.Diagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error,
                "LINT_INTERNAL_IO_ERROR",
                PathToUtf8(projectPath),
                "AssetLinter",
                "",
                std::string("Internal or I/O failure during asset lint: ") + ex.what(),
                {}
            });
            ioReport.ErrorCount = 1;
            ioReport.ExitCode = LintExitCode::InternalIOError;
            return ioReport;
        }
    }

    bool AssetLinter::RunExportPreflight(const std::filesystem::path& projectPath,
                                         const AssetLintOptions& options,
                                         std::string& outError,
                                         AssetLintReport* outReport) {
        AssetLintReport report = LintProject(projectPath, options);
        if (outReport) {
            *outReport = report;
        }
        if (report.Passed()) {
            outError.clear();
            return true;
        }

        std::ostringstream err;
        err << "Asset lint preflight failed [" << (report.ProfileName.empty() ? "Default" : report.ProfileName)
            << "] (" << report.ErrorCount << " errors, " << report.WarningCount << " warnings)";
        const size_t limit = (std::min)(report.Diagnostics.size(), size_t{ 3 });
        for (size_t i = 0; i < limit; ++i) {
            const auto& d = report.Diagnostics[i];
            err << "\n - [" << d.Code << "] " << d.SourcePath << ": " << d.Message;
            if (!d.ProvenanceChain.empty()) {
                err << " (via ";
                for (size_t j = 0; j < d.ProvenanceChain.size(); ++j) {
                    if (j > 0) err << " -> ";
                    err << d.ProvenanceChain[j];
                }
                err << ")";
            }
        }
        if (report.Diagnostics.size() > limit) {
            err << "\n - ... (" << (report.Diagnostics.size() - limit) << " more diagnostics)";
        }
        outError = err.str();
        return false;
    }

} // namespace Kite
