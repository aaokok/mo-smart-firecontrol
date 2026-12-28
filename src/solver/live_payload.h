#pragma once

#include "solver/solver_context.h"
#include <BulletTypeClass.h>
#include <WeaponTypeClass.h>
#include <CCINIClass.h>
#include <WarheadTypeClass.h>

namespace sfc {

inline double ReadTemporalHealthFactor(const WarheadTypeClass* wh) noexcept {
    const double stock = (!_stricmp(wh->ID, "ChronoBeam") || !_stricmp(wh->ID, "ChronoWarpWH") ||
                          !_stricmp(wh->ID, "ChronoBlasterWH")) ? 1.0 : 0.0;
    auto* ini = CCINIClass::INI_Rules;
    return ini ? std::clamp(ini->ReadDouble(wh->ID, "Temporal.HealthFactor", stock), 0.0, 1.0) : stock;
}

// Ares 3.0 extensions are not fields of YRpp BulletTypeClass. Prefer the
// active rules INI when available. A released INI must not lead to guessing
// an extension offset. The stock MO 3.3.6 fallback is explicit in snapshots.
inline SplitPattern ReadSplitPattern(const BulletTypeClass* p) noexcept {
    if (!p || !p->AirburstWeapon || p->Cluster <= 1) return {};
    auto* child = p->AirburstWeapon->Projectile;
    const bool aa = child && child->AA;
    char flag[32]{};
    if (auto* ini = CCINIClass::INI_Rules; ini && ini->ReadString(p->ID, "Splits", "", flag) > 0) {
        if (!ini->ReadBool(p->ID, "Splits", false)) return {};
        if (!ini->ReadBool(p->ID, "AroundTarget", true)) return {};
        const double keep = ini->ReadDouble(p->ID, "RetargetAccuracy", 0.0);
        return {p->Cluster, std::clamp(keep, 0.0, 1.0), aa, false};
    }
    if (!_stricmp(p->ID, "SeitaadMissileP") || !_stricmp(p->ID, "HarbingerFakeP"))
        return {p->Cluster, 0.0, aa, true};
    if (!_stricmp(p->ID, "GodsbaneP")) return {p->Cluster, 0.65, aa, true};
    if (!_stricmp(p->ID, "FoxMissileP") || !_stricmp(p->ID, "FoxMissilePE"))
        return {p->Cluster, 0.5, aa, true};
    return {0, 0.0, aa, true};
}

} // namespace sfc
