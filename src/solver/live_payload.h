#pragma once

#include "solver/solver_context.h"
#include "bridge/ares_interop.h"
#include <BulletTypeClass.h>
#include <TechnoTypeClass.h>
#include <WeaponTypeClass.h>
#include <CCINIClass.h>
#include <WarheadTypeClass.h>

namespace sfc {

inline bool IsNavalOnly(const TechnoTypeClass* type) noexcept {
    return type && IsNavalOnly(type->LandTargeting == LandTargetingType::Land_Not_OK,
                               type->Naval, type->Underwater, type->NavalTargeting);
}

inline double ReadTemporalHealthFactor(const WarheadTypeClass* wh) noexcept {
    const auto ext = AresInterop::ReadWarheadExt(wh);
    if (ext.HasTemporalFactor) return ext.TemporalHealthFactor;
    const double stock = (!_stricmp(wh->ID, "ChronoBeam") || !_stricmp(wh->ID, "ChronoWarpWH") ||
                          !_stricmp(wh->ID, "ChronoBlasterWH")) ? 1.0 : 0.0;
    auto* ini = CCINIClass::INI_Rules;
    const double factor = ini ? ini->ReadDouble(wh->ID, "Temporal.HealthFactor", stock) : stock;
    return std::isfinite(factor) ? factor : stock;
}

// Read live, map-adjusted Ares split flags on verified 3.0 builds; fall back to INI / stock IDs otherwise.
inline SplitPattern ReadSplitPattern(const BulletTypeClass* p) noexcept {
    if (!p || !p->AirburstWeapon || p->Cluster <= 0) return {};
    auto* child = p->AirburstWeapon->Projectile;
    const bool aa = child && child->AA;
    const auto ext = AresInterop::ReadProjectile(p);
    if (ext.Valid) {
        if (!ext.Splits || !ext.AroundTarget) return {};
        return {p->Cluster, std::clamp(ext.Accuracy, 0.0, 1.0), aa, false, ext.RetargetSelf};
    }
    char flag[32]{};
    if (auto* ini = CCINIClass::INI_Rules; ini && ini->ReadString(p->ID, "Splits", "", flag) > 0) {
        if (!ini->ReadBool(p->ID, "Splits", false)) return {};
        if (!ini->ReadBool(p->ID, "AroundTarget", true)) return {};
        const double keep = ini->ReadDouble(p->ID, "RetargetAccuracy", 0.0);
        return {p->Cluster, std::clamp(keep, 0.0, 1.0), aa, true, ini->ReadBool(p->ID, "RetargetSelf", true)};
    }
    if (!_stricmp(p->ID, "SeitaadMissileP") || !_stricmp(p->ID, "HarbingerFakeP"))
        return {p->Cluster, 0.0, aa, true};
    if (!_stricmp(p->ID, "UraganPunchesP")) return {p->Cluster, 0.8, aa, true};
    if (!_stricmp(p->ID, "GodsbaneP")) return {p->Cluster, 0.65, aa, true};
    if (!_stricmp(p->ID, "FoxMissileP") || !_stricmp(p->ID, "FoxMissilePE"))
        return {p->Cluster, 0.5, aa, true};
    return {0, 0.0, aa, true};
}

} // namespace sfc
