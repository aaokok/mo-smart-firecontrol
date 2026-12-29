#pragma once

#include "solver/engine_math.h"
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

// Ares 3.0 10051C50. UnitClass dispatches ConsideredAircraft before Organic.
enum class Category : uint8_t { Building, Aircraft, Infantry, Vehicle, Terrain };
inline constexpr int UnknownHeight = INT32_MIN;
inline int BlastHeight(int aboveFloor, bool bridge, bool considerBridges) noexcept {
    return aboveFloor >= 416 && bridge && considerBridges ? aboveFloor - 416 : aboveFloor;
}

struct Target {
    int HP = 0;
    int Strength = 0;
    int Height = UnknownHeight; // above the explosion cell floor, including the bridge correction
    int House = -1;
    Category Kind = Category::Vehicle;
    bool Airborne = false;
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

struct Effects {
    int Relative[5]{}; // signed percentage points by Category, not Verses
    int AirThreshold = 0;
    int Owner = -1; // -1 inherits AffectsAllies
    bool Enemies = true;
    bool IsRelative = false;

    bool Allows(bool same, bool allied, bool affectsAllies) const noexcept {
        if (same && Owner != -1) return Owner != 0;
        return (same || allied) ? affectsAllies : Enemies;
    }

    bool CanReachAir(int height) const noexcept {
        return height == UnknownHeight || height > AirThreshold;
    }
};

struct Warhead {
    double ProneDamage = 1.0;
    uint16_t Flags = Ordinary;
    Effects Ext{};
    int SourceHouse = -1;
    uint32_t Allies = 0;
    bool Affects(const Target& t, bool affectsAllies, bool friendly = false) const noexcept {
        if (SourceHouse < 0 || t.House < 0) return friendly ? affectsAllies : Ext.Enemies;
        return Ext.Allows(SourceHouse == t.House, (Allies & (1u << (t.House & 31))) != 0, affectsAllies);
    }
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

// Ares 10053A80 overrides the input to GetTotalDamage AFTER armor.
// Negative percentages use current HP. The multiply is a low-dword IMUL.
inline int RelativeBase(const Target& t, const Effects& effects) noexcept {
    const int p = effects.Relative[static_cast<unsigned>(t.Kind)];
    const uint32_t hp = static_cast<uint32_t>(p < 0 ? t.HP : t.Strength);
    const int32_t n = static_cast<int32_t>(hp * static_cast<uint32_t>(p));
    return p < 0 ? -(n / 100) : n / 100;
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
                uint32_t sourceType = 0, int originHeight = UnknownHeight, bool oldMath = false) noexcept {
    if (damage <= 0 || Blocked(t, wh, sourceType)) return 0;
    if (t.Airborne && !wh.Ext.CanReachAir(originHeight == UnknownHeight ? t.Height : originHeight)) return 0;
    int d = wh.Ext.IsRelative ? RelativeBase(t, wh.Ext) : Armored(damage, t, wh);
    if (!oldMath) {
        d = engine_math::Falloff(d, distance, spread, percent);
    } else if (spread > 0 && percent != 1.0f) {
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
                  uint32_t sourceType = 0, int originHeight = UnknownHeight) noexcept {
    return Loss(damage, t, wh, verses, maxDamage, distance, spread, percent, sourceType, originHeight) * t.Scale();
}
} // namespace hit
} // namespace sfc
