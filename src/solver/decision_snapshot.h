#pragma once

#include "solver/damage_matrix_cache.h"
#include "solver/solver_context.h"
#include "solver/solver_pipeline.h"

#include <cstdio>
#include <cstring>
#include <cstdint>

namespace sfc {

// ============================================================================
// Decision Snapshot Recorder & JSON v6 Serializer (Zero Exceptions, Zero YRpp)
// Shared between SmartFireControl.dll (F9 hotkey dry-run export, ZERO new hooks)
// and sfc_sim.exe (offline replay & round-trip self-verification).
// ============================================================================

struct SnapshotWarheadEntry {
    WarheadTypeClass* Ptr = nullptr;
    uint32_t          Id = 0; // 1-based snapshot warhead ID
    char              Name[40]{};
};

struct SnapshotVersesEntry {
    uint32_t WhId = 0;
    uint32_t ArmorIdx = 0;
    double   Verses = 0.0;
    bool     Fallback = false;
    bool     PA = false;
    bool     FF = false;
    bool     Ret = false;
};

struct SnapshotProbeEntry {
    int16_t FriendIdx = -1;
    int16_t EnemyIdx = -1;
    int8_t  NativeSlot = -2;   // -2 = not probed, -1 = actual negative result
    int8_t  FireErr = -2;      // -2 = not probed, -1 = FireError::NONE
    int8_t  CloseEnough = -1;  // -1 = not probed, 0 = false, 1 = true
    int8_t  SpecialGate = -1;  // -1 = not probed, 0 = false, 1 = true
};

struct SnapshotDecisionEntry {
    int8_t  Action = 0;     // 0 = Keep/NoOp, 1 = Assign, 2 = CeaseFire
    int16_t EnemyIdx = -1;
    int8_t  WeaponIdx = -1;
};

// Large POD workspace: ALWAYS declare as static / global, NEVER on stack!
struct SnapshotBuffer {
    static constexpr int kMaxWarheads = 256;
    static constexpr int kMaxVerses   = 4096;
    static constexpr int kMaxProbes   = 1024;
    static constexpr int kMaxArmors   = 256;

    int  Frame = 0;
    int  MaxOrdersPerFrame = 64;
    uint32_t StaggerSeed = UINT32_MAX;
    int LiveMode = -1; // -1 for synthetic snapshots
    int SolveMode = -1;
    bool Truncated = false;
    char Trigger[48]{};
    char RulesLabel[64]{};

    // Pre-Step-3 snapshot copy so RunSolveAndDispatch mutations (AllocHp / CurTargetLosBlocked) don't alter inputs
    int16_t SelfAllyIdx[solver_cfg::kMaxFriends]{};
    bool    InAutoCooldown[solver_cfg::kMaxFriends]{};
    bool    PreCurTargetLosBlocked[solver_cfg::kMaxFriends]{};

    char EnemyNames[solver_cfg::kMaxEnemies][32]{};
    char FriendNames[solver_cfg::kMaxFriends][32]{};

    SnapshotWarheadEntry Warheads[kMaxWarheads]{};
    int WarheadCount = 0;

    SnapshotVersesEntry Verses[kMaxVerses]{};
    int VersesCount = 0;

    SnapshotProbeEntry Probes[kMaxProbes]{};
    int ProbeCount = 0;

    SnapshotDecisionEntry Decisions[solver_cfg::kMaxFriends]{};
    SolveCycleTelemetry   Telemetry{};

    void Reset() noexcept {
        Frame = 0;
        MaxOrdersPerFrame = 64;
        StaggerSeed = UINT32_MAX;
        LiveMode = SolveMode = -1;
        Truncated = false;
        Trigger[0] = '\0';
        RulesLabel[0] = '\0';
        WarheadCount = 0;
        VersesCount = 0;
        ProbeCount = 0;
        Telemetry = SolveCycleTelemetry{};
        for (int i = 0; i < solver_cfg::kMaxFriends; ++i) {
            SelfAllyIdx[i] = -1;
            InAutoCooldown[i] = false;
            PreCurTargetLosBlocked[i] = false;
            FriendNames[i][0] = '\0';
            Decisions[i] = SnapshotDecisionEntry{};
        }
        for (int i = 0; i < solver_cfg::kMaxEnemies; ++i) {
            EnemyNames[i][0] = '\0';
        }
    }

    uint32_t RegisterWarhead(WarheadTypeClass* pWh, const char* name) noexcept {
        if (!pWh) {
            return 0u;
        }
        for (int i = 0; i < WarheadCount; ++i) {
            if (Warheads[i].Ptr == pWh) {
                return Warheads[i].Id;
            }
        }
        if (WarheadCount >= kMaxWarheads) {
            Truncated = true;
            return 0u;
        }
        SnapshotWarheadEntry& e = Warheads[WarheadCount];
        e.Ptr = pWh;
        e.Id = static_cast<uint32_t>(WarheadCount + 1);
        if (name && name[0]) {
            std::strncpy(e.Name, name, sizeof(e.Name) - 1);
            e.Name[sizeof(e.Name) - 1] = '\0';
        } else {
            std::snprintf(e.Name, sizeof(e.Name), "WH_%u", e.Id);
        }
        ++WarheadCount;
        return e.Id;
    }

    uint32_t FindWarheadId(WarheadTypeClass* pWh) const noexcept {
        if (!pWh) return 0u;
        for (int i = 0; i < WarheadCount; ++i) {
            if (Warheads[i].Ptr == pWh) return Warheads[i].Id;
        }
        return 0u;
    }

    // Collect every (warhead, armor) Verses ground truth touched by enemies or allies in this frame
    void CollectVersesTable(const SolverContext& ctx) noexcept {
        uint32_t uniqueArmors[kMaxArmors]{};
        int armorCount = 0;
        auto addArmor = [&](uint32_t arm) {
            for (int i = 0; i < armorCount; ++i) {
                if (uniqueArmors[i] == arm) return;
            }
            if (armorCount < kMaxArmors) {
                uniqueArmors[armorCount++] = arm;
            } else {
                Truncated = true;
            }
        };
        for (int i = 0; i < ctx.EnemyCount; ++i) {
            addArmor(ctx.Enemies[i].ArmorIdx);
        }
        for (int i = 0; i < ctx.AllyCount; ++i) {
            addArmor(ctx.Allies[i].ArmorIdx);
        }

        VersesCount = 0;
        for (int wi = 0; wi < WarheadCount; ++wi) {
            WarheadTypeClass* pWh = Warheads[wi].Ptr;
            const uint32_t whId = Warheads[wi].Id;
            for (int ai = 0; ai < armorCount; ++ai) {
                if (VersesCount >= kMaxVerses) {
                    Truncated = true;
                    return;
                }
                const uint32_t armIdx = uniqueArmors[ai];
                const CachedVerses cv = DamageMatrixCache::Query(pWh, armIdx);
                if (!cv.Valid) {
                    continue;
                }
                SnapshotVersesEntry& ve = Verses[VersesCount++];
                ve.WhId = whId;
                ve.ArmorIdx = armIdx;
                ve.Verses = cv.Verses;
                ve.Fallback = cv.Fallback;
                ve.PA = cv.PassiveAcquire;
                ve.FF = cv.ForceFire;
                ve.Ret = cv.Retaliate;
            }
        }
    }

    SnapshotProbeEntry* FindOrAddProbe(int16_t fi, int16_t ei) noexcept {
        for (int i = 0; i < ProbeCount; ++i) {
            if (Probes[i].FriendIdx == fi && Probes[i].EnemyIdx == ei) {
                return &Probes[i];
            }
        }
        if (ProbeCount >= kMaxProbes) {
            Truncated = true;
            return nullptr;
        }
        SnapshotProbeEntry& p = Probes[ProbeCount++];
        p = SnapshotProbeEntry{};
        p.FriendIdx = fi;
        p.EnemyIdx = ei;
        return &p;
    }

    static int16_t FindFriendIdxByUid(const SolverContext& ctx, uint32_t uid) noexcept {
        for (int i = 0; i < ctx.FriendCount; ++i) {
            if (ctx.Friends[i].UniqueId == uid) return static_cast<int16_t>(i);
        }
        return -1;
    }

    static int16_t FindEnemyIdxByUid(const SolverContext& ctx, uint32_t uid) noexcept {
        for (int i = 0; i < ctx.EnemyCount; ++i) {
            if (ctx.Enemies[i].UniqueId == uid) return static_cast<int16_t>(i);
        }
        return -1;
    }
};

// Dry-run recording wrapper around any EngineOps (LiveEngineOps or SimEngineOps).
// Calls read-only engine queries (SelectWeapon / GetFireError / IsCloseEnough / VerifySpecialGate),
// records their exact outputs + decisions, and NEVER issues AssignTarget/CeaseFire to the game!
template <typename InnerOps>
struct RecordingDryRunOps {
    const SolverContext* Ctx = nullptr;
    SnapshotBuffer*      Buf = nullptr;
    InnerOps             Inner{};

    int SelectWeapon(const FriendSnap& f, const EnemySnap& e) const noexcept {
        const int slot = Inner.SelectWeapon(f, e);
        const int16_t fi = SnapshotBuffer::FindFriendIdxByUid(*Ctx, f.UniqueId);
        const int16_t ei = SnapshotBuffer::FindEnemyIdxByUid(*Ctx, e.UniqueId);
        if (fi >= 0 && ei >= 0) {
            if (auto* p = Buf->FindOrAddProbe(fi, ei)) {
                p->NativeSlot = static_cast<int8_t>(slot);
            }
        }
        return slot;
    }

    FireError GetFireError(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        const FireError fe = Inner.GetFireError(f, e, nativeSlot);
        const int16_t fi = SnapshotBuffer::FindFriendIdxByUid(*Ctx, f.UniqueId);
        const int16_t ei = SnapshotBuffer::FindEnemyIdxByUid(*Ctx, e.UniqueId);
        if (fi >= 0 && ei >= 0) {
            if (auto* p = Buf->FindOrAddProbe(fi, ei)) {
                p->NativeSlot = static_cast<int8_t>(nativeSlot);
                p->FireErr = static_cast<int8_t>(fe);
            }
        }
        return fe;
    }

    bool IsCloseEnough(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        const bool ok = Inner.IsCloseEnough(f, e, nativeSlot);
        const int16_t fi = SnapshotBuffer::FindFriendIdxByUid(*Ctx, f.UniqueId);
        const int16_t ei = SnapshotBuffer::FindEnemyIdxByUid(*Ctx, e.UniqueId);
        if (fi >= 0 && ei >= 0) {
            if (auto* p = Buf->FindOrAddProbe(fi, ei)) {
                p->CloseEnough = ok ? 1 : 0;
            }
        }
        return ok;
    }

    bool VerifySpecialGate(const FriendSnap& f, const EnemySnap& e) const noexcept {
        const bool ok = Inner.VerifySpecialGate(f, e);
        const int16_t fi = SnapshotBuffer::FindFriendIdxByUid(*Ctx, f.UniqueId);
        const int16_t ei = SnapshotBuffer::FindEnemyIdxByUid(*Ctx, e.UniqueId);
        if (fi >= 0 && ei >= 0) {
            if (auto* p = Buf->FindOrAddProbe(fi, ei)) {
                p->SpecialGate = ok ? 1 : 0;
            }
        }
        return ok;
    }

    bool AssignTarget(const FriendSnap& f, const EnemySnap& /*e*/, int enemyIdx, int8_t weaponIdx) const noexcept {
        const int16_t fi = SnapshotBuffer::FindFriendIdxByUid(*Ctx, f.UniqueId);
        if (fi >= 0) {
            Buf->Decisions[fi].Action = 1;
            Buf->Decisions[fi].EnemyIdx = static_cast<int16_t>(enemyIdx);
            Buf->Decisions[fi].WeaponIdx = weaponIdx;
        }
        return true; // Dry-run succeeds so RunSolveAndDispatch deducts AllocHp identically to live run
    }

    void CeaseFire(const FriendSnap& f) const noexcept {
        const int16_t fi = SnapshotBuffer::FindFriendIdxByUid(*Ctx, f.UniqueId);
        if (fi >= 0) {
            Buf->Decisions[fi].Action = 2;
            Buf->Decisions[fi].EnemyIdx = -1;
            Buf->Decisions[fi].WeaponIdx = -1;
        }
    }
};

inline void WriteJsonEscapedString(FILE* fp, const char* s) noexcept {
    std::fputc('"', fp);
    if (s) {
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
            if (*p == '"' || *p == '\\') {
                std::fputc('\\', fp);
                std::fputc(static_cast<int>(*p), fp);
            } else if (*p >= 32 && *p < 127) {
                std::fputc(static_cast<int>(*p), fp);
            } else {
                std::fputc('_', fp);
            }
        }
    }
    std::fputc('"', fp);
}

inline bool WriteDecisionSnapshotJson(FILE* fp, const SolverContext& ctx, const SnapshotBuffer& buf) noexcept {
    if (!fp) return false;
    const RulesRangeParams& rp = ctx.RangeParams;
    const uint32_t radWhId = buf.FindWarheadId(rp.RadSiteWarhead);

    std::fprintf(fp, "{\n");
    std::fprintf(fp, "  \"version\": 6, \"dry_run\": 1, \"truncated\": %d,\n", buf.Truncated ? 1 : 0);
    std::fprintf(fp, "  \"live_mode\": %d, \"solve_mode\": %d, \"stagger_seed\": %u,\n",
                 buf.LiveMode, buf.SolveMode, buf.StaggerSeed);
    std::fprintf(fp, "  \"frame\": %d,\n", buf.Frame);
    std::fprintf(fp, "  \"max_orders\": %d,\n", buf.MaxOrdersPerFrame);
    std::fprintf(fp, "  \"trigger\": "); WriteJsonEscapedString(fp, buf.Trigger); std::fprintf(fp, ",\n");
    std::fprintf(fp, "  \"rules_label\": "); WriteJsonEscapedString(fp, buf.RulesLabel); std::fprintf(fp, ",\n");
    std::fprintf(fp, "  \"max_bldg_range_bonus\": %d,\n", ctx.MaxBuildingRangeBonus);
    std::fprintf(fp, "  \"lowest_ground_z\": %d,\n", ctx.LowestGroundZ);

    std::fprintf(fp, "  \"range_params\": {\n");
    std::fprintf(fp, "    \"elev_inc\": %d, \"elev_bonus\": %.17g, \"elev_cap\": %.17g, \"max_elev_bonus\": %d,\n",
                 rp.ElevationIncrement, rp.ElevationIncrementBonus, rp.ElevationBonusCap, rp.MaxElevBonusLeptons);
    auto writeLut = [&](const char* name, const auto& lut) {
        std::fprintf(fp, "    \"%s\": [", name);
        for (int i = 0; i < solver_cfg::kElevLutSize; ++i) {
            std::fprintf(fp, "%s%d", i ? "," : "", lut[i]);
        }
        std::fprintf(fp, "],\n");
    };
    writeLut("elev_direct", rp.ElevBonusDirect);
    writeLut("elev_arcing", rp.ElevBonusArcing);
    std::fprintf(fp, "    \"bunker_bonus\": %d, \"open_topped_bonus\": %d, \"open_topped_mult\": %.17g, \"overload_safe\": %d, \"b_scat\": %d, \"rad_wh_id\": %u, \"rad_factor\": %.17g, \"max_damage\": %d\n",
                 rp.BunkerRangeBonusLeptons, rp.OpenToppedRangeBonusLeptons,
                 static_cast<double>(rp.OpenToppedDamageMult), rp.OverloadSafeCount,
                 rp.BallisticScatterLeptons, radWhId, rp.RadLevelFactor, rp.MaxDamage);
    std::fprintf(fp, "  },\n");

    // Warheads
    std::fprintf(fp, "  \"warheads\": [\n");
    for (int i = 0; i < buf.WarheadCount; ++i) {
        std::fprintf(fp, "    {\"id\": %u, \"name\": ", buf.Warheads[i].Id);
        WriteJsonEscapedString(fp, buf.Warheads[i].Name);
        std::fprintf(fp, "}%s\n", (i + 1 < buf.WarheadCount) ? "," : "");
    }
    std::fprintf(fp, "  ],\n");

    // Verses ground truth
    std::fprintf(fp, "  \"verses\": [\n");
    for (int i = 0; i < buf.VersesCount; ++i) {
        const auto& v = buf.Verses[i];
        std::fprintf(fp, "    {\"wh\": %u, \"arm\": %u, \"v\": %.17g, \"pa\": %d, \"ff\": %d, \"ret\": %d, \"fallback\": %d}%s\n",
                     v.WhId, v.ArmorIdx, static_cast<double>(v.Verses),
                     v.PA ? 1 : 0, v.FF ? 1 : 0, v.Ret ? 1 : 0, v.Fallback ? 1 : 0,
                     (i + 1 < buf.VersesCount) ? "," : "");
    }
    std::fprintf(fp, "  ],\n");

    // Enemies
    std::fprintf(fp, "  \"enemies\": [\n");
    for (int i = 0; i < ctx.EnemyCount; ++i) {
        const EnemySnap& e = ctx.Enemies[i];
        std::fprintf(fp, "    {\"idx\": %d, \"name\": ", i);
        WriteJsonEscapedString(fp, buf.EnemyNames[i]);
        std::fprintf(fp,
            ", \"uid\": %u, \"x\": %d, \"y\": %d, \"z\": %d, \"arm\": %u, \"lvl\": %d, "
            "\"armor_base\": %.17g, \"stronger\": %.17g, \"immunity\": %u, \"type_immune\": %u, \"aircraft\": %d, "
            "\"current_hp\": %d, \"strength\": %d, \"damage_kind\": %u, \"blast_height\": %d, \"house\": %d, "
            "\"arm_m\": %.17g, \"hp\": %.17g, \"inc\": %.17g, \"cost\": %.17g, \"threat\": %.17g, "
            "\"bldg_rng\": %d, \"warp\": %d, \"hpr\": %.17g, \"master\": %d, \"carrier\": %d, "
            "\"ctrl\": %u, \"air\": %d, \"water\": %d, \"bldg\": %d, \"host\": %d, \"armed\": %d, "
            "\"sui\": %d, \"msl\": %d, \"org\": %d, \"unnat\": %d, \"uw\": %d, \"hov\": %d, "
            "\"mc\": %d, \"warpable\": %d, \"warping\": %d}%s\n",
            e.UniqueId, e.Coord.X, e.Coord.Y, e.Coord.Z, e.ArmorIdx, static_cast<int>(e.CellLevel),
            e.Defense.Armor, e.Defense.Stronger, static_cast<unsigned>(e.Defense.Flags), e.Defense.ImmuneSourceType, int(e.IsAircraft),
            e.Defense.HP, e.Defense.Strength, unsigned(e.Defense.Kind), e.Defense.Height, e.Defense.House,
            e.EffectiveArmorMult, e.RealRawHp, e.IncomingRawDmg, e.BaseCost, e.LiveThreat,
            e.BuildingRangeBonusLeptons, e.WarpRemaining, static_cast<double>(e.HealthRatio),
            static_cast<int>(e.MasterIdx), static_cast<int>(e.CarrierIdx),
            static_cast<unsigned int>(e.ControlStatusMask),
            e.IsInAir ? 1 : 0, e.IsOnWater ? 1 : 0, e.IsBuilding ? 1 : 0,
            e.IsHostage ? 1 : 0, e.IsArmed ? 1 : 0, e.IsSuicide ? 1 : 0,
            e.IsMissileSpawn ? 1 : 0, e.IsOrganic ? 1 : 0, e.IsUnnatural ? 1 : 0,
            e.IsUnderwater ? 1 : 0, e.IsHover ? 1 : 0, e.IsMindControllable ? 1 : 0,
            e.IsWarpable ? 1 : 0, e.IsBeingWarped ? 1 : 0,
            (i + 1 < ctx.EnemyCount) ? "," : "");
    }
    std::fprintf(fp, "  ],\n");

    // Allies
    std::fprintf(fp, "  \"allies\": [\n");
    for (int i = 0; i < ctx.AllyCount; ++i) {
        const AllySnap& a = ctx.Allies[i];
        std::fprintf(fp,
            "    {\"idx\": %d, \"x\": %d, \"y\": %d, \"z\": %d, \"arm\": %u, "
            "\"armor_base\": %.17g, \"stronger\": %.17g, \"immunity\": %u, \"type_immune\": %u, \"aircraft\": %d, "
            "\"current_hp\": %d, \"strength\": %d, \"damage_kind\": %u, \"blast_height\": %d, \"house\": %d, "
            "\"hp\": %.17g, \"max_hp\": %.17g, \"val\": %.17g, \"air\": %d, \"armed\": %d}%s\n",
            i, a.Coord.X, a.Coord.Y, a.Coord.Z, a.ArmorIdx,
            a.Defense.Armor, a.Defense.Stronger, static_cast<unsigned>(a.Defense.Flags), a.Defense.ImmuneSourceType, int(a.IsAircraft),
            a.Defense.HP, a.Defense.Strength, unsigned(a.Defense.Kind), a.Defense.Height, a.Defense.House,
            a.RealRawHp, a.MaxRawHp, a.TargetValue,
            a.IsInAir ? 1 : 0, a.IsArmedPlayerUnit ? 1 : 0,
            (i + 1 < ctx.AllyCount) ? "," : "");
    }
    std::fprintf(fp, "  ],\n");

    // Friends
    std::fprintf(fp, "  \"friends\": [\n");
    for (int i = 0; i < ctx.FriendCount; ++i) {
        const FriendSnap& f = ctx.Friends[i];
        std::fprintf(fp, "    {\"idx\": %d, \"name\": ", i);
        WriteJsonEscapedString(fp, buf.FriendNames[i]);
        std::fprintf(fp,
            ", \"uid\": %u, \"x\": %d, \"y\": %d, \"z\": %d, \"face\": %u, \"lvl\": %d, "
            "\"cur_e\": %d, \"rearm\": %d, \"los0\": %d, \"los1\": %d, \"max_q\": %d, "
            "\"air_rng\": %d, \"ext_rng\": %d, \"peak\": %.17g, \"fp\": %.17g, "
            "\"ch\": %u, \"nav\": %u, \"pctrl\": %u, \"cur_mc\": %d, \"max_mc\": %d, "
            "\"self_hpr\": %.17g, \"inf_mc\": %d, \"slow\": %d, \"emp\": %d, \"dself\": %d, "
            "\"pass\": %d, \"hastgt\": %d, \"air\": %d, \"mov\": %d, \"tur\": %d, \"gat\": %d, "
            "\"psec\": %d, \"ovp\": %d, \"rdy\": %d, \"aoe\": %d, \"obs\": %d, \"lock\": %d, "
            "\"invuln\": %d, \"cur_blk\": %d, \"inff\": %d, \"ally_idx\": %d, \"cd\": %d, \"weapons\": [",
            f.UniqueId, f.Coord.X, f.Coord.Y, f.Coord.Z, static_cast<unsigned int>(f.FacingRaw),
            static_cast<int>(f.CellLevel), static_cast<int>(f.CurEnemyIdx), static_cast<int>(f.RearmLeft),
            static_cast<int>(f.LosBlockedEnemyIdx[0]), static_cast<int>(f.LosBlockedEnemyIdx[1]),
            f.MaxQueryRadius, f.AirRangeBonus, f.ExtraRangeBonusLeptons, f.PeakShotDmg, f.EffFirepowerMult,
            static_cast<unsigned int>(f.ActiveChannel), static_cast<unsigned int>(f.NavalTargeting),
            static_cast<unsigned int>(f.ProfileControlMask), static_cast<int>(f.CurControlNodes),
            static_cast<int>(f.MaxControlNodes), static_cast<double>(f.SelfHealthRatio),
            f.InfiniteMindControl ? 1 : 0, f.IsTurretlessSlowTurn ? 1 : 0, f.HasEmpEffect ? 1 : 0,
            f.DamageSelf ? 1 : 0, f.UsesPassengerWeapon ? 1 : 0, f.HasCurrentTarget ? 1 : 0,
            f.IsInAir ? 1 : 0, f.IsMoving ? 1 : 0, f.HasTurret ? 1 : 0, f.IsGattling ? 1 : 0,
            f.PreferSecondaryOnGround ? 1 : 0, f.IsOverpoweredBuilding ? 1 : 0, f.IsReadySoon ? 1 : 0,
            f.HasAoeWeapon ? 1 : 0, f.NeedsObstacleFallback ? 1 : 0, f.HardLocked ? 1 : 0,
            f.CurTargetInvuln ? 1 : 0, buf.PreCurTargetLosBlocked[i] ? 1 : 0, f.IsInfantryFiring ? 1 : 0,
            static_cast<int>(buf.SelfAllyIdx[i]), buf.InAutoCooldown[i] ? 1 : 0);
        for (uint8_t wi = 0; wi < f.WeaponCount && wi < 2; ++wi) {
            const ResolvedWeapon& w = f.Weapons[wi];
            const uint32_t whId = buf.FindWarheadId(w.Warhead);
            std::fprintf(fp,
                "%s{\"wh\": %u, \"min_r\": %d, \"max_r\": %d, \"spl\": %d, \"rad\": %d, "
                "\"burst_index\": %d, \"cluster\": %d, \"keep\": %.17g, \"child_aa\": %d, \"profile_fallback\": %d, \"health_factor\": %.17g, "
                "\"retarget_self\": %d, \"source_house\": %d, \"allies_mask\": %u, \"aff_owner\": %d, \"aff_enemy\": %d, "
                "\"air_threshold\": %d, \"relative\": %d, \"rel_b\": %d, \"rel_a\": %d, \"rel_i\": %d, \"rel_v\": %d, \"rel_t\": %d, "
                "\"rounds\": %d, \"source_type\": %u, \"hit_flags\": %u, \"prone\": %.17g, "
                "\"pmax\": %.17g, \"dmg\": %.17g, \"rof\": %.17g, \"slot\": %d, \"ctrl\": %u, "
                "\"ag\": %d, \"water_only\": %d, \"aa\": %d, \"omni\": %d, \"aff_a\": %d, \"hrad\": %d, \"aoe\": %d, "
                "\"loco\": %d, \"arc\": %d, \"inacc\": %d, \"flak\": %d, \"elev\": %d, \"obs\": %d, \"mc\": %d, \"tmp\": %d, \"conly\": %d}",
                (wi > 0) ? ", " : "",
                whId, w.MinRange, w.EffMaxRange, w.SplashRadiusLeptons, w.RadLevel,
                w.BurstIndex, w.Split.Count, w.Split.Keep, int(w.Split.CanAA), int(w.Split.Fallback), w.TemporalHealthFactor,
                int(w.Split.RetargetSelf), w.Impact.SourceHouse, w.Impact.Allies, w.Impact.Ext.Owner, int(w.Impact.Ext.Enemies),
                w.Impact.Ext.AirThreshold, int(w.Impact.Ext.IsRelative), w.Impact.Ext.Relative[0], w.Impact.Ext.Relative[1],
                w.Impact.Ext.Relative[2], w.Impact.Ext.Relative[3], w.Impact.Ext.Relative[4],
                w.Rounds, w.SourceType, static_cast<unsigned>(w.Impact.Flags), w.Impact.ProneDamage,
                static_cast<double>(w.PercentAtMax), w.BaseVolleyDmg, w.EffROF,
                static_cast<int>(w.SlotIdx), static_cast<unsigned int>(w.ControlMask),
                w.CanAG ? 1 : 0, int(w.WaterOnly), w.CanAA ? 1 : 0, w.OmniFire ? 1 : 0, w.AffectsAllies ? 1 : 0,
                w.HasRadiation ? 1 : 0, w.IsAoe ? 1 : 0, w.IsLocomotor ? 1 : 0, w.IsArcing ? 1 : 0,
                w.IsInaccurate ? 1 : 0, w.FlakScatter ? 1 : 0,
                w.SubjectToElevation ? 1 : 0, w.SubjectToObstacles ? 1 : 0,
                w.IsMindControl ? 1 : 0, w.IsTemporal ? 1 : 0, w.IsControlOnly ? 1 : 0);
        }
        std::fprintf(fp, "]}%s\n", (i + 1 < ctx.FriendCount) ? "," : "");
    }
    std::fprintf(fp, "  ],\n");

    // Recorded engine probes
    std::fprintf(fp, "  \"probes\": [\n");
    for (int i = 0; i < buf.ProbeCount; ++i) {
        const auto& p = buf.Probes[i];
        std::fprintf(fp, "    {\"fi\": %d, \"ei\": %d, \"slot\": %d, \"fe\": %d, \"close\": %d, \"sg\": %d}%s\n",
                     static_cast<int>(p.FriendIdx), static_cast<int>(p.EnemyIdx),
                     static_cast<int>(p.NativeSlot), static_cast<int>(p.FireErr),
                     static_cast<int>(p.CloseEnough), static_cast<int>(p.SpecialGate),
                     (i + 1 < buf.ProbeCount) ? "," : "");
    }
    std::fprintf(fp, "  ],\n");

    // Recorded baseline decisions
    std::fprintf(fp, "  \"decisions\": [\n");
    for (int i = 0; i < ctx.FriendCount; ++i) {
        const auto& d = buf.Decisions[i];
        std::fprintf(fp, "    {\"fi\": %d, \"act\": %d, \"ei\": %d, \"wi\": %d}%s\n",
                     i, static_cast<int>(d.Action), static_cast<int>(d.EnemyIdx),
                     static_cast<int>(d.WeaponIdx), (i + 1 < ctx.FriendCount) ? "," : "");
    }
    std::fprintf(fp, "  ],\n");

    std::fprintf(fp,
        "  \"telemetry\": {\"retargets\": %d, \"probes\": %d, \"los_checks\": %u, \"los_blocked\": %u, "
        "\"los_skips\": %u, \"special\": %u, \"cease\": %u, \"budget_hit\": %d}\n",
        buf.Telemetry.Retargets, buf.Telemetry.EngineProbes, buf.Telemetry.LosChecks,
        buf.Telemetry.LosBlocked, buf.Telemetry.LosMemoSkips, buf.Telemetry.SpecialOrders,
        buf.Telemetry.CeaseFires, buf.Telemetry.BudgetHit ? 1 : 0);
    std::fprintf(fp, "}\n");
    return std::fflush(fp) == 0 && std::ferror(fp) == 0 && !buf.Truncated;
}

} // namespace sfc
