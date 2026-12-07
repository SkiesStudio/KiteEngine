#include <Kite/VFXBeamBuilder.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace Kite {

    namespace {
        glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback) {
            const float lenSq = glm::dot(v, v);
            if (lenSq > 1e-10f && std::isfinite(lenSq)) {
                return v * glm::inversesqrt(lenSq);
            }
            return fallback;
        }

        void BuildPerpBasis(const glm::vec3& dir, glm::vec3& outSide, glm::vec3& outUp) {
            const glm::vec3 refUp = (std::abs(dir.y) < 0.99f)
                ? glm::vec3(0.0f, 1.0f, 0.0f)
                : glm::vec3(1.0f, 0.0f, 0.0f);
            outSide = SafeNormalize(glm::cross(refUp, dir), glm::vec3(1.0f, 0.0f, 0.0f));
            outUp = SafeNormalize(glm::cross(dir, outSide), glm::vec3(0.0f, 1.0f, 0.0f));
        }

        float SignedNoise1D(uint32_t seed, float x) {
            const float i0 = std::floor(x);
            const float f = x - i0;
            const float u = f * f * (3.0f - 2.0f * f);
            const uint32_t xi = static_cast<uint32_t>(static_cast<int32_t>(i0));
            const uint32_t h0 = VFXHashPRNG::FinalizeU32(seed ^ (xi * 747796405u + 2891336453u));
            const uint32_t h1 = VFXHashPRNG::FinalizeU32(seed ^ ((xi + 1u) * 747796405u + 2891336453u));
            const float a = (static_cast<float>(h0 >> 8) * (1.0f / 16777216.0f)) * 2.0f - 1.0f;
            const float b = (static_cast<float>(h1 >> 8) * (1.0f / 16777216.0f)) * 2.0f - 1.0f;
            return a + (b - a) * u;
        }
    } // namespace

    void VFXBeamBuilder::Reset() {
        m_Output.Clear();
        m_ActiveBeamCount = 0u;
        m_ElapsedTime = 0.0f;
    }

    void VFXBeamBuilder::Update(const ParticlePool* pool,
                                const ParticleEmitterConfig& config,
                                uint32_t seed,
                                float dt,
                                const glm::mat4& localToWorld) {
        if (std::isfinite(dt) && dt > 0.0f) {
            m_ElapsedTime += dt;
        }

        m_Output.Clear();
        m_ActiveBeamCount = 0u;

        const VFXBeamConfig& bc = config.Beam;
        const uint32_t segCount = std::clamp(bc.SegmentCount, 2u, 64u);
        const uint32_t nodeCount = segCount + 1u;
        const float baseHalfWidth = std::max(0.001f, bc.Width * 0.5f);
        const float noiseAmp = std::max(0.0f, std::isfinite(bc.NoiseAmplitude) ? bc.NoiseAmplitude : 0.0f);
        const float noiseFreq = std::max(0.0f, std::isfinite(bc.NoiseFrequency) ? bc.NoiseFrequency : 0.0f);
        const float noiseScroll = std::isfinite(bc.NoiseScrollSpeed) ? bc.NoiseScrollSpeed : 0.0f;
        const float uvTileLen = std::max(0.001f, std::isfinite(bc.UVTileLength) ? bc.UVTileLength : 1.0f);
        const bool isAxial = (bc.Alignment == VFXRibbonAlignment::Axial);
        const bool isWrapUV = (bc.UVMode == VFXRibbonUVMode::Wrap);
        const bool isLocalSpace = (config.SimulationSpace == ParticleSimulationSpace::Local);

        struct BeamSegmentSpec {
            glm::vec3 StartWorld{0.0f};
            glm::vec3 EndWorld{0.0f};
            glm::vec4 Color{1.0f};
            float WidthScale = 1.0f;
            uint32_t BeamSeed = 0u;
            float AgeNorm = 0.0f;
        };

        std::vector<BeamSegmentSpec> beams;
        const glm::vec3 originPt = isLocalSpace
            ? bc.StartOffset
            : glm::vec3(localToWorld * glm::vec4(bc.StartOffset, 1.0f));
        if (!bc.UseParticleEndpoints) {
            BeamSegmentSpec spec{};
            spec.StartWorld = originPt;
            spec.EndWorld = isLocalSpace
                ? bc.EndOffset
                : glm::vec3(localToWorld * glm::vec4(bc.EndOffset, 1.0f));
            spec.Color = config.StartColor;
            spec.WidthScale = 1.0f;
            spec.BeamSeed = seed;
            spec.AgeNorm = 0.0f;
            beams.push_back(spec);
        } else if (pool && pool->GetActiveCount() > 0u) {
            const uint32_t maxBeams = std::clamp(bc.MaxParticleBeams, 1u, 16u);
            const uint32_t count = std::min(pool->GetActiveCount(), maxBeams);
            const auto& positions = pool->GetPositions();
            const auto& colors = pool->GetColors();
            const auto& sizes = pool->GetSizes();
            const auto& ages = pool->GetAges();
            const auto& lifetimes = pool->GetLifetimes();
            const auto& uids = pool->GetParticleUIDs();

            beams.reserve(count);
            for (uint32_t i = 0u; i < count; ++i) {
                BeamSegmentSpec spec{};
                spec.StartWorld = originPt;
                spec.EndWorld = positions[i];
                spec.Color = colors[i];
                spec.WidthScale = std::max(0.05f, sizes[i]);
                const uint32_t uid = (i < uids.size()) ? uids[i] : (i + 1u);
                spec.BeamSeed = seed ^ (uid * 2654435761u);
                const float life = std::max(1e-5f, lifetimes[i]);
                spec.AgeNorm = std::clamp(ages[i] / life, 0.0f, 1.0f);
                beams.push_back(spec);
            }
        }

        if (beams.empty()) {
            return;
        }

        glm::vec3 bMin(std::numeric_limits<float>::max());
        glm::vec3 bMax(std::numeric_limits<float>::lowest());
        bool anyBounds = false;
        std::vector<glm::vec3> pts(nodeCount);

        for (const auto& beam : beams) {
            const glm::vec3 span = beam.EndWorld - beam.StartWorld;
            const float totalLen = glm::length(span);
            if (!std::isfinite(totalLen) || totalLen <= 1e-4f) {
                continue;
            }

            const glm::vec3 dir = span / totalLen;
            glm::vec3 side(1.0f, 0.0f, 0.0f);
            glm::vec3 up(0.0f, 1.0f, 0.0f);
            BuildPerpBasis(dir, side, up);

            for (uint32_t i = 0u; i < nodeCount; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(segCount);
                glm::vec3 pt = glm::mix(beam.StartWorld, beam.EndWorld, t);
                if (i > 0u && i + 1u < nodeCount && noiseAmp > 0.0f) {
                    const float env = std::sin(3.14159265358979323846f * t);
                    const float phase = t * noiseFreq + m_ElapsedTime * noiseScroll;
                    const float nx = SignedNoise1D(beam.BeamSeed ^ 0x9E3779B9u, phase);
                    const float ny = SignedNoise1D(beam.BeamSeed ^ 0x85EBCA6Bu, phase * 1.17f + 7.3f);
                    pt += (side * nx + up * ny) * (noiseAmp * env);
                }
                pts[i] = pt;
            }

            const uint32_t baseNode = static_cast<uint32_t>(m_Output.Nodes.size());
            float cumDist = 0.0f;
            for (uint32_t i = 0u; i < nodeCount; ++i) {
                if (i > 0u) {
                    cumDist += glm::length(pts[i] - pts[i - 1u]);
                }
                glm::vec3 tangent = dir;
                if (i == 0u) {
                    tangent = SafeNormalize(pts[1u] - pts[0u], dir);
                } else if (i + 1u == nodeCount) {
                    tangent = SafeNormalize(pts[i] - pts[i - 1u], dir);
                } else {
                    tangent = SafeNormalize(pts[i + 1u] - pts[i - 1u], dir);
                }

                const float t = static_cast<float>(i) / static_cast<float>(segCount);
                const float taper = bc.TaperEnds
                    ? std::max(0.15f, std::sin(3.14159265358979323846f * t))
                    : 1.0f;
                const float effHalfWidth = baseHalfWidth * beam.WidthScale * taper;
                const float vCoord = isWrapUV ? (cumDist / uvTileLen) : t;

                uint32_t segFlags = 0u;
                if (i == 0u) segFlags |= VFXRibbonSegmentFlag_StripStart;
                if (i + 1u == nodeCount) segFlags |= VFXRibbonSegmentFlag_StripEnd;
                if (isAxial) segFlags |= VFXRibbonSegmentFlag_AxialAlign;

                VFXRibbonOutputNode node{};
                node.Position = pts[i];
                node.HalfWidth = effHalfWidth;
                node.Tangent = tangent;
                node.VCoord = vCoord;
                node.Color = beam.Color;
                node.AgeNorm = beam.AgeNorm;
                node.TailFade = 1.0f;
                node.SegmentFlags = segFlags;
                m_Output.Nodes.push_back(node);

                const glm::vec3 worldPt = isLocalSpace
                    ? glm::vec3(localToWorld * glm::vec4(pts[i], 1.0f))
                    : pts[i];
                const float pad = std::max(0.01f, effHalfWidth);
                bMin = glm::min(bMin, worldPt - glm::vec3(pad));
                bMax = glm::max(bMax, worldPt + glm::vec3(pad));
                anyBounds = true;
            }

            for (uint32_t k = 0u; k + 1u < nodeCount; ++k) {
                const uint32_t v00 = (baseNode + k) * 2u + 0u;
                const uint32_t v01 = (baseNode + k) * 2u + 1u;
                const uint32_t v10 = (baseNode + k + 1u) * 2u + 0u;
                const uint32_t v11 = (baseNode + k + 1u) * 2u + 1u;
                m_Output.Indices.push_back(v00);
                m_Output.Indices.push_back(v01);
                m_Output.Indices.push_back(v11);
                m_Output.Indices.push_back(v11);
                m_Output.Indices.push_back(v10);
                m_Output.Indices.push_back(v00);
            }
            ++m_ActiveBeamCount;
        }

        if (anyBounds) {
            m_Output.BoundsMin = bMin;
            m_Output.BoundsMax = bMax;
            m_Output.HasBounds = true;
        }
    }

} // namespace Kite
