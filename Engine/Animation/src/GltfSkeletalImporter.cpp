#include <Kite/SkeletalMeshImporter.hpp>
#include "SkeletalImporterCommon.hpp"
#include <Kite/GeometryTangents.hpp>
#include <Kite/SkeletalMorphTargets.hpp>
#include <cgltf.h>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <set>

namespace Kite {
namespace {

bool BuildGltfSkeletonFromSkin(const std::string& rigName,
                               const cgltf_data* raw,
                               const cgltf_skin* skin,
                               std::shared_ptr<Skeleton>& outRig,
                               std::unordered_map<const cgltf_node*, int>& outNodeToBone,
                               std::vector<int>* outOldToNew,
                               std::string* diagnostic) {
    auto fail = [&](const char* message) { if (diagnostic) *diagnostic = message; return false; };
    if (!skin || skin->joints_count == 0 || skin->joints_count > Skeleton::MaxSupportedJoints) return fail("Rig count exceeds import limits");

    auto rig = std::make_shared<Skeleton>(rigName);
    outNodeToBone.clear();
    std::vector<const cgltf_node*> bones;
    std::unordered_set<std::string> names;

    const auto addNode = [&](const cgltf_node* node) {
        if (outNodeToBone.contains(node)) return;
        Bone bone;
        const auto index = size_t(node - raw->nodes);
        bone.Name = node->name && *node->name ? node->name : "Node_" + std::to_string(index);
        if (names.contains(bone.Name)) bone.Name += "#" + std::to_string(index);
        names.insert(bone.Name);
        cgltf_float matrix[16]; cgltf_node_transform_local(node, matrix); bone.LocalTransform = glm::make_mat4(matrix);
        if (!node->has_matrix) {
            bone.HasExplicitBindTRS = true;
            bone.BindTranslation = glm::make_vec3(node->translation);
            bone.BindScale = glm::make_vec3(node->scale);
            bone.BindRotation = glm::quat(node->rotation[3], node->rotation[0], node->rotation[1], node->rotation[2]);
        }
        outNodeToBone[node] = rig->AddBone(bone);
        bones.push_back(node);
    };

    // Preserve original joint indices; append helper ancestors, including those above root joints.
    for (size_t i = 0; i < skin->joints_count; ++i) {
        if (!skin->joints[i] || outNodeToBone.contains(skin->joints[i])) return fail("Duplicate or null skin joint");
        addNode(skin->joints[i]);
    }
    for (size_t i = 0; i < skin->joints_count; ++i) {
        std::unordered_set<const cgltf_node*> visited;
        for (auto* node = skin->joints[i]->parent; node; node = node->parent) {
            if (!visited.insert(node).second) return fail("Cyclic joint ancestors");
            addNode(node);
            if (bones.size() > Skeleton::MaxSupportedJoints) return fail("Rig including helper nodes exceeds 1024 joints");
        }
    }
    for (size_t i = 0; i < bones.size(); ++i) {
        if (bones[i]->parent) rig->GetBones()[i].ParentID = outNodeToBone.at(bones[i]->parent);
        if (i < skin->joints_count && skin->inverse_bind_matrices) {
            cgltf_float matrix[16];
            if (!cgltf_accessor_read_float(skin->inverse_bind_matrices, i, matrix, 16)) return fail("Invalid inverse bind accessor");
            rig->GetBones()[i].InverseBindMatrix = glm::make_mat4(matrix);
        }
    }
    if (!rig->RebuildDerivedData()) return fail("Unsupported or invalid rig transforms");
    std::vector<glm::mat4> globals; rig->ComputeBindPoseGlobalTransforms(globals);
    for (size_t i = skin->joints_count; i < bones.size(); ++i) rig->GetBones()[i].InverseBindMatrix = glm::inverse(globals[i]);
    std::vector<int> oldToNew;
    if (!Skeleton::SortBonesTopologically(rig->GetBones(), &oldToNew) || !rig->RebuildDerivedData()) {
        return fail("Failed to topologically order glTF skeleton");
    }
    for (auto& [nodePtr, boneIdx] : outNodeToBone) {
        boneIdx = oldToNew[static_cast<size_t>(boneIdx)];
    }
    if (outOldToNew) *outOldToNew = std::move(oldToNew);
    outRig = std::move(rig);
    return true;
}

bool BuildGltfSkeletonFromAnimatedNodes(const std::string& rigName,
                                        const cgltf_data* raw,
                                        std::shared_ptr<Skeleton>& outRig,
                                        std::unordered_map<const cgltf_node*, int>& outNodeToBone,
                                        std::string* diagnostic) {
    auto fail = [&](const std::string& message) { if (diagnostic) *diagnostic = message; return false; };
    std::unordered_set<const cgltf_node*> required;
    for (size_t a = 0; a < raw->animations_count; ++a) {
        const auto& anim = raw->animations[a];
        for (size_t c = 0; c < anim.channels_count; ++c) {
            if (anim.channels[c].target_node) required.insert(anim.channels[c].target_node);
        }
    }
    if (required.empty()) return fail("glTF contains no animated hierarchy nodes");

    std::vector<const cgltf_node*> seeds(required.begin(), required.end());
    for (const auto* node : seeds) {
        std::unordered_set<const cgltf_node*> visited;
        for (const auto* p = node->parent; p; p = p->parent) {
            if (!visited.insert(p).second) return fail("Cyclic joint ancestors");
            required.insert(p);
        }
    }

    // Order parent-before-child starting from root nodes.
    std::vector<const cgltf_node*> ordered;
    std::unordered_set<const cgltf_node*> seen;
    for (size_t i = 0; i < raw->nodes_count; ++i) {
        const auto* node = &raw->nodes[i];
        if (!node->parent && required.contains(node)) {
            std::vector<const cgltf_node*> q{ node };
            for (size_t k = 0; k < q.size(); ++k) {
                const auto* cur = q[k];
                if (!seen.insert(cur).second) return fail("Cyclic glTF node hierarchy");
                if (required.contains(cur)) {
                    ordered.push_back(cur);
                    if (ordered.size() > Skeleton::MaxSupportedJoints) return fail("glTF animated hierarchy exceeds 1024 joints");
                }
                for (size_t c = 0; c < cur->children_count; ++c) {
                    if (cur->children[c]) q.push_back(cur->children[c]);
                }
            }
        }
    }
    if (ordered.size() != required.size()) return fail("Incomplete glTF parent chain for animated hierarchy");

    auto rig = std::make_shared<Skeleton>(rigName);
    outNodeToBone.clear();
    std::unordered_set<std::string> names;
    for (const auto* node : ordered) {
        if (!node->name || !*node->name) return fail("glTF joint missing name in reference hierarchy");
        std::string name(node->name);
        if (!names.insert(name).second) return fail("Ambiguous duplicate bone name in glTF hierarchy: " + name);
        Bone bone;
        bone.Name = std::move(name);
        bone.ParentID = node->parent ? outNodeToBone.at(node->parent) : -1;
        cgltf_float matrix[16];
        cgltf_node_transform_local(node, matrix);
        bone.LocalTransform = glm::make_mat4(matrix);
        if (!node->has_matrix) {
            bone.HasExplicitBindTRS = true;
            bone.BindTranslation = glm::make_vec3(node->translation);
            bone.BindScale = glm::make_vec3(node->scale);
            bone.BindRotation = glm::quat(node->rotation[3], node->rotation[0], node->rotation[1], node->rotation[2]);
        } else {
            BoneTransform trs;
            if (!BoneTransform::TryFromMatrix(bone.LocalTransform, trs)) {
                return fail("Non-TRS or singular node transform in glTF hierarchy for bone '" + bone.Name + "'");
            }
            bone.HasExplicitBindTRS = true;
            bone.BindTranslation = trs.Translation;
            bone.BindRotation = trs.Rotation;
            bone.BindScale = trs.Scale;
        }
        outNodeToBone[node] = rig->AddBone(bone);
    }

    std::vector<std::string> errors;
    if (!rig->RebuildDerivedData(&errors)) {
        return fail(errors.empty() ? "Invalid glTF reference hierarchy" : errors.front());
    }
    std::vector<glm::mat4> globals;
    if (!rig->ComputeBindPoseGlobalTransforms(globals)) return fail("Failed to compute bind pose global transforms");
    for (size_t i = 0; i < globals.size(); ++i) {
        const float det = glm::determinant(globals[i]);
        if (!std::isfinite(det) || std::abs(det) < 1e-12f) {
            return fail("Singular global bind transform for glTF joint '" + rig->GetBones()[i].Name + "'");
        }
        rig->GetBones()[i].InverseBindMatrix = glm::inverse(globals[i]);
    }
    outRig = std::move(rig);
    return true;
}

bool ExtractGltfClips(const cgltf_data* raw,
                      const std::unordered_map<const cgltf_node*, int>& nodeToBone,
                      const Skeleton& rig,
                      std::vector<std::shared_ptr<AnimationClip>>& outClips,
                      std::string* diagnostic) {
    auto fail = [&](const char* message) { if (diagnostic) *diagnostic = message; return false; };
    outClips.clear();
    for (size_t a = 0; a < raw->animations_count; ++a) {
        const auto& animation = raw->animations[a];
        auto clip = std::make_shared<AnimationClip>(animation.name ? animation.name : "Clip_" + std::to_string(a), 0.0f);
        std::unordered_map<int, AnimationChannel> channels;
        std::vector<AnimationFloatCurve> curves;
        std::set<std::pair<int,int>> targets;
        std::unordered_set<std::string> seenCurveNames;
        float duration = 0;
        for (size_t c = 0; c < animation.channels_count; ++c) {
            const auto& source = animation.channels[c];
            if (source.target_path == cgltf_animation_path_type_weights) {
                if (!source.target_node || !source.target_node->mesh || !source.sampler ||
                    !source.sampler->input || !source.sampler->output ||
                    source.sampler->input->count == 0 || source.sampler->input->count > 1000000) {
                    continue;
                }
                const cgltf_mesh* targetMesh = source.target_node->mesh;
                size_t morphTargetCount = targetMesh->weights_count;
                for (size_t mp = 0; mp < targetMesh->primitives_count; ++mp) {
                    morphTargetCount = std::max(morphTargetCount, targetMesh->primitives[mp].targets_count);
                }
                if (morphTargetCount == 0 || morphTargetCount > kMaxMorphTargetsPerMesh) {
                    continue;
                }
                const auto* sampler = source.sampler;
                AnimationInterpolation mode;
                switch (sampler->interpolation) {
                    case cgltf_interpolation_type_step: mode = AnimationInterpolation::Step; break;
                    case cgltf_interpolation_type_linear: mode = AnimationInterpolation::Linear; break;
                    case cgltf_interpolation_type_cubic_spline: mode = AnimationInterpolation::CubicSpline; break;
                    default: return fail("Unsupported morph animation interpolation");
                }
                const bool cubic = (mode == AnimationInterpolation::CubicSpline);
                const size_t expectedOut = sampler->input->count * morphTargetCount * (cubic ? 3u : 1u);
                if (sampler->output->count != expectedOut) {
                    return fail("Morph animation sampler count mismatch");
                }
                std::vector<AnimationFloatCurve> targetCurves(morphTargetCount);
                for (size_t t = 0; t < morphTargetCount; ++t) {
                    std::string tName = (targetMesh->target_names && t < targetMesh->target_names_count &&
                                         targetMesh->target_names[t] && *targetMesh->target_names[t])
                        ? std::string(targetMesh->target_names[t])
                        : ("MorphTarget_" + std::to_string(t));
                    if (!seenCurveNames.insert(tName).second) {
                        tName += "_" + std::to_string(t);
                        seenCurveNames.insert(tName);
                    }
                    targetCurves[t].Id = "morph_" + tName;
                    targetCurves[t].Name = std::move(tName);
                    targetCurves[t].Interpolation = (cubic && sampler->input->count < 2)
                        ? AnimationInterpolation::Linear
                        : mode;
                    targetCurves[t].Keys.reserve(sampler->input->count);
                }
                for (size_t k = 0; k < sampler->input->count; ++k) {
                    float time = 0.0f;
                    if (!cgltf_accessor_read_float(sampler->input, k, &time, 1) || !std::isfinite(time) || time < 0.0f) {
                        return fail("Unreadable morph animation key time");
                    }
                    duration = std::max(duration, time);
                    for (size_t t = 0; t < morphTargetCount; ++t) {
                        float val = 0.0f, inTan = 0.0f, outTan = 0.0f;
                        const size_t valIdx = cubic ? ((k * 3u + 1u) * morphTargetCount + t) : (k * morphTargetCount + t);
                        if (!cgltf_accessor_read_float(sampler->output, valIdx, &val, 1)) {
                            return fail("Unreadable morph animation weight value");
                        }
                        if (cubic) {
                            const size_t inIdx = (k * 3u + 0u) * morphTargetCount + t;
                            const size_t outIdx = (k * 3u + 2u) * morphTargetCount + t;
                            if (!cgltf_accessor_read_float(sampler->output, inIdx, &inTan, 1) ||
                                !cgltf_accessor_read_float(sampler->output, outIdx, &outTan, 1)) {
                                return fail("Unreadable morph animation cubic tangents");
                            }
                        }
                        auto& keys = targetCurves[t].Keys;
                        if (!keys.empty() && time <= keys.back().TimeStamp) {
                            continue;
                        }
                        Keyframe<float> kf;
                        kf.TimeStamp = time;
                        kf.Value = val;
                        kf.InTangent.x = inTan;
                        kf.OutTangent.x = outTan;
                        keys.push_back(kf);
                    }
                }
                for (auto& tc : targetCurves) {
                    if (!tc.Keys.empty()) {
                        if (tc.Interpolation == AnimationInterpolation::CubicSpline && tc.Keys.size() < 2) {
                            tc.Interpolation = AnimationInterpolation::Linear;
                        }
                        curves.push_back(std::move(tc));
                    }
                }
                continue;
            }
            const auto it = nodeToBone.find(source.target_node); if (it == nodeToBone.end()) continue;
            if (source.target_node->has_matrix) return fail("Animated matrix nodes require explicit TRS baking");
            if (!targets.insert({it->second, int(source.target_path)}).second) return fail("Duplicate animated node property");
            const auto* sampler = source.sampler;
            if (!sampler || !sampler->input || !sampler->output || sampler->input->count > 1000000) return fail("Invalid animation sampler");
            AnimationInterpolation mode;
            switch (sampler->interpolation) {
                case cgltf_interpolation_type_step: mode = AnimationInterpolation::Step; break;
                case cgltf_interpolation_type_linear: mode = AnimationInterpolation::Linear; break;
                case cgltf_interpolation_type_cubic_spline: mode = AnimationInterpolation::CubicSpline; break;
                default: return fail("Unsupported animation interpolation");
            }
            const bool cubic = mode == AnimationInterpolation::CubicSpline;
            if (sampler->output->count != sampler->input->count * (cubic ? 3 : 1)) return fail("Animation sampler count mismatch");
            auto& channel = channels[it->second]; channel.BoneIndex = it->second; channel.BoneName = rig.GetBones()[it->second].Name;
            const bool rotation = source.target_path == cgltf_animation_path_type_rotation;
            if (source.target_path == cgltf_animation_path_type_translation) channel.PositionsInterpolation = mode;
            else if (rotation) channel.RotationsInterpolation = mode;
            else if (source.target_path == cgltf_animation_path_type_scale) channel.ScalesInterpolation = mode;
            else return fail("Unsupported animated property");
            for (size_t k = 0; k < sampler->input->count; ++k) {
                float time; glm::vec4 value(0), in(0), out(0);
                if (!cgltf_accessor_read_float(sampler->input, k, &time, 1) || !cgltf_accessor_read_float(sampler->output, k*(cubic?3:1)+(cubic?1:0), &value.x, rotation?4:3)) return fail("Unreadable animation key");
                if (cubic && (!cgltf_accessor_read_float(sampler->output, k*3, &in.x, rotation?4:3) || !cgltf_accessor_read_float(sampler->output, k*3+2, &out.x, rotation?4:3))) return fail("Unreadable cubic tangents");
                duration = std::max(duration, time);
                if (rotation) channel.Rotations.push_back({time, glm::quat(value.w, value.x, value.y, value.z), in, out});
                else if (source.target_path == cgltf_animation_path_type_translation) channel.Positions.push_back({time, glm::vec3(value), in, out});
                else channel.Scales.push_back({time, glm::vec3(value), in, out});
            }
        }
        clip->SetDuration(duration);
        if (!curves.empty()) {
            clip->SetCurves(std::move(curves));
        }
        std::vector<int> order; for (const auto& [id, channel] : channels) order.push_back(id);
        std::sort(order.begin(), order.end()); for (auto id : order) clip->AddChannel(channels[id]);
        if (!clip->RebuildDerivedData(&rig)) return fail("Invalid animation channel data");
        outClips.push_back(std::move(clip));
    }
    return true;
}

}

bool SkeletalMeshImporter::LoadGLTF(const std::filesystem::path& path, SkeletalMeshData& outMesh,
                                   std::shared_ptr<Skeleton>& outSkeleton,
                                   std::vector<std::shared_ptr<AnimationClip>>& outClips,
                                   std::string* diagnostic) {
    auto fail = [&](const char* message) { if (diagnostic) *diagnostic = message; return false; };
    if (diagnostic) diagnostic->clear();
    cgltf_options options{}; cgltf_data* raw = nullptr;
    if (cgltf_parse_file(&options, path.string().c_str(), &raw) != cgltf_result_success) return fail("Cannot parse glTF");
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> owner(raw, cgltf_free);
    if (cgltf_load_buffers(&options, raw, path.string().c_str()) != cgltf_result_success || cgltf_validate(raw) != cgltf_result_success)
        return fail("Invalid glTF accessors, hierarchy or buffers");
    if (raw->skins_count != 1) return fail("Import requires exactly one skin; select/split multi-skin sources explicitly");
    const auto* skin = &raw->skins[0];
    if (skin->joints_count == 0 || skin->joints_count > Skeleton::MaxSupportedJoints || raw->materials_count > 4095) return fail("Rig/material count exceeds import limits");
    std::vector<const cgltf_mesh*> meshes;
    for (size_t i = 0; i < raw->nodes_count; ++i) {
        const auto& node = raw->nodes[i];
        if (node.mesh && node.skin == skin && std::find(meshes.begin(), meshes.end(), node.mesh) == meshes.end()) meshes.push_back(node.mesh);
    }
    if (meshes.empty()) return fail("No mesh node is bound to the selected skin");
    std::shared_ptr<Skeleton> rig;
    std::unordered_map<const cgltf_node*, int> nodeToBone;
    std::vector<int> oldToNew;
    if (!BuildGltfSkeletonFromSkin(path.stem().string(), raw, skin, rig, nodeToBone, &oldToNew, diagnostic)) return false;
    SkeletalMeshData geometry; geometry.Name = path.stem().string(); geometry.SkeletonRef = rig;
    std::vector<std::shared_ptr<AnimationClip>> clips;
    for (size_t i = 0; i < raw->materials_count; ++i) {
        std::string matName = (raw->materials[i].name && *raw->materials[i].name)
            ? std::string(raw->materials[i].name)
            : "Material_" + std::to_string(i);
        geometry.MaterialSlots.push_back({ "slot_" + std::to_string(i), std::move(matName), "" });
    }
    geometry.MaterialSlots.push_back({ "slot_default", "Default", "" });
    std::vector<SkeletalMorphTargetInput> morphInputs;
    for (const auto* mesh : meshes) for (size_t p = 0; p < mesh->primitives_count; ++p) {
        const auto& primitive = mesh->primitives[p];
        if (primitive.type != cgltf_primitive_type_triangles) return fail("Only triangle skin primitives are supported");
        if (primitive.targets_count > kMaxMorphTargetsPerMesh) return fail("glTF morph target count exceeds 256 limit");
        const cgltf_accessor *position = nullptr, *normal = nullptr, *tangent = nullptr, *uv = nullptr, *color = nullptr;
        const cgltf_accessor* joints[2]{}; const cgltf_accessor* weights[2]{};
        for (size_t a = 0; a < primitive.attributes_count; ++a) {
            const auto& attribute = primitive.attributes[a];
            if (attribute.type == cgltf_attribute_type_position) position = attribute.data;
            if (attribute.type == cgltf_attribute_type_normal) normal = attribute.data;
            if (attribute.type == cgltf_attribute_type_tangent) tangent = attribute.data;
            if (attribute.type == cgltf_attribute_type_texcoord && attribute.index == 0) uv = attribute.data;
            if (attribute.type == cgltf_attribute_type_color && attribute.index == 0) color = attribute.data;
            if (attribute.type == cgltf_attribute_type_joints || attribute.type == cgltf_attribute_type_weights) {
                if (attribute.index > 1) return fail("At most eight source influences are supported");
                (attribute.type == cgltf_attribute_type_joints ? joints : weights)[attribute.index] = attribute.data;
            }
        }
        if (!position || position->count > 10000000 || !joints[0] || !weights[0]) return fail("Skinned primitives require positions, joints and weights");
        for (int set = 0; set < 2; ++set) if (bool(joints[set]) != bool(weights[set])) return fail("Joint/weight attribute sets do not match");
        std::vector<SkeletalVertexUnpacked> vertices(position->count);
        for (size_t v = 0; v < vertices.size(); ++v) {
            auto& vertex = vertices[v];
            if (!cgltf_accessor_read_float(position, v, &vertex.Position.x, 3)) return fail("Unreadable vertex position");
            if (normal && !cgltf_accessor_read_float(normal, v, &vertex.Normal.x, 3)) return fail("Unreadable vertex normal");
            if (uv && !cgltf_accessor_read_float(uv, v, &vertex.TexCoord.x, 2)) return fail("Unreadable vertex UV");
            if (color) {
                if (color->type == cgltf_type_vec3) {
                    glm::vec3 rgb(1.0f);
                    if (!cgltf_accessor_read_float(color, v, &rgb.x, 3)) return fail("Unreadable vertex color");
                    vertex.Color = glm::vec4(rgb, 1.0f);
                } else if (!cgltf_accessor_read_float(color, v, &vertex.Color.x, 4)) {
                    return fail("Unreadable vertex color");
                }
            }
            if (tangent) {
                glm::vec4 t(1.0f, 0.0f, 0.0f, 1.0f);
                if (!cgltf_accessor_read_float(tangent, v, &t.x, 4)) return fail("Unreadable vertex tangent");
                vertex.Tangent = Geometry::OrthogonalizeTangent(vertex.Normal, glm::vec3(t), t.w);
            }
            std::unordered_map<int, float> influences;
            for (int set = 0; set < 2; ++set) if (joints[set]) {
                cgltf_uint ids[4]{}; cgltf_float values[4]{};
                if (!cgltf_accessor_read_uint(joints[set], v, ids, 4) || !cgltf_accessor_read_float(weights[set], v, values, 4)) return fail("Unreadable skin influences");
                for (int i = 0; i < 4; ++i) {
                    if (ids[i] >= skin->joints_count || !std::isfinite(values[i]) || values[i] < 0) return fail("Invalid source joint or weight");
                    influences[int(ids[i])] += values[i];
                }
            }
            std::vector<std::pair<int,float>> sorted(influences.begin(), influences.end());
            std::sort(sorted.begin(), sorted.end(), [](auto a, auto b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
            for (size_t i = 0; i < std::min(size_t(4), sorted.size()); ++i) vertex.AddBoneData(oldToNew[static_cast<size_t>(sorted[i].first)], sorted[i].second);
            vertex.NormalizeWeights(rig->GetRootBoneIndex());
        }
        const size_t count = primitive.indices ? primitive.indices->count : vertices.size();
        if (count == 0 || count > 30000000 || count % 3) return fail("Invalid triangle index count");
        std::vector<uint32_t> indices(count);
        for (size_t i = 0; i < count; ++i) {
            const size_t index = primitive.indices ? cgltf_accessor_read_index(primitive.indices, i) : i;
            if (index >= vertices.size()) return fail("Source index exceeds vertex count"); indices[i] = uint32_t(index);
        }
        const auto first = uint32_t(geometry.Indices.size()), offset = uint32_t(geometry.Vertices.size());
        std::vector<std::vector<uint32_t>> srcToEmitted(vertices.size());
        if (normal) {
            if (!tangent) {
                Geometry::ComputeTriangleMeshTangents(vertices.data(), vertices.size(),
                                                      indices.data(), indices.size());
            }
            geometry.Vertices.reserve(geometry.Vertices.size() + vertices.size());
            for (size_t v = 0; v < vertices.size(); ++v) {
                srcToEmitted[v].push_back(static_cast<uint32_t>(geometry.Vertices.size()));
                geometry.Vertices.push_back(SkeletalVertex::FromUnpacked(vertices[v]));
            }
            for (auto index : indices) geometry.Indices.push_back(offset + index);
        } else {
            std::vector<SkeletalVertexUnpacked> expanded;
            expanded.reserve(indices.size());
            std::vector<uint32_t> sequentialIndices;
            sequentialIndices.reserve(indices.size());
            for (size_t i = 0; i < indices.size(); i += 3) {
                auto n = glm::cross(vertices[indices[i+1]].Position - vertices[indices[i]].Position, vertices[indices[i+2]].Position - vertices[indices[i]].Position);
                n = glm::length(n) > 1e-6f ? glm::normalize(n) : glm::vec3(0, 1, 0);
                for (int j = 0; j < 3; ++j) {
                    const uint32_t srcV = indices[i + j];
                    auto vertex = vertices[srcV];
                    vertex.Normal = n;
                    if (tangent) {
                        vertex.Tangent = Geometry::OrthogonalizeTangent(n, glm::vec3(vertex.Tangent), vertex.Tangent.w);
                    }
                    sequentialIndices.push_back(uint32_t(i + j));
                    const uint32_t emittedIdx = static_cast<uint32_t>(geometry.Vertices.size() + expanded.size());
                    srcToEmitted[srcV].push_back(emittedIdx);
                    geometry.Indices.push_back(emittedIdx);
                    expanded.push_back(vertex);
                }
            }
            if (!tangent) {
                Geometry::ComputeTriangleMeshTangents(expanded.data(), expanded.size(),
                                                      sequentialIndices.data(), sequentialIndices.size());
            }
            geometry.Vertices.reserve(geometry.Vertices.size() + expanded.size());
            for (const auto& uvVert : expanded) {
                geometry.Vertices.push_back(SkeletalVertex::FromUnpacked(uvVert));
            }
        }
        if (primitive.targets_count > 0) {
            if (morphInputs.size() < primitive.targets_count) {
                morphInputs.resize(primitive.targets_count);
            }
            for (size_t t = 0; t < primitive.targets_count; ++t) {
                auto& mIn = morphInputs[t];
                if (mIn.Name.empty()) {
                    mIn.Name = (mesh->target_names && t < mesh->target_names_count &&
                                mesh->target_names[t] && *mesh->target_names[t])
                        ? std::string(mesh->target_names[t])
                        : ("MorphTarget_" + std::to_string(t));
                }
                if (mesh->weights && t < mesh->weights_count) {
                    mIn.DefaultWeight = static_cast<float>(mesh->weights[t]);
                }
                const auto& mTarget = primitive.targets[t];
                const cgltf_accessor *dpAcc = nullptr, *dnAcc = nullptr, *dtAcc = nullptr;
                for (size_t ma = 0; ma < mTarget.attributes_count; ++ma) {
                    const auto& attr = mTarget.attributes[ma];
                    if (attr.type == cgltf_attribute_type_position) dpAcc = attr.data;
                    else if (attr.type == cgltf_attribute_type_normal) dnAcc = attr.data;
                    else if (attr.type == cgltf_attribute_type_tangent) dtAcc = attr.data;
                }
                for (size_t srcV = 0; srcV < vertices.size(); ++srcV) {
                    glm::vec3 dp(0.0f), dn(0.0f), dt(0.0f);
                    if (dpAcc && srcV < dpAcc->count && !cgltf_accessor_read_float(dpAcc, srcV, &dp.x, 3)) {
                        return fail("Unreadable glTF morph position delta");
                    }
                    const bool hasN = (dnAcc != nullptr && srcV < dnAcc->count);
                    if (hasN && !cgltf_accessor_read_float(dnAcc, srcV, &dn.x, 3)) {
                        return fail("Unreadable glTF morph normal delta");
                    }
                    const bool hasT = (dtAcc != nullptr && srcV < dtAcc->count);
                    if (hasT && !cgltf_accessor_read_float(dtAcc, srcV, &dt.x, 3)) {
                        return fail("Unreadable glTF morph tangent delta");
                    }
                    if (glm::length(dp) <= kMorphDeltaEpsilon &&
                        (!hasN || glm::length(dn) <= kMorphDeltaEpsilon) &&
                        (!hasT || glm::length(dt) <= kMorphDeltaEpsilon)) {
                        continue;
                    }
                    for (uint32_t emittedV : srcToEmitted[srcV]) {
                        SkeletalMorphVertexDelta vd{};
                        vd.VertexIndex = emittedV;
                        vd.DeltaPos = dp;
                        vd.DeltaNormal = dn;
                        vd.DeltaTangent = dt;
                        vd.HasNormal = hasN;
                        vd.HasTangent = hasT;
                        mIn.Deltas.push_back(vd);
                    }
                }
            }
        }
        geometry.Submeshes.push_back({first, uint32_t(count), primitive.material ? uint32_t(primitive.material - raw->materials) : uint32_t(raw->materials_count)});
        if (geometry.Vertices.size() > 10000000 || geometry.Indices.size() > 30000000) return fail("Combined geometry exceeds import limits");
    }
    if (!morphInputs.empty()) {
        auto morphData = std::make_shared<SkeletalMorphTargetData>();
        if (!SkeletalMorphTargetData::BuildFromSparseInput(
                static_cast<uint32_t>(geometry.Vertices.size()),
                morphInputs,
                geometry.Vertices,
                *morphData,
                diagnostic)) {
            return false;
        }
        geometry.MorphData = std::move(morphData);
        geometry.DeformationSupport = SkeletalDeformationSupport::MorphTargets;
    }
    if (!ExtractGltfClips(raw, nodeToBone, *rig, clips, diagnostic)) return false;
    geometry.ComputeJointInfluenceBounds();
    if (!geometry.Validate(diagnostic)) return false;
    outMesh = std::move(geometry); outSkeleton = std::move(rig); outClips = std::move(clips); return true;
}

bool SkeletalMeshImporter::LoadAnimationGLTF(const std::filesystem::path& path,
                                             const Skeleton* targetSkeleton,
                                             std::shared_ptr<Skeleton>& outSkeleton,
                                             std::vector<std::shared_ptr<AnimationClip>>& outClips,
                                             std::string* diagnostic) {
    auto fail = [&](const char* message) { if (diagnostic) *diagnostic = message; return false; };
    if (diagnostic) diagnostic->clear();
    cgltf_options options{}; cgltf_data* raw = nullptr;
    if (cgltf_parse_file(&options, path.string().c_str(), &raw) != cgltf_result_success) return fail("Cannot parse glTF");
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> owner(raw, cgltf_free);
    if (cgltf_load_buffers(&options, raw, path.string().c_str()) != cgltf_result_success || cgltf_validate(raw) != cgltf_result_success)
        return fail("Invalid glTF accessors, hierarchy or buffers");
    if (raw->animations_count == 0) return fail("glTF contains no animation clips");
    if (raw->skins_count > 1) return fail("Multi-skin glTF requires an explicit selection");

    std::shared_ptr<Skeleton> sourceRig;
    std::unordered_map<const cgltf_node*, int> nodeToBone;
    if (raw->skins_count == 1) {
        if (!BuildGltfSkeletonFromSkin(path.stem().string(), raw, &raw->skins[0], sourceRig, nodeToBone, nullptr, diagnostic)) {
            return false;
        }
    } else {
        if (!BuildGltfSkeletonFromAnimatedNodes(path.stem().string(), raw, sourceRig, nodeToBone, diagnostic)) {
            return false;
        }
    }

    std::vector<std::shared_ptr<AnimationClip>> rawClips;
    if (!ExtractGltfClips(raw, nodeToBone, *sourceRig, rawClips, diagnostic)) return false;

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
