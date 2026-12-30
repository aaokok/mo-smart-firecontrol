#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sfc::engine_math {

// Standard 3D blast distance truncation (replaces x87 LUT bit-level replication).
inline int BlastNorm(double square) noexcept {
    if (!(square > 0.0)) return 0;
    return static_cast<int>(std::min(std::sqrt(square), static_cast<double>(INT32_MAX)));
}

// Linear blast falloff from center (distance == 0) to edge (distance == radius).
inline int Falloff(int damage, int distance, int radius, float percent) noexcept {
    if (damage <= 0) return 0;
    if (radius <= 0 || percent == 1.0f || distance <= 0) return damage;
    if (distance >= radius) return std::max(0, static_cast<int>(static_cast<double>(damage) * static_cast<double>(percent)));
    const double base = static_cast<double>(damage);
    const double edge = base * static_cast<double>(percent);
    const double value = (base - edge) * static_cast<double>(radius - distance) / static_cast<double>(radius) + edge;
    return std::max(0, static_cast<int>(value));
}

inline double Percent(double value) noexcept {
    return value * 0.01;
}

// Initial WarpRemaining with Ares Temporal.HealthFactor interpolation.
inline int WarpStart(int full, int hp, int strength, double factor) noexcept {
    if (strength <= 0 || full <= 0 || !std::isfinite(factor)) return 1;
    if (factor == 0.0 || hp == strength) return full;
    const double target = (static_cast<double>(full) * static_cast<double>(hp)) / static_cast<double>(strength);
    const double value = static_cast<double>(full) + (target - static_cast<double>(full)) * factor;
    const double clamped = std::clamp(value, 1.0, static_cast<double>(INT32_MAX));
    return static_cast<int>(std::llround(clamped));
}

// Ares maximum concurrent temporal beams counted per target (including primary).
inline constexpr int BeamLimit = 51;

} // namespace sfc::engine_math
