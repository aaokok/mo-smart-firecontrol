#pragma once

#include "offline_ares_stub.h"
#include "solver/solver_context.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sfc::sim {

struct RealWeaponDef {
    hit::Warhead Impact{};
    int         SubRounds = 1; // divisor for the legacy static threat/unsplit proxy
    SplitPattern Split{};
    bool SpacedBurst = false;
    bool Promoted = false;
    std::string Id;
    std::string WarheadName;
    uint32_t    WarheadId = 0u;
    double      Damage = 0.0;             // Base per-shot damage
    int32_t     Burst = 1;
    int32_t     BurstDelays[4] = { 4, 4, 4, 4 }; // YR BurstDelay0..3 (default 4f)
    bool        ExplicitDelay[4]{};
    double      VolleyDamage = 0.0;       // Damage * Burst
    int32_t     ROF = 30;                 // Frames between bursts
    double      EffROF = 30.0;            // Including burst inter-shot delay
    int32_t     MinRangeLeptons = 0;
    int32_t     RangeLeptons = 1280;
    int32_t     SplashRadiusLeptons = 0;  // CellSpread * 256
    float       PercentAtMax = 1.0f;
    int32_t     RadLevel = 0;
    int32_t     ProjectileSpeed = 0;      // 0 = instant hitscan; >0 = leptons/frame
    int32_t     FlightSpeed = 0;          // Physical wave mode, Inviso is independent of Speed
    int32_t     Acceleration = 0;
    bool        Guided = false;
    // Optional one-level split. Damage/Warhead above remain the solver's
    // compact payload estimate, not the physical damage of the carrier.
    std::shared_ptr<const RealWeaponDef> Carrier; // physical parent at the release point
    std::shared_ptr<const RealWeaponDef> Fragment;
    std::shared_ptr<const RealWeaponDef> Shrapnel; // single instantaneous secondary hit
    int32_t     Cluster = 0;
    int32_t     SplitRange = 0;
    int32_t     SplitRadius = 0;
    double      ScatterMin = -1.0;        // negative selects the global fallback
    double      ScatterMax = -1.0;
    uint8_t     ControlMask = ControlBits::None;

    // Live debuff / special effects (including Airburst/Shrapnel chain propagation)
    int32_t     EmpDuration = 0;
    int32_t     EmpCap = -1;
    int32_t     DisableWeaponsDuration = 0;
    int32_t     AttachEffectDuration = 0;
    bool        AttachEffectCumulative = false;
    double      AttachEffectArmorMult = 1.0;
    double      AttachEffectFirepowerMult = 1.0;
    double      AttachEffectSpeedMult = 1.0;
    double      AttachEffectRofMult = 1.0;

    bool        CanAG = true;
    bool        WaterOnly = false;
    bool        PassiveGround = true;    // Scripted acquisition, separate from explicit targeting
    bool        CanAA = false;
    bool        OmniFire = false;
    bool        AffectsAllies = true;
    bool        AffectsEnemies = true;
    bool        IsArcing = false;
    bool        IsInaccurate = false;
    bool        FlakScatter = false;
    bool        SubjectToElevation = true;
    bool        SubjectToObstacles = false;
    bool        IsMindControl = false;
    bool        IsTemporal = false;
    double      TemporalHealthFactor = 0.0;
    bool        IsControlOnly = false;
    bool        IsSuicide = false;
};

struct GroundWeaponStage {
    int End = 0;
    RealWeaponDef Weapon;
};

struct RealUnitDef {
    uint32_t TypeKey = 0;
    uint16_t DefenseFlags = 0;
    hit::Category DamageKind = hit::Category::Vehicle;
    int AirHeight = 0;
    bool TypeImmune = false;
    std::string Id;
    std::string Name;
    std::string ArmorName;
    uint32_t    ArmorIdx = 0u;
    double      MaxHp = 100.0;
    double      Cost = 200.0;
    double      SpeedLeptonsPerFrame = 0.0;
    double      JumpjetSpeed = 0.0;
    bool        IsInfantry = false;
    bool        InfantryType = false;   // InfantryTypes membership, independent of AI Category
    double      WaveArmor = 1.0;        // Both benchmark slots use Countries[0]
    int         LeadershipRating = 0;
    int         SightLeptons = 0;
    double      StaticThreatDps = 0.0;
    int32_t     TurnRateROT = 8;
    int32_t     MaxAmmo = -1;            // -1 = unlimited; >0 = real MO Ammo count (e.g. CHRTNK=1, TTNK=2, SEITAAD=1)
    int32_t     ReloadAmount = 1;
    int32_t     ReloadFrames = 0;        // Reload / EmptyReload frames when Ammo > 0
    int8_t      NoAmmoWeapon = -1;       // Ares NoAmmoWeapon (-1 = none; 0/1 = fallback slot when Ammo <= NoAmmoAmount)
    int32_t     NoAmmoAmount = 0;        // Ares NoAmmoAmount (default 0)
    uint8_t     Channel = ChannelBits::Direct;
    uint8_t     SlotChannel[2]{};        // Per-slot ChannelBits (e.g. SEITAAD/CBRIS Control + Direct)
    uint8_t     NavalTargeting = 0u;
    uint8_t     WeaponCount = 0u;
    RealWeaponDef Weapons[2]{};
    std::vector<GroundWeaponStage> GroundCycle;
    int         RateUp = 1, RateDown = 1;

    bool        HasTurret = true;
    bool        IsTurretlessSlowTurn = false;
    bool        IsBuilding = false;
    bool        IsAircraft = false;
    bool        IsInAir = false;
    bool        IsSuicide = false;
    bool        IsMindControllable = true;
    bool        IsWarpable = true;
    bool        DamageSelf = false;
    bool        InfiniteMindControl = false;
    bool        HasEmpEffect = false;
    bool        IsGattling = false;
    int16_t     MaxControlNodes = 0;
};

struct RulesLoadStats {
    bool        Loaded = false;
    std::string SourcePath;
    int         TotalSections = 0;
    int         ArmorCount = 0;
    int         WarheadCount = 0;
    int         SelfTestPassed = 0;
    int         SelfTestTotal = 0;
    double      LoadTimeMs = 0.0;
};

class RulesMoDb {
public:
    static constexpr const char* kDefaultMoRulesPath = "d:\\心灵终结\\_MO_Mod_Backup\\rulesmo.ini.orig";

    bool LoadFromIni(const char* iniPath) noexcept;
    void ApplyToOfflineStub() const noexcept;

    bool IsLoaded() const noexcept { return m_stats.Loaded; }
    const RulesLoadStats& Stats() const noexcept { return m_stats; }
    const RulesRangeParams& RangeParams() const noexcept { return m_rangeParams; }
    double Gravity() const noexcept { return m_gravity; }
    int MinDamage() const noexcept { return m_minDamage; }
    int MaxDamage() const noexcept { return m_maxDamage; }
    bool TeamRetaliate() const noexcept { return m_teamRetaliate; }

    int FindArmorIndex(const char* armorName) const noexcept;
    uint32_t FindWarheadId(const char* whName) const noexcept;
    const RealUnitDef* ResolveUnit(const char* unitId) noexcept;
    void DumpUnitSummary(const char* unitId) noexcept;
    void PrintLoadSummary() const noexcept;

private:
    struct Impl;
    Impl* m_impl = nullptr;
    RulesLoadStats m_stats{};
    RulesRangeParams m_rangeParams{};
    double m_gravity = 6.0;
    int m_minDamage = 1;
    int m_maxDamage = 1000;
    bool m_teamRetaliate = false;

public:
    RulesMoDb() noexcept = default;
    ~RulesMoDb() noexcept;
    RulesMoDb(const RulesMoDb&) = delete;
    RulesMoDb& operator=(const RulesMoDb&) = delete;
};

ResolvedWeapon BuildResolvedWeaponFromReal(const RealWeaponDef& w, int8_t slotIdx) noexcept;

} // namespace sfc::sim
