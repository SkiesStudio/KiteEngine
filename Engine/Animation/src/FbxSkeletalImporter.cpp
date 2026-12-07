#include <Kite/SkeletalMeshImporter.hpp>
#include "SkeletalImporterCommon.hpp"
#include <Kite/FbxCurveBaker.hpp>
#include <Kite/GeometryTangents.hpp>
#include <Kite/SkeletalMorphTargets.hpp>
#include <ufbx.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace Kite {
namespace {
glm::mat4 Matrix(const ufbx_matrix& u) {
    glm::mat4 result(1);
    for (int c = 0; c < 4; ++c) result[c] = glm::vec4(u.cols[c].x, u.cols[c].y, u.cols[c].z, c == 3 ? 1 : 0);
    return result;
}
glm::vec3 Vector(const ufbx_vec3& value) { return {float(value.x),float(value.y),float(value.z)}; }
glm::quat Rotation(const ufbx_quat& value) { return {float(value.w),float(value.x),float(value.y),float(value.z)}; }

bool BuildFbxSkeletonFromNodes(const std::string& rigName,
                               std::vector<const ufbx_node*>& nodes,
                               std::unordered_map<const ufbx_node*, int>& indices,
                               const ufbx_skin_deformer* skin,
                               const glm::mat4& inverseGeometryBind,
                               std::shared_ptr<Skeleton>& outRig,
                               std::vector<int>* outOldToNew,
                               std::string* diagnostic) {
    auto fail = [&](const std::string& message) { if (diagnostic) *diagnostic = message; return false; };
    auto rig = std::make_shared<Skeleton>(rigName);
    const size_t skinCount = skin ? skin->clusters.count : 0;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto* node = nodes[i];
        Bone bone;
        bone.Name = std::string(node->name.data, node->name.length);
        if (bone.Name.empty()) bone.Name = "FBX_Node_" + std::to_string(node->element_id);
        bone.ParentID = (node->parent && indices.contains(node->parent)) ? indices.at(node->parent) : -1;
        bone.LocalTransform = Matrix(node->node_to_parent);
        if (skin && i < skinCount) {
            bone.InverseBindMatrix = Matrix(skin->clusters[i]->geometry_to_bone) * inverseGeometryBind;
        } else {
            const glm::mat4 worldMat = Matrix(node->node_to_world);
            const float worldDet = glm::determinant(worldMat);
            if (!std::isfinite(worldDet) || std::abs(worldDet) < 1e-12f) {
                return fail("Incomplete or singular FBX reference node transform for bone '" + bone.Name + "'");
            }
            bone.InverseBindMatrix = glm::inverse(worldMat);
        }
        bone.HasExplicitBindTRS = true;
        bone.BindTranslation = Vector(node->local_transform.translation);
        bone.BindRotation = Rotation(node->local_transform.rotation);
        bone.BindScale = Vector(node->local_transform.scale);
        const auto composed = glm::translate(glm::mat4(1), bone.BindTranslation) *
                              glm::mat4_cast(bone.BindRotation) *
                              glm::scale(glm::mat4(1), bone.BindScale);
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                if (!std::isfinite(composed[c][r]) || std::abs(composed[c][r] - bone.LocalTransform[c][r]) > 0.001f) {
                    return fail("FBX local transform cannot be represented by the runtime TRS contract");
                }
            }
        }
        rig->AddBone(bone);
    }
    std::vector<std::string> errors;
    if (!rig->RebuildDerivedData(&errors)) {
        return fail(errors.empty() ? "Invalid FBX hierarchy" : errors.front());
    }
    std::vector<int> oldToNew;
    if (!Skeleton::SortBonesTopologically(rig->GetBones(), &oldToNew) || !rig->RebuildDerivedData(&errors)) {
        return fail(errors.empty() ? "Invalid FBX hierarchy topological order" : errors.front());
    }
    std::vector<const ufbx_node*> sortedNodes(nodes.size(), nullptr);
    for (size_t oldIdx = 0; oldIdx < nodes.size(); ++oldIdx) {
        const int newIdx = oldToNew[oldIdx];
        sortedNodes[static_cast<size_t>(newIdx)] = nodes[oldIdx];
        indices[nodes[oldIdx]] = newIdx;
    }
    nodes = std::move(sortedNodes);
    if (outOldToNew) *outOldToNew = std::move(oldToNew);
    outRig = std::move(rig);
    return true;
}

bool CollectSkinFbxNodes(const ufbx_skin_deformer* skin,
                         std::vector<const ufbx_node*>& outNodes,
                         std::unordered_map<const ufbx_node*, int>& outIndices,
                         std::string* diagnostic) {
    auto fail = [&](const std::string& message) { if (diagnostic) *diagnostic = message; return false; };
    outNodes.clear();
    outIndices.clear();
    for (auto cluster : skin->clusters) {
        if (!cluster->bone_node || outIndices.contains(cluster->bone_node)) return fail("Invalid or duplicate FBX cluster node");
        outIndices[cluster->bone_node] = int(outNodes.size());
        outNodes.push_back(cluster->bone_node);
    }
    for (size_t i = 0; i < outNodes.size(); ++i) {
        auto parent = outNodes[i]->parent;
        if (parent && !outIndices.contains(parent)) {
            if (outNodes.size() >= Skeleton::MaxSupportedJoints) return fail("FBX hierarchy exceeds 1024 joints including helper nodes");
            outIndices[parent] = int(outNodes.size());
            outNodes.push_back(parent);
        }
    }
    return true;
}

bool CollectMeshlessFbxNodes(const ufbx_scene* source,
                             std::vector<const ufbx_node*>& outNodes,
                             std::unordered_map<const ufbx_node*, int>& outIndices,
                             std::string* diagnostic) {
    auto fail = [&](const std::string& message) { if (diagnostic) *diagnostic = message; return false; };
    outNodes.clear();
    outIndices.clear();
    std::unordered_set<const ufbx_node*> required;
    for (const auto* node : source->nodes) {
        if (!node || node == source->root_node || node->is_root) continue;
        if (node->attrib_type == UFBX_ELEMENT_BONE) {
            required.insert(node);
        }
    }
    for (const auto* stack : source->anim_stacks) {
        if (!stack) continue;
        for (const auto* layer : stack->layers) {
            if (!layer) continue;
            for (const auto& prop : layer->anim_props) {
                if (const auto* animNode = ufbx_as_node(prop.element)) {
                    if (animNode != source->root_node && !animNode->is_root) {
                        required.insert(animNode);
                    }
                }
            }
        }
    }
    if (required.empty()) {
        return fail("Meshless FBX contains no bones or animated hierarchy nodes");
    }

    // Pull in intermediate ancestor nodes (stopping below scene root_node).
    std::vector<const ufbx_node*> seeds(required.begin(), required.end());
    for (const auto* node : seeds) {
        std::unordered_set<const ufbx_node*> chainVisited;
        for (const auto* p = node->parent; p && p != source->root_node && !p->is_root; p = p->parent) {
            if (!chainVisited.insert(p).second) return fail("Cyclic FBX node parent chain");
            required.insert(p);
        }
    }

    // Order parent-before-child via BFS starting beneath root_node.
    std::vector<const ufbx_node*> queue;
    if (source->root_node) {
        for (const auto* child : source->root_node->children) {
            queue.push_back(child);
        }
    }
    for (size_t q = 0; q < queue.size(); ++q) {
        const auto* current = queue[q];
        if (required.contains(current)) {
            if (outNodes.size() >= Skeleton::MaxSupportedJoints) return fail("FBX hierarchy exceeds 1024 joints");
            if (!outIndices.contains(current)) {
                outIndices[current] = int(outNodes.size());
                outNodes.push_back(current);
            }
        }
        for (const auto* child : current->children) {
            queue.push_back(child);
        }
    }
    return !outNodes.empty() ? true : fail("Failed to extract ordered FBX skeleton nodes");
}

bool BakeFbxStacks(const ufbx_scene* source,
                   const std::vector<const ufbx_node*>& nodes,
                   const Skeleton& rig,
                   const ufbx_mesh* morphMesh,
                   std::vector<std::shared_ptr<AnimationClip>>& outClips,
                   std::string* diagnostic) {
    outClips.clear();
    FbxBakeTolerances bakeTolerances;
    for (auto stack : source->anim_stacks) {
        std::string bakeError;
        FbxBakeStats bakeStats;
        auto clip = FbxCurveBaker::BakeAnimStack(stack, nodes, rig, bakeTolerances, &bakeStats, &bakeError);
        if (!clip) {
            if (diagnostic) *diagnostic = bakeError.empty() ? "Failed to bake FBX animation stack" : bakeError;
            return false;
        }
        if (morphMesh && morphMesh->blend_deformers.count > 0 && stack->anim && clip->GetDuration() > 0.0f) {
            std::vector<AnimationFloatCurve> curves = clip->GetCurves();
            std::unordered_set<std::string> seenNames;
            for (const auto& existing : curves) seenNames.insert(existing.Name);
            const double tBeg = stack->time_begin;
            const double tEnd = stack->time_end;
            const double dur = std::max(1e-4, tEnd - tBeg);
            const uint32_t sampleCount = static_cast<uint32_t>(std::clamp(std::ceil(dur * 30.0) + 1.0, 2.0, 3600.0));
            for (const ufbx_blend_deformer* bd : morphMesh->blend_deformers) {
                if (!bd) continue;
                for (const ufbx_blend_channel* ch : bd->channels) {
                    if (!ch) continue;
                    bool hasAnim = false;
                    for (const ufbx_anim_layer* layer : stack->anim->layers) {
                        if (layer && ufbx_find_anim_prop(layer, &ch->element, UFBX_DeformPercent)) {
                            hasAnim = true;
                            break;
                        }
                    }
                    if (!hasAnim) continue;
                    std::string cName = ch->name.length > 0
                        ? std::string(ch->name.data, ch->name.length)
                        : ("MorphTarget_" + std::to_string(curves.size()));
                    if (!seenNames.insert(cName).second) {
                        cName += "_" + std::to_string(curves.size());
                        seenNames.insert(cName);
                    }
                    AnimationFloatCurve curve;
                    curve.Id = "morph_" + cName;
                    curve.Name = std::move(cName);
                    curve.Interpolation = AnimationInterpolation::Linear;
                    curve.Keys.reserve(sampleCount);
                    for (uint32_t s = 0u; s < sampleCount; ++s) {
                        const double frac = static_cast<double>(s) / static_cast<double>(sampleCount - 1u);
                        const double evalT = tBeg + frac * dur;
                        const float localT = static_cast<float>(frac * dur);
                        const float w = static_cast<float>(ufbx_evaluate_blend_weight(stack->anim, ch, evalT));
                        if (!curve.Keys.empty() && localT <= curve.Keys.back().TimeStamp) continue;
                        Keyframe<float> kf;
                        kf.TimeStamp = localT;
                        kf.Value = std::isfinite(w) ? w : 0.0f;
                        curve.Keys.push_back(kf);
                    }
                    if (!curve.Keys.empty()) {
                        curves.push_back(std::move(curve));
                    }
                }
            }
            if (!curves.empty()) {
                clip->SetCurves(std::move(curves));
            }
        }
        outClips.push_back(std::move(clip));
    }
    return true;
}
}
bool SkeletalMeshImporter::LoadFBX(const std::filesystem::path& path, SkeletalMeshData& outMesh,
                                 std::shared_ptr<Skeleton>& outRig, std::vector<std::shared_ptr<AnimationClip>>& outClips,
                                 std::string* diagnostic) {
    if (diagnostic) diagnostic->clear();
    auto fail = [&](const std::string& message) { if (diagnostic) *diagnostic = message; return false; };
    ufbx_load_opts options{}; options.target_axes = ufbx_axes_right_handed_y_up; options.target_unit_meters = 1;
    options.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_HELPER_NODES;
    options.generate_missing_normals = true;
    ufbx_error error{};
    std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> source(ufbx_load_file(path.string().c_str(), &options, &error), ufbx_free_scene);
    if (!source) return fail("FBX load failed: " + std::string(error.description.data, error.description.length));
    ufbx_mesh* mesh = nullptr; ufbx_skin_deformer* skin = nullptr;
    for (auto candidate : source->meshes) if (candidate->skin_deformers.count) {
        if (mesh || candidate->skin_deformers.count != 1) return fail("Multiple FBX skins/meshes require an explicit selection");
        mesh = candidate; skin = candidate->skin_deformers[0];
    }
    if (!mesh || !skin || skin->clusters.count == 0 || skin->clusters.count > Skeleton::MaxSupportedJoints) return fail("FBX requires one nonempty skin with at most 1024 joints");
    SkinningMode preferredSkinningMode = SkinningMode::LBS;
    float defaultHybridDqsBlend = 0.5f;
    if (skin->skinning_method == UFBX_SKINNING_METHOD_DUAL_QUATERNION) {
        preferredSkinningMode = SkinningMode::DualQuaternion;
    } else if (skin->skinning_method == UFBX_SKINNING_METHOD_BLENDED_DQ_LINEAR) {
        preferredSkinningMode = SkinningMode::HybridLBSDQS;
        if (skin->dq_weights.count > 0) {
            double weightSum = 0.0;
            size_t validCount = 0;
            for (size_t i = 0; i < skin->dq_weights.count; ++i) {
                const double w = skin->dq_weights[i];
                if (std::isfinite(w)) {
                    weightSum += std::clamp(w, 0.0, 1.0);
                    ++validCount;
                }
            }
            if (validCount > 0) {
                defaultHybridDqsBlend = static_cast<float>(weightSum / static_cast<double>(validCount));
            }
        }
    } else if (skin->skinning_method != UFBX_SKINNING_METHOD_LINEAR && skin->skinning_method != UFBX_SKINNING_METHOD_RIGID) {
        return fail("Unsupported FBX skinning method");
    }
    // Bake the common mesh bind basis once; inverse binds compensate exactly.
    // Use bind_to_world, not the current animated node_to_world.
    const auto geometryBind = Matrix(skin->clusters[0]->bind_to_world) * Matrix(skin->clusters[0]->geometry_to_bone);
    const float determinant = glm::determinant(geometryBind);
    if (!std::isfinite(determinant) || std::abs(determinant)<1e-12f) return fail("Singular FBX mesh bind basis");
    const auto inverseGeometryBind = glm::inverse(geometryBind);
    const auto normalBasis = glm::transpose(glm::mat3(inverseGeometryBind));
    for (auto cluster : skin->clusters) {
        const auto basis = Matrix(cluster->bind_to_world)*Matrix(cluster->geometry_to_bone);
        for (int c=0;c<4;++c) for (int r=0;r<4;++r)
            if (std::abs(basis[c][r]-geometryBind[c][r])>1e-4f*std::max(1.0f,std::abs(geometryBind[c][r]))) return fail("Inconsistent FBX cluster bind bases");
    }
    if (mesh->vertices.count>10000000 || mesh->num_triangles>10000000) return fail("FBX geometry budget exceeded");
    std::unordered_map<const ufbx_node*, int> indices;
    std::vector<const ufbx_node*> nodes;
    if (!CollectSkinFbxNodes(skin, nodes, indices, diagnostic)) return false;
    std::shared_ptr<Skeleton> rig;
    std::vector<int> oldToNew;
    if (!BuildFbxSkeletonFromNodes(path.stem().string(), nodes, indices, skin, inverseGeometryBind, rig, &oldToNew, diagnostic)) return false;
    SkeletalMeshData data; data.Name = std::string(mesh->name.data,mesh->name.length); data.SkeletonRef = rig;
    data.PreferredSkinningMode = preferredSkinningMode;
    data.DefaultHybridDQSBlendFactor = defaultHybridDqsBlend;
    if (data.Name.empty()) data.Name = path.stem().string();
    std::vector<SkeletalVertexUnpacked> vertices(mesh->vertices.count);
    for (size_t i=0;i<vertices.size();++i) vertices[i].Position = glm::vec3(geometryBind*glm::vec4(Vector(mesh->vertices[i]),1));
    // All influences participate before the strongest four are chosen.
    std::vector<std::vector<std::pair<int,float>>> influences(vertices.size());
    for (size_t c=0;c<skin->clusters.count;++c) {
        auto cluster = skin->clusters[c];
        if (cluster->vertices.count != cluster->weights.count) return fail("Invalid FBX skin weight arrays");
        for (size_t w=0;w<cluster->vertices.count;++w) {
            const auto v = cluster->vertices[w]; const float weight = float(cluster->weights[w]);
            if (v>=vertices.size() || !std::isfinite(weight) || weight<0) return fail("Invalid FBX skin influence");
            if (weight>0) influences[v].push_back({int(c),weight});
        }
    }
    for (size_t i=0;i<vertices.size();++i) {
        auto& weights = influences[i]; std::stable_sort(weights.begin(),weights.end(),[](const auto& a,const auto& b) { return a.second>b.second; });
        for (size_t w=0;w<std::min<size_t>(4,weights.size());++w) {
            vertices[i].AddBoneData(oldToNew[static_cast<size_t>(weights[w].first)], weights[w].second);
        }
        vertices[i].NormalizeWeights(rig->GetRootBoneIndex());
    }
    const size_t materialCount = std::max<size_t>(1,mesh->materials.count);
    data.MaterialSlots.resize(materialCount);
    for (size_t m = 0; m < materialCount; ++m) {
        std::string slotName = (m < mesh->materials.count && mesh->materials[m]->name.length > 0)
            ? std::string(mesh->materials[m]->name.data, mesh->materials[m]->name.length)
            : (m == 0 && mesh->materials.count == 0 ? "Default" : "Material_" + std::to_string(m));
        data.MaterialSlots[m] = { "slot_" + std::to_string(m), std::move(slotName), "" };
    }
    if (mesh->num_triangles > UINT32_MAX/3) return fail("FBX index limit exceeded");
    std::vector<uint32_t> triangles(std::max<size_t>(3,mesh->max_face_triangles*3));
    const bool hasAuthoredTangents = mesh->vertex_tangent.exists;
    bool needsTangentGeneration = !hasAuthoredTangents;
    const auto tangentBasis = glm::mat3(geometryBind);
    std::vector<std::vector<uint32_t>> controlToEmitted(vertices.size());
    for (size_t material=0;material<materialCount;++material) {
        const auto first = uint32_t(data.Indices.size());
        for (size_t f=0;f<mesh->faces.count;++f) {
            const auto faceMaterial = mesh->face_material.count ? mesh->face_material[f] : 0;
            if (faceMaterial>=materialCount) return fail("Invalid FBX material index");
            if (faceMaterial!=material || mesh->faces[f].num_indices<3) continue;
            const auto count = ufbx_triangulate_face(triangles.data(),triangles.size(),mesh,mesh->faces[f]);
            if (!count) return fail("Failed FBX polygon triangulation");
            for (size_t t=0;t<size_t(count)*3;++t) {
                const auto offset = t%3;
                const auto corner = triangles[determinant<0 && offset ? t-offset+(3-offset) : t]; const auto control = mesh->vertex_indices[corner];
                if (control>=vertices.size() || data.Vertices.size()>=UINT32_MAX) return fail("Invalid FBX corner or vertex limit");
                SkeletalVertexUnpacked vertex = vertices[control];
                if (mesh->vertex_normal.exists) vertex.Normal = glm::normalize(normalBasis*Vector(ufbx_get_vertex_vec3(&mesh->vertex_normal,corner)));
                if (mesh->vertex_uv.exists) { const auto uv = ufbx_get_vertex_vec2(&mesh->vertex_uv,corner); vertex.TexCoord = {float(uv.x),float(uv.y)}; }
                if (mesh->vertex_color.exists) {
                    const auto c = ufbx_get_vertex_vec4(&mesh->vertex_color, corner);
                    vertex.Color = {float(c.x), float(c.y), float(c.z), float(c.w)};
                }
                if (hasAuthoredTangents) {
                    const glm::vec3 authoredT = tangentBasis * Vector(ufbx_get_vertex_vec3(&mesh->vertex_tangent, corner));
                    const float authoredLenSq = glm::dot(authoredT, authoredT);
                    if (!std::isfinite(authoredLenSq) || authoredLenSq <= 1e-10f) {
                        needsTangentGeneration = true;
                    } else {
                        float handedness = (determinant < 0.0f) ? -1.0f : 1.0f;
                        if (mesh->vertex_bitangent.exists) {
                            const glm::vec3 authoredB = tangentBasis * Vector(ufbx_get_vertex_vec3(&mesh->vertex_bitangent, corner));
                            const float bLenSq = glm::dot(authoredB, authoredB);
                            if (std::isfinite(bLenSq) && bLenSq > 1e-10f) {
                                handedness = (glm::dot(glm::cross(vertex.Normal, authoredT), authoredB) < 0.0f) ? -1.0f : 1.0f;
                            }
                        }
                        vertex.Tangent = Geometry::OrthogonalizeTangent(vertex.Normal, authoredT, handedness);
                    }
                }
                controlToEmitted[control].push_back(static_cast<uint32_t>(data.Vertices.size()));
                data.Indices.push_back(uint32_t(data.Vertices.size())); data.Vertices.push_back(SkeletalVertex::FromUnpacked(vertex));
            }
        }
        const auto count = uint32_t(data.Indices.size())-first;
        if (count) data.Submeshes.push_back({first,count,uint32_t(material)});
    }
    if (needsTangentGeneration) {
        data.ComputeTangents();
    }
    if (mesh->blend_deformers.count > 0) {
        std::vector<SkeletalMorphTargetInput> morphInputs;
        const glm::mat3 posDeltaBasis(geometryBind);
        for (const ufbx_blend_deformer* bd : mesh->blend_deformers) {
            if (!bd) continue;
            for (const ufbx_blend_channel* ch : bd->channels) {
                if (!ch) continue;
                const ufbx_blend_shape* shape = ch->target_shape;
                if (!shape && ch->keyframes.count > 0) {
                    shape = ch->keyframes[ch->keyframes.count - 1].shape;
                }
                if (!shape) continue;
                if (morphInputs.size() >= kMaxMorphTargetsPerMesh) {
                    return fail("FBX blendshape target count exceeds 256 limit");
                }
                SkeletalMorphTargetInput mIn;
                mIn.Name = ch->name.length > 0
                    ? std::string(ch->name.data, ch->name.length)
                    : ("MorphTarget_" + std::to_string(morphInputs.size()));
                mIn.DefaultWeight = std::isfinite(ch->weight) ? static_cast<float>(ch->weight) : 0.0f;
                const bool hasN = (shape->normal_offsets.count == shape->offset_vertices.count);
                for (size_t oi = 0; oi < shape->offset_vertices.count; ++oi) {
                    const uint32_t ctrl = shape->offset_vertices[oi];
                    if (ctrl >= controlToEmitted.size()) continue;
                    const glm::vec3 dp = (oi < shape->position_offsets.count)
                        ? (posDeltaBasis * Vector(shape->position_offsets[oi]))
                        : glm::vec3(0.0f);
                    const glm::vec3 dn = (hasN && oi < shape->normal_offsets.count)
                        ? (normalBasis * Vector(shape->normal_offsets[oi]))
                        : glm::vec3(0.0f);
                    if (glm::length(dp) <= kMorphDeltaEpsilon && (!hasN || glm::length(dn) <= kMorphDeltaEpsilon)) {
                        continue;
                    }
                    for (uint32_t emittedV : controlToEmitted[ctrl]) {
                        SkeletalMorphVertexDelta vd{};
                        vd.VertexIndex = emittedV;
                        vd.DeltaPos = dp;
                        vd.DeltaNormal = dn;
                        vd.HasNormal = hasN;
                        vd.HasTangent = false;
                        mIn.Deltas.push_back(vd);
                    }
                }
                morphInputs.push_back(std::move(mIn));
            }
        }
        if (!morphInputs.empty()) {
            auto morphData = std::make_shared<SkeletalMorphTargetData>();
            if (!SkeletalMorphTargetData::BuildFromSparseInput(
                    static_cast<uint32_t>(data.Vertices.size()),
                    morphInputs,
                    data.Vertices,
                    *morphData,
                    diagnostic)) {
                return false;
            }
            data.MorphData = std::move(morphData);
            data.DeformationSupport = SkeletalDeformationSupport::MorphTargets;
        }
    }
    data.ComputeJointInfluenceBounds();
    if (!data.Validate(diagnostic)) return false;
    std::vector<std::shared_ptr<AnimationClip>> clips;
    if (!BakeFbxStacks(source.get(), nodes, *rig, mesh, clips, diagnostic)) return false;
    outMesh = std::move(data); outRig = std::move(rig); outClips = std::move(clips); return true;
}

bool SkeletalMeshImporter::LoadAnimationFBX(const std::filesystem::path& path,
                                            const Skeleton* targetSkeleton,
                                            std::shared_ptr<Skeleton>& outSkeleton,
                                            std::vector<std::shared_ptr<AnimationClip>>& outClips,
                                            std::string* diagnostic) {
    if (diagnostic) diagnostic->clear();
    auto fail = [&](const std::string& message) { if (diagnostic) *diagnostic = message; return false; };
    ufbx_load_opts options{};
    options.target_axes = ufbx_axes_right_handed_y_up;
    options.target_unit_meters = 1;
    options.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_HELPER_NODES;
    ufbx_error error{};
    std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> source(
        ufbx_load_file(path.string().c_str(), &options, &error), ufbx_free_scene);
    if (!source) return fail("FBX load failed: " + std::string(error.description.data, error.description.length));
    if (source->anim_stacks.count == 0) return fail("FBX contains no animation stacks");

    ufbx_skin_deformer* skin = nullptr;
    for (auto candidate : source->meshes) {
        if (candidate->skin_deformers.count) {
            if (skin || candidate->skin_deformers.count != 1) {
                return fail("Multiple FBX skins require an explicit selection");
            }
            skin = candidate->skin_deformers[0];
        }
    }

    std::vector<const ufbx_node*> nodes;
    std::unordered_map<const ufbx_node*, int> indices;
    std::shared_ptr<Skeleton> sourceRig;
    if (skin && skin->clusters.count > 0) {
        if (skin->clusters.count > Skeleton::MaxSupportedJoints) return fail("FBX skin exceeds 1024 joints");
        const glm::mat4 geometryBind = Matrix(skin->clusters[0]->bind_to_world) * Matrix(skin->clusters[0]->geometry_to_bone);
        const float det = glm::determinant(geometryBind);
        if (!std::isfinite(det) || std::abs(det) < 1e-12f) return fail("Singular FBX mesh bind basis");
        if (!CollectSkinFbxNodes(skin, nodes, indices, diagnostic)) return false;
        if (!BuildFbxSkeletonFromNodes(path.stem().string(), nodes, indices, skin, glm::inverse(geometryBind), sourceRig, nullptr, diagnostic)) {
            return false;
        }
    } else {
        if (!CollectMeshlessFbxNodes(source.get(), nodes, indices, diagnostic)) return false;
        if (!BuildFbxSkeletonFromNodes(path.stem().string(), nodes, indices, nullptr, glm::mat4(1.0f), sourceRig, nullptr, diagnostic)) {
            return false;
        }
    }

    std::vector<std::shared_ptr<AnimationClip>> rawClips;
    if (!BakeFbxStacks(source.get(), nodes, *sourceRig, nullptr, rawClips, diagnostic)) return false;

    if (targetSkeleton) {
        std::vector<std::shared_ptr<AnimationClip>> boundClips;
        if (!Detail::BindImportedClipsToTargetSkeleton(rawClips, *sourceRig, *targetSkeleton, boundClips, diagnostic)) {
            return false;
        }
        outSkeleton.reset();
        outClips = std::move(boundClips);
    } else {
        outSkeleton = std::move(sourceRig);
        outClips = std::move(rawClips);
    }
    return true;
}
}
