#include "solver/target_scoring.h"

#include "solver/damage_matrix_cache.h"

#include <RulesClass.h>
#include <TechnoTypeClass.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace sfc {
namespace {

using namespace solver_cfg;

static_assert(kOverkillExponent == 0.75, "FastOverkillPenalty requires kOverkillExponent == 0.75");

inline double FastOverkillPenalty(double effRatio) noexcept {
    if (effRatio <= 0.0) {
        return 0.0;
    }
    if (effRatio >= 1.0) {
        return 1.0;
    }
    const double s = std::sqrt(effRatio);
    return s * std::sqrt(s); // Exact x^(3/4) == x^0.75 using 2x SSE2 sqrtsd instead of CRT std::pow
}

// Compute hull facing turn factor (pure math, zero engine calls).
// Strengthens turn penalty for turretless slow-ROT units (Turret=no && ROT <= 4, e.g., EMPR ROT=3).
inline double ComputeTurnFactor(const FriendSnap& f, const ResolvedWeapon& rw, const EnemySnap& e) noexcept {
    if (f.HasTurret || rw.OmniFire) {
        return 1.0;
    }
    const double dx = static_cast<double>(e.Coord.X - f.Coord.X);
    const double dy = static_cast<double>(e.Coord.Y - f.Coord.Y);
    if (dx * dx + dy * dy < 1.0) {
        return 1.0;
    }
    // YR DirStruct: 0 = North (-Y), 0x4000 = East (+X), clockwise in 16-bit [0..65535]
    const double desiredRad = std::atan2(dx, -dy);
    double desiredRaw = desiredRad * (32768.0 / kPi);
    if (desiredRaw < 0.0) {
        desiredRaw += 65536.0;
    }
    double diff = std::fabs(desiredRaw - static_cast<double>(f.FacingRaw));
    if (diff > 32768.0) {
        diff = 65536.0 - diff;
    }
    const double norm = diff / 32768.0; // [0, 1]
    const double penaltyScale = (f.Profile && f.Profile->IsTurretlessSlowTurn) ? 0.60 : 0.22;
    return 1.0 - penaltyScale * norm;
}

inline void InsertTopCand(AoeCand* arr, int& count, int maxK, const AoeCand& c) noexcept {
    if (count < maxK) {
        arr[count++] = c;
    } else if (c.BaseScore <= arr[count - 1].BaseScore) {
        return;
    } else {
        arr[count - 1] = c;
    }
    for (int i = count - 1; i > 0 && arr[i].BaseScore > arr[i - 1].BaseScore; --i) {
        std::swap(arr[i], arr[i - 1]);
    }
}

inline void InsertTargetCand(TargetCand* arr, int& count, int maxK, const TargetCand& c) noexcept {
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

// Two-Stage same-dimension AOE splash + friendly-fire scoring (ZERO engine calls!).
double EvaluateAoeTotalScore(
    const SolverContext& ctx,
    const FriendSnap& f,
    const ResolvedWeapon& rw,
    int centerIdx,
    double baseScore) noexcept {
    if (rw.SplashRadiusLeptons < kAoeMinRadiusLeptons || !rw.EvalWeapon || !rw.EvalWeapon->Warhead) {
        return baseScore;
    }

    const EnemySnap& centerE = ctx.Enemies[centerIdx];
    WarheadTypeClass* pWH = rw.EvalWeapon->Warhead;
    const double invR = 1.0 / static_cast<double>(rw.SplashRadiusLeptons);
    const double falloffSpan = 1.0 - static_cast<double>(rw.PercentAtMax);
    const double rofScale = 30.0 / rw.EffROF;
    const double turnFactor = ComputeTurnFactor(f, rw, centerE);

    double splashGain = 0.0;
    {
        int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
        ctx.EnemyGrid.ComputeQueryRange(centerE.Coord.X, centerE.Coord.Y, rw.SplashRadiusLeptons, bx0, bx1, by0, by1);
        for (int by = by0; by <= by1; ++by) {
            for (int bx = bx0; bx <= bx1; ++bx) {
                for (int16_t jIdx = ctx.EnemyGrid.BucketHead(bx, by); jIdx >= 0; jIdx = ctx.EnemyGrid.NextItem(jIdx)) {
                    if (jIdx == centerIdx) {
                        continue;
                    }
                    const EnemySnap& j = ctx.Enemies[jIdx];
                    if (j.IsInAir != centerE.IsInAir) {
                        continue;
                    }
                    const int64_t dx = static_cast<int64_t>(j.Coord.X) - static_cast<int64_t>(centerE.Coord.X);
                    const int64_t dy = static_cast<int64_t>(j.Coord.Y) - static_cast<int64_t>(centerE.Coord.Y);
                    const int64_t d2 = dx * dx + dy * dy;
                    if (d2 > rw.SplashRadiusSq) {
                        continue;
                    }

                    const CachedVerses cv = DamageMatrixCache::Query(pWH, j.ArmorIdx);
                    if (!cv.Valid || cv.Verses <= 0.001f) {
                        continue;
                    }

                    const double dist = std::sqrt(static_cast<double>(d2));
                    const double falloff = 1.0 - falloffSpan * (dist * invR);
                    const double splashDmg = rw.BaseVolleyDmg * static_cast<double>(cv.Verses) * falloff;
                    if (splashDmg <= 1.0) {
                        continue;
                    }

                    const double splashDps = splashDmg * rofScale;
                    if (!j.AlreadyLethal) {
                        const double allocHp = (j.AllocHp > 1.0) ? j.AllocHp : 1.0;
                        const double denom = (allocHp > splashDmg) ? allocHp : splashDmg;
                        double term = (splashDps * j.TargetValue) / denom;
                        if (j.Tier >= 1 && splashDmg > allocHp) {
                            const double effRatio = allocHp / splashDmg;
                            if (j.TargetValue >= kHighValueTargetThreshold) {
                                term *= (0.72 + 0.28 * effRatio);
                            } else {
                                term *= FastOverkillPenalty(effRatio);
                            }
                        }
                        if (rw.HasRadiation) {
                            term *= 1.15;
                        }
                        splashGain += term;
                    } else {
                        const double realHp = (j.RealRawHp > 1.0) ? j.RealRawHp : 1.0;
                        const double denom = (realHp > splashDmg) ? realHp : splashDmg;
                        splashGain += 0.08 * (splashDps * j.TargetValue) / denom;
                    }
                }
            }
        }
    }

    double ffLoss = 0.0;
    if ((rw.AffectsAllies || rw.RadLevel > 0) && ctx.AllyCount > 0) {
        RulesClass* pRules = RulesClass::Instance;
        WarheadTypeClass* pRadWH = (rw.RadLevel > 0 && pRules) ? pRules->RadSiteWarhead : nullptr;
        const double radFactor = (pRules && pRules->RadLevelFactor > 0.0) ? pRules->RadLevelFactor : 0.2;

        int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
        ctx.AllyGrid.ComputeQueryRange(centerE.Coord.X, centerE.Coord.Y, rw.SplashRadiusLeptons, bx0, bx1, by0, by1);
        for (int by = by0; by <= by1; ++by) {
            for (int bx = bx0; bx <= bx1; ++bx) {
                for (int16_t aIdx = ctx.AllyGrid.BucketHead(bx, by); aIdx >= 0; aIdx = ctx.AllyGrid.NextItem(aIdx)) {
                    const AllySnap& a = ctx.Allies[aIdx];
                    if (a.IsInAir != centerE.IsInAir) {
                        continue;
                    }
                    const int64_t dx = static_cast<int64_t>(a.Coord.X) - static_cast<int64_t>(centerE.Coord.X);
                    const int64_t dy = static_cast<int64_t>(a.Coord.Y) - static_cast<int64_t>(centerE.Coord.Y);
                    const int64_t d2 = dx * dx + dy * dy;
                    if (d2 > rw.SplashRadiusSq) {
                        continue;
                    }

                    const double dist = std::sqrt(static_cast<double>(d2));
                    const double falloff = 1.0 - falloffSpan * (dist * invR);

                    const bool skipDirectSelfBlast = (a.Ptr == f.Ptr && f.Type && !f.Type->DamageSelf);
                    double ffDmg = 0.0;
                    if (rw.AffectsAllies && !skipDirectSelfBlast) {
                        const CachedVerses cv = DamageMatrixCache::Query(pWH, a.ArmorIdx);
                        if (cv.Valid && cv.Verses > 0.001f) {
                            ffDmg += rw.BaseVolleyDmg * static_cast<double>(cv.Verses) * falloff;
                        }
                    }
                    if (pRadWH && !a.IsInAir) {
                        const CachedVerses radCv = DamageMatrixCache::Query(pRadWH, a.ArmorIdx);
                        if (radCv.Valid && radCv.Verses > 0.001f) {
                            ffDmg += static_cast<double>(rw.RadLevel) * radFactor * static_cast<double>(radCv.Verses) * 3.5 * falloff;
                        }
                    }
                    if (ffDmg <= 1.0) {
                        continue;
                    }

                    const double ffDps = ffDmg * rofScale;
                    const double refHp = (a.RealRawHp > a.MaxRawHp * 0.50) ? a.RealRawHp : (a.MaxRawHp * 0.50);
                    const double denom = (refHp > ffDmg) ? refHp : ffDmg;
                    ffLoss += kFriendlyFirePenaltyScale * (ffDps * a.TargetValue) / denom;
                }
            }
        }
    }

    return baseScore + (splashGain - ffLoss) * turnFactor;
}

bool ShouldKeepCurrentTarget(
    const SolverContext& ctx,
    const FriendSnap& f,
    const TargetChoiceResult& res,
    const TargetCand& topCand,
    bool inAutoCooldown) noexcept {
    const int curIdx = f.CurEnemyIdx;
    if (res.CurTargetInvalid || curIdx < 0 || topCand.EnemyIdx == curIdx) {
        return false;
    }

    const EnemySnap& curE = ctx.Enemies[curIdx];
    const EnemySnap& bestE = ctx.Enemies[topCand.EnemyIdx];

    // Urgent switch bypasses cooldown & hysteresis:
    // - Escalating to Tier 0 (hostage master / suicide)
    // - Escaping from a suppressed rescuable mind-controlled friendly hostage (Tier >= 2)
    // - Escaping from a net-negative friendly-fire AOE target to a net-positive target
    const bool urgentSwitch =
        (bestE.Tier == 0 && curE.Tier > 0) ||
        (curE.IsHostage && curE.Tier >= 2 && !bestE.IsHostage) ||
        ((f.Weapons[res.CurWpnIdx].IsAoe || f.Weapons[topCand.WeaponIdx].IsAoe) && res.CurScore <= 0.0 && topCand.Score > 0.0);

    if (urgentSwitch) {
        return false;
    }
    if (inAutoCooldown) {
        return true;
    }

    double hyst = kHysteresisTier1;
    if (bestE.Tier >= 2 && curE.Tier < 2) {
        hyst = kHysteresisTier2;
    } else if (curE.Tier >= 2 && bestE.Tier < 2) {
        hyst = 1.10;
    }
    if (f.RearmLeft == 0 && !f.HasTurret) {
        hyst += 0.15;
    }
    if (((f.Profile && f.Profile->IsTurretlessSlowTurn && f.RearmLeft <= 18) || f.IsInfantryFiring) &&
        res.CurScore > 0.0) {
        hyst = std::max(hyst, kSlowTurnPreFireHysteresis);
    }
    const double requiredScore = (res.CurScore > 0.0)
        ? (res.CurScore * hyst)
        : (res.CurScore + std::fabs(res.CurScore) * (hyst - 1.0) + 0.15);
    return topCand.Score < requiredScore;
}

} // namespace

bool IsEnemyInResolvedWeaponRange(
    const RulesRangeParams& rp,
    const FriendSnap& f,
    const ResolvedWeapon& rw,
    const EnemySnap& e) noexcept {
    const int64_t dx = static_cast<int64_t>(f.Coord.X) - static_cast<int64_t>(e.Coord.X);
    const int64_t dy = static_cast<int64_t>(f.Coord.Y) - static_cast<int64_t>(e.Coord.Y);
    const int64_t dz = static_cast<int64_t>(f.Coord.Z) - static_cast<int64_t>(e.Coord.Z);
    const int64_t dist2DSq = dx * dx + dy * dy;
    const int64_t dist3DSq = dist2DSq + dz * dz;

    if (rw.MinRangeSq > 0 && dist3DSq < rw.MinRangeSq) {
        return false;
    }

    int64_t total = static_cast<int64_t>(rw.EffMaxRange) + static_cast<int64_t>(f.ExtraRangeBonusLeptons);
    if (e.IsInAir && f.AirRangeBonus != 0) {
        total += static_cast<int64_t>(f.AirRangeBonus);
    }

    // Exact zero-call replication of TechnoClass::Elevation_Distance / Elevation_Range_Bonus (techno.cpp:1488-1517)
    if (rw.SubjectToElevation && !f.IsInAir && !e.IsInAir && dz > 0 && rp.ElevationIncrementBonus > 0.0) {
        const int32_t levelDiff = static_cast<int32_t>(dz / kLevelLeptonHeight);
        if (levelDiff > 0) {
            const double rawBonus = static_cast<double>(levelDiff / rp.ElevationIncrement) * rp.ElevationIncrementBonus;
            const double bonusCells = (rawBonus < rp.ElevationBonusCap) ? rawBonus : rp.ElevationBonusCap;
            const int64_t rangeBonus = static_cast<int64_t>(static_cast<int32_t>(bonusCells)) << 8;
            if (rw.IsArcing) {
                total += rangeBonus;
            } else {
                const int64_t h = static_cast<int64_t>(levelDiff) * kLevelLeptonHeight;
                total += static_cast<int64_t>(std::sqrt(static_cast<double>(rangeBonus * rangeBonus + h * h)));
            }
        }
    }

    if (e.IsBuilding && !rw.IsArcing && e.BuildingRangeBonusLeptons > 0) {
        total += static_cast<int64_t>(e.BuildingRangeBonusLeptons);
    }
    if (total <= 0) {
        return false;
    }

    const int64_t maxSq = total * total;
    if (rw.IsArcing) {
        return dist2DSq <= maxSq;
    }
    return dist3DSq <= maxSq;
}

bool ScoreFriendVsEnemyBase(
    const SolverContext& ctx,
    const FriendSnap& f,
    const EnemySnap& e,
    bool fallbackMode,
    double& outScore,
    double& outShotDmg,
    int8_t& outWpnIdx) noexcept {
    outScore = -1.0;
    outShotDmg = 0.0;
    outWpnIdx = 0;

    if (f.WeaponCount == 0) {
        return false;
    }

    int8_t wi = 0;
    CachedVerses cv{};
    bool haveCv = false;

    if (f.WeaponCount == 2) {
        const ResolvedWeapon& w0 = f.Weapons[0];
        const ResolvedWeapon& w1 = f.Weapons[1];
        if (f.IsGattling) {
            wi = (e.IsInAir && w1.CanAA) ? 1 : 0;
        } else if (f.IsOverpoweredBuilding) {
            // Overpowered defense buildings (e.g. Tesla Coil) fire Secondary slot 1 when valid
            wi = (e.IsInAir ? (w1.CanAA ? 1 : 0) : (w1.CanAG ? 1 : 0));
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
        } else if (f.PreferSecondaryOnGround ||
                   (w0.IsLocomotor && e.IsBuilding) ||
                   !w0.CanAG ||
                   (f.NavalTargeting == static_cast<uint8_t>(NavalTargetingType::Organic_Secondary) && e.IsOrganic && w1.CanAG) ||
                   (f.NavalTargeting == static_cast<uint8_t>(NavalTargetingType::Underwater_Secondary) && e.IsOnWater && w1.CanAG)) {
            wi = 1;
        } else if (w0.EvalWeapon && w0.EvalWeapon->Warhead) {
            cv = DamageMatrixCache::Query(w0.EvalWeapon->Warhead, e.ArmorIdx);
            if (cv.Valid && cv.Verses > 0.001f) {
                wi = 0;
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
    if (e.IsInAir) {
        if (!rw.CanAA) {
            return false;
        }
    } else {
        if (!rw.CanAG) {
            return false;
        }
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

    const double shotDmg = rw.BaseVolleyDmg * static_cast<double>(cv.Verses);
    if (shotDmg <= 0.5) {
        return false;
    }

    const double effDps = shotDmg * (30.0 / rw.EffROF);
    double score = 0.0;

    if (!fallbackMode) {
        const double allocHp = (e.AllocHp > 1.0) ? e.AllocHp : 1.0;
        const double denom = (allocHp > shotDmg) ? allocHp : shotDmg;
        score = (effDps * e.TargetValue) / denom;

        if (e.Tier >= 1 && shotDmg > allocHp) {
            const double effRatio = allocHp / shotDmg;
            if (e.TargetValue >= kHighValueTargetThreshold) {
                score *= (0.72 + 0.28 * effRatio);
            } else {
                score *= FastOverkillPenalty(effRatio);
            }
        }
    } else {
        const double realHp = (e.RealRawHp > 1.0) ? e.RealRawHp : 1.0;
        const double denom = (realHp > shotDmg) ? realHp : shotDmg;
        score = (effDps * e.TargetValue) / denom;

        if (e.Tier >= 1 && shotDmg > realHp) {
            const double effRatio = realHp / shotDmg;
            if (e.TargetValue >= kHighValueTargetThreshold) {
                score *= (0.72 + 0.28 * effRatio);
            } else {
                score *= FastOverkillPenalty(effRatio);
            }
        }
        if (e.EstRawHp <= 0.0 && e.TargetValue < kHighValueTargetThreshold) {
            score *= 0.25;
        }
    }

    // Mild tactical preference for high-damage EMP units (TTNK / VOLKOV) vs un-EMP'd high-threat non-organic units
    // without sacrificing lethal focus fire.
    if (f.Profile && f.Profile->HasEmpEffect &&
        !e.IsOrganic && !e.IsBuilding && e.LiveThreat > 25.0 &&
        ((e.ControlStatusMask | e.PendingControlMask) & ControlBits::Emp) == 0u) {
        score *= kEmpBonusDirectMult;
    }

    score *= ComputeTurnFactor(f, rw, e);

    if (score <= 0.0) {
        return false;
    }
    outScore = score;
    outShotDmg = shotDmg;
    outWpnIdx = wi;
    return true;
}

void DeductAoeSplashAllocHp(
    SolverContext& ctx,
    const ResolvedWeapon& rw,
    int centerIdx) noexcept {
    if (rw.SplashRadiusLeptons < kAoeMinRadiusLeptons || !rw.EvalWeapon || !rw.EvalWeapon->Warhead) {
        return;
    }
    const EnemySnap& centerE = ctx.Enemies[centerIdx];
    WarheadTypeClass* pWH = rw.EvalWeapon->Warhead;
    const double invR = 1.0 / static_cast<double>(rw.SplashRadiusLeptons);
    const double falloffSpan = 1.0 - static_cast<double>(rw.PercentAtMax);

    int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
    ctx.EnemyGrid.ComputeQueryRange(centerE.Coord.X, centerE.Coord.Y, rw.SplashRadiusLeptons, bx0, bx1, by0, by1);
    for (int by = by0; by <= by1; ++by) {
        for (int bx = bx0; bx <= bx1; ++bx) {
            for (int16_t jIdx = ctx.EnemyGrid.BucketHead(bx, by); jIdx >= 0; jIdx = ctx.EnemyGrid.NextItem(jIdx)) {
                if (jIdx == centerIdx) {
                    continue;
                }
                EnemySnap& j = ctx.Enemies[jIdx];
                if (j.IsInAir != centerE.IsInAir || j.AlreadyLethal) {
                    continue;
                }
                const int64_t dx = static_cast<int64_t>(j.Coord.X) - static_cast<int64_t>(centerE.Coord.X);
                const int64_t dy = static_cast<int64_t>(j.Coord.Y) - static_cast<int64_t>(centerE.Coord.Y);
                const int64_t d2 = dx * dx + dy * dy;
                if (d2 > rw.SplashRadiusSq) {
                    continue;
                }
                const CachedVerses cv = DamageMatrixCache::Query(pWH, j.ArmorIdx);
                if (!cv.Valid || cv.Verses <= 0.001f) {
                    continue;
                }
                const double dist = std::sqrt(static_cast<double>(d2));
                const double falloff = 1.0 - falloffSpan * (dist * invR);
                const double splashDmg = rw.BaseVolleyDmg * static_cast<double>(cv.Verses) * falloff;
                if (splashDmg > 1.0) {
                    DeductEnemyAllocHp(j, splashDmg * kAoeSplashDeductFactor);
                }
            }
        }
    }
}

TargetChoiceResult SelectBestTargetForFriend(
    const SolverContext& ctx,
    const FriendSnap& f,
    bool inAutoCooldown) noexcept {
    TargetChoiceResult res{};
    const int curIdx = f.CurEnemyIdx;

    // Evaluate current target validity & score (force invalid if Step 4 lazy LOS probe detected cliff/wall block)
    if (curIdx >= 0 && !f.CurTargetLosBlocked) {
        const EnemySnap& curE = ctx.Enemies[curIdx];
        if (curE.AlreadyLethal) {
            res.CurTargetInvalid = true;
        } else if (!ScoreFriendVsEnemyBase(ctx, f, curE, false, res.CurScore, res.CurShotDmg, res.CurWpnIdx)) {
            res.CurTargetInvalid = true;
        } else {
            res.CurTargetInvalid = false;
            if (f.Weapons[res.CurWpnIdx].IsAoe) {
                res.CurScore = EvaluateAoeTotalScore(ctx, f, f.Weapons[res.CurWpnIdx], curIdx, res.CurScore);
            }
        }
    } else {
        res.CurTargetInvalid = true;
    }

    int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
    ctx.EnemyGrid.ComputeQueryRange(f.Coord.X, f.Coord.Y, f.MaxQueryRadius, bx0, bx1, by0, by1);

    if (!f.HasAoeWeapon && !f.NeedsObstacleFallback) {
        // Ultra-fast single-target Top-1 path (zero Top-K insertion overhead for unobstructed non-AOE weapons!)
        int bestIdx = -1;
        double bestScore = -1.0;
        double bestShotDmg = 0.0;
        int8_t bestWpnIdx = 0;

        int fallbackIdx = -1;
        double fallbackScore = -1.0;
        double fallbackShotDmg = 0.0;
        int8_t fallbackWpnIdx = 0;

        for (int by = by0; by <= by1; ++by) {
            for (int bx = bx0; bx <= bx1; ++bx) {
                for (int16_t eIdx = ctx.EnemyGrid.BucketHead(bx, by); eIdx >= 0; eIdx = ctx.EnemyGrid.NextItem(eIdx)) {
                    const EnemySnap& e = ctx.Enemies[eIdx];
                    if (e.AlreadyLethal) {
                        double fs = -1.0, fdmg = 0.0;
                        int8_t fwi = 0;
                        if (ScoreFriendVsEnemyBase(ctx, f, e, true, fs, fdmg, fwi) && fs > fallbackScore) {
                            fallbackScore = fs;
                            fallbackShotDmg = fdmg;
                            fallbackWpnIdx = fwi;
                            fallbackIdx = eIdx;
                        }
                        continue;
                    }

                    double s = -1.0, dmg = 0.0;
                    int8_t wi = 0;
                    if (ScoreFriendVsEnemyBase(ctx, f, e, false, s, dmg, wi) && s > bestScore) {
                        bestScore = s;
                        bestShotDmg = dmg;
                        bestWpnIdx = wi;
                        bestIdx = eIdx;
                    }
                }
            }
        }

        if (bestIdx < 0 && fallbackIdx >= 0) {
            bestIdx = fallbackIdx;
            bestScore = fallbackScore;
            bestShotDmg = fallbackShotDmg;
            bestWpnIdx = fallbackWpnIdx;
        }
        if (bestIdx >= 0) {
            res.Cands[0] = TargetCand{ static_cast<int16_t>(bestIdx), bestWpnIdx, bestScore, bestShotDmg };
            res.CandCount = 1;
        }
    } else if (!f.HasAoeWeapon) {
        // Non-AOE obstacle-sensitive weapon (cliff/wall/arcing): retain fixed Top-3 candidates for Step 4 LOS fallback
        TargetCand normTop[kFallbackTopK]{};
        int normCount = 0;
        TargetCand fallTop[kFallbackTopK]{};
        int fallCount = 0;

        for (int by = by0; by <= by1; ++by) {
            for (int bx = bx0; bx <= bx1; ++bx) {
                for (int16_t eIdx = ctx.EnemyGrid.BucketHead(bx, by); eIdx >= 0; eIdx = ctx.EnemyGrid.NextItem(eIdx)) {
                    if (f.CurTargetLosBlocked && eIdx == curIdx) {
                        continue; // Skip known cliff/wall-blocked current target
                    }
                    const EnemySnap& e = ctx.Enemies[eIdx];
                    if (e.AlreadyLethal) {
                        double fs = -1.0, fdmg = 0.0;
                        int8_t fwi = 0;
                        if (ScoreFriendVsEnemyBase(ctx, f, e, true, fs, fdmg, fwi)) {
                            InsertTargetCand(fallTop, fallCount, kFallbackTopK, TargetCand{ eIdx, fwi, fs, fdmg });
                        }
                        continue;
                    }

                    double s = -1.0, dmg = 0.0;
                    int8_t wi = 0;
                    if (ScoreFriendVsEnemyBase(ctx, f, e, false, s, dmg, wi)) {
                        InsertTargetCand(normTop, normCount, kFallbackTopK, TargetCand{ eIdx, wi, s, dmg });
                    }
                }
            }
        }

        const TargetCand* src = (normCount > 0) ? normTop : fallTop;
        const int cnt = (normCount > 0) ? normCount : fallCount;
        for (int c = 0; c < cnt; ++c) {
            res.Cands[res.CandCount++] = src[c];
        }
    } else {
        // Two-Stage Top-5 AOE candidate collection + splash & friendly-fire refinement (exports Top-3 for LOS fallback)
        AoeCand normTop[kAoeTopK]{};
        int normCount = 0;
        AoeCand fallTop[kAoeTopK]{};
        int fallCount = 0;

        for (int by = by0; by <= by1; ++by) {
            for (int bx = bx0; bx <= bx1; ++bx) {
                for (int16_t eIdx = ctx.EnemyGrid.BucketHead(bx, by); eIdx >= 0; eIdx = ctx.EnemyGrid.NextItem(eIdx)) {
                    if (f.CurTargetLosBlocked && eIdx == curIdx) {
                        continue;
                    }
                    const EnemySnap& e = ctx.Enemies[eIdx];
                    if (e.AlreadyLethal) {
                        double fs = -1.0, fdmg = 0.0;
                        int8_t fwi = 0;
                        if (ScoreFriendVsEnemyBase(ctx, f, e, true, fs, fdmg, fwi)) {
                            InsertTopCand(fallTop, fallCount, kAoeTopK, AoeCand{ eIdx, fwi, fs, fdmg });
                        }
                        continue;
                    }

                    double s = -1.0, dmg = 0.0;
                    int8_t wi = 0;
                    if (ScoreFriendVsEnemyBase(ctx, f, e, false, s, dmg, wi)) {
                        InsertTopCand(normTop, normCount, kAoeTopK, AoeCand{ eIdx, wi, s, dmg });
                    }
                }
            }
        }

        auto fillFromAoeTop = [&](const AoeCand* arr, int count) {
            bool anyAoe = false;
            for (int c = 0; c < count; ++c) {
                if (f.Weapons[arr[c].WeaponIdx].IsAoe) {
                    anyAoe = true;
                    break;
                }
            }
            if (!anyAoe) {
                const int keep = std::min(count, f.NeedsObstacleFallback ? kFallbackTopK : 1);
                for (int c = 0; c < keep; ++c) {
                    res.Cands[res.CandCount++] = TargetCand{ arr[c].EnemyIdx, arr[c].WeaponIdx, arr[c].BaseScore, arr[c].ShotDmg };
                }
                return;
            }

            const int keepMax = f.NeedsObstacleFallback ? kFallbackTopK : 1;
            for (int c = 0; c < count; ++c) {
                const ResolvedWeapon& rw = f.Weapons[arr[c].WeaponIdx];
                const double total = rw.IsAoe
                    ? EvaluateAoeTotalScore(ctx, f, rw, arr[c].EnemyIdx, arr[c].BaseScore)
                    : arr[c].BaseScore;
                const bool vetoFodderFf =
                    rw.IsAoe &&
                    (total < kAoeSevereFfCeaseThreshold) &&
                    (ctx.Enemies[arr[c].EnemyIdx].TargetValue < kHighValueTargetThreshold);
                if (!vetoFodderFf) {
                    InsertTargetCand(res.Cands, res.CandCount, keepMax,
                        TargetCand{ arr[c].EnemyIdx, arr[c].WeaponIdx, total, arr[c].ShotDmg });
                }
            }
        };

        if (normCount > 0) {
            fillFromAoeTop(normTop, normCount);
        }
        if (res.CandCount == 0 && fallCount > 0) {
            fillFromAoeTop(fallTop, fallCount);
        }
    }

    if (res.CandCount == 0) {
        if (!res.CurTargetInvalid && curIdx >= 0 && f.Weapons[res.CurWpnIdx].IsAoe &&
            ctx.Enemies[curIdx].TargetValue < kHighValueTargetThreshold &&
            res.CurScore < kAoeSevereFfCeaseThreshold) {
            res.ShouldCeaseSevereAoeFf = true;
        }
        return res;
    }

    // Apply switch hysteresis / cooldown against current target:
    // If current target should be kept, place it as sole candidate (no Step 4 retarget).
    if (ShouldKeepCurrentTarget(ctx, f, res, res.Cands[0], inAutoCooldown)) {
        res.Cands[0] = TargetCand{ static_cast<int16_t>(curIdx), res.CurWpnIdx, res.CurScore, res.CurShotDmg };
        res.CandCount = 1;
    }

    return res;
}

} // namespace sfc
