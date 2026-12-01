#include <Kite/BlendSpace2D.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace Kite {

    namespace {
        struct Point2D {
            double x = 0.0;
            double y = 0.0;
            uint32_t id = 0;
        };

        struct Tri2D {
            uint32_t a = 0;
            uint32_t b = 0;
            uint32_t c = 0;
            bool bad = false;
        };

        struct Edge2D {
            uint32_t a = 0;
            uint32_t b = 0;
        };

        double Orient2D(const Point2D& a, const Point2D& b, const Point2D& c) {
            return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        }

        // Exact circumcircle test in double precision for CCW triangle (a, b, c).
        bool InCircumcircle(const Point2D& a, const Point2D& b, const Point2D& c, const Point2D& p, double eps) {
            const double ax = a.x - p.x;
            const double ay = a.y - p.y;
            const double bx = b.x - p.x;
            const double by = b.y - p.y;
            const double cx = c.x - p.x;
            const double cy = c.y - p.y;

            const double asq = ax * ax + ay * ay;
            const double bsq = bx * bx + by * by;
            const double csq = cx * cx + cy * cy;

            const double det =
                ax * (by * csq - cy * bsq) -
                ay * (bx * csq - cx * bsq) +
                asq * (bx * cy - cx * by);

            return det > eps;
        }

        double WrapPositive(double value, double modulus) {
            if (modulus <= 1e-6) return 0.0;
            double r = std::fmod(value, modulus);
            if (r < 0.0) r += modulus;
            if (r >= modulus) r -= modulus;
            return r;
        }

        struct OrderedMarker {
            std::string name;
            double time = 0.0;
        };

        std::vector<OrderedMarker> GetSortedMarkers(const AnimationClip& clip) {
            std::vector<OrderedMarker> out;
            const double dur = std::max(0.0, static_cast<double>(clip.GetDuration()));
            out.reserve(clip.GetSyncMarkers().size());
            for (const auto& m : clip.GetSyncMarkers()) {
                if (m.Name.empty() || !std::isfinite(m.Time)) continue;
                out.push_back({ m.Name, std::clamp(static_cast<double>(m.Time), 0.0, dur) });
            }
            std::stable_sort(out.begin(), out.end(), [](const OrderedMarker& lhs, const OrderedMarker& rhs) {
                return lhs.time < rhs.time;
            });
            return out;
        }
    } // namespace

    bool BlendSpace2D::AddPoint(glm::vec2 position, const std::shared_ptr<const AnimationClip>& clip,
                                const AnimationId& id, std::string* diagnostic) {
        if (diagnostic) diagnostic->clear();
        if (!clip) {
            if (diagnostic) *diagnostic = "BlendSpace2D point requires a valid clip";
            return false;
        }
        if (!std::isfinite(position.x) || !std::isfinite(position.y)) {
            if (diagnostic) *diagnostic = "BlendSpace2D point coordinates must be finite";
            return false;
        }
        for (const auto& existing : m_Points) {
            const glm::vec2 diff = existing.Position - position;
            if (glm::dot(diff, diff) < 1e-10f) {
                if (diagnostic) *diagnostic = "Duplicate 2D blend point coordinate";
                return false;
            }
        }
        BlendSpacePoint2D pt;
        pt.Id = id.empty() ? ("pt-" + std::to_string(m_Points.size())) : id;
        pt.Position = position;
        pt.Clip = clip;
        m_Points.push_back(std::move(pt));
        RebuildTopology();
        return true;
    }

    void BlendSpace2D::Clear() {
        m_Points.clear();
        m_IsCollinear = false;
        m_CollinearOrder.clear();
        m_Triangles.clear();
        m_HullEdges.clear();
    }

    void BlendSpace2D::RebuildTopology() {
        m_IsCollinear = false;
        m_CollinearOrder.clear();
        m_Triangles.clear();
        m_HullEdges.clear();

        const size_t n = m_Points.size();
        if (n <= 1) return;

        // Find farthest pair deterministically for collinearity / span check.
        size_t iA = 0, iB = 1;
        double maxDist2 = -1.0;
        for (size_t i = 0; i < n; ++i) {
            for (size_t j = i + 1; j < n; ++j) {
                const double dx = static_cast<double>(m_Points[j].Position.x) - static_cast<double>(m_Points[i].Position.x);
                const double dy = static_cast<double>(m_Points[j].Position.y) - static_cast<double>(m_Points[i].Position.y);
                const double d2 = dx * dx + dy * dy;
                if (d2 > maxDist2) {
                    maxDist2 = d2;
                    iA = i;
                    iB = j;
                }
            }
        }

        const double len = std::sqrt(std::max(0.0, maxDist2));
        if (len < 1e-6) {
            m_IsCollinear = true;
            m_CollinearOrigin = m_Points[0].Position;
            m_CollinearAxis = glm::vec2(1.0f, 0.0f);
            for (size_t i = 0; i < n; ++i) {
                m_CollinearOrder.push_back({ static_cast<uint32_t>(i), 0.0f });
            }
            return;
        }

        const double ux = (static_cast<double>(m_Points[iB].Position.x) - static_cast<double>(m_Points[iA].Position.x)) / len;
        const double uy = (static_cast<double>(m_Points[iB].Position.y) - static_cast<double>(m_Points[iA].Position.y)) / len;
        // Orient axis consistently along +X then +Y for deterministic ordering across equivalent collinear inputs.
        double ax = ux;
        double ay = uy;
        if (ax < -1e-6 || (std::abs(ax) <= 1e-6 && ay < 0.0)) {
            ax = -ax;
            ay = -ay;
        }

        double maxPerp = 0.0;
        for (size_t i = 0; i < n; ++i) {
            const double rx = static_cast<double>(m_Points[i].Position.x) - static_cast<double>(m_Points[iA].Position.x);
            const double ry = static_cast<double>(m_Points[i].Position.y) - static_cast<double>(m_Points[iA].Position.y);
            const double perp = std::abs(rx * (-ay) + ry * ax);
            if (perp > maxPerp) maxPerp = perp;
        }

        if (n == 2 || maxPerp <= 1e-5 * len) {
            m_IsCollinear = true;
            m_CollinearOrigin = m_Points[iA].Position;
            m_CollinearAxis = glm::vec2(static_cast<float>(ax), static_cast<float>(ay));
            m_CollinearOrder.reserve(n);
            for (size_t i = 0; i < n; ++i) {
                const double rx = static_cast<double>(m_Points[i].Position.x) - static_cast<double>(m_CollinearOrigin.x);
                const double ry = static_cast<double>(m_Points[i].Position.y) - static_cast<double>(m_CollinearOrigin.y);
                m_CollinearOrder.push_back({ static_cast<uint32_t>(i), static_cast<float>(rx * ax + ry * ay) });
            }
            std::stable_sort(m_CollinearOrder.begin(), m_CollinearOrder.end(),
                [](const CollinearEntry& lhs, const CollinearEntry& rhs) {
                    if (std::abs(lhs.Projection - rhs.Projection) > 1e-6f) {
                        return lhs.Projection < rhs.Projection;
                    }
                    return lhs.PointIndex < rhs.PointIndex;
                });
            return;
        }

        // Bowyer-Watson Delaunay Triangulation in deterministic sorted order.
        double minX = std::numeric_limits<double>::max();
        double maxX = std::numeric_limits<double>::lowest();
        double minY = minX;
        double maxY = maxX;

        std::vector<Point2D> pts;
        pts.reserve(n + 3);
        for (size_t i = 0; i < n; ++i) {
            const double px = m_Points[i].Position.x;
            const double py = m_Points[i].Position.y;
            minX = std::min(minX, px);
            maxX = std::max(maxX, px);
            minY = std::min(minY, py);
            maxY = std::max(maxY, py);
            pts.push_back({ px, py, static_cast<uint32_t>(i) });
        }

        const double cx = 0.5 * (minX + maxX);
        const double cy = 0.5 * (minY + maxY);
        const double span = std::max({ maxX - minX, maxY - minY, 1.0 });
        const double delta = span * 64.0;
        const double areaEps = 1e-9 * span * span;
        const double circleEps = -1e-12 * span * span * span * span;

        const uint32_t stA = static_cast<uint32_t>(n);
        const uint32_t stB = static_cast<uint32_t>(n + 1);
        const uint32_t stC = static_cast<uint32_t>(n + 2);
        pts.push_back({ cx - 2.0 * delta, cy - delta, stA });
        pts.push_back({ cx + 2.0 * delta, cy - delta, stB });
        pts.push_back({ cx, cy + 2.0 * delta, stC });

        std::vector<uint32_t> insertOrder(n);
        for (size_t i = 0; i < n; ++i) insertOrder[i] = static_cast<uint32_t>(i);
        std::sort(insertOrder.begin(), insertOrder.end(), [&](uint32_t ia, uint32_t ib) {
            if (std::abs(pts[ia].x - pts[ib].x) > 1e-9) return pts[ia].x < pts[ib].x;
            if (std::abs(pts[ia].y - pts[ib].y) > 1e-9) return pts[ia].y < pts[ib].y;
            return ia < ib;
        });

        std::vector<Tri2D> tris;
        tris.push_back({ stA, stB, stC, false });

        for (uint32_t pIdx : insertOrder) {
            const Point2D& p = pts[pIdx];
            std::vector<Edge2D> polygon;

            for (auto& tri : tris) {
                if (Orient2D(pts[tri.a], pts[tri.b], pts[tri.c]) < 0.0) {
                    std::swap(tri.b, tri.c);
                }
                if (InCircumcircle(pts[tri.a], pts[tri.b], pts[tri.c], p, circleEps)) {
                    tri.bad = true;
                    polygon.push_back({ tri.a, tri.b });
                    polygon.push_back({ tri.b, tri.c });
                    polygon.push_back({ tri.c, tri.a });
                } else {
                    tri.bad = false;
                }
            }

            tris.erase(std::remove_if(tris.begin(), tris.end(), [](const Tri2D& t) { return t.bad; }), tris.end());

            // Keep edges shared by exactly one bad triangle (cavity boundary).
            for (size_t i = 0; i < polygon.size(); ++i) {
                bool shared = false;
                for (size_t j = 0; j < polygon.size(); ++j) {
                    if (i == j) continue;
                    if ((polygon[i].a == polygon[j].a && polygon[i].b == polygon[j].b) ||
                        (polygon[i].a == polygon[j].b && polygon[i].b == polygon[j].a)) {
                        shared = true;
                        break;
                    }
                }
                if (!shared) {
                    uint32_t ea = polygon[i].a;
                    uint32_t eb = polygon[i].b;
                    if (Orient2D(pts[ea], pts[eb], p) < 0.0) {
                        std::swap(ea, eb);
                    }
                    tris.push_back({ ea, eb, pIdx, false });
                }
            }
        }

        std::vector<Edge2D> allRealEdges;
        for (const auto& tri : tris) {
            if (tri.a >= n || tri.b >= n || tri.c >= n) continue;
            const double area = Orient2D(pts[tri.a], pts[tri.b], pts[tri.c]);
            if (std::abs(area) <= areaEps) continue;
            uint32_t a = tri.a, b = tri.b, c = tri.c;
            if (area < 0.0) std::swap(b, c);
            m_Triangles.push_back({ a, b, c });
            allRealEdges.push_back({ a, b });
            allRealEdges.push_back({ b, c });
            allRealEdges.push_back({ c, a });
        }

        if (m_Triangles.empty()) {
            // Numeric collinear fallback if all triangles collapsed.
            m_IsCollinear = true;
            m_CollinearOrigin = m_Points[iA].Position;
            m_CollinearAxis = glm::vec2(static_cast<float>(ax), static_cast<float>(ay));
            m_CollinearOrder.reserve(n);
            for (size_t i = 0; i < n; ++i) {
                const double rx = static_cast<double>(m_Points[i].Position.x) - static_cast<double>(m_CollinearOrigin.x);
                const double ry = static_cast<double>(m_Points[i].Position.y) - static_cast<double>(m_CollinearOrigin.y);
                m_CollinearOrder.push_back({ static_cast<uint32_t>(i), static_cast<float>(rx * ax + ry * ay) });
            }
            std::stable_sort(m_CollinearOrder.begin(), m_CollinearOrder.end(),
                [](const CollinearEntry& lhs, const CollinearEntry& rhs) {
                    return lhs.Projection < rhs.Projection;
                });
            return;
        }

        // Convex hull boundary edges appear once among the CCW triangle set.
        for (size_t i = 0; i < allRealEdges.size(); ++i) {
            bool shared = false;
            for (size_t j = 0; j < allRealEdges.size(); ++j) {
                if (i == j) continue;
                if ((allRealEdges[i].a == allRealEdges[j].a && allRealEdges[i].b == allRealEdges[j].b) ||
                    (allRealEdges[i].a == allRealEdges[j].b && allRealEdges[i].b == allRealEdges[j].a)) {
                    shared = true;
                    break;
                }
            }
            if (!shared) {
                m_HullEdges.push_back({ allRealEdges[i].a, allRealEdges[i].b });
            }
        }
    }

    size_t BlendSpace2D::EvaluateWeights(glm::vec2 parameter, BlendSampleWeight* outWeights, size_t maxOut) const {
        if (!outWeights || maxOut == 0 || m_Points.empty()) return 0;

        if (!std::isfinite(parameter.x) || !std::isfinite(parameter.y)) {
            outWeights[0] = { 0u, 1.0f };
            return 1;
        }

        if (m_Points.size() == 1) {
            outWeights[0] = { 0u, 1.0f };
            return 1;
        }

        if (m_IsCollinear && !m_CollinearOrder.empty()) {
            const float proj = glm::dot(parameter - m_CollinearOrigin, m_CollinearAxis);
            if (proj <= m_CollinearOrder.front().Projection || m_CollinearOrder.size() == 1) {
                outWeights[0] = { m_CollinearOrder.front().PointIndex, 1.0f };
                return 1;
            }
            if (proj >= m_CollinearOrder.back().Projection) {
                outWeights[0] = { m_CollinearOrder.back().PointIndex, 1.0f };
                return 1;
            }
            for (size_t i = 0; i + 1 < m_CollinearOrder.size(); ++i) {
                const float p0 = m_CollinearOrder[i].Projection;
                const float p1 = m_CollinearOrder[i + 1].Projection;
                if (proj <= p1) {
                    const float span = p1 - p0;
                    const float t = (span > 1e-6f) ? std::clamp((proj - p0) / span, 0.0f, 1.0f) : 0.0f;
                    size_t written = 0;
                    if (1.0f - t > 1e-6f && written < maxOut) {
                        outWeights[written++] = { m_CollinearOrder[i].PointIndex, 1.0f - t };
                    }
                    if (t > 1e-6f && written < maxOut) {
                        outWeights[written++] = { m_CollinearOrder[i + 1].PointIndex, t };
                    }
                    if (written == 0) {
                        outWeights[0] = { m_CollinearOrder[i].PointIndex, 1.0f };
                        written = 1;
                    }
                    return written;
                }
            }
            outWeights[0] = { m_CollinearOrder.back().PointIndex, 1.0f };
            return 1;
        }

        // Search Delaunay triangles for containing triangle (barycentric >= -eps).
        const double qx = parameter.x;
        const double qy = parameter.y;
        int bestTriIndex = -1;
        double bestMinBary = -1e-5;
        double bestU = 0.0, bestV = 0.0, bestW = 0.0;

        for (size_t ti = 0; ti < m_Triangles.size(); ++ti) {
            const auto& tri = m_Triangles[ti];
            const auto& pa = m_Points[tri.A].Position;
            const auto& pb = m_Points[tri.B].Position;
            const auto& pc = m_Points[tri.C].Position;

            const double ax = pa.x, ay = pa.y;
            const double bx = pb.x, by = pb.y;
            const double cx = pc.x, cy = pc.y;

            const double v0x = bx - ax, v0y = by - ay;
            const double v1x = cx - ax, v1y = cy - ay;
            const double v2x = qx - ax, v2y = qy - ay;

            const double denom = v0x * v1y - v1x * v0y;
            if (std::abs(denom) <= 1e-12) continue;

            const double v = (v2x * v1y - v1x * v2y) / denom;
            const double w = (v0x * v2y - v2x * v0y) / denom;
            const double u = 1.0 - v - w;
            const double minB = std::min({ u, v, w });
            if (minB >= -1e-5 && (bestTriIndex < 0 || minB > bestMinBary)) {
                bestTriIndex = static_cast<int>(ti);
                bestMinBary = minB;
                bestU = u;
                bestV = v;
                bestW = w;
            }
        }

        auto emitNormalized = [&](BlendSampleWeight* arr, size_t count) -> size_t {
            if (count == 0) return 0;
            float sum = 0.0f;
            for (size_t i = 0; i < count; ++i) sum += arr[i].Weight;
            if (sum <= 1e-6f) {
                arr[0].Weight = 1.0f;
                return 1;
            }
            for (size_t i = 0; i < count; ++i) arr[i].Weight /= sum;
            return count;
        };

        if (bestTriIndex >= 0) {
            const auto& tri = m_Triangles[static_cast<size_t>(bestTriIndex)];
            const uint32_t idx[3] = { tri.A, tri.B, tri.C };
            const double raw[3] = { std::max(0.0, bestU), std::max(0.0, bestV), std::max(0.0, bestW) };
            size_t written = 0;
            for (int k = 0; k < 3 && written < maxOut; ++k) {
                if (raw[k] > 1e-6) {
                    outWeights[written++] = { idx[k], static_cast<float>(raw[k]) };
                }
            }
            if (written == 0) {
                outWeights[0] = { tri.A, 1.0f };
                written = 1;
            }
            return emitNormalized(outWeights, written);
        }

        // Outside convex hull: closest point on convex-hull boundary edge.
        double bestDist2 = std::numeric_limits<double>::max();
        uint32_t bestA = 0, bestB = 0;
        double bestT = 0.0;
        bool foundEdge = false;

        auto considerEdge = [&](uint32_t ia, uint32_t ib) {
            const double ax = m_Points[ia].Position.x, ay = m_Points[ia].Position.y;
            const double bx = m_Points[ib].Position.x, by = m_Points[ib].Position.y;
            const double abx = bx - ax, aby = by - ay;
            const double len2 = abx * abx + aby * aby;
            double t = 0.0;
            if (len2 > 1e-12) {
                t = std::clamp(((qx - ax) * abx + (qy - ay) * aby) / len2, 0.0, 1.0);
            }
            const double px = ax + abx * t;
            const double py = ay + aby * t;
            const double dx = qx - px, dy = qy - py;
            const double d2 = dx * dx + dy * dy;
            if (!foundEdge || d2 < bestDist2 - 1e-12) {
                foundEdge = true;
                bestDist2 = d2;
                bestA = ia;
                bestB = ib;
                bestT = t;
            }
        };

        if (!m_HullEdges.empty()) {
            for (const auto& edge : m_HullEdges) considerEdge(edge.A, edge.B);
        } else {
            for (const auto& tri : m_Triangles) {
                considerEdge(tri.A, tri.B);
                considerEdge(tri.B, tri.C);
                considerEdge(tri.C, tri.A);
            }
        }

        if (foundEdge) {
            size_t written = 0;
            const double wA = 1.0 - bestT;
            const double wB = bestT;
            if (wA > 1e-6 && written < maxOut) outWeights[written++] = { bestA, static_cast<float>(wA) };
            if (wB > 1e-6 && written < maxOut) outWeights[written++] = { bestB, static_cast<float>(wB) };
            if (written == 0) {
                outWeights[0] = { bestA, 1.0f };
                written = 1;
            }
            return emitNormalized(outWeights, written);
        }

        outWeights[0] = { 0u, 1.0f };
        return 1;
    }

    std::vector<BlendSampleWeight> BlendSpace2D::EvaluateWeights(glm::vec2 parameter) const {
        std::array<BlendSampleWeight, MaxActiveSamples> buf{};
        const size_t n = EvaluateWeights(parameter, buf.data(), buf.size());
        return std::vector<BlendSampleWeight>(buf.begin(), buf.begin() + n);
    }

    float BlendSpace2D::GetBlendedDuration(glm::vec2 parameter) const {
        if (m_Points.empty()) return 1.0f;
        std::array<BlendSampleWeight, MaxActiveSamples> weights{};
        const size_t count = EvaluateWeights(parameter, weights.data(), weights.size());
        if (count == 0) return 1.0f;
        float total = 0.0f;
        for (size_t i = 0; i < count; ++i) {
            const auto& clip = m_Points[weights[i].PointIndex].Clip;
            const float dur = clip ? std::max(0.0f, clip->GetDuration()) : 1.0f;
            total += weights[i].Weight * dur;
        }
        return total;
    }

    void BlendSpace2D::ComputeSyncAlignedTimes(const AnimationClip* const* clips,
                                               const float* weights,
                                               size_t count,
                                               double phaseOrTime,
                                               bool inputIsPhase,
                                               bool loop,
                                               float* outTimes,
                                               float& outBlendedDuration) {
        outBlendedDuration = 0.0f;
        if (!clips || !weights || !outTimes || count == 0) {
            outBlendedDuration = 1.0f;
            return;
        }

        size_t dominantIdx = 0;
        float dominantWeight = -1.0f;
        size_t activeCount = 0;

        for (size_t i = 0; i < count; ++i) {
            outTimes[i] = 0.0f;
            const float dur = clips[i] ? std::max(0.0f, clips[i]->GetDuration()) : 0.0f;
            const float w = std::max(0.0f, weights[i]);
            outBlendedDuration += w * dur;
            if (w > 1e-5f && clips[i]) {
                ++activeCount;
                if (w > dominantWeight) {
                    dominantWeight = w;
                    dominantIdx = i;
                }
            }
        }

        double normalizedPhase = 0.0;
        if (inputIsPhase) {
            normalizedPhase = loop ? WrapPositive(phaseOrTime, 1.0) : std::clamp(phaseOrTime, 0.0, 1.0);
        } else if (outBlendedDuration > 1e-6f) {
            normalizedPhase = loop
                ? WrapPositive(phaseOrTime / static_cast<double>(outBlendedDuration), 1.0)
                : std::clamp(phaseOrTime / static_cast<double>(outBlendedDuration), 0.0, 1.0);
        }

        // Check whether all active clips share a non-empty compatible ordered SyncMarker sequence
        // without allocating heap memory on steady-state evaluations.
        constexpr size_t MaxClipMarkers = 32;
        if (loop && activeCount >= 2 && clips[dominantIdx] && !clips[dominantIdx]->GetSyncMarkers().empty()) {
            std::array<std::array<const SyncMarkerDefinition*, MaxClipMarkers>, MaxActiveSamples> clipMarkers{};
            std::array<size_t, MaxActiveSamples> clipMarkerCounts{};
            bool exceedsStackLimit = false;

            for (size_t i = 0; i < count && i < MaxActiveSamples; ++i) {
                if (clips[i] && weights[i] > 1e-5f && clips[i]->GetDuration() > 1e-6f) {
                    size_t n = 0;
                    for (const auto& m : clips[i]->GetSyncMarkers()) {
                        if (m.Name.empty() || !std::isfinite(m.Time)) continue;
                        if (n >= MaxClipMarkers) {
                            exceedsStackLimit = true;
                            break;
                        }
                        clipMarkers[i][n++] = &m;
                    }
                    std::stable_sort(clipMarkers[i].begin(), clipMarkers[i].begin() + n,
                        [](const SyncMarkerDefinition* lhs, const SyncMarkerDefinition* rhs) {
                            return lhs->Time < rhs->Time;
                        });
                    clipMarkerCounts[i] = n;
                }
            }

            if (!exceedsStackLimit) {
                std::array<std::string_view, MaxClipMarkers> commonNames{};
                size_t segCount = 0;
                std::array<size_t, MaxActiveSamples> cursors{};

                for (size_t d = 0; d < clipMarkerCounts[dominantIdx]; ++d) {
                    const std::string_view targetName = clipMarkers[dominantIdx][d]->Name;
                    bool presentInAll = true;
                    std::array<size_t, MaxActiveSamples> nextCursors{};
                    for (size_t i = 0; i < count && i < MaxActiveSamples; ++i) {
                        if (!clips[i] || weights[i] <= 1e-5f || clips[i]->GetDuration() <= 1e-6f) continue;
                        size_t idx = cursors[i];
                        while (idx < clipMarkerCounts[i] && clipMarkers[i][idx]->Name != targetName) {
                            ++idx;
                        }
                        if (idx >= clipMarkerCounts[i]) {
                            presentInAll = false;
                            break;
                        }
                        nextCursors[i] = idx + 1;
                    }
                    if (presentInAll && segCount < MaxClipMarkers) {
                        commonNames[segCount++] = targetName;
                        cursors = nextCursors;
                    }
                }

                if (segCount > 0) {
                    std::array<std::array<double, MaxClipMarkers>, MaxActiveSamples> syncedTimes{};
                    for (size_t i = 0; i < count && i < MaxActiveSamples; ++i) {
                        if (!clips[i] || weights[i] <= 1e-5f || clips[i]->GetDuration() <= 1e-6f) continue;
                        const double dur = static_cast<double>(clips[i]->GetDuration());
                        size_t c = 0;
                        for (size_t m = 0; m < segCount; ++m) {
                            while (c < clipMarkerCounts[i] && clipMarkers[i][c]->Name != commonNames[m]) {
                                ++c;
                            }
                            syncedTimes[i][m] = std::clamp(static_cast<double>(clipMarkers[i][c]->Time), 0.0, dur);
                            ++c;
                        }
                    }

                    if (segCount == 1) {
                        for (size_t i = 0; i < count && i < MaxActiveSamples; ++i) {
                            if (!clips[i]) continue;
                            const double dur = std::max(0.0, static_cast<double>(clips[i]->GetDuration()));
                            outTimes[i] = (dur > 1e-6)
                                ? static_cast<float>(WrapPositive(syncedTimes[i][0] + normalizedPhase * dur, dur))
                                : 0.0f;
                        }
                        return;
                    }

                    std::array<double, MaxClipMarkers> segFracs{};
                    double totalWeightSum = 0.0;
                    for (size_t i = 0; i < count && i < MaxActiveSamples; ++i) {
                        if (!clips[i] || weights[i] <= 1e-5f || clips[i]->GetDuration() <= 1e-6f) continue;
                        const double dur = static_cast<double>(clips[i]->GetDuration());
                        const double w = static_cast<double>(weights[i]);
                        totalWeightSum += w;
                        for (size_t s = 0; s < segCount; ++s) {
                            const double t0 = syncedTimes[i][s];
                            const double t1 = (s + 1 < segCount) ? syncedTimes[i][s + 1] : (syncedTimes[i][0] + dur);
                            const double segLen = std::max(1e-6, t1 - t0);
                            segFracs[s] += w * (segLen / dur);
                        }
                    }

                    double fracSum = 0.0;
                    for (size_t s = 0; s < segCount; ++s) fracSum += segFracs[s];
                    if (totalWeightSum > 1e-6 && fracSum > 1e-6) {
                        for (size_t s = 0; s < segCount; ++s) segFracs[s] /= fracSum;

                        double accum = 0.0;
                        size_t chosenSeg = segCount - 1;
                        double localU = 0.0;
                        for (size_t s = 0; s < segCount; ++s) {
                            const double nextAccum = (s + 1 < segCount) ? (accum + segFracs[s]) : 1.0;
                            if (normalizedPhase <= nextAccum || s + 1 == segCount) {
                                chosenSeg = s;
                                const double width = std::max(1e-6, nextAccum - accum);
                                localU = std::clamp((normalizedPhase - accum) / width, 0.0, 1.0);
                                break;
                            }
                            accum = nextAccum;
                        }

                        for (size_t i = 0; i < count && i < MaxActiveSamples; ++i) {
                            if (!clips[i]) continue;
                            const double dur = static_cast<double>(clips[i]->GetDuration());
                            if (dur <= 1e-6 || weights[i] <= 1e-5f) {
                                outTimes[i] = static_cast<float>(dur > 1e-6 ? WrapPositive(normalizedPhase * dur, dur) : 0.0);
                                continue;
                            }
                            const double t0 = syncedTimes[i][chosenSeg];
                            const double t1 = (chosenSeg + 1 < segCount)
                                ? syncedTimes[i][chosenSeg + 1]
                                : (syncedTimes[i][0] + dur);
                            const double localTime = t0 + localU * std::max(0.0, t1 - t0);
                            outTimes[i] = static_cast<float>(WrapPositive(localTime, dur));
                        }
                        return;
                    }
                }
            }
        }

        // Deterministic normalized-phase fallback (or absolute clamp for non-looping clips).
        for (size_t i = 0; i < count; ++i) {
            if (!clips[i]) continue;
            const double dur = std::max(0.0, static_cast<double>(clips[i]->GetDuration()));
            if (dur <= 1e-6) {
                outTimes[i] = 0.0f;
            } else if (!loop && !inputIsPhase) {
                outTimes[i] = static_cast<float>(std::clamp(phaseOrTime, 0.0, dur));
            } else {
                outTimes[i] = static_cast<float>(normalizedPhase * dur);
            }
        }
    }

    bool BlendSpace2D::BlendPosesWeighted(const AnimationPose* const* poses,
                                          const float* weights,
                                          size_t count,
                                          AnimationPose& outPose) {
        if (!poses || !weights || count == 0) return false;

        // Identify dominant contribution for consistent quaternion hemisphere selection.
        size_t dominantIdx = 0;
        float maxW = -1.0f;
        float weightSum = 0.0f;
        for (size_t i = 0; i < count; ++i) {
            if (!poses[i] || poses[i]->IsEmpty() || !std::isfinite(weights[i]) || weights[i] < 0.0f) {
                return false;
            }
            weightSum += weights[i];
            if (weights[i] > maxW) {
                maxW = weights[i];
                dominantIdx = i;
            }
        }
        if (weightSum <= 1e-6f) return false;

        const size_t boneCount = poses[dominantIdx]->Transforms.size();
        const Skeleton* binding = poses[dominantIdx]->GetSkeletonBinding();
        for (size_t i = 0; i < count; ++i) {
            if (poses[i]->Transforms.size() != boneCount || poses[i]->GetSkeletonBinding() != binding) {
                return false;
            }
        }

        if (outPose.Transforms.size() != boneCount) {
            outPose.Transforms.resize(boneCount);
        }
        if (binding) {
            outPose.BindSkeleton(*binding);
        }

        const float invSum = 1.0f / weightSum;
        for (size_t b = 0; b < boneCount; ++b) {
            glm::vec3 sumT(0.0f);
            glm::quat sumR(0.0f, 0.0f, 0.0f, 0.0f);
            glm::vec3 sumS(0.0f);

            const glm::quat domR = glm::normalize(poses[dominantIdx]->Transforms[b].Rotation);
            for (size_t i = 0; i < count; ++i) {
                const float w = weights[i] * invSum;
                if (w <= 1e-6f) continue;
                const auto& xf = poses[i]->Transforms[b];
                if (!xf.IsValid()) return false;
                sumT += xf.Translation * w;
                glm::quat q = glm::normalize(xf.Rotation);
                if (glm::dot(q, domR) < 0.0f) {
                    q = -q;
                }
                sumR += q * w;
                sumS += xf.Scale * w;
            }

            const float qLen2 = glm::dot(sumR, sumR);
            const glm::quat finalR = (qLen2 > 1e-12f) ? glm::normalize(sumR) : domR;
            BoneTransform blended(sumT, finalR, sumS);
            if (!blended.IsValid()) return false;
            outPose.Transforms[b] = blended;
        }
        return true;
    }

    void BlendSpace2D::SamplePoseScratch(glm::vec2 parameter, float normalizedPhaseOrTime, bool inputIsPhase,
                                         const Skeleton& skeleton,
                                         const std::vector<const std::vector<int>*>& boneChannelMaps,
                                         const std::vector<BoneTransform>& bindPose,
                                         AnimationPose* scratchPoses, size_t scratchPoseCapacity,
                                         AnimationPose& outPose, bool loop,
                                         float* outDominantWeight, uint32_t* outDominantPointIndex) const {
        if (outDominantWeight) *outDominantWeight = 0.0f;
        if (outDominantPointIndex) *outDominantPointIndex = 0;

        if (m_Points.empty() || !scratchPoses || scratchPoseCapacity == 0) {
            outPose.InitFromSkeletonBindPose(skeleton);
            return;
        }

        std::array<BlendSampleWeight, MaxActiveSamples> weights{};
        const size_t count = EvaluateWeights(parameter, weights.data(), std::min(weights.size(), scratchPoseCapacity));
        if (count == 0) {
            outPose.InitFromSkeletonBindPose(skeleton);
            return;
        }

        std::array<const AnimationClip*, MaxActiveSamples> activeClips{};
        std::array<float, MaxActiveSamples> activeWeights{};
        std::array<float, MaxActiveSamples> activeTimes{};
        for (size_t i = 0; i < count; ++i) {
            const uint32_t pIdx = weights[i].PointIndex;
            activeClips[i] = m_Points[pIdx].Clip.get();
            activeWeights[i] = weights[i].Weight;
            if (outDominantWeight && weights[i].Weight > *outDominantWeight) {
                *outDominantWeight = weights[i].Weight;
                if (outDominantPointIndex) *outDominantPointIndex = pIdx;
            }
        }

        float blendedDur = 1.0f;
        ComputeSyncAlignedTimes(activeClips.data(), activeWeights.data(), count,
                                static_cast<double>(normalizedPhaseOrTime), inputIsPhase, loop,
                                activeTimes.data(), blendedDur);

        if (count == 1) {
            const uint32_t pIdx = weights[0].PointIndex;
            if (pIdx < boneChannelMaps.size() && boneChannelMaps[pIdx] && !bindPose.empty()) {
                activeClips[0]->SamplePosePrebound(activeTimes[0], skeleton, *boneChannelMaps[pIdx], bindPose, outPose, loop);
            } else {
                activeClips[0]->SamplePose(activeTimes[0], skeleton, outPose, loop);
            }
            return;
        }

        std::array<const AnimationPose*, MaxActiveSamples> posePtrs{};
        for (size_t i = 0; i < count; ++i) {
            const uint32_t pIdx = weights[i].PointIndex;
            if (pIdx < boneChannelMaps.size() && boneChannelMaps[pIdx] && !bindPose.empty()) {
                activeClips[i]->SamplePosePrebound(activeTimes[i], skeleton, *boneChannelMaps[pIdx], bindPose, scratchPoses[i], loop);
            } else {
                activeClips[i]->SamplePose(activeTimes[i], skeleton, scratchPoses[i], loop);
            }
            posePtrs[i] = &scratchPoses[i];
        }

        if (!BlendPosesWeighted(posePtrs.data(), activeWeights.data(), count, outPose)) {
            outPose.InitFromSkeletonBindPose(skeleton);
        }
    }

    void BlendSpace2D::SamplePose(glm::vec2 parameter, float normalizedPhaseOrTime, bool inputIsPhase,
                                  const Skeleton& skeleton, AnimationPose& outPose, bool loop) const {
        std::array<AnimationPose, MaxActiveSamples> scratch{};
        std::vector<const std::vector<int>*> emptyMaps;
        std::vector<BoneTransform> emptyBind;
        SamplePoseScratch(parameter, normalizedPhaseOrTime, inputIsPhase, skeleton,
                          emptyMaps, emptyBind, scratch.data(), scratch.size(), outPose, loop);
    }

}
