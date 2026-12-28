#pragma once

// Optional verification in the sandbox only. Observe the same six callbacks
// as bench_damage without changing orders, random state, damage or victim HP.
#include "bridge/ares_interop.h"
#include "solver/live_damage.h"
#include "solver/live_payload.h"
#include <MapClass.h>
#include <TemporalClass.h>
#include <WeaponTypeClass.h>
#include <cstdio>

namespace bench_hit {
struct Payload {
    WarheadTypeClass* Wh;
    TechnoClass* Owner;
    int Health;
    int Multiplier;
    CoordStruct Detonation;
};

// Observe the engine's rounding and precision without resetting its FPU.
inline unsigned ControlWord() noexcept {
    unsigned short fpuControl;
    __asm { fnstcw fpuControl }
    return fpuControl;
}

inline FILE* out = nullptr;
inline FILE* warp = nullptr;
inline void ObserveWarp(int frame) noexcept {
    if (!warp) return;
    const auto& units = TechnoClass::Array;
    for (int i = 0; i < units.Count; ++i) {
        auto* u = units.Items[i];
        if (!u || !u->IsAlive || u->InLimbo || !u->TemporalTargetingMe) continue;
        auto* beam = u->TemporalTargetingMe;
        int count = 0, sum = 0;
        for (auto* b = beam; b && count < 52; b = b->PrevTemporal) {
            ++count;
            sum += b->WarpPerStep;
        }
        std::fprintf(warp, "%d,%lu,%s,%d,%d,%d,%d,%d,%d,0x%04X\n", frame, u->UniqueID,
            u->GetTechnoType()->ID, u->Health, u->GetTechnoType()->Strength,
            beam->WarpRemaining, beam->WarpPerStep, count, sum, ControlWord());
    }
}
inline void Start(const char* file) noexcept {
    char path[MAX_PATH]{};
    if (std::snprintf(path, sizeof(path), "%s.check.csv", file) >= MAX_PATH) return;
    out = std::fopen(path, "w");
    if (!out) return;
    if (std::snprintf(path, sizeof(path), "%s.warp.csv", file) < MAX_PATH)
        warp = std::fopen(path, "w");
    if (warp) std::fputs("frame,id,type,hp,max_hp,remaining,step,beams,total_step,x87\n", warp);
    sfc::AresInterop::Initialize();
    std::fputs("event,bullet,context,id,unit,wh,rank,raw,expected,observed,armor,stronger,flags,verses,distance,armored,native,house_armor,"
               "x87,spread,percent,dx,dy,dz,burst,ammo,cluster,keep,child_damage,relative,threshold,blast_height,house_effect\n", out);
}
inline bool Finish() noexcept {
    if (!out) return false;
    const bool warpError = !warp || std::ferror(warp);
    const bool warpClosed = warp && std::fclose(warp) == 0;
    warp = nullptr;
    const int error = std::ferror(out);
    const int closed = std::fclose(out);
    out = nullptr;
    return !error && !closed && !warpError && warpClosed;
}
inline int Rank(TechnoClass* u) noexcept {
    return u->Veterancy.IsElite() ? 2 : (u->Veterancy.IsVeteran() ? 1 : 0);
}
inline void Launch(unsigned long bullet, TechnoClass* u, BulletTypeClass* projectile,
                   WarheadTypeClass* wh, int actual) noexcept {
    if (!out || !wh || !u->Owner || !u->GetTechnoType()) return;
    int base = 0;
    for (int i = 0; i < 2; ++i) {
        const auto* slot = u->GetWeapon(i);
        const auto* w = slot ? slot->WeaponType : nullptr;
        if (!w || w->Warhead != wh || w->Projectile != projectile || w->Damage <= 0) continue;
        if (base && base != w->Damage) return;
        base = w->Damage;
    }
    if (!base) return;
    const int expected = sfc::hit::Launch(base, sfc::ReadFirepower(u, RulesClass::Instance));
    const auto pattern = sfc::ReadSplitPattern(projectile);
    const int childDamage = pattern.Count ? projectile->AirburstWeapon->Damage : 0;
    std::fprintf(out, "L,%lu,0,%lu,%s,%s,%d,%d,%d,%d,,,,,,,,,0x%04X,,,,,,%d,%d,%d,%.17g,%d,,,,\n", bullet, u->UniqueID,
                 u->GetTechnoType()->ID, wh->ID, Rank(u), base, expected, actual,
                 ControlWord(), u->CurrentBurstIndex, u->Ammo, pattern.Count, pattern.Keep, childDamage);
}
inline void Impact(unsigned long bullet, int context, const Payload& p, TechnoClass* u,
                   WarheadTypeClass* wh, TechnoClass* source, int distance, int actual) noexcept {
    using namespace sfc;
    if (!out || !wh || wh != p.Wh || p.Owner != source || !u->Owner || p.Health <= 0) return;
    auto* type = u->GetTechnoType();
    AresVersesData data{};
    if (!type || !AresInterop::ReadVersesDirect(wh, static_cast<uint32_t>(type->Armor), data)) return;
    const auto defense = ReadHitTarget(u, type, u->WhatAmI(), RulesClass::Instance, nullptr);
    const auto impact = ReadHitWarhead(wh);
    const int height = ReadBlastHeight(p.Detonation);
    const int raw = hit::Detonation(p.Health, p.Multiplier);
    const int armored = hit::Armored(raw, defense, impact);
    const int expected = hit::Loss(raw, defense, impact, data.Verses, RulesClass::Instance->MaxDamage,
        distance, static_cast<int>(wh->CellSpread * 256), wh->PercentAtMax, 0, height);
    const auto cw = ControlWord();
    const int native = MapClass::GetTotalDamage(armored, wh, type->Armor, distance);
    const auto c = u->GetCoords();
    std::fprintf(out, "H,%lu,%d,%lu,%s,%s,%d,%d,%d,%d,%.17g,%.17g,%u,%.17g,%d,%d,%d,%.17g,"
                      "0x%04X,%.9g,%.9g,%d,%d,%d,,,,,,%d,%d,%d,%d\n",
        bullet, context, u->UniqueID, type->ID, wh->ID, Rank(u), raw, expected, actual,
        defense.Armor, defense.Stronger, static_cast<unsigned>(defense.Flags), data.Verses, distance, armored, native, u->Owner->ArmorMultiplier,
        cw, wh->CellSpread, wh->PercentAtMax, c.X - p.Detonation.X, c.Y - p.Detonation.Y, c.Z - p.Detonation.Z,
        impact.Ext.Relative[static_cast<unsigned>(defense.Kind)], impact.Ext.AirThreshold, height, impact.Ext.Owner);
}
} // namespace bench_hit
