#pragma once

#include "offline_ares_stub.h"
#include "solver/solver_context.h"

#include <cmath>
#include <cstdint>

namespace sfc::sim {

struct SimWeaponArchetype {
    uint32_t WarheadId = kWhNone;
    double   Damage = 0.0;          // Per-volley total damage (Damage * Burst)
    int32_t  ROF = 30;              // Frames between shots (30 FPS)
    int32_t  MinRange = 0;          // Leptons (256 leptons = 1 cell)
    int32_t  Range = 1280;          // Leptons
    int32_t  SplashRadius = 0;      // Leptons (0 = single target)
    float    PercentAtMax = 1.0f;
    int32_t  ProjectileSpeed = 0;   // 0 = instant hitscan; >0 = leptons per frame
    uint8_t  ControlMask = ControlBits::None;
    int32_t  DebuffDuration = 0;
    double   DebuffArmorMult = 1.0; // e.g. 0.45 for CRYO shred
    bool     CanAG = true;
    bool     CanAA = false;
    bool     AffectsAllies = false;
    bool     IsArcing = false;
    bool     SubjectToObstacles = false;
    bool     IsMindControl = false;
    bool     IsTemporal = false;
    bool     IsControlOnly = false;
};

struct SimUnitArchetype {
    const char* Name = "UNKNOWN";
    uint32_t    ArmorIdx = kArmorHeavy;
    double      MaxHp = 400.0;
    double      Cost = 800.0;
    double      SpeedLeptonsPerFrame = 18.0; // 0 for buildings/immobile
    double      StaticThreatDps = 40.0;
    uint8_t     Channel = ChannelBits::Direct;
    uint8_t     WeaponCount = 1;
    SimWeaponArchetype Weapons[2]{};
    bool        HasTurret = true;
    bool        IsBuilding = false;
    bool        IsSuicide = false;
    bool        IsMindControllable = true;
    bool        IsWarpable = true;
    bool        DamageSelf = false;
    bool        InfiniteMindControl = false;
    int16_t     MaxControlNodes = 0;
};

enum UnitKind : int {
    kUnitE2 = 0,       // Conscript (infantry)
    kUnitShock,        // Shock Trooper (anti-armor inf)
    kUnitPanther,      // Panther / MBT (high single-shot AP)
    kUnitMammoth,      // Mammoth / Heavy Tank (high HP + dual cannon + minor splash)
    kUnitArty,         // AOE Artillery (arcing, heavy splash, friendly fire)
    kUnitDemo,         // Suicide Demolition Truck (Tier 0 urgent threat)
    kUnitCryo,         // Cryocopter / Cryo Legionnaire (Channel C armor shred)
    kUnitMind,         // Mastermind (Channel M infinite MC w/ overload)
    kUnitCleg,         // Chrono Legionnaire (Channel T temporal erasure)
    kUnitRiot,         // Riot Trooper (dual-weapon garrison clearer)
    kUnitGarrisonBld,  // Enemy Garrisoned Building (armor = kArmorGarrison)
    kUnitCount
};

inline const SimUnitArchetype& GetArchetype(UnitKind kind) noexcept {
    static const SimUnitArchetype kDb[kUnitCount] = {
        // kUnitE2
        {
            "E2", kArmorInfantry, 125.0, 100.0, 14.0, 24.0, ChannelBits::Direct, 1,
            { { kWhSA, 16.0, 20, 0, 1280, 0, 1.0f, 0, ControlBits::None, 0, 1.0, true, false, false, false, false, false, false, false }, {} },
            true, false, false, true, true, false, false, 0
        },
        // kUnitShock
        {
            "SHOCK", kArmorInfantry, 280.0, 400.0, 13.0, 48.0, ChannelBits::Direct, 1,
            { { kWhShock, 85.0, 50, 0, 1408, 76, 0.5f, 0, ControlBits::None, 0, 1.0, true, false, false, false, false, false, false, false }, {} },
            true, false, false, true, true, false, false, 0
        },
        // kUnitPanther
        {
            "PANTHER", kArmorHeavy, 450.0, 900.0, 22.0, 95.0, ChannelBits::Direct, 1,
            { { kWhAP, 180.0, 55, 0, 1664, 64, 0.5f, 160, ControlBits::None, 0, 1.0, true, false, false, false, true, false, false, false }, {} },
            true, false, false, true, true, false, false, 0
        },
        // kUnitMammoth
        {
            "MAMM", kArmorHeavy, 950.0, 1750.0, 15.0, 145.0, ChannelBits::Direct, 1,
            { { kWhHeavyAP, 260.0, 58, 0, 1792, 110, 0.4f, 170, ControlBits::None, 0, 1.0, true, false, false, false, true, false, false, false }, {} },
            true, false, false, true, true, false, false, 0
        },
        // kUnitArty
        {
            "ARTY", kArmorLight, 320.0, 1200.0, 13.0, 115.0, ChannelBits::Direct, 1,
            { { kWhArtilleryHE, 240.0, 85, 512, 2560, 420, 0.25f, 95, ControlBits::None, 0, 1.0, true, false, true, true, true, false, false, false }, {} },
            false, false, false, true, true, true, false, 0
        },
        // kUnitDemo
        {
            "DEMO", kArmorLight, 300.0, 1500.0, 28.0, 220.0, ChannelBits::Direct, 1,
            { { kWhSuicideBomb, 650.0, 30, 0, 384, 512, 0.3f, 0, ControlBits::None, 0, 1.0, true, false, true, false, false, false, false, false }, {} },
            true, false, true, false, true, true, false, 0
        },
        // kUnitCryo
        {
            "CRYO", kArmorLight, 380.0, 1100.0, 20.0, 20.0, ChannelBits::Control, 1,
            { { kWhCryoShred, 5.0, 35, 0, 1792, 0, 1.0f, 0, static_cast<uint8_t>(ControlBits::ArmorShred | ControlBits::SpeedDown), 90, 0.50, true, false, false, false, false, false, false, true }, {} },
            true, false, false, true, true, false, false, 0
        },
        // kUnitMind
        {
            "MIND", kArmorLight, 500.0, 1750.0, 16.0, 90.0, ChannelBits::MindControl, 1,
            { { kWhMindControl, 1.0, 60, 0, 1920, 0, 1.0f, 0, ControlBits::MindControl, 0, 1.0, true, false, false, false, false, true, false, true }, {} },
            true, false, false, false, true, false, true, 3
        },
        // kUnitCleg
        {
            "CLEG", kArmorInfantry, 220.0, 1500.0, 16.0, 75.0, ChannelBits::Temporal, 1,
            { { kWhTemporal, 55.0, 20, 0, 1664, 0, 1.0f, 0, ControlBits::None, 0, 1.0, true, false, false, false, false, false, true, true }, {} },
            true, false, false, true, true, false, false, 0
        },
        // kUnitRiot
        {
            "RIOT", kArmorInfantry, 260.0, 450.0, 15.0, 42.0, ChannelBits::Direct, 2,
            {
                { kWhRiotGun,     45.0, 25, 0, 1408, 0, 1.0f, 0, ControlBits::None, 0, 1.0, true, false, false, false, false, false, false, false },
                { kWhRiotGrenade, 80.0, 45, 0, 1408, 128, 0.5f, 110, ControlBits::None, 0, 1.0, true, false, false, true, true, false, false, false }
            },
            true, false, false, true, true, false, false, 0
        },
        // kUnitGarrisonBld
        {
            "GARR_BLD", kArmorGarrison, 1200.0, 800.0, 0.0, 65.0, ChannelBits::Direct, 1,
            { { kWhSA, 48.0, 22, 0, 1664, 0, 1.0f, 0, ControlBits::None, 0, 1.0, true, false, false, false, false, false, false, false }, {} },
            true, true, false, false, false, false, false, 0
        }
    };
    return kDb[static_cast<int>(kind)];
}

inline ResolvedWeapon BuildResolvedWeapon(const SimWeaponArchetype& w, int8_t slotIdx) noexcept {
    ResolvedWeapon rw{};
    rw.Warhead = MakeWarheadHandle(w.WarheadId);
    rw.MinRange = w.MinRange;
    const int margin = (w.Range <= 384) ? (w.Range / 4) : solver_cfg::kDefaultRangeMarginLeptons;
    rw.EffMaxRange = (w.Range > margin) ? (w.Range - margin) : w.Range;
    rw.MinRangeSq = static_cast<int64_t>(rw.MinRange) * static_cast<int64_t>(rw.MinRange);
    rw.EffMaxRangeSq = static_cast<int64_t>(rw.EffMaxRange) * static_cast<int64_t>(rw.EffMaxRange);
    rw.SplashRadiusLeptons = w.SplashRadius;
    rw.SplashRadiusSq = static_cast<int64_t>(w.SplashRadius) * static_cast<int64_t>(w.SplashRadius);
    rw.PercentAtMax = w.PercentAtMax;
    rw.BaseVolleyDmg = w.Damage;
    rw.EffROF = (w.ROF > 0) ? static_cast<double>(w.ROF) : 15.0;
    rw.SlotIdx = slotIdx;
    rw.ControlMask = w.ControlMask;
    rw.CanAG = w.CanAG;
    rw.CanAA = w.CanAA;
    rw.OmniFire = false;
    rw.AffectsAllies = w.AffectsAllies;
    rw.HasRadiation = false;
    rw.IsAoe = (w.SplashRadius >= solver_cfg::kAoeMinRadiusLeptons);
    rw.IsLocomotor = false;
    rw.IsArcing = w.IsArcing;
    rw.SubjectToElevation = true;
    rw.SubjectToObstacles = w.SubjectToObstacles;
    rw.IsMindControl = w.IsMindControl;
    rw.IsTemporal = w.IsTemporal;
    rw.IsControlOnly = w.IsControlOnly;
    return rw;
}

inline void InitDefaultRulesRangeParams(RulesRangeParams& rp) noexcept {
    rp = RulesRangeParams{};
    rp.ElevationIncrement = 1;
    rp.ElevationIncrementBonus = 1.0;
    rp.ElevationBonusCap = 4.0;
    rp.MaxElevBonusLeptons = 1024;
    rp.OverloadSafeCount = 3;
    for (int lvl = 0; lvl < solver_cfg::kElevLutSize; ++lvl) {
        int64_t bonus = 0;
        if (lvl > 0) {
            const int capped = (lvl < 4) ? lvl : 4;
            bonus = static_cast<int64_t>(capped) << 8;
        }
        rp.ElevBonusArcing[lvl] = static_cast<int32_t>(bonus);
        const int64_t h = static_cast<int64_t>(lvl) * solver_cfg::kLevelLeptonHeight;
        rp.ElevBonusDirect[lvl] = (lvl > 0)
            ? static_cast<int32_t>(std::sqrt(static_cast<double>(bonus * bonus + h * h)))
            : 0;
    }
}

} // namespace sfc::sim
