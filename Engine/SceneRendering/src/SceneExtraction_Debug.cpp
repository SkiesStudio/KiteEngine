#include <Kite/SceneExtraction.hpp>
#include <Kite/Scene.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/WindField.hpp>
#include <Kite/WindRenderTypes.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

#include "SceneExtractionInternal.hpp"

namespace Kite::Detail::SceneExtract {

    void ExtractDebugOverlayLines(const Scene& scene, const SceneExtractionOptions& options, RenderWorld& world) {
        const glm::dvec3 originD = world.HasViewOrigin ? world.ViewOriginD : glm::dvec3(0.0);
        const auto shiftDebug = [&](const glm::vec3& p) {
            return world.HasViewOrigin ? glm::vec3(glm::dvec3(p) - originD) : p;
        };
        for (const auto& line : scene.ExtractExtensionDebug()) {
            if (!options.DebugDraw.IsChannelEnabled(line.Channel)) {
                continue;
            }
            world.DebugLines.push_back({
                line.CodeLease,
                shiftDebug({line.From[0], line.From[1], line.From[2]}),
                shiftDebug({line.To[0], line.To[1], line.To[2]}),
                {line.Color[0], line.Color[1], line.Color[2], line.Color[3]},
                line.DepthTest && options.DebugDraw.DepthTestEnabled});
        }
        if (!options.DebugDraw.Enabled) {
            return;
        }

        const bool baseDepthTest = options.DebugDraw.DepthTestEnabled;
        auto pushLine = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec4& color, bool depthTest) {
            world.DebugLines.push_back({ {}, a, b, color, depthTest && baseDepthTest });
        };
        auto emitWireBox = [&](const glm::vec3& bmin, const glm::vec3& bmax, const glm::vec4& color, bool depthTest) {
            const glm::vec3 c[8] = {
                { bmin.x, bmin.y, bmin.z }, { bmax.x, bmin.y, bmin.z },
                { bmax.x, bmax.y, bmin.z }, { bmin.x, bmax.y, bmin.z },
                { bmin.x, bmin.y, bmax.z }, { bmax.x, bmin.y, bmax.z },
                { bmax.x, bmax.y, bmax.z }, { bmin.x, bmax.y, bmax.z }
            };
            pushLine(c[0], c[1], color, depthTest); pushLine(c[1], c[2], color, depthTest);
            pushLine(c[2], c[3], color, depthTest); pushLine(c[3], c[0], color, depthTest);
            pushLine(c[4], c[5], color, depthTest); pushLine(c[5], c[6], color, depthTest);
            pushLine(c[6], c[7], color, depthTest); pushLine(c[7], c[4], color, depthTest);
            pushLine(c[0], c[4], color, depthTest); pushLine(c[1], c[5], color, depthTest);
            pushLine(c[2], c[6], color, depthTest); pushLine(c[3], c[7], color, depthTest);
        };
        auto emitWireCircle = [&](const glm::vec3& center, float radius, const glm::vec3& normal,
                                  const glm::vec4& color, int segments, bool depthTest) {
            if (radius <= 1e-4f || segments < 3) return;
            const glm::vec3 n = glm::normalize(normal);
            const glm::vec3 upRef = (std::abs(n.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
            const glm::vec3 t = glm::normalize(glm::cross(n, upRef));
            const glm::vec3 b = glm::normalize(glm::cross(n, t));
            const float step = 6.283185307f / static_cast<float>(segments);
            glm::vec3 prev = center + t * radius;
            for (int s = 1; s <= segments; ++s) {
                const float ang = static_cast<float>(s) * step;
                const glm::vec3 cur = center + (t * std::cos(ang) + b * std::sin(ang)) * radius;
                pushLine(prev, cur, color, depthTest);
                prev = cur;
            }
        };

        if (options.DebugDraw.ShowEntityBounds) {
            for (const auto& mesh : world.Meshes) {
                const auto bounds = scene.ComputeEntityWorldBounds(static_cast<entt::entity>(mesh.EntityID));
                if (glm::any(glm::greaterThan(bounds.Max, bounds.Min))) {
                    const glm::vec4 col = mesh.Selected
                        ? glm::vec4(1.0f, 0.9f, 0.15f, 1.0f)
                        : glm::vec4(0.15f, 0.85f, 1.0f, 0.85f);
                    emitWireBox(shiftDebug(bounds.Min), shiftDebug(bounds.Max), col, !mesh.Selected);
                }
            }
            for (const auto& skin : world.Skins) {
                if (skin.HasValidBounds && glm::any(glm::greaterThan(skin.WorldBoundsMax, skin.WorldBoundsMin))) {
                    const glm::vec4 col = skin.Selected
                        ? glm::vec4(1.0f, 0.9f, 0.15f, 1.0f)
                        : glm::vec4(0.25f, 1.0f, 0.6f, 0.85f);
                    emitWireBox(skin.WorldBoundsMin, skin.WorldBoundsMax, col, !skin.Selected);
                }
            }
        }

        if (options.DebugDraw.ShowLightVolumes) {
            const glm::vec4 pointCol(1.0f, 0.80f, 0.25f, 0.90f);
            for (const auto& pl : world.PointLights) {
                emitWireCircle(pl.Position, pl.Radius, {1.0f, 0.0f, 0.0f}, pointCol, 16, true);
                emitWireCircle(pl.Position, pl.Radius, {0.0f, 1.0f, 0.0f}, pointCol, 16, true);
                emitWireCircle(pl.Position, pl.Radius, {0.0f, 0.0f, 1.0f}, pointCol, 16, true);
            }
            const glm::vec4 spotCol(1.0f, 0.55f, 0.15f, 0.90f);
            for (const auto& sl : world.SpotLights) {
                const glm::vec3 dir = (glm::length(sl.Direction) > 1e-4f)
                    ? glm::normalize(sl.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
                const glm::vec3 endCenter = sl.Position + dir * sl.Range;
                const float baseRadius = std::tan(glm::radians(std::clamp(sl.OuterAngle, 1.0f, 89.0f))) * sl.Range;
                const glm::vec3 upRef = (std::abs(dir.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                const glm::vec3 right = glm::normalize(glm::cross(dir, upRef)) * baseRadius;
                const glm::vec3 up = glm::normalize(glm::cross(right, dir)) * baseRadius;
                pushLine(sl.Position, endCenter, spotCol, true);
                pushLine(sl.Position, endCenter + right, spotCol, true);
                pushLine(sl.Position, endCenter - right, spotCol, true);
                pushLine(sl.Position, endCenter + up, spotCol, true);
                pushLine(sl.Position, endCenter - up, spotCol, true);
                emitWireCircle(endCenter, baseRadius, dir, spotCol, 16, true);
            }
            const glm::vec4 rectCol(1.0f, 0.92f, 0.40f, 0.90f);
            for (const auto& rl : world.RectLights) {
                const glm::vec3 dir = (glm::length(rl.Direction) > 1e-4f)
                    ? glm::normalize(rl.Direction) : glm::vec3(0.0f, 0.0f, -1.0f);
                const glm::vec3 up = (glm::length(rl.Up) > 1e-4f)
                    ? glm::normalize(rl.Up) : glm::vec3(0.0f, 1.0f, 0.0f);
                const glm::vec3 right = glm::normalize(glm::cross(dir, up)) * (rl.Width * 0.5f);
                const glm::vec3 halfUp = up * (rl.Height * 0.5f);
                const glm::vec3 p0 = rl.Position - right - halfUp;
                const glm::vec3 p1 = rl.Position + right - halfUp;
                const glm::vec3 p2 = rl.Position + right + halfUp;
                const glm::vec3 p3 = rl.Position - right + halfUp;
                pushLine(p0, p1, rectCol, true); pushLine(p1, p2, rectCol, true);
                pushLine(p2, p3, rectCol, true); pushLine(p3, p0, rectCol, true);
                pushLine(rl.Position, rl.Position + dir * std::max(0.5f, rl.Range * 0.2f), rectCol, true);
            }
        }

        if (options.DebugDraw.ShowReflectionProbes) {
            const glm::vec4 probeCol(0.35f, 0.85f, 1.0f, 0.90f);
            const glm::vec4 probeXRay(0.55f, 0.95f, 1.0f, 1.0f);
            for (const auto& rp : world.ReflectionProbes) {
                const glm::vec3 center = rp.Position + rp.BoxOffset;
                if (rp.Shape == 0) {
                    const glm::vec3 halfExt = rp.BoxExtents * 0.5f;
                    emitWireBox(center - halfExt, center + halfExt, probeCol, true);
                } else {
                    emitWireCircle(rp.Position, rp.Radius, {1.0f, 0.0f, 0.0f}, probeCol, 16, true);
                    emitWireCircle(rp.Position, rp.Radius, {0.0f, 1.0f, 0.0f}, probeCol, 16, true);
                    emitWireCircle(rp.Position, rp.Radius, {0.0f, 0.0f, 1.0f}, probeCol, 16, true);
                }
                constexpr float kCross = 0.25f;
                pushLine(rp.Position - glm::vec3(kCross, 0.0f, 0.0f), rp.Position + glm::vec3(kCross, 0.0f, 0.0f), probeXRay, false);
                pushLine(rp.Position - glm::vec3(0.0f, kCross, 0.0f), rp.Position + glm::vec3(0.0f, kCross, 0.0f), probeXRay, false);
                pushLine(rp.Position - glm::vec3(0.0f, 0.0f, kCross), rp.Position + glm::vec3(0.0f, 0.0f, kCross), probeXRay, false);
            }
        }

        if (options.DebugDraw.ShowNavMesh) {
            if (const Navigation::NavigationWorld* navWorld = scene.GetNavigationWorld()) {
                uint32_t drawMask = Navigation::NavDebugDraw_None;
                if (options.DebugDraw.IsNavChannelEnabled("NavMeshPolys"))       drawMask |= Navigation::NavDebugDraw_Polys;
                if (options.DebugDraw.IsNavChannelEnabled("NavMeshTileBorders")) drawMask |= Navigation::NavDebugDraw_TileBorders;
                if (options.DebugDraw.IsNavChannelEnabled("NavMeshObstacles"))   drawMask |= Navigation::NavDebugDraw_Obstacles;
                if (options.DebugDraw.IsNavChannelEnabled("NavOffMeshLinks"))    drawMask |= Navigation::NavDebugDraw_OffMeshLinks;
                if (options.DebugDraw.IsNavChannelEnabled("NavAgentPaths"))      drawMask |= Navigation::NavDebugDraw_AgentPaths;
                if (drawMask != Navigation::NavDebugDraw_None) {
                    std::vector<Navigation::NavDebugLine> navLines;
                    navWorld->ExtractDebugLines(drawMask, navLines);
                    for (const auto& line : navLines) {
                        const float r = static_cast<float>(line.ColorABGR & 0xFFu) / 255.0f;
                        const float g = static_cast<float>((line.ColorABGR >> 8u) & 0xFFu) / 255.0f;
                        const float b = static_cast<float>((line.ColorABGR >> 16u) & 0xFFu) / 255.0f;
                        const float a = static_cast<float>((line.ColorABGR >> 24u) & 0xFFu) / 255.0f;
                        pushLine(shiftDebug(line.Start), shiftDebug(line.End), glm::vec4(r, g, b, a), true);
                    }
                }
            }
        }

        if (options.DebugDraw.IsWindChannelEnabled()) {
            if (const Scene* runtimeScene = scene.GetRuntimeScene()) {
                const WindField& wf = runtimeScene->GetWindField();
                const double windTime = runtimeScene->GetInterpolatedWindSimTimeSeconds();
                constexpr float kGridSpacing = 4.0f;
                const glm::vec3 gridOrigin = glm::floor(world.Camera.Position / kGridSpacing) * kGridSpacing;
                for (int iy = -1; iy <= 1; ++iy) {
                    for (int iz = -3; iz <= 3; ++iz) {
                        for (int ix = -3; ix <= 3; ++ix) {
                            const glm::vec3 p = gridOrigin + glm::vec3(
                                static_cast<float>(ix) * kGridSpacing,
                                static_cast<float>(iy) * kGridSpacing,
                                static_cast<float>(iz) * kGridSpacing);
                            const WindSample ws = wf.Sample(p, windTime);
                            if (!(ws.Speed > 1e-3f) || !std::isfinite(ws.Speed)) continue;
                            const glm::vec3 dir = ws.Velocity / ws.Speed;
                            const float arrowLen = std::clamp(ws.Speed * 0.25f, 0.35f, 3.0f);
                            const glm::vec3 tip = p + dir * arrowLen;
                            const float tCol = std::clamp(ws.Speed / 25.0f, 0.0f, 1.0f);
                            const glm::vec4 col = (tCol < 0.5f)
                                ? glm::mix(glm::vec4(0.20f, 0.85f, 1.00f, 0.90f), glm::vec4(1.00f, 0.90f, 0.20f, 0.95f), tCol * 2.0f)
                                : glm::mix(glm::vec4(1.00f, 0.90f, 0.20f, 0.95f), glm::vec4(1.00f, 0.25f, 0.20f, 1.00f), (tCol - 0.5f) * 2.0f);
                            pushLine(p, tip, col, true);
                            const glm::vec3 upRef = (std::abs(dir.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                            const glm::vec3 side = glm::normalize(glm::cross(dir, upRef));
                            const glm::vec3 headBase = tip - dir * (arrowLen * 0.25f);
                            const float headWidth = arrowLen * 0.14f;
                            pushLine(tip, headBase + side * headWidth, col, true);
                            pushLine(tip, headBase - side * headWidth, col, true);
                        }
                    }
                }

                const glm::vec4 zoneCol(0.25f, 0.90f, 0.95f, 0.70f);
                for (const auto& z : wf.GetSortedZones()) {
                    const glm::vec3 zp = shiftDebug(z.WorldPos);
                    if (z.Shape == static_cast<uint32_t>(WindZoneShape::Spherical)) {
                        emitWireCircle(zp, z.Radius, {1.0f, 0.0f, 0.0f}, zoneCol, 20, true);
                        emitWireCircle(zp, z.Radius, {0.0f, 1.0f, 0.0f}, zoneCol, 20, true);
                        emitWireCircle(zp, z.Radius, {0.0f, 0.0f, 1.0f}, zoneCol, 20, true);
                    } else {
                        emitWireBox(zp - z.HalfExtents, zp + z.HalfExtents, zoneCol, true);
                    }
                }
            }
        }

        if (world.DDGIProbeGrid && world.DDGIProbeGrid->Enabled) {
            const auto& ddgi = *world.DDGIProbeGrid;
            const uint32_t cascadeCount = DDGIContract::ResolveEffectiveCascadeCount(ddgi);
            const glm::ivec3 dims = glm::max(ddgi.GridDimensions, glm::ivec3(1));

            if (options.DebugDraw.IsNavChannelEnabled("DDGICascades")) {
                static constexpr glm::vec4 kCascadeColors[3] = {
                    { 0.15f, 0.90f, 1.00f, 0.95f },
                    { 0.25f, 1.00f, 0.35f, 0.85f },
                    { 1.00f, 0.72f, 0.15f, 0.75f }
                };
                for (uint32_t c = 0u; c < cascadeCount; ++c) {
                    const glm::vec3 origin = DDGIContract::ComputeCascadeWorldOrigin(ddgi, c, world.Camera.Position);
                    const glm::vec3 spacing = DDGIContract::ComputeCascadeSpacing(ddgi, c);
                    const glm::vec3 bmax = origin + glm::vec3(dims - 1) * spacing;
                    emitWireBox(origin, bmax, kCascadeColors[c], true);
                }
            }

            if (options.DebugDraw.IsNavChannelEnabled("DDGIProbeStates")) {
                const glm::vec3 origin0 = DDGIContract::ComputeCascadeWorldOrigin(ddgi, 0u, world.Camera.Position);
                const glm::vec3 spacing0 = DDGIContract::ComputeCascadeSpacing(ddgi, 0u);
                const int maxDim = std::max({ dims.x, dims.y, dims.z });
                const int step = std::max(1, maxDim / 8);
                const float crossR = std::clamp(std::min({ spacing0.x, spacing0.y, spacing0.z }) * 0.12f, 0.08f, 0.45f);
                const glm::vec4 probeCol(0.30f, 0.95f, 0.55f, 0.85f);
                for (int y = 0; y < dims.y; y += step) {
                    for (int z = 0; z < dims.z; z += step) {
                        for (int x = 0; x < dims.x; x += step) {
                            const glm::vec3 p = origin0 + glm::vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)) * spacing0;
                            pushLine(p - glm::vec3(crossR, 0.0f, 0.0f), p + glm::vec3(crossR, 0.0f, 0.0f), probeCol, true);
                            pushLine(p - glm::vec3(0.0f, crossR, 0.0f), p + glm::vec3(0.0f, crossR, 0.0f), probeCol, true);
                            pushLine(p - glm::vec3(0.0f, 0.0f, crossR), p + glm::vec3(0.0f, 0.0f, crossR), probeCol, true);
                        }
                    }
                }
            }
        }
    }

} // namespace Kite::Detail::SceneExtract
