#pragma once

#include "sim_real_arena.h"
#include "wave_physics.h"

#include "solver/damage_matrix_cache.h"
#include "solver/solver_context.h"

#include <cmath>
#include <cstdint>

namespace sfc::sim {

constexpr int kRealMaxUnits = solver_cfg::kMaxAllies + solver_cfg::kMaxEnemies;
constexpr int kRealMaxBullets = 1536;
constexpr int kRealMaxFrames = 4500; // 150 seconds at 30 FPS
constexpr int kRealSolveInterval = 4;

struct RealSimUnit {
    uint32_t           SourceId = 0; // external ID, distinct from the solver's dense index
    int                Squad = -1;
    int                AimDelay = 0;
    uint32_t           Launches = 0;
    uint32_t           DelayDraws = 0;
    int                Charge = 0;
    int                Attacker = -1;
    bool               Moving = false;
    int                TurnSign = 0;
    double             LastDX = 0, LastDY = 0;
    bool               Approaching = true;
    int                WayX = -1;
    int                WayY = -1;
    uint32_t           UniqueId = 0;
    const RealUnitDef* Def = nullptr;
    int                Team = 0; // 0 = Blue, 1 = Red
    int                OriginalTeam = 0;
    double             X = 0.0;
    double             Y = 0.0;
    int8_t             CellLevel = 0;
    double             Hp = 100.0;
    double             MaxHp = 100.0;
    int                Rearm = 0;
    int                BurstIndex = 0;
    int8_t             BurstWpnIdx = 0;
    int                Ammo = -1;
    int                ReloadTimer = 0;
    int                TargetIdx = -1;
    int8_t             TargetWpnIdx = 0;
    int                MasterUnitIdx = -1;
    int                ControlledCount = 0;

    // Live Ares debuff / control states
    int                EmpFrames = 0;
    int                DisableWeaponFrames = 0;
    int                AttachEffectFrames = 0;
    double             ArmorMult = 1.0;
    double             FirepowerMult = 1.0;
    double             SpeedMult = 1.0;
    int                BeamTarget = -1;
    int                BeamHead = -1; // incoming primary
    int                BeamNext = -1; // next outgoing helper on the same target
    int8_t             BeamSlot = -1;
    int                WarpRemaining = 0;
    bool               BeingWarped = false;
    bool               Alive = false;
};

struct RealSimBullet {
    wave::Flight         Path{};
    int                  Created = -1;
    uint32_t             SplitKey = 0;
    bool                 Fragment = false;
    int                  Team = 0;
    int                  ShooterIdx = -1;
    int                  TargetIdx = -1;
    const RealWeaponDef* Wpn = nullptr;
    double               ShotDamage = 0.0;
    int                  FramesLeft = 0;
    bool                 Active = false;
};

struct RealCliffWall {
    bool   Enabled = false;
    double X = 0.0;
    double YMin = 0.0;
    double YMax = 0.0;
};

struct SquadOrder {
    int Side = 0;
    int Id = 0;
    int Start = 0;
    int Target = -1;
};

struct RealArenaWorld {
    bool             Scripted = false;
    bool             NearestWave = false;
    bool UsesWaveTiming() const noexcept { return Scripted || NearestWave; }
    bool             FlightModel = false;
    bool             Routing = false;
    bool             RestartReload = false;
    bool             Split = false;
    bool             CountryArmor = false;
    bool             Cadence = false;
    bool             Staged = false;
    bool             Chain = false;
    bool             Retaliate = false;
    bool             TraceDamage = false;
    int              Frame = 0;
    double           Radiation = 0;
    double           RadExcess = 0;
    uint32_t         Seed = 0;
    struct {
        int Launched = 0;
        int Resolved = 0;
        int PrimaryHit = 0;
        int Lost = 0;
        int Harmful = 0;
        int Detours = 0;
        int Waits = 0;
        double Effective = 0.0;
        double Excess = 0.0;
        double Applied = 0.0;
        double Delayed = 0.0;
    } Stats{};
    bool             Overflow = false;
    SquadOrder       Squads[kRealMaxUnits]{};
    int              SquadCount = 0;
    RulesMoDb*       Db = nullptr;
    RealSimUnit      Units[kRealMaxUnits]{};
    int              UnitCount = 0;
    RealSimBullet    Bullets[kRealMaxBullets]{};
    RealCliffWall    Cliff{};
    SolverContext    Ctx{};
    uint32_t         RngState = 1337u;
    int              ControlledTeam = 0; // 0 = Blue, 1 = Red

    // Telemetry for ControlledTeam
    double   OwnTotalDmg = 0.0;
    double   OwnOverkillDmg = 0.0;
    double   OwnFfDmg = 0.0;
    uint64_t OwnRetargets = 0;
    uint64_t OwnCeaseFires = 0;
    uint64_t OwnLosChecks = 0;
    uint64_t OwnLosBlocked = 0;
    uint64_t OwnLosMemoSkips = 0;
    uint64_t SolveCycles = 0;
    double   TotalSolveUs = 0.0;

    uint32_t NextRand() noexcept {
        uint32_t x = RngState;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        RngState = x;
        return x;
    }

    double RandUnit() noexcept {
        return static_cast<double>(NextRand() & 0xFFFFu) / 65535.0;
    }

    int AddUnit(int team, const char* unitId, double x, double y, int8_t cellLevel = 0) noexcept {
        if (UnitCount >= kRealMaxUnits || !Db) return -1;
        const RealUnitDef* def = Db->ResolveUnit(unitId);
        if (!def) return -1;
        const int idx = UnitCount++;
        RealSimUnit& u = Units[idx];
        u = RealSimUnit{};
        u.UniqueId = static_cast<uint32_t>(2000 + idx);
        u.Def = def;
        u.Team = team;
        u.OriginalTeam = team;
        u.X = x;
        u.Y = y;
        u.CellLevel = def->IsInAir ? static_cast<int8_t>(0) : cellLevel;
        u.MaxHp = def->MaxHp;
        u.Hp = def->MaxHp;
        u.Ammo = def->MaxAmmo;
        u.ReloadTimer = 0;
        u.WarpRemaining = static_cast<int>(def->MaxHp * 10.0);
        u.Alive = true;
        return idx;
    }
};

inline double Dist2D(double x0, double y0, double x1, double y1) noexcept {
    const double dx = x1 - x0;
    const double dy = y1 - y0;
    return std::sqrt(dx * dx + dy * dy);
}

inline bool SegmentHitsCliff(const RealCliffWall& c, double x0, double y0, double x1, double y1) noexcept {
    if (!c.Enabled) return false;
    if ((x0 < c.X && x1 < c.X) || (x0 > c.X && x1 > c.X)) return false;
    const double dx = x1 - x0;
    if (std::fabs(dx) < 1e-6) return false;
    const double t = (c.X - x0) / dx;
    if (t < 0.0 || t > 1.0) return false;
    const double yHit = y0 + t * (y1 - y0);
    return (yHit >= c.YMin && yHit <= c.YMax);
}

inline CachedVerses QueryVersesFull(uint32_t whId, uint32_t armorIdx) noexcept {
    return DamageMatrixCache::Query(MakeWarheadHandle(whId), armorIdx);
}

// Shared static arena instance (avoids placing a full arena on the 32-bit stack).
RealArenaWorld& GetRealArenaWorld() noexcept;
void ResetRealArena(RulesMoDb& db, uint32_t seed, int ownTeam) noexcept;

void RunRealSmartFireV2ForTeam(RealArenaWorld& w, int team, int frame) noexcept;

// Combat & weapon resolution (sim/arena/arena_combat.cpp)
int PickRealWeaponIndex(const RealSimUnit& shooter, const RealSimUnit& target) noexcept;
void ReleaseMcVictims(RealArenaWorld& w, int masterIdx) noexcept;
void KillRealUnit(RealArenaWorld& w, int idx) noexcept;
void ApplyDebuffsToUnit(RealSimUnit& v, const RealWeaponDef& wp, double verses) noexcept;
hit::Target RealDefense(const RealArenaWorld& w, const RealSimUnit& u, int sourceTeam) noexcept;
void AdvanceBeams(RealArenaWorld& w) noexcept;
void ApplyRealDamage(
    RealArenaWorld& w,
    int attackerTeam,
    int victimIdx,
    uint32_t whId,
    double rawDmg,
    const RealWeaponDef* debuffSource = nullptr,
    int shooterIdx = -1,
    int distance = 0, int height = hit::UnknownHeight) noexcept;
void DetonateRealPayload(
    RealArenaWorld& w,
    int attackerTeam,
    int shooterIdx,
    int centerIdx,
    const RealWeaponDef& wp,
    double shotDmg,
    const wave::Flight* impact = nullptr, int releaseHeight = hit::UnknownHeight) noexcept;
void ReleaseFragments(RealArenaWorld& w, const RealSimBullet& carrier) noexcept;
void FireShrapnel(RealArenaWorld& w, int shooterIdx, int targetIdx, const RealWeaponDef& child) noexcept;
void AdvanceCharge(RealSimUnit& u) noexcept;
const RealWeaponDef& ActiveWeapon(
    const RealArenaWorld& w,
    const RealSimUnit& u,
    const RealSimUnit& target,
    int slot) noexcept;
void AnswerAttack(RealArenaWorld& w, RealSimUnit& u) noexcept;
int ShotDelay(const RealArenaWorld& w, RealSimUnit& u, const RealWeaponDef& wp, int burstSlot) noexcept;
void FireRealWeapon(RealArenaWorld& w, int shooterIdx, int targetIdx, int8_t wpnIdx) noexcept;

// Movement, squad orders & local ground traffic (sim/arena/arena_movement.cpp)
struct GroundTraffic {
    static constexpr int Dim = 64;
    static constexpr int Cell = 512;
    int Head[Dim * Dim];
    int Next[kRealMaxUnits];
    double X[kRealMaxUnits], Y[kRealMaxUnits], Radius[kRealMaxUnits];

    static int Bucket(int x, int y) noexcept {
        return (y & (Dim - 1)) * Dim + (x & (Dim - 1));
    }

    void Build(const RealArenaWorld& w) noexcept;
    void Step(RealArenaWorld& w, int i, double nx, double ny, double step) const noexcept;
};

void RunRealVanillaAI(RealArenaWorld& w, int team) noexcept;
void RunSquadOrders(RealArenaWorld& w, int frame) noexcept;
double ApproachSpeed(const RealSimUnit& u) noexcept;
void SeparateGroundUnits(RealArenaWorld& w) noexcept;
int ResolveMoveGoal(const RealArenaWorld& w, RealSimUnit& u) noexcept;

} // namespace sfc::sim
