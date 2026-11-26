#include "solver/special_channels.h"

#include "solver/damage_matrix_cache.h"

#include <TechnoTypeClass.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace sfc {
namespace {

using namespace solver_cfg;

inline void InsertSpecialCand(TargetCand* arr, int& count, int maxK, const TargetCand& c) noexcept {
    if (count < maxK) {
        arr[count++] = c;
    } else if (c.Score <= arr[count - 1].Score) {
        return;
    } else {
        arr[count - 1] = c;
    }
    for (int i = count - 1; i > 0 && arr[i].Score > arr[i - 1].Score; --i) {
        std::swap(arr[i], arr[i - 1]);
    }
}

inline double ComputeSpecialTurnFactor(const FriendSnap& f, const ResolvedWeapon& rw, const EnemySnap& e) noexcept {
    if (f.HasTurret || rw.OmniFire) {
        return 1.0;
    }
    const double dx = static_cast<double>(e.Coord.X - f.Coord.X);
    const double dy = static_cast<double>(e.Coord.Y - f.Coord.Y);
    if (dx * dx + dy * dy < 1.0) {
        return 1.0;
    }
    const double desiredRad = std::atan2(dx, -dy);
    double desiredRaw = desiredRad * (32768.0 / kPi);
    if (desiredRaw < 0.0) {
        desiredRaw += 65536.0;
    }
    double diff = std::fabs(desiredRaw - static_cast<double>(f.FacingRaw));
    if (diff > 32768.0) {
        diff = 65536.0 - diff;
    }
    const double norm = diff / 32768.0;
    const double scale = (f.Profile && f.Profile->IsTurretlessSlowTurn) ? 0.45 : 0.18;
    return 1.0 - scale * norm;
}

// Channel M: MindControl scoring (inverted HP preference: full-HP high-value units, anti-collision, overload cap)
bool ScoreMindControl(
    const SolverContext& ctx,
    const FriendSnap& f,
    const EnemySnap& e,
    double& outScore,
    int8_t& outWpnIdx) noexcept {
    outScore = -1.0;
    outWpnIdx = 0;

    if (f.WeaponCount == 0 || !e.IsMindControllable || e.IsHostage) {
        return false;
    }

    // MIND Option B: when already at safe overload threshold (e.g. 3/3), only capture 4th unit if high-value & healthy!
    if (f.InfiniteMindControl && f.CurControlNodes >= ctx.RangeParams.OverloadSafeCount) {
        if (f.SelfHealthRatio <= kMindOverloadMinHpRatio ||
            e.BaseCost < kMindOverloadMinTargetCost ||
            e.HealthRatio < 0.45f ||
            e.IsBuilding ||
            e.AlreadyLethal) {
            return false;
        }
    }

    const ResolvedWeapon& rw = f.Weapons[0];
    if (!rw.EvalWeapon || !rw.EvalWeapon->Warhead || !rw.IsMindControl) {
        return false;
    }
    if (e.IsInAir ? !rw.CanAA : !rw.CanAG) {
        return false;
    }
    if (!IsEnemyInResolvedWeaponRange(ctx.RangeParams, f, rw, e)) {
        return false;
    }

    const CachedVerses cv = DamageMatrixCache::Query(rw.EvalWeapon->Warhead, e.ArmorIdx);
    if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) {
        return false;
    }

    // Inverted HP preference: full-HP units are strongly preferred over dying fodder
    const double hpFactor = 0.25 + 0.75 * static_cast<double>(e.HealthRatio);
    double score = (e.BaseCost * 0.015 + e.LiveThreat * 0.50) * hpFactor;

    if (e.IsBuilding) {
        score *= 0.20;
    }
    if (e.AlreadyLethal || e.EstRawHp <= 0.0) {
        score *= 0.10; // Never waste mind control on a unit doomed by in-flight shells
    }
    if (e.Tier == 0) {
        score *= 1.35; // Capturing an enemy mind-controller or suicide threat is huge value
    }
    if ((e.PendingControlMask & ControlBits::MindControl) != 0u) {
        score *= 0.05; // Anti-collision: another MC unit already claimed this target this cycle
    }

    score *= ComputeSpecialTurnFactor(f, rw, e);
    if (score <= 0.0) {
        return false;
    }
    outScore = score;
    outWpnIdx = 0;
    return true;
}

// Channel C: Dedicated Control / ArmorShred / FirepowerSuppression / EMP scoring
bool ScoreControlChannel(
    const SolverContext& ctx,
    const FriendSnap& f,
    const EnemySnap& e,
    double& outScore,
    int8_t& outWpnIdx) noexcept {
    outScore = -1.0;
    outWpnIdx = 0;

    if (f.WeaponCount == 0) {
        return false;
    }

    // Zero-call dual-slot selection mirroring What_Weapon_Should_I_Use (techno.cpp:457-484):
    // handles Gattling odd AA vs even ground, Land_Secondary, NavalTargeting, and Verses=0% fallback
    // (critical for COON / RACC: Slot 0 RaccoonEMP 3% vs buildings / 0% vs tanks, Slot 1 RaccoonBeam 3% vs tanks).
    int8_t wi = 0;
    CachedVerses cv{};
    bool haveCv = false;

    if (f.WeaponCount == 2) {
        const ResolvedWeapon& w0 = f.Weapons[0];
        const ResolvedWeapon& w1 = f.Weapons[1];
        if (f.IsGattling) {
            wi = (e.IsInAir && w1.CanAA) ? 1 : 0;
        } else if (e.IsInAir) {
            if (w1.CanAA && w1.EvalWeapon && w1.EvalWeapon->Warhead) {
                const CachedVerses cv1 = DamageMatrixCache::Query(w1.EvalWeapon->Warhead, e.ArmorIdx);
                if (cv1.Valid && cv1.Verses > 0.001f) {
                    wi = 1;
                    cv = cv1;
                    haveCv = true;
                } else {
                    wi = 0;
                }
            } else {
                wi = 0;
            }
        } else if (!w0.CanAG) {
            wi = 1;
        } else if (f.PreferSecondaryOnGround ||
                   (f.NavalTargeting == static_cast<uint8_t>(NavalTargetingType::Organic_Secondary) && e.IsOrganic && w1.CanAG) ||
                   (f.NavalTargeting == static_cast<uint8_t>(NavalTargetingType::Underwater_Secondary) && e.IsOnWater && w1.CanAG)) {
            if (w1.CanAG && w1.EvalWeapon && w1.EvalWeapon->Warhead) {
                const CachedVerses cv1 = DamageMatrixCache::Query(w1.EvalWeapon->Warhead, e.ArmorIdx);
                if (cv1.Valid && cv1.Verses > 0.001f) {
                    wi = 1;
                    cv = cv1;
                    haveCv = true;
                } else {
                    wi = 0;
                }
            } else {
                wi = 0;
            }
        } else if (w0.EvalWeapon && w0.EvalWeapon->Warhead) {
            const CachedVerses cv0 = DamageMatrixCache::Query(w0.EvalWeapon->Warhead, e.ArmorIdx);
            if (cv0.Valid && cv0.Verses > 0.001f) {
                wi = 0;
                cv = cv0;
                haveCv = true;
            } else {
                wi = 1;
            }
        } else {
            wi = 1;
        }
    }

    const ResolvedWeapon& rw = f.Weapons[wi];
    if (!rw.EvalWeapon || !rw.EvalWeapon->Warhead) {
        return false;
    }
    if (e.IsInAir ? !rw.CanAA : !rw.CanAG) {
        return false;
    }
    if (!IsEnemyInResolvedWeaponRange(ctx.RangeParams, f, rw, e)) {
        return false;
    }

    if (!haveCv) {
        cv = DamageMatrixCache::Query(rw.EvalWeapon->Warhead, e.ArmorIdx);
    }
    if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) {
        return false;
    }

    // Use per-slot ControlMask so dual-slot controllers (COON Slot 0 Emp vs Slot 1 FirepowerDown)
    // and multi-stage shredders (CRYO Stages 1..6 ArmorShred) match the active slot's debuff semantics!
    const uint8_t effMask = (rw.ControlMask != ControlBits::None)
        ? rw.ControlMask
        : (f.Profile ? f.Profile->ControlEffectMask : ControlBits::None);
    const uint8_t existingAndPending = static_cast<uint8_t>(e.ControlStatusMask | e.PendingControlMask);

    double score = 0.0;
    if ((effMask & ControlBits::ArmorShred) != 0u) {
        // Armor shredders (e.g. CRYO / COYO / SYNC): prioritize high-HP high-value hard targets
        const double toughness = std::sqrt(std::max(100.0, e.RealRawHp)) * 0.12;
        score = (e.TargetValue * 1.2 + e.BaseCost * 0.01) * toughness;
        if ((existingAndPending & ControlBits::ArmorShred) != 0u) {
            score *= 0.25; // Already shredded or claimed -> spread debuff across enemy frontline
        }
    } else if ((effMask & ControlBits::FirepowerDown) != 0u) {
        // Firepower suppression / disarm (e.g. SUPR -0.5x, COON/RACC RaccoonBeam 0x): prioritize highest live DPS!
        // Armed heavy units score dramatically higher than $100 E2 riflemen or unarmed buildings.
        const double dpsWeight = (e.LiveThreat > 1.0) ? (e.LiveThreat * 1.15) : 0.0;
        const double costWeight = e.IsArmed ? (e.BaseCost * 0.008) : (e.BaseCost * 0.0005);
        score = dpsWeight + costWeight;
        if ((existingAndPending & ControlBits::FirepowerDown) != 0u) {
            score *= 0.12; // Already suppressed/disarmed or claimed -> spread to next live threat
        }
    } else {
        // General EMP / slow control (e.g. COON/RACC Slot 0 RaccoonEMP vs enemy base defenses)
        score = e.LiveThreat * 0.85 + e.BaseCost * 0.012 + e.TargetValue * 0.6;
        if ((effMask & ControlBits::Emp) != 0u && (existingAndPending & ControlBits::Emp) != 0u) {
            score *= 0.15;
        } else if ((effMask & ControlBits::SpeedDown) != 0u && (existingAndPending & ControlBits::SpeedDown) != 0u) {
            score *= 0.20;
        }
    }

    // Prefer healthy targets that will stay alive long enough for debuff value to pay off
    score *= (0.35 + 0.65 * static_cast<double>(e.HealthRatio));

    if (e.Tier == 0) {
        score *= 1.40;
    } else if (e.IsBuilding && !e.IsArmed) {
        score *= 0.10;
    }
    if (e.IsHostage && e.IsArmed && e.Tier >= 2) {
        // Non-lethal suppression on an armed mind-controlled friendly hostage is actually useful!
        score = std::max(score, e.LiveThreat * 0.45);
    }
    if (e.AlreadyLethal || e.EstRawHp <= 0.0) {
        score *= 0.15; // Don't waste control on enemies about to die to in-flight projectiles
    }

    score *= ComputeSpecialTurnFactor(f, rw, e);
    if (score <= 0.0) {
        return false;
    }
    outScore = score;
    outWpnIdx = wi;
    return true;
}

// Channel T: Temporal erasure scoring (encourages cooperative focus-fire stacking)
bool ScoreTemporalChannel(
    const SolverContext& ctx,
    const FriendSnap& f,
    const EnemySnap& e,
    double& outScore,
    int8_t& outWpnIdx) noexcept {
    outScore = -1.0;
    outWpnIdx = 0;

    if (f.WeaponCount == 0 || !e.IsWarpable) {
        return false;
    }
    const ResolvedWeapon& rw = f.Weapons[0];
    if (!rw.EvalWeapon || !rw.EvalWeapon->Warhead || !rw.IsTemporal) {
        return false;
    }
    if (e.IsInAir ? !rw.CanAA : !rw.CanAG) {
        return false;
    }
    if (!IsEnemyInResolvedWeaponRange(ctx.RangeParams, f, rw, e)) {
        return false;
    }

    const CachedVerses cv = DamageMatrixCache::Query(rw.EvalWeapon->Warhead, e.ArmorIdx);
    if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) {
        return false;
    }

    const double warpRemain = std::max(10.0, static_cast<double>(e.WarpRemaining));
    const double warpRate = std::max(1.0, rw.BaseVolleyDmg) * static_cast<double>(cv.Verses);
    double score = (e.TargetValue * warpRate * 100.0) / warpRemain;

    // Encourage multiple Temporal units to stack on the same target for faster erasure!
    if (e.IsBeingWarped) {
        score *= 1.35;
    }
    if (e.Tier == 0) {
        score *= 1.50;
    } else if (e.IsHostage && e.Tier >= 2) {
        score *= 0.05; // Never erase a rescuable friendly hostage if other targets exist
    }
    if (e.AlreadyLethal) {
        score *= 0.35; // Save Temporal beam for full-HP threats instead of units already dying to shells
    }

    score *= ComputeSpecialTurnFactor(f, rw, e);
    if (score <= 0.0) {
        return false;
    }
    outScore = score;
    outWpnIdx = 0;
    return true;
}

bool ScoreSpecialByChannel(
    const SolverContext& ctx,
    const FriendSnap& f,
    const EnemySnap& e,
    double& outScore,
    int8_t& outWpnIdx) noexcept {
    switch (f.ActiveChannel) {
    case ChannelBits::MindControl:
        return ScoreMindControl(ctx, f, e, outScore, outWpnIdx);
    case ChannelBits::Control:
        return ScoreControlChannel(ctx, f, e, outScore, outWpnIdx);
    case ChannelBits::Temporal:
        return ScoreTemporalChannel(ctx, f, e, outScore, outWpnIdx);
    default:
        return false;
    }
}

} // namespace

TargetChoiceResult SelectBestTargetForSpecialChannel(
    const SolverContext& ctx,
    const FriendSnap& f,
    bool inAutoCooldown) noexcept {
    TargetChoiceResult res{};
    const int curIdx = f.CurEnemyIdx;

    if (curIdx >= 0 && !f.CurTargetLosBlocked) {
        if (ScoreSpecialByChannel(ctx, f, ctx.Enemies[curIdx], res.CurScore, res.CurWpnIdx)) {
            res.CurTargetInvalid = false;
        } else {
            res.CurTargetInvalid = true;
        }
    } else {
        res.CurTargetInvalid = true;
    }

    int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
    ctx.EnemyGrid.ComputeQueryRange(f.Coord.X, f.Coord.Y, f.MaxQueryRadius, bx0, bx1, by0, by1);

    const int maxCands = f.NeedsObstacleFallback ? kFallbackTopK : 1;
    for (int by = by0; by <= by1; ++by) {
        for (int bx = bx0; bx <= bx1; ++bx) {
            for (int16_t eIdx = ctx.EnemyGrid.BucketHead(bx, by); eIdx >= 0; eIdx = ctx.EnemyGrid.NextItem(eIdx)) {
                if (f.CurTargetLosBlocked && eIdx == curIdx) {
                    continue;
                }
                double s = -1.0;
                int8_t wi = 0;
                if (ScoreSpecialByChannel(ctx, f, ctx.Enemies[eIdx], s, wi)) {
                    InsertSpecialCand(res.Cands, res.CandCount, maxCands, TargetCand{ eIdx, wi, s, 0.0 });
                }
            }
        }
    }

    if (res.CandCount == 0) {
        // For MIND at overload threshold (e.g. 3/3) when no high-value 4th target exists,
        // silence any vanilla auto-acquired cheap target so it doesn't overload on fodder!
        if (f.ActiveChannel == ChannelBits::MindControl &&
            f.InfiniteMindControl &&
            f.CurControlNodes >= ctx.RangeParams.OverloadSafeCount &&
            curIdx >= 0 && res.CurTargetInvalid) {
            res.ShouldCeaseSpecialGuard = true;
        }
        return res;
    }

    // Apply switch hysteresis when current target is still a valid special-channel target
    if (!res.CurTargetInvalid && curIdx >= 0 && res.Cands[0].EnemyIdx != curIdx) {
        const EnemySnap& curE = ctx.Enemies[curIdx];
        const EnemySnap& bestE = ctx.Enemies[res.Cands[0].EnemyIdx];
        const bool urgent =
            (bestE.Tier == 0 && curE.Tier > 0) ||
            (curE.IsHostage && curE.Tier >= 2 && !bestE.IsHostage);
        if (!urgent) {
            if (inAutoCooldown || res.Cands[0].Score < res.CurScore * kHysteresisTier1) {
                res.Cands[0] = TargetCand{ static_cast<int16_t>(curIdx), res.CurWpnIdx, res.CurScore, 0.0 };
                res.CandCount = 1;
            }
        }
    }

    return res;
}

void CommitSpecialChannelTarget(
    SolverContext& ctx,
    const FriendSnap& f,
    int enemyIdx,
    int8_t weaponIdx) noexcept {
    if (enemyIdx < 0 || enemyIdx >= ctx.EnemyCount) {
        return;
    }
    EnemySnap& e = ctx.Enemies[enemyIdx];
    switch (f.ActiveChannel) {
    case ChannelBits::MindControl:
        e.PendingControlMask |= ControlBits::MindControl;
        break;
    case ChannelBits::Control: {
        uint8_t mask = ControlBits::None;
        if (weaponIdx >= 0 && weaponIdx < static_cast<int8_t>(f.WeaponCount)) {
            mask = f.Weapons[weaponIdx].ControlMask;
        }
        if (mask == ControlBits::None && f.Profile) {
            mask = f.Profile->ControlEffectMask;
        }
        e.PendingControlMask |= (mask != ControlBits::None) ? mask : ControlBits::ArmorShred;
        break;
    }
    case ChannelBits::Temporal:
        e.IsBeingWarped = true; // Encourage other Temporal units to co-focus this target in the same cycle!
        break;
    default:
        break;
    }
}

} // namespace sfc
