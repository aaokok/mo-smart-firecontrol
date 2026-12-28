#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sfc {

// Positive, ordinary weapons only. Control, healing, and forced damage have
// different paths in YR. Keep forecast weights out of these conversions.
namespace hit {
enum Flag : uint16_t {
    Radiation = 1, Poison = 2, Psychic = 4, Penetrating = 8, Ordinary = 16,
    Immune = 32, Prone = 64, NonC4Building = 128, FallbackArmor = 256
};

struct Target {
    double Armor = 1.0;     // House::GetArmorMultiplier(type) * unit ArmorBias
    double Stronger = 1.0;  // a separate integer division
    uint32_t ImmuneSourceType = 0; // TypeImmune, same owner only
    uint16_t Flags = 0;

    double Scale() const noexcept { return Armor * Stronger; }
    void SetArmor(double category, double unit, double veteran = 1.0) noexcept {
        auto checked = [this](double m) {
            if (m > 0 && std::isfinite(m)) return m;
            Flags |= FallbackArmor;
            return 1.0;
        };
        Armor = checked(category) * checked(unit);
        Stronger = checked(veteran);
    }
};

struct Warhead {
    double ProneDamage = 1.0;
    uint16_t Flags = Ordinary;
};

struct Firepower {
    double Base = 1.0; // house * individual
    double Combat = 1.0;
    float Occupy = 1.0f;
    float Bunker = 1.0f;
    float OpenTopped = 1.0f;

    double Product() const noexcept { return Base * Combat * Occupy * Bunker * OpenTopped; }
};

inline int Integer(double x) noexcept {
    if (!(x > 0)) return 0;
    return x >= INT32_MAX ? INT32_MAX : static_cast<int>(x);
}

// TechnoClass::Fire_At (eef08d2, techno.cpp:3832-3850).
inline int Launch(int damage, const Firepower& fp) noexcept {
    int d = Integer(fp.Base * damage);
    d = Integer(d * fp.Combat);
    if (fp.Occupy != 1) d = Integer(d * fp.Occupy);
    if (fp.Bunker != 1) d = Integer(d * fp.Bunker);
    if (fp.OpenTopped != 1) d = Integer(d * fp.OpenTopped);
    return d;
}

inline int Detonation(int health, int multiplier) noexcept {
    if (health <= 0 || multiplier <= 0) return 0;
    return static_cast<int>(std::min<int64_t>((static_cast<int64_t>(health) * multiplier) >> 8, INT32_MAX));
}

inline bool Blocked(const Target& t, const Warhead& wh, uint32_t sourceType) noexcept {
    return (t.Flags & (Immune | wh.Flags)) != 0 ||
           (t.ImmuneSourceType != 0 && t.ImmuneSourceType == sourceType);
}

// InfantryClass::Take_Damage then TechnoClass::Take_Damage (4783421).
inline int Armored(int d, const Target& t, const Warhead& wh) noexcept {
    if (t.Flags & Prone) d = std::max(1, Integer(d * wh.ProneDamage));
    d = Integer(d / t.Armor);
    d = Integer(d / t.Stronger);
    return std::max(1, d);
}

// x87 truncates the product. A nearest-rounded SSE double can round UP
// to an integer first. Check only exact integer boundaries, excluding
// simple binary fractions that multiply exactly at game damage magnitudes.
inline int Versus(int base, double verses) noexcept {
    const double product = base * verses;
    const int d = Integer(product);
    if (d > 0 && product == d && verses * 256 != std::trunc(verses * 256) &&
        std::fma(static_cast<double>(base), verses, -product) < 0) return d - 1;
    return d;
}

// One projectile, before clipping to current health. combat.cpp:77-95,
// ObjectClass::Take_Damage and Ares' double-precision Verses hook.
inline int Loss(int damage, const Target& t, const Warhead& wh, double verses,
                int maxDamage, int distance = 0, int spread = 0, float percent = 1.0f,
                uint32_t sourceType = 0) noexcept {
    if (damage <= 0 || Blocked(t, wh, sourceType)) return 0;
    int d = Armored(damage, t, wh);
    if (spread > 0 && percent != 1.0f) {
        const float base = static_cast<float>(d);
        const float edge = base * percent;
        d = Integer((base - edge) * (spread - distance) / spread + edge);
    }
    d = std::min(maxDamage, Versus(d, verses));
    return (t.Flags & NonC4Building) ? std::max(1, d) : d;
}

// Solver HP and reservations use HP * effective armor. Restore that scale
// only AFTER computing the integer loss, once per projectile.
inline double Raw(int damage, const Target& t, const Warhead& wh, double verses,
                  int maxDamage, int distance = 0, int spread = 0, float percent = 1.0f,
                  uint32_t sourceType = 0) noexcept {
    return Loss(damage, t, wh, verses, maxDamage, distance, spread, percent, sourceType) * t.Scale();
}
} // namespace hit
} // namespace sfc
