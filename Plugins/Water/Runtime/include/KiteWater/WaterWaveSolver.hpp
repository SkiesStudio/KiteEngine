#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace KiteWater {

inline constexpr double kWaterPiD = 3.14159265358979323846;
inline constexpr double kWaterTwoPiD = 6.28318530717958647692;
inline constexpr double kWaterGravityD = 9.81;

struct GerstnerWaveOctaveParams {
    double DirX = 1.0;
    double DirZ = 0.0;
    double Wavelength = 32.0;
    double Amplitude = 0.5;
    double WaveNumber = 0.1963495408; // 2*pi / Wavelength
    double Omega = 1.387872;          // sqrt(g * k)
    double SteepnessQ = 0.25;         // Normalized Gerstner Q
};

struct GerstnerSpectrumParams {
    std::array<GerstnerWaveOctaveParams, 8> Octaves{};
    std::uint32_t OctaveCount = 0u;
    double WindCoupling = 1.0;
    double BaseAmplitude = 0.0;
};

struct WaterWaveSample {
    std::array<double, 3> Displacement{0.0, 0.0, 0.0};
    std::array<float, 3> Normal{0.0f, 1.0f, 0.0f};
    std::array<float, 3> OrbitalVelocity{0.0f, 0.0f, 0.0f};
    double SurfaceHeightOffset = 0.0;
};

/**
 * @brief Deterministic CPU/GPU-matched Gerstner spectrum builder.
 *
 * Uses exact dispersion omega = sqrt(g * k) and normalized Q scaling so wave
 * fronts never self-intersect and phase evaluation stays LWC-exact at +-50 km.
 */
inline GerstnerSpectrumParams BuildGerstnerSpectrum(float swellAmplitude,
                                                    float swellWavelength,
                                                    float swellSteepness,
                                                    float choppiness,
                                                    float windCoupling,
                                                    float fallbackWindDirDeg,
                                                    std::uint32_t waveOctaves,
                                                    float engineWindX,
                                                    float engineWindZ) noexcept {
    GerstnerSpectrumParams spec{};
    const std::uint32_t count = std::clamp<std::uint32_t>(waveOctaves, 1u, 8u);
    spec.OctaveCount = count;
    spec.WindCoupling = std::max(0.0, static_cast<double>(windCoupling));

    const double wLen = std::hypot(static_cast<double>(engineWindX), static_cast<double>(engineWindZ));
    double baseDirX = 0.0;
    double baseDirZ = 0.0;
    if (wLen > 0.05) {
        baseDirX = static_cast<double>(engineWindX) / wLen;
        baseDirZ = static_cast<double>(engineWindZ) / wLen;
    } else {
        const double rad = static_cast<double>(fallbackWindDirDeg) * (kWaterPiD / 180.0);
        baseDirX = std::cos(rad);
        baseDirZ = std::sin(rad);
    }

    const double clampedWindSpeed = std::min(wLen, 25.0);
    const double windAmpScale = 1.0 + 0.08 * spec.WindCoupling * clampedWindSpeed;
    const double effAmplitude = std::max(0.0, static_cast<double>(swellAmplitude) * windAmpScale);
    const double baseWavelength = std::max(0.5, static_cast<double>(swellWavelength));
    const double maxSteepnessSum = std::clamp(
        static_cast<double>(swellSteepness) * std::max(static_cast<double>(choppiness), 0.25),
        0.0,
        0.92);
    spec.BaseAmplitude = effAmplitude;

    // Must remain bit-identical to WaterCommon.hlsli kWaterSpreadAngles.
    static constexpr double kSpreadAngles[8]{
        0.0, -0.37, 0.52, -0.81, 0.23, -0.58, 0.94, -0.19
    };
    const double spreadScale = 0.5 + 0.5 * std::clamp(static_cast<double>(choppiness), 0.0, 1.0);

    double weightSum = 0.0;
    std::array<double, 8> weights{};
    for (std::uint32_t i = 0u; i < count; ++i) {
        weights[i] = std::pow(0.56, static_cast<double>(i) * 0.95);
        weightSum += weights[i];
    }
    const double invWeightSum = (weightSum > 1e-8) ? (1.0 / weightSum) : 1.0;

    for (std::uint32_t i = 0u; i < count; ++i) {
        auto& oct = spec.Octaves[i];
        const double angle = kSpreadAngles[i] * spreadScale;
        const double c = std::cos(angle);
        const double s = std::sin(angle);
        oct.DirX = baseDirX * c - baseDirZ * s;
        oct.DirZ = baseDirX * s + baseDirZ * c;

        oct.Wavelength = std::max(0.5, baseWavelength * std::pow(0.56, static_cast<double>(i)));
        oct.Amplitude = effAmplitude * (weights[i] * invWeightSum);
        oct.WaveNumber = kWaterTwoPiD / oct.Wavelength;
        oct.Omega = std::sqrt(kWaterGravityD * oct.WaveNumber);

        const double kA = oct.WaveNumber * std::max(oct.Amplitude, 1e-6);
        oct.SteepnessQ = (effAmplitude > 1e-6)
            ? (maxSteepnessSum / (static_cast<double>(count) * kA))
            : 0.0;
    }
    return spec;
}

/**
 * @brief Evaluates parametric Gerstner displacement, normal, and orbital velocity.
 *
 * Wraps world coordinates modulo wavelength in double precision before computing
 * sin/cos so multi-kilometer LWC coordinates remain completely jitter-free.
 */
inline WaterWaveSample EvaluateGerstnerParametric(const GerstnerSpectrumParams& spec,
                                                  double refWorldX,
                                                  double refWorldZ,
                                                  double timeSeconds,
                                                  double amplitudeScale = 1.0) noexcept {
    WaterWaveSample out{};
    if (spec.OctaveCount == 0u || spec.BaseAmplitude <= 1e-7 || amplitudeScale <= 1e-6) {
        return out;
    }

    double dx = 0.0;
    double dy = 0.0;
    double dz = 0.0;
    double tx = 1.0, ty = 0.0, tz = 0.0;
    double bx = 0.0, by = 0.0, bz = 1.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;

    for (std::uint32_t i = 0u; i < spec.OctaveCount; ++i) {
        const auto& oct = spec.Octaves[i];
        const double A = oct.Amplitude * amplitudeScale;
        if (A <= 1e-7) continue;

        const double proj = oct.DirX * refWorldX + oct.DirZ * refWorldZ;
        const double cycles = (proj / oct.Wavelength) - ((oct.Omega * timeSeconds) / kWaterTwoPiD);
        const double wrappedCycles = cycles - std::floor(cycles);
        const double phase = kWaterTwoPiD * wrappedCycles;

        const double s = std::sin(phase);
        const double c = std::cos(phase);

        const double QA = oct.SteepnessQ * A;
        const double kA = oct.WaveNumber * A;
        const double QkA = oct.SteepnessQ * kA;

        dx += QA * oct.DirX * c;
        dy += A * s;
        dz += QA * oct.DirZ * c;

        // Time derivative d/dt of (dx, dy, dz) for wave surge / lift velocity.
        vx += QA * oct.DirX * oct.Omega * s;
        vy -= A * oct.Omega * c;
        vz += QA * oct.DirZ * oct.Omega * s;

        tx -= oct.DirX * oct.DirX * QkA * s;
        ty += oct.DirX * kA * c;
        tz -= oct.DirX * oct.DirZ * QkA * s;

        bx -= oct.DirX * oct.DirZ * QkA * s;
        by += oct.DirZ * kA * c;
        bz -= oct.DirZ * oct.DirZ * QkA * s;
    }

    // Normal = normalize(cross(B, T)) (Wait: T is dP/dX, B is dP/dZ -> dP/dZ x dP/dX = +Y)
    double nx = by * tz - bz * ty;
    double ny = bz * tx - bx * tz;
    double nz = bx * ty - by * tx;
    const double nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (nLen > 1e-8) {
        const double inv = 1.0 / nLen;
        nx *= inv;
        ny *= inv;
        nz *= inv;
        if (ny < 0.0) {
            nx = -nx; ny = -ny; nz = -nz;
        }
    } else {
        nx = 0.0; ny = 1.0; nz = 0.0;
    }

    out.Displacement = {dx, dy, dz};
    out.Normal = {static_cast<float>(nx), static_cast<float>(ny), static_cast<float>(nz)};
    out.OrbitalVelocity = {static_cast<float>(vx), static_cast<float>(vy), static_cast<float>(vz)};
    out.SurfaceHeightOffset = dy;
    return out;
}

/**
 * @brief Evaluates the Eulerian wave height at fixed world XZ using 2-step horizontal inversion.
 *
 * Ensures multi-pontoon buoyancy matches the displaced GPU vertex surface at sharp crests.
 */
inline WaterWaveSample EvaluateGerstnerAtWorldXZ(const GerstnerSpectrumParams& spec,
                                                 double worldX,
                                                 double worldZ,
                                                 double timeSeconds,
                                                 double amplitudeScale = 1.0) noexcept {
    WaterWaveSample sample = EvaluateGerstnerParametric(spec, worldX, worldZ, timeSeconds, amplitudeScale);
    if (spec.OctaveCount == 0u || spec.BaseAmplitude <= 1e-7 || amplitudeScale <= 1e-6) {
        return sample;
    }
    // 2 fixed-point refinement steps solving (x0 + dx(x0, z0), z0 + dz(x0, z0)) = (worldX, worldZ).
    double rx = worldX - sample.Displacement[0];
    double rz = worldZ - sample.Displacement[2];
    sample = EvaluateGerstnerParametric(spec, rx, rz, timeSeconds, amplitudeScale);
    rx = worldX - sample.Displacement[0];
    rz = worldZ - sample.Displacement[2];
    return EvaluateGerstnerParametric(spec, rx, rz, timeSeconds, amplitudeScale);
}

} // namespace KiteWater
