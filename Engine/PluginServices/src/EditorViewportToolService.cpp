#include "PluginServicesInternal.hpp"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <cstring>

namespace Kite::PluginServicesDetail {
namespace {

constexpr std::size_t kMaxViewportOverlayLinesPerScene = 32768u;
constexpr float kTwoPi = 6.28318530717958647692f;

bool ValidateServiceAccess(void* user,
                           std::uint64_t owner,
                           PluginServiceSession::State*& outState,
                           SDK::EditorViewportToolStatus& outStatus) {
    outState = static_cast<PluginServiceSession::State*>(user);
    if (!outState) {
        outStatus = SDK::EditorViewportToolStatus::InactiveScope;
        return false;
    }
    if (outState->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0) {
        outStatus = SDK::EditorViewportToolStatus::WrongThread;
        return false;
    }
    if (!outState->Alive || !Registry::OwnerIsActive(outState->Registrations, owner)) {
        outStatus = SDK::EditorViewportToolStatus::InactiveScope;
        return false;
    }
    outStatus = SDK::EditorViewportToolStatus::Ok;
    return true;
}

bool ValidateFiniteVec3(const float* v) {
    return v && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool ValidateFiniteVec4(const float* v) {
    return v && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) && std::isfinite(v[3]);
}

bool IntersectRayAABB(const glm::vec3& origin,
                      const glm::vec3& dir,
                      const glm::vec3& bmin,
                      const glm::vec3& bmax,
                      float maxT) {
    float tMin = 0.0f;
    float tMax = maxT;
    for (int axis = 0; axis < 3; ++axis) {
        const float d = dir[axis];
        const float o = origin[axis];
        if (std::abs(d) < 1e-8f) {
            if (o < bmin[axis] || o > bmax[axis]) return false;
        } else {
            const float invD = 1.0f / d;
            float t0 = (bmin[axis] - o) * invD;
            float t1 = (bmax[axis] - o) * invD;
            if (t0 > t1) std::swap(t0, t1);
            tMin = std::max(tMin, t0);
            tMax = std::min(tMax, t1);
            if (tMax < tMin) return false;
        }
    }
    return true;
}

bool IntersectRayTriangle(const glm::vec3& origin,
                          const glm::vec3& dir,
                          const glm::vec3& v0,
                          const glm::vec3& v1,
                          const glm::vec3& v2,
                          float& outT,
                          glm::vec3& outLocalNormal) {
    const glm::vec3 edge1 = v1 - v0;
    const glm::vec3 edge2 = v2 - v0;
    const glm::vec3 pvec = glm::cross(dir, edge2);
    const float det = glm::dot(edge1, pvec);
    if (std::abs(det) < 1e-8f) return false;

    const float invDet = 1.0f / det;
    const glm::vec3 tvec = origin - v0;
    const float u = glm::dot(tvec, pvec) * invDet;
    if (u < 0.0f || u > 1.0f) return false;

    const glm::vec3 qvec = glm::cross(tvec, edge1);
    const float v = glm::dot(dir, qvec) * invDet;
    if (v < 0.0f || (u + v) > 1.0f) return false;

    const float t = glm::dot(edge2, qvec) * invDet;
    if (!std::isfinite(t) || t < 0.0f) return false;

    outT = t;
    outLocalNormal = glm::cross(edge1, edge2);
    return true;
}

void AppendOverlayLine(PluginServiceSession::State& state,
                       std::uint64_t sceneId,
                       std::uint64_t owner,
                       const glm::vec3& from,
                       const glm::vec3& to,
                       const float* color4,
                       bool depthTest = false) {
    auto& lines = state.SceneViewportOverlayLines[sceneId];
    if (lines.size() >= kMaxViewportOverlayLinesPerScene) return;
    PluginViewportOverlayLine line{};
    line.From = {from.x, from.y, from.z};
    line.To = {to.x, to.y, to.z};
    line.Color = {
        std::clamp(color4[0], 0.0f, 1.0f),
        std::clamp(color4[1], 0.0f, 1.0f),
        std::clamp(color4[2], 0.0f, 1.0f),
        std::clamp(color4[3], 0.0f, 1.0f)
    };
    line.DepthTest = depthTest;
    lines.emplace_back(owner, line);
}

void AppendWireCircle(PluginServiceSession::State& state,
                      std::uint64_t sceneId,
                      std::uint64_t owner,
                      const glm::vec3& center,
                      const glm::vec3& tangentU,
                      const glm::vec3& tangentV,
                      float radius,
                      const float* color4,
                      int segments) {
    for (int s = 0; s < segments; ++s) {
        const float a0 = (kTwoPi * static_cast<float>(s)) / static_cast<float>(segments);
        const float a1 = (kTwoPi * static_cast<float>(s + 1)) / static_cast<float>(segments);
        const glm::vec3 p0 = center + (tangentU * std::cos(a0) + tangentV * std::sin(a0)) * radius;
        const glm::vec3 p1 = center + (tangentU * std::cos(a1) + tangentV * std::sin(a1)) * radius;
        AppendOverlayLine(state, sceneId, owner, p0, p1, color4, false);
    }
}

SDK::EditorViewportToolStatus RegisterViewportToolImpl(void* user,
                                                       std::uint64_t owner,
                                                       const SDK::ViewportToolCallbacksPOD* desc) {
    SDK::EditorViewportToolStatus status = SDK::EditorViewportToolStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidateServiceAccess(user, owner, state, status)) return status;
    if (!desc || !desc->ToolId || desc->ToolId[0] == '\0') {
        return SDK::EditorViewportToolStatus::InvalidArgument;
    }
    if (desc->Version != SDK::Version || desc->StructSize != sizeof(SDK::ViewportToolCallbacksPOD)) {
        return SDK::EditorViewportToolStatus::UnsupportedVersion;
    }
    if (desc->User && !desc->DestroyUser) {
        return SDK::EditorViewportToolStatus::InvalidArgument;
    }
    const std::string pluginId = Registry::PluginIdFor(state->Registrations, owner);
    const std::string toolId = desc->ToolId;
    if (pluginId.empty() || !toolId.starts_with(pluginId + "/") || toolId.size() <= pluginId.size() + 1u) {
        return SDK::EditorViewportToolStatus::InvalidArgument;
    }
    if (state->ViewportTools.contains(toolId)) {
        return SDK::EditorViewportToolStatus::AlreadyRegistered;
    }
    auto codeLease = Registry::LeaseFor(state->Registrations, owner);
    if (!codeLease) {
        return SDK::EditorViewportToolStatus::InactiveScope;
    }

    auto entry = std::make_shared<RegisteredViewportTool>();
    entry->Owner = owner;
    entry->CodeLease = std::move(codeLease);
    entry->ToolId = toolId;
    entry->DisplayName = (desc->DisplayName && desc->DisplayName[0] != '\0') ? desc->DisplayName : toolId;
    entry->Callbacks = *desc;
    entry->Callbacks.ToolId = entry->ToolId.c_str();
    entry->Callbacks.DisplayName = entry->DisplayName.c_str();
    entry->Active = true;

    state->ViewportTools.emplace(toolId, std::move(entry));
    return SDK::EditorViewportToolStatus::Ok;
}

SDK::EditorViewportToolStatus UnregisterViewportToolImpl(void* user,
                                                         std::uint64_t owner,
                                                         const char* toolId) {
    SDK::EditorViewportToolStatus status = SDK::EditorViewportToolStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidateServiceAccess(user, owner, state, status)) return status;
    if (!toolId || toolId[0] == '\0') return SDK::EditorViewportToolStatus::InvalidArgument;

    const auto it = state->ViewportTools.find(toolId);
    if (it == state->ViewportTools.end()) return SDK::EditorViewportToolStatus::NotFound;
    if (it->second->Owner != owner) return SDK::EditorViewportToolStatus::InactiveScope;

    if (state->ExplicitActiveViewportToolId == toolId) {
        state->ExplicitActiveViewportToolId.clear();
    }
    it->second->Active = false;
    state->ViewportTools.erase(it);
    return SDK::EditorViewportToolStatus::Ok;
}

SDK::EditorViewportToolStatus SetActiveViewportToolImpl(void* user,
                                                        std::uint64_t owner,
                                                        const char* toolId) {
    SDK::EditorViewportToolStatus status = SDK::EditorViewportToolStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidateServiceAccess(user, owner, state, status)) return status;

    if (!toolId || toolId[0] == '\0') {
        if (!state->ExplicitActiveViewportToolId.empty()) {
            const auto it = state->ViewportTools.find(state->ExplicitActiveViewportToolId);
            if (it != state->ViewportTools.end() && it->second->Owner == owner) {
                state->ExplicitActiveViewportToolId.clear();
            }
        }
        return SDK::EditorViewportToolStatus::Ok;
    }

    const auto it = state->ViewportTools.find(toolId);
    if (it == state->ViewportTools.end() || !it->second->Active) {
        return SDK::EditorViewportToolStatus::NotFound;
    }
    if (it->second->Owner != owner) {
        return SDK::EditorViewportToolStatus::InactiveScope;
    }
    state->ExplicitActiveViewportToolId = toolId;
    return SDK::EditorViewportToolStatus::Ok;
}

SDK::EditorViewportToolStatus RaycastViewportImpl(void* user,
                                                  std::uint64_t owner,
                                                  std::uint64_t sceneId,
                                                  const float* rayOrigin3,
                                                  const float* rayDir3,
                                                  float maxDistance,
                                                  SDK::ViewportRayHitPOD* outHit) {
    SDK::EditorViewportToolStatus status = SDK::EditorViewportToolStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidateServiceAccess(user, owner, state, status)) return status;
    if (!ValidateFiniteVec3(rayOrigin3) || !ValidateFiniteVec3(rayDir3) ||
        !std::isfinite(maxDistance) || maxDistance <= 0.0f || !outHit) {
        return SDK::EditorViewportToolStatus::InvalidArgument;
    }
    *outHit = {};

    const glm::vec3 rawDir(rayDir3[0], rayDir3[1], rayDir3[2]);
    const float dirLen = glm::length(rawDir);
    if (!std::isfinite(dirLen) || dirLen <= 1e-6f) {
        return SDK::EditorViewportToolStatus::InvalidArgument;
    }
    const glm::vec3 origin(rayOrigin3[0], rayOrigin3[1], rayOrigin3[2]);
    const glm::vec3 dir = rawDir / dirLen;

    SceneData* sd = SceneData::FindInstance(sceneId);
    if (!sd) return SDK::EditorViewportToolStatus::InvalidScene;

    float bestDist = maxDistance;

    // 1. Live PhysicsScene raycast when running or attached.
    if (Scene* rt = sd->GetRuntimeScene()) {
        if (PhysicsScene* phys = rt->GetPhysicsScene()) {
            RayCastHit physHit{};
            if (phys->CastRay(origin, dir, bestDist, physHit) &&
                std::isfinite(physHit.Distance) && physHit.Distance >= 0.0f && physHit.Distance <= bestDist) {
                bestDist = physHit.Distance;
                outHit->Hit = 1u;
                outHit->IsProceduralFallback = 0u;
                outHit->Distance = physHit.Distance;
                outHit->Position[0] = physHit.Position.x;
                outHit->Position[1] = physHit.Position.y;
                outHit->Position[2] = physHit.Position.z;
                outHit->Normal[0] = physHit.Normal.x;
                outHit->Normal[1] = physHit.Normal.y;
                outHit->Normal[2] = physHit.Normal.z;
                if (Entity hitEnt = rt->FindEntityByBodyID(physHit.HitBodyID)) {
                    outHit->EntityUUID = static_cast<std::uint64_t>(hitEnt.GetUUID());
                }
                outHit->ProxyId = 0u;
            }
        }
    }

    // 2. Edit-mode / procedural mesh CPU raycast fallback across active LOD 0 triangles.
    const std::vector<ExtensionProceduralMesh> procMeshes = sd->ExtractExtensionProceduralMeshes();
    for (const auto& mesh : procMeshes) {
        if (!mesh.Visible || mesh.LODCount == 0u) continue;
        const auto& lod0 = mesh.LODs[0];
        if (!lod0.Vertices || !lod0.Indices || lod0.Vertices->empty() || lod0.Indices->size() < 3u) continue;

        glm::mat4 worldMat(1.0f);
        if (mesh.UseEntityTransform && mesh.EntityHandle != 0u) {
            Entity entity = sd->GetEntityByUUID(UUID(mesh.EntityHandle));
            if (!entity) continue;
            worldMat = sd->GetWorldTransform(entity);
        } else {
            const glm::vec3 pos(mesh.Position[0], mesh.Position[1], mesh.Position[2]);
            glm::quat rot(mesh.RotationWxyz[0], mesh.RotationWxyz[1], mesh.RotationWxyz[2], mesh.RotationWxyz[3]);
            const float qLen = glm::length(rot);
            rot = (std::isfinite(qLen) && qLen > 1e-6f) ? (rot / qLen) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            const glm::vec3 scl(mesh.Scale[0], mesh.Scale[1], mesh.Scale[2]);
            worldMat = glm::translate(glm::mat4(1.0f), pos) *
                       glm::mat4_cast(rot) *
                       glm::scale(glm::mat4(1.0f), scl);
        }

        if (std::abs(glm::determinant(worldMat)) < 1e-10f) continue;
        const glm::mat4 invWorld = glm::inverse(worldMat);

        const glm::vec3 localOrigin = glm::vec3(invWorld * glm::vec4(origin, 1.0f));
        const glm::vec3 localRawDir = glm::vec3(invWorld * glm::vec4(dir, 0.0f));
        const float localDirLen = glm::length(localRawDir);
        if (!std::isfinite(localDirLen) || localDirLen <= 1e-8f) continue;
        const glm::vec3 localDir = localRawDir / localDirLen;
        const float maxLocalT = bestDist * localDirLen + 1e-2f;

        const glm::vec3 bmin(mesh.LocalBoundsMin[0], mesh.LocalBoundsMin[1], mesh.LocalBoundsMin[2]);
        const glm::vec3 bmax(mesh.LocalBoundsMax[0], mesh.LocalBoundsMax[1], mesh.LocalBoundsMax[2]);
        const bool hasBounds = (bmin.x <= bmax.x) && (bmin.y <= bmax.y) && (bmin.z <= bmax.z);
        if (hasBounds) {
            const glm::vec3 pad(1e-3f);
            if (!IntersectRayAABB(localOrigin, localDir, bmin - pad, bmax + pad, maxLocalT)) {
                continue;
            }
        }

        const auto& verts = *lod0.Vertices;
        const auto& inds = *lod0.Indices;
        const std::size_t vertCount = verts.size();
        const std::size_t triCount = inds.size() / 3u;
        const glm::mat3 normalMat = glm::transpose(glm::mat3(invWorld));

        for (std::size_t tri = 0; tri < triCount; ++tri) {
            const std::uint32_t i0 = inds[tri * 3u + 0u];
            const std::uint32_t i1 = inds[tri * 3u + 1u];
            const std::uint32_t i2 = inds[tri * 3u + 2u];
            if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) continue;

            const glm::vec3 v0(verts[i0].Position[0], verts[i0].Position[1], verts[i0].Position[2]);
            const glm::vec3 v1(verts[i1].Position[0], verts[i1].Position[1], verts[i1].Position[2]);
            const glm::vec3 v2(verts[i2].Position[0], verts[i2].Position[1], verts[i2].Position[2]);

            float localT = 0.0f;
            glm::vec3 localNormal{};
            if (!IntersectRayTriangle(localOrigin, localDir, v0, v1, v2, localT, localNormal)) continue;

            const glm::vec3 localHit = localOrigin + localDir * localT;
            const glm::vec3 worldHit = glm::vec3(worldMat * glm::vec4(localHit, 1.0f));
            const float worldDist = glm::dot(worldHit - origin, dir);
            if (!std::isfinite(worldDist) || worldDist < 0.0f || worldDist >= bestDist) continue;

            glm::vec3 worldNormal = normalMat * localNormal;
            const float nLen = glm::length(worldNormal);
            if (std::isfinite(nLen) && nLen > 1e-8f) {
                worldNormal /= nLen;
            } else {
                worldNormal = glm::vec3(0.0f, 1.0f, 0.0f);
            }
            if (glm::dot(worldNormal, dir) > 0.0f) {
                worldNormal = -worldNormal;
            }

            bestDist = worldDist;
            outHit->Hit = 1u;
            outHit->IsProceduralFallback = 1u;
            outHit->Distance = worldDist;
            outHit->Position[0] = worldHit.x;
            outHit->Position[1] = worldHit.y;
            outHit->Position[2] = worldHit.z;
            outHit->Normal[0] = worldNormal.x;
            outHit->Normal[1] = worldNormal.y;
            outHit->Normal[2] = worldNormal.z;
            outHit->EntityUUID = mesh.EntityHandle;
            outHit->ProxyId = mesh.ProxyId;
        }
    }

    return outHit->Hit ? SDK::EditorViewportToolStatus::Ok : SDK::EditorViewportToolStatus::NoHit;
}

SDK::EditorViewportToolStatus DrawGizmoHandleImpl(void* user,
                                                  std::uint64_t owner,
                                                  std::uint64_t sceneId,
                                                  const float* position3,
                                                  float radius,
                                                  const float* color4,
                                                  std::uint32_t kind) {
    SDK::EditorViewportToolStatus status = SDK::EditorViewportToolStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidateServiceAccess(user, owner, state, status)) return status;
    if (!SceneData::FindInstance(sceneId)) return SDK::EditorViewportToolStatus::InvalidScene;
    if (!ValidateFiniteVec3(position3) || !ValidateFiniteVec4(color4) ||
        !std::isfinite(radius) || radius <= 0.0f) {
        return SDK::EditorViewportToolStatus::InvalidArgument;
    }

    const glm::vec3 c(position3[0], position3[1], position3[2]);
    if (kind == 1u) {
        AppendOverlayLine(*state, sceneId, owner, c - glm::vec3(radius, 0.0f, 0.0f), c + glm::vec3(radius, 0.0f, 0.0f), color4);
        AppendOverlayLine(*state, sceneId, owner, c - glm::vec3(0.0f, radius, 0.0f), c + glm::vec3(0.0f, radius, 0.0f), color4);
        AppendOverlayLine(*state, sceneId, owner, c - glm::vec3(0.0f, 0.0f, radius), c + glm::vec3(0.0f, 0.0f, radius), color4);
    } else if (kind == 2u) {
        const glm::vec3 corners[8] = {
            c + glm::vec3(-radius, -radius, -radius), c + glm::vec3( radius, -radius, -radius),
            c + glm::vec3(-radius,  radius, -radius), c + glm::vec3( radius,  radius, -radius),
            c + glm::vec3(-radius, -radius,  radius), c + glm::vec3( radius, -radius,  radius),
            c + glm::vec3(-radius,  radius,  radius), c + glm::vec3( radius,  radius,  radius)
        };
        static constexpr int kEdges[12][2] = {
            {0,1},{2,3},{4,5},{6,7},
            {0,2},{1,3},{4,6},{5,7},
            {0,4},{1,5},{2,6},{3,7}
        };
        for (const auto& e : kEdges) {
            AppendOverlayLine(*state, sceneId, owner, corners[e[0]], corners[e[1]], color4);
        }
    } else {
        AppendWireCircle(*state, sceneId, owner, c, glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), radius, color4, 12);
        AppendWireCircle(*state, sceneId, owner, c, glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), radius, color4, 12);
        AppendWireCircle(*state, sceneId, owner, c, glm::vec3(0, 1, 0), glm::vec3(0, 0, 1), radius, color4, 12);
    }
    return SDK::EditorViewportToolStatus::Ok;
}

SDK::EditorViewportToolStatus DrawBrushDecalRingImpl(void* user,
                                                     std::uint64_t owner,
                                                     std::uint64_t sceneId,
                                                     const float* center3,
                                                     const float* normal3,
                                                     float innerRadius,
                                                     float outerRadius,
                                                     const float* color4) {
    SDK::EditorViewportToolStatus status = SDK::EditorViewportToolStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidateServiceAccess(user, owner, state, status)) return status;
    if (!SceneData::FindInstance(sceneId)) return SDK::EditorViewportToolStatus::InvalidScene;
    if (!ValidateFiniteVec3(center3) || !ValidateFiniteVec3(normal3) || !ValidateFiniteVec4(color4) ||
        !std::isfinite(innerRadius) || !std::isfinite(outerRadius) || outerRadius <= 0.0f || innerRadius < 0.0f) {
        return SDK::EditorViewportToolStatus::InvalidArgument;
    }

    const glm::vec3 center(center3[0], center3[1], center3[2]);
    glm::vec3 n(normal3[0], normal3[1], normal3[2]);
    const float nLen = glm::length(n);
    n = (std::isfinite(nLen) && nLen > 1e-6f) ? (n / nLen) : glm::vec3(0.0f, 1.0f, 0.0f);

    const glm::vec3 refUp = (std::abs(n.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 tangentU = glm::normalize(glm::cross(refUp, n));
    const glm::vec3 tangentV = glm::cross(n, tangentU);
    const glm::vec3 liftedCenter = center + n * 0.03f;

    AppendWireCircle(*state, sceneId, owner, liftedCenter, tangentU, tangentV, outerRadius, color4, 32);
    if (innerRadius > 1e-4f && innerRadius < outerRadius) {
        AppendWireCircle(*state, sceneId, owner, liftedCenter, tangentU, tangentV, innerRadius, color4, 24);
    }
    AppendOverlayLine(*state, sceneId, owner, liftedCenter, liftedCenter + n * (outerRadius * 0.25f), color4, false);
    return SDK::EditorViewportToolStatus::Ok;
}

bool CanInvokeHostWidget(PluginServiceSession::State* state) {
    if (!state) return false;
    if (state->ViewportToolHost.CanDraw) {
        return state->ViewportToolHost.CanDraw(state->ViewportToolHost.User);
    }
    return false;
}

bool DragVec3Impl(void* user, std::uint64_t owner, const char* label, float* values3, float speed) {
    return Checked([&] {
        auto* state = Access(user, owner);
        if (!state || !label || !values3 || !CanInvokeHostWidget(state) || !state->ViewportToolHost.DragVec3) return false;
        return state->ViewportToolHost.DragVec3(state->ViewportToolHost.User, label, values3, speed);
    });
}

bool SliderFloatImpl(void* user, std::uint64_t owner, const char* label, float* value, float minValue, float maxValue) {
    return Checked([&] {
        auto* state = Access(user, owner);
        if (!state || !label || !value || !CanInvokeHostWidget(state) || !state->ViewportToolHost.SliderFloat) return false;
        return state->ViewportToolHost.SliderFloat(state->ViewportToolHost.User, label, value, minValue, maxValue);
    });
}

bool CheckboxImpl(void* user, std::uint64_t owner, const char* label, std::uint8_t* value) {
    return Checked([&] {
        auto* state = Access(user, owner);
        if (!state || !label || !value || !CanInvokeHostWidget(state) || !state->ViewportToolHost.Checkbox) return false;
        return state->ViewportToolHost.Checkbox(state->ViewportToolHost.User, label, value);
    });
}

bool ComboImpl(void* user,
               std::uint64_t owner,
               const char* label,
               std::int32_t* currentItem,
               const char* const* items,
               std::uint32_t itemCount) {
    return Checked([&] {
        auto* state = Access(user, owner);
        if (!state || !label || !currentItem || (!items && itemCount) ||
            !CanInvokeHostWidget(state) || !state->ViewportToolHost.Combo) {
            return false;
        }
        return state->ViewportToolHost.Combo(state->ViewportToolHost.User, label, currentItem, items, itemCount);
    });
}

bool AssetPickerImpl(void* user,
                     std::uint64_t owner,
                     const char* label,
                     char* pathBuffer,
                     std::uint32_t bufferBytes,
                     const char* extensionFilter) {
    return Checked([&] {
        auto* state = Access(user, owner);
        if (!state || !label || !pathBuffer || bufferBytes == 0u ||
            !CanInvokeHostWidget(state) || !state->ViewportToolHost.AssetPicker) {
            return false;
        }
        return state->ViewportToolHost.AssetPicker(state->ViewportToolHost.User, label, pathBuffer, bufferBytes, extensionFilter);
    });
}

SDK::EditorViewportToolStatus PushPluginUndoCommandImpl(void* user,
                                                        std::uint64_t owner,
                                                        std::uint64_t sceneId,
                                                        const char* label,
                                                        const SDK::PluginUndoCallbacksPOD* callbacks) {
    SDK::EditorViewportToolStatus status = SDK::EditorViewportToolStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidateServiceAccess(user, owner, state, status)) return status;
    if (!SceneData::FindInstance(sceneId)) return SDK::EditorViewportToolStatus::InvalidScene;
    if (!callbacks || !label || label[0] == '\0' || !callbacks->Undo || !callbacks->Redo || !callbacks->Destroy) {
        return SDK::EditorViewportToolStatus::InvalidArgument;
    }
    if (callbacks->Version != SDK::Version || callbacks->StructSize != sizeof(SDK::PluginUndoCallbacksPOD)) {
        return SDK::EditorViewportToolStatus::UnsupportedVersion;
    }

    const auto histIt = state->SceneTransactionHistories.find(sceneId);
    if (histIt == state->SceneTransactionHistories.end() || !histIt->second) {
        return SDK::EditorViewportToolStatus::NotAvailable;
    }
    SceneTransactionHistory* history = histIt->second;
    if (history->IsRecordingSuspended() || history->IsTransactionOpen()) {
        return SDK::EditorViewportToolStatus::NotAvailable;
    }

    auto codeLease = Registry::LeaseFor(state->Registrations, owner);
    if (!codeLease) return SDK::EditorViewportToolStatus::InactiveScope;

    auto entry = std::make_shared<PluginUndoEntry>();
    entry->State = state->weak_from_this();
    entry->Owner = owner;
    entry->CodeLease = std::move(codeLease);
    entry->Data = callbacks->Data;
    entry->Undo = callbacks->Undo;
    entry->Redo = callbacks->Redo;
    entry->Destroy = callbacks->Destroy;
    entry->Disarmed = false;

    auto undoFn = [entry]() -> bool {
        auto st = entry->State.lock();
        if (entry->Disarmed || !st || !st->Access(entry->Owner) || !entry->Undo) return false;
        return Checked([&] { return entry->Undo(entry->Data); });
    };
    auto redoFn = [entry]() -> bool {
        auto st = entry->State.lock();
        if (entry->Disarmed || !st || !st->Access(entry->Owner) || !entry->Redo) return false;
        return Checked([&] { return entry->Redo(entry->Data); });
    };

    const std::size_t estimated = std::max<std::size_t>(callbacks->EstimatedBytes, 64u);
    if (!history->PushCustomCommand(label, std::move(undoFn), std::move(redoFn), estimated)) {
        entry->AbandonWithoutDestroy();
        return SDK::EditorViewportToolStatus::NotAvailable;
    }

    auto& weakList = state->OwnerUndoEntries[owner];
    std::erase_if(weakList, [](const auto& wp) { return wp.expired(); });
    weakList.push_back(entry);
    return SDK::EditorViewportToolStatus::Ok;
}

SDK::EditorViewportToolStatus DrawOverlayLinesImpl(void* user,
                                                   std::uint64_t owner,
                                                   std::uint64_t sceneId,
                                                   const SDK::DebugLineDesc* lines,
                                                   std::uint32_t count) {
    SDK::EditorViewportToolStatus status = SDK::EditorViewportToolStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidateServiceAccess(user, owner, state, status)) return status;
    if (!SceneData::FindInstance(sceneId)) return SDK::EditorViewportToolStatus::InvalidScene;
    if (count == 0u) return SDK::EditorViewportToolStatus::Ok;
    if (!lines) return SDK::EditorViewportToolStatus::InvalidArgument;

    for (std::uint32_t i = 0u; i < count; ++i) {
        const SDK::DebugLineDesc& l = lines[i];
        if (!ValidateFiniteVec3(l.From) || !ValidateFiniteVec3(l.To) || !ValidateFiniteVec4(l.Color)) {
            return SDK::EditorViewportToolStatus::InvalidArgument;
        }
    }
    for (std::uint32_t i = 0u; i < count; ++i) {
        const SDK::DebugLineDesc& l = lines[i];
        AppendOverlayLine(*state, sceneId, owner,
                          glm::vec3(l.From[0], l.From[1], l.From[2]),
                          glm::vec3(l.To[0], l.To[1], l.To[2]),
                          l.Color, l.DepthTest != 0u);
    }
    return SDK::EditorViewportToolStatus::Ok;
}

bool ManipulatePointGizmoImpl(void* user,
                              std::uint64_t owner,
                              std::uint64_t sceneId,
                              std::uint32_t op,
                              float* inOutWorldPos3,
                              std::uint8_t* outActive,
                              std::uint8_t* outFinished) {
    if (outActive) *outActive = 0u;
    if (outFinished) *outFinished = 0u;
    SDK::EditorViewportToolStatus status = SDK::EditorViewportToolStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidateServiceAccess(user, owner, state, status)) return false;
    if (!SceneData::FindInstance(sceneId) || !ValidateFiniteVec3(inOutWorldPos3)) return false;
    if (!state->ViewportToolHost.ManipulatePointGizmo) return false;
    return Checked([&] {
        return state->ViewportToolHost.ManipulatePointGizmo(
            state->ViewportToolHost.User, op, inOutWorldPos3, outActive, outFinished);
    });
}

} // namespace

void InitEditorViewportToolService(PluginServiceSession::State& state) {
    state.ViewportToolApi = {};
    state.ViewportToolApi.StructSize = sizeof(SDK::EditorViewportToolService);
    state.ViewportToolApi.Version = SDK::Version;
    state.ViewportToolApi.SdkFingerprint = KITE_PLUGIN_SDK_FINGERPRINT;
    state.ViewportToolApi.User = &state;
    state.ViewportToolApi.RegisterViewportTool = &RegisterViewportToolImpl;
    state.ViewportToolApi.UnregisterViewportTool = &UnregisterViewportToolImpl;
    state.ViewportToolApi.SetActiveViewportTool = &SetActiveViewportToolImpl;
    state.ViewportToolApi.RaycastViewport = &RaycastViewportImpl;
    state.ViewportToolApi.DrawGizmoHandle = &DrawGizmoHandleImpl;
    state.ViewportToolApi.DrawBrushDecalRing = &DrawBrushDecalRingImpl;
    state.ViewportToolApi.DragVec3 = &DragVec3Impl;
    state.ViewportToolApi.SliderFloat = &SliderFloatImpl;
    state.ViewportToolApi.Checkbox = &CheckboxImpl;
    state.ViewportToolApi.Combo = &ComboImpl;
    state.ViewportToolApi.AssetPicker = &AssetPickerImpl;
    state.ViewportToolApi.PushPluginUndoCommand = &PushPluginUndoCommandImpl;
    state.ViewportToolApi.DrawOverlayLines = &DrawOverlayLinesImpl;
    state.ViewportToolApi.ManipulatePointGizmo = &ManipulatePointGizmoImpl;
}

void ClearOwnerEditorViewportTools(PluginServiceSession::State& state, std::uint64_t owner) {
    if (const auto undoIt = state.OwnerUndoEntries.find(owner); undoIt != state.OwnerUndoEntries.end()) {
        for (const auto& weakEntry : undoIt->second) {
            if (auto entry = weakEntry.lock()) {
                entry->DisarmAndDestroy();
            }
        }
        state.OwnerUndoEntries.erase(undoIt);
    }

    for (auto it = state.ViewportTools.begin(); it != state.ViewportTools.end();) {
        if (it->second->Owner == owner) {
            if (state.ExplicitActiveViewportToolId == it->first) {
                state.ExplicitActiveViewportToolId.clear();
            }
            it->second->Active = false;
            it = state.ViewportTools.erase(it);
        } else {
            ++it;
        }
    }

    for (auto it = state.SceneViewportOverlayLines.begin(); it != state.SceneViewportOverlayLines.end();) {
        std::erase_if(it->second, [owner](const auto& pair) { return pair.first == owner; });
        if (it->second.empty()) {
            it = state.SceneViewportOverlayLines.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace Kite::PluginServicesDetail

namespace Kite {
using namespace Kite::PluginServicesDetail;

void PluginServiceSession::SetEditorViewportToolHost(const EditorViewportToolHostCallbacks* host,
                                                     std::shared_ptr<void> lifetime) {
    if (!m_State || m_State->Thread != std::this_thread::get_id()) return;
    if (host) {
        m_State->ViewportToolHost = *host;
        m_State->ViewportToolHostLifetime = std::move(lifetime);
    } else {
        m_State->ViewportToolHost = {};
        m_State->ViewportToolHostLifetime.reset();
    }
}

void PluginServiceSession::SetSceneTransactionHistory(std::uint64_t sceneId, SceneTransactionHistory* history) {
    if (!m_State || m_State->Thread != std::this_thread::get_id() || sceneId == 0u) return;
    if (history) {
        m_State->SceneTransactionHistories[sceneId] = history;
    } else {
        m_State->SceneTransactionHistories.erase(sceneId);
    }
}

bool PluginServiceSession::QueryViewportToolCapture(std::uint64_t sceneId,
                                                    std::uint64_t selectedEntityUUID,
                                                    const SDK::ViewportMouseStatePOD& mouse) const {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        JobSystem::GetActiveTaskDepth() != 0 || sceneId == 0u) {
        return false;
    }
    const auto toolsSnapshot = m_State->ViewportTools;
    std::uint64_t effectiveUUID = selectedEntityUUID;
    if (!m_State->ActiveViewportModePanelId.empty()) {
        if (m_State->ViewportModeSuspendedForPlay) {
            return false;
        }
        const auto pIt = m_State->EditorPanels.find(m_State->ActiveViewportModePanelId);
        if (pIt != m_State->EditorPanels.end() && pIt->second && pIt->second->Active) {
            const std::uint64_t resolved = ResolveEditorPanelTargetEntity(
                *m_State, *pIt->second, sceneId, selectedEntityUUID);
            if (resolved != 0ull) {
                effectiveUUID = resolved;
            }
            if (!pIt->second->LinkedViewportToolId.empty()) {
                const auto tIt = toolsSnapshot.find(pIt->second->LinkedViewportToolId);
                if (tIt == toolsSnapshot.end() || !tIt->second || !tIt->second->Active ||
                    !m_State->Access(tIt->second->Owner)) {
                    return false;
                }
                if (tIt->second->Callbacks.IsActive) {
                    const bool active = Checked([&] {
                        return tIt->second->Callbacks.IsActive(
                            tIt->second->Callbacks.User, sceneId, effectiveUUID);
                    });
                    if (!active) return false;
                }
                if (tIt->second->Callbacks.WantsCapture) {
                    return Checked([&] {
                        return tIt->second->Callbacks.WantsCapture(
                            tIt->second->Callbacks.User, sceneId, &mouse);
                    });
                }
                return false;
            }
            // Active ViewportMode with no LinkedViewportToolId still owns viewport mode exclusively
            return false;
        }
    }

    auto checkTool = [&](const std::shared_ptr<RegisteredViewportTool>& tool) -> bool {
        if (!tool || !tool->Active || !m_State->Access(tool->Owner)) return false;
        if (tool->Callbacks.IsActive) {
            const bool active = Checked([&] {
                return tool->Callbacks.IsActive(tool->Callbacks.User, sceneId, effectiveUUID);
            });
            if (!active) return false;
        }
        if (tool->Callbacks.WantsCapture) {
            return Checked([&] {
                return tool->Callbacks.WantsCapture(tool->Callbacks.User, sceneId, &mouse);
            });
        }
        return false;
    };

    if (!m_State->ExplicitActiveViewportToolId.empty()) {
        if (const auto it = toolsSnapshot.find(m_State->ExplicitActiveViewportToolId); it != toolsSnapshot.end()) {
            if (checkTool(it->second)) return true;
        }
    }
    for (const auto& [id, tool] : toolsSnapshot) {
        if (id == m_State->ExplicitActiveViewportToolId) continue;
        if (checkTool(tool)) return true;
    }
    return false;
}

bool PluginServiceSession::DispatchViewportToolFrame(std::uint64_t sceneId,
                                                     std::uint64_t selectedEntityUUID,
                                                     const SDK::ViewportMouseStatePOD& mouse,
                                                     bool allowInput,
                                                     bool* outConsumedInput) {
    if (outConsumedInput) *outConsumedInput = false;
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        JobSystem::GetActiveTaskDepth() != 0 || sceneId == 0u) {
        return false;
    }

    m_State->SceneViewportOverlayLines.erase(sceneId);

    const auto toolsSnapshot = m_State->ViewportTools;
    bool dispatchedAny = false;
    bool consumed = false;
    std::uint64_t effectiveUUID = selectedEntityUUID;

    auto dispatchTool = [&](const std::shared_ptr<RegisteredViewportTool>& tool) {
        if (!tool || !tool->Active || !m_State->Access(tool->Owner)) return;
        if (tool->Callbacks.IsActive) {
            const bool active = Checked([&] {
                return tool->Callbacks.IsActive(tool->Callbacks.User, sceneId, effectiveUUID);
            });
            if (!active) return;
        }
        dispatchedAny = true;
        if (allowInput && !consumed && tool->Callbacks.OnViewportEvent) {
            consumed = Checked([&] {
                return tool->Callbacks.OnViewportEvent(tool->Callbacks.User, sceneId, effectiveUUID, &mouse);
            });
        }
        if (tool->Active && m_State->Access(tool->Owner) && tool->Callbacks.OnDrawOverlay) {
            Checked([&] {
                tool->Callbacks.OnDrawOverlay(tool->Callbacks.User, sceneId, effectiveUUID, &mouse);
                return true;
            });
        }
    };

    if (!m_State->ActiveViewportModePanelId.empty()) {
        if (m_State->ViewportModeSuspendedForPlay) {
            return false;
        }
        const auto pIt = m_State->EditorPanels.find(m_State->ActiveViewportModePanelId);
        if (pIt != m_State->EditorPanels.end() && pIt->second && pIt->second->Active) {
            const std::uint64_t resolved = ResolveEditorPanelTargetEntity(
                *m_State, *pIt->second, sceneId, selectedEntityUUID);
            if (resolved != 0ull) {
                effectiveUUID = resolved;
            }
            if (!pIt->second->LinkedViewportToolId.empty()) {
                if (const auto tIt = toolsSnapshot.find(pIt->second->LinkedViewportToolId);
                    tIt != toolsSnapshot.end()) {
                    dispatchTool(tIt->second);
                }
            }
            if (outConsumedInput) *outConsumedInput = consumed;
            return dispatchedAny;
        }
    }

    if (!m_State->ExplicitActiveViewportToolId.empty()) {
        if (const auto it = toolsSnapshot.find(m_State->ExplicitActiveViewportToolId); it != toolsSnapshot.end()) {
            dispatchTool(it->second);
        }
    }
    for (const auto& [id, tool] : toolsSnapshot) {
        if (id == m_State->ExplicitActiveViewportToolId) continue;
        dispatchTool(tool);
    }

    if (outConsumedInput) *outConsumedInput = consumed;
    return dispatchedAny;
}

void PluginServiceSession::ExtractViewportToolOverlayLines(std::uint64_t sceneId,
                                                           std::vector<PluginViewportOverlayLine>& outLines) const {
    outLines.clear();
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id()) return;
    const auto it = m_State->SceneViewportOverlayLines.find(sceneId);
    if (it == m_State->SceneViewportOverlayLines.end()) return;
    outLines.reserve(it->second.size());
    for (const auto& [owner, line] : it->second) {
        if (m_State->Access(owner)) {
            outLines.push_back(line);
        }
    }
}

} // namespace Kite
