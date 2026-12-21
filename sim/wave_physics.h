#pragma once

#include "rules_loader.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sfc::sim::wave {

// One RNG stream per projectile. Scatter must not advance the squad/order stream.
inline double Draw(uint32_t& state) noexcept {
    state = state * 1664525u + 1013904223u;
    return static_cast<double>(state >> 8) / 16777216.0;
}

struct Flight {
    double X{}, Y{}, AimX{}, AimY{}, Speed{};
    double OffsetX{}, OffsetY{};
    int TicksLeft{};
    bool Expired{};

    void Launch(const RealWeaponDef& wp, double x, double y, double tx, double ty,
                double gravity, int scatter, uint32_t key, bool locked = false) noexcept {
        *this = {};
        X = x;
        Y = y;
        if (wp.IsInaccurate && !locked) {
            const double high = wp.ScatterMax >= 0 ? wp.ScatterMax : scatter;
            const double low = wp.ScatterMin >= 0 ? wp.ScatterMin : (wp.FlakScatter ? 0.0 : high * 0.5);
            const double r = high - (high - std::min(low, high)) * Draw(key);
            const double angle = Draw(key) * 6.283185307179586;
            OffsetX = std::cos(angle) * r;
            OffsetY = std::sin(angle) * r;
        }
        AimX = tx + OffsetX;
        AimY = ty + OffsetY;
        const double distance = std::hypot(AimX - x, AimY - y);
        // Approximation for the flat test arena. Arcing time scales with sqrt(range / gravity).
        const double travel = wp.IsArcing ? std::sqrt(distance / gravity) :
            distance / std::max(1, wp.FlightSpeed);
        TicksLeft = std::max(1, static_cast<int>(std::ceil(travel)));
        if (wp.Guided) {
            // Stop chasing a target the missile can never catch.
            const int ramp = wp.Acceleration > 0 ? wp.FlightSpeed / wp.Acceleration : 0;
            TicksLeft += ramp + std::max(1, 2 * wp.RangeLeptons / std::max(1, wp.FlightSpeed));
        }
    }

    bool Advance(const RealWeaponDef& wp, bool alive, double tx, double ty) noexcept {
        if (!wp.Guided) return --TicksLeft <= 0;
        if (alive) {
            AimX = tx + OffsetX;
            AimY = ty + OffsetY;
        }
        Speed = wp.Acceleration > 0 ? std::min<double>(wp.FlightSpeed, Speed + wp.Acceleration)
                                   : wp.FlightSpeed;
        const double dx = AimX - X, dy = AimY - Y;
        const double d = std::hypot(dx, dy);
        if (d <= Speed) return true;
        X += Speed * dx / d;
        Y += Speed * dy / d;
        Expired = (--TicksLeft <= 0);
        return Expired;
    }
};

inline double BodyRadius(const RealUnitDef& d) noexcept {
    return d.IsInfantry ? 74.0 : 128.0;
}

inline double DamageAt(double d, double radius, double edge) noexcept {
    if (radius <= 0 || d > radius) return 0.0;
    return std::max(0.0, 1.0 - (1.0 - edge) * (d / radius));
}

} // namespace sfc::sim::wave
