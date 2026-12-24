#include "arena/real_arena_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace sfc::sim {

// Mirrors Ares 3.0 What_Weapon_Should_I_Use + Hooks.Ammo.cpp:119 (NoAmmoWeapon)
int PickRealWeaponIndex(const RealSimUnit& shooter, const RealSimUnit& target) noexcept {
    const RealUnitDef& sd = *shooter.Def;
    const RealUnitDef& td = *target.Def;
    if (sd.WeaponCount == 0) return -1;

    // Ares 3.0 TechnoClass_SelectWeapon_NoAmmoWeapon: unconditional fallback when Ammo <= NoAmmoAmount
    if (sd.MaxAmmo > 0 && sd.NoAmmoWeapon >= 0 && sd.NoAmmoWeapon < sd.WeaponCount &&
        shooter.Ammo <= sd.NoAmmoAmount) {
        return sd.NoAmmoWeapon;
    }

    if (sd.WeaponCount == 1) return 0;

    // Air target prefers AA secondary (like PANTHER/MAMM Gattling even stage)
    if (td.IsInAir) {
        if (sd.Weapons[1].CanAA) return 1;
        if (sd.Weapons[0].CanAA) return 0;
        return -1;
    }

    const CachedVerses cv0 = QueryVersesFull(sd.Weapons[0].WarheadId, td.ArmorIdx);
    if (!cv0.Valid || cv0.Verses <= 0.0001f) {
        return 1;
    }
    const CachedVerses cv1 = QueryVersesFull(sd.Weapons[1].WarheadId, td.ArmorIdx);
    if (!cv1.Valid || cv1.Verses <= 0.0001f) {
        return 0;
    }
    return 0;
}

void ReleaseMcVictims(RealArenaWorld& w, int masterIdx) noexcept {
    for (int i = 0; i < w.UnitCount; ++i) {
        RealSimUnit& u = w.Units[i];
        if (u.Alive && u.MasterUnitIdx == masterIdx) {
            u.Team = u.OriginalTeam;
            u.MasterUnitIdx = -1;
            u.TargetIdx = -1;
        }
    }
}

void KillRealUnit(RealArenaWorld& w, int idx) noexcept {
    RealSimUnit& u = w.Units[idx];
    if (!u.Alive) return;
    u.Alive = false;
    u.Hp = 0.0;
    u.TargetIdx = -1;
    if (u.MasterUnitIdx >= 0 && u.MasterUnitIdx < w.UnitCount) {
        if (w.Units[u.MasterUnitIdx].ControlledCount > 0) {
            --w.Units[u.MasterUnitIdx].ControlledCount;
        }
        u.MasterUnitIdx = -1;
    }
    if (u.ControlledCount > 0) {
        ReleaseMcVictims(w, idx);
        u.ControlledCount = 0;
    }
}

void ApplyDebuffsToUnit(RealSimUnit& v, const RealWeaponDef& wp, double verses) noexcept {
    if (verses <= 0.0001) return;
    if (wp.EmpDuration > 0) {
        int nextEmp = v.EmpFrames + wp.EmpDuration;
        if (wp.EmpCap > 0 && nextEmp > wp.EmpCap) nextEmp = wp.EmpCap;
        if (nextEmp > v.EmpFrames) v.EmpFrames = nextEmp;
    }
    if (wp.DisableWeaponsDuration > 0) {
        v.DisableWeaponFrames = std::max(v.DisableWeaponFrames, wp.DisableWeaponsDuration);
    }
    if (wp.AttachEffectDuration > 0) {
        v.AttachEffectFrames = std::max(v.AttachEffectFrames, wp.AttachEffectDuration);
        if (wp.AttachEffectArmorMult < 0.99) {
            v.ArmorMult = std::min(v.ArmorMult, std::max(0.05, wp.AttachEffectArmorMult));
        }
        if (wp.AttachEffectFirepowerMult < 0.99) {
            // Note: MO Suppressor uses negative FirepowerMultiplier (-0.5 -> reduces FP by 50% or suppresses)
            const double mult = (wp.AttachEffectFirepowerMult < 0.0)
                ? std::max(0.10, 1.0 + wp.AttachEffectFirepowerMult)
                : wp.AttachEffectFirepowerMult;
            v.FirepowerMult = std::min(v.FirepowerMult, mult);
        }
        if (wp.AttachEffectSpeedMult < 0.99) {
            v.SpeedMult = std::min(v.SpeedMult, std::max(0.05, wp.AttachEffectSpeedMult));
        }
    }
}

void ApplyRealDamage(
    RealArenaWorld& w,
    int attackerTeam,
    int victimIdx,
    uint32_t whId,
    double rawDmg,
    const RealWeaponDef* debuffSource,
    int shooterIdx) noexcept {
    RealSimUnit& v = w.Units[victimIdx];
    if (!v.Alive) return;

    const CachedVerses cv = QueryVersesFull(whId, v.Def->ArmorIdx);
    if (!cv.Valid || cv.Verses <= 0.0001f) {
        return;
    }

    if (debuffSource && v.Team != attackerTeam) {
        ApplyDebuffsToUnit(v, *debuffSource, static_cast<double>(cv.Verses));
    }

    if (rawDmg <= 0.0) return;

    const double arm = (v.ArmorMult > 0.05) ? v.ArmorMult : 0.05;
    double effDmg = (rawDmg * static_cast<double>(cv.Verses)) / arm;
    if (w.CountryArmor && v.Def->WaveArmor != 1.0) {
        // The engine truncates the armored hit before applying Verses.
        // Keep the solver snapshot unchanged, as in the live adapter.
        effDmg = std::floor(rawDmg / (arm * v.Def->WaveArmor)) * static_cast<double>(cv.Verses);
    }
    if (effDmg <= 0.0) return;
    if (w.FlightModel) {
        effDmg = std::clamp(std::floor(effDmg), static_cast<double>(w.Db->MinDamage()),
                            static_cast<double>(w.Db->MaxDamage()));
    }
    w.Stats.Effective += effDmg;
    w.Stats.Excess += std::max(0.0, effDmg - v.Hp);
    w.Stats.Applied += std::min(v.Hp, effDmg);
    if (!debuffSource) {
        w.Radiation += std::min(v.Hp, effDmg);
        w.RadExcess += std::max(0.0, effDmg - v.Hp);
    }

    if (attackerTeam == w.ControlledTeam) {
        if (v.Team == w.ControlledTeam) {
            w.OwnFfDmg += (effDmg < v.Hp) ? effDmg : v.Hp;
        } else {
            w.OwnTotalDmg += effDmg;
            if (effDmg > v.Hp) {
                w.OwnOverkillDmg += (effDmg - v.Hp);
            }
        }
    }

    v.Hp -= effDmg;
    if (w.Retaliate && v.Team != attackerTeam && shooterIdx >= 0 && effDmg > 0) {
        v.Attacker = shooterIdx;
    }
    if (v.Hp <= 0.0) {
        KillRealUnit(w, victimIdx);
    }
}

void DetonateRealPayload(
    RealArenaWorld& w,
    int attackerTeam,
    int shooterIdx,
    int centerIdx,
    const RealWeaponDef& wp,
    double shotDmg,
    const wave::Flight* impact) noexcept {
    // Free fragments can aim at empty ground. There is no implicit victim.
    const auto* target = centerIdx >= 0 ? &w.Units[centerIdx] : nullptr;
    if (!target && !impact) return;
    const double hp = target ? target->Hp : 0;
    const double applied = w.Stats.Applied, excess = w.Stats.Excess;
    const double rad = w.Radiation, radExcess = w.RadExcess;
    const double cx = impact ? impact->AimX : target->X;
    const double cy = impact ? impact->AimY : target->Y;
    const bool direct = target && target->Alive && (!impact ||
        Dist2D(cx, cy, target->X, target->Y) <= wave::BodyRadius(*target->Def));
    if (impact && direct) ++w.Stats.PrimaryHit;
    const bool centerAir = target && target->Def->IsInAir;
    const double dmg = std::max(0.0, shotDmg);

    // Direct hit: honor Warhead AffectsAllies / AffectsEnemies and shooter DamageSelf
    if (direct) {
        const bool isAlly = (w.Units[centerIdx].Team == attackerTeam);
        const bool skipSelf = (centerIdx == shooterIdx && !w.Units[centerIdx].Def->DamageSelf);
        if ((!isAlly && wp.AffectsEnemies) || (isAlly && wp.AffectsAllies && !skipSelf)) {
            ApplyRealDamage(w, attackerTeam, centerIdx, wp.WarheadId, dmg, &wp, shooterIdx);
        }
    }

    // Radiation burst (mirrors target_scoring.cpp:197-201 for EMPR/DESO)
    const uint32_t radWhId = ExtractWarheadId(w.Ctx.RangeParams.RadSiteWarhead);
    const double radFactor = w.Ctx.RangeParams.RadLevelFactor;
    const int32_t splashR = std::max(wp.SplashRadiusLeptons, (wp.RadLevel > 0 ? 512 : 0));

    if (splashR >= 32) {
        const double invR = 1.0 / static_cast<double>(splashR);
        const double falloffSpan = 1.0 - static_cast<double>(wp.PercentAtMax);
        for (int i = 0; i < w.UnitCount; ++i) {
            if (!w.Units[i].Alive) continue;
            if (w.Units[i].Def->IsInAir != centerAir) continue;
            const bool isAlly = (w.Units[i].Team == attackerTeam);
            const bool skipSelf = (i == shooterIdx && !w.Units[i].Def->DamageSelf);
            if (i == centerIdx && direct) {
                // Still apply radiation to center ground target
                if (wp.RadLevel > 0 && radWhId > 0u && !centerAir && !skipSelf) {
                    const double radDmg = static_cast<double>(wp.RadLevel) * radFactor * 3.0;
                    ApplyRealDamage(w, attackerTeam, i, radWhId, radDmg, nullptr);
                }
                continue;
            }
            const double d = Dist2D(cx, cy, w.Units[i].X, w.Units[i].Y);
            if (d > static_cast<double>(splashR)) continue;
            const double falloff = w.FlightModel ?
                wave::DamageAt(d, wp.SplashRadiusLeptons, wp.PercentAtMax) :
                std::max(0.05, 1.0 - falloffSpan * (d * invR));

            if (wp.SplashRadiusLeptons >= 32 && d <= static_cast<double>(wp.SplashRadiusLeptons)) {
                if ((!isAlly && wp.AffectsEnemies) || (isAlly && wp.AffectsAllies && !skipSelf)) {
                    ApplyRealDamage(w, attackerTeam, i, wp.WarheadId, dmg * falloff, &wp, shooterIdx);
                }
            }
            if (wp.RadLevel > 0 && radWhId > 0u && !w.Units[i].Def->IsInAir && !skipSelf) {
                const double radScale = w.FlightModel ? wave::DamageAt(d, 512, wp.PercentAtMax) : falloff;
                const double radDmg = static_cast<double>(wp.RadLevel) * radFactor * 3.0 * radScale;
                ApplyRealDamage(w, attackerTeam, i, radWhId, radDmg, nullptr);
            }
        }
    }
    if (w.TraceDamage) {
        std::printf("Payload %d,%u,%u,%s,%.8f,%.8f,%.8f,%.8f,%.8f\n",
            w.Frame, w.Units[shooterIdx].SourceId, target ? target->SourceId : 0, wp.WarheadName.c_str(),
            target ? hp - target->Hp : 0.0, w.Stats.Applied - applied, w.Stats.Excess - excess,
            w.Radiation - rad, w.RadExcess - radExcess);
    }
}

// Split at the carrier's limited travel range. Use the aim area, not the
// release point, for AroundTarget. Select distinct targets without replacement.
void ReleaseFragments(RealArenaWorld& w, const RealSimBullet& carrier) noexcept {
    const auto& wp = *carrier.Wpn;
    const auto& child = *wp.Fragment;
    const auto& goal = w.Units[carrier.TargetIdx];
    const auto& path = carrier.Path;
    const double cx = goal.Alive ? goal.X : path.AimX;
    const double cy = goal.Alive ? goal.Y : path.AimY;
    const double d = Dist2D(path.X, path.Y, cx, cy);
    const double t = std::min(1.0, wp.SplitRange / std::max(d, 1.0));
    const double x = path.X + (cx - path.X) * t, y = path.Y + (cy - path.Y) * t;
    int choices[kRealMaxUnits], n = 0;
    for (int j = 0; j < w.UnitCount; ++j) {
        const auto& e = w.Units[j];
        if (!e.Alive || e.Team == carrier.Team || (e.Def->IsInAir ? !child.CanAA : !child.CanAG)
            || std::abs(cx - e.X) > wp.SplitRadius || std::abs(cy - e.Y) > wp.SplitRadius) continue;
        const auto cv = QueryVersesFull(child.WarheadId, e.Def->ArmorIdx);
        if (cv.Valid && cv.Verses > 0.0f) choices[n++] = j;
    }
    uint32_t key = carrier.SplitKey;
    int slot = 0;
    for (int i = 0; i < wp.Cluster; ++i) {
        while (slot < kRealMaxBullets && w.Bullets[slot].Active) ++slot;
        if (slot == kRealMaxBullets) { w.Overflow = true; return; }
        auto& b = w.Bullets[slot++];
        b = {};
        b.Active = true;
        b.Created = w.Frame; // Never advance on the release frame, regardless of slot order.
        b.Team = carrier.Team;
        b.ShooterIdx = carrier.ShooterIdx;
        b.Wpn = &child;
        b.ShotDamage = child.Damage;
        double tx = cx, ty = cy;
        if (n) {
            const int selected = static_cast<int>(wave::Draw(key) * n);
            b.TargetIdx = choices[selected];
            choices[selected] = choices[--n];
            tx = w.Units[b.TargetIdx].X;
            ty = w.Units[b.TargetIdx].Y;
        } else {
            tx += (2 * wave::Draw(key) - 1) * wp.SplitRadius;
            ty += (2 * wave::Draw(key) - 1) * wp.SplitRadius;
        }
        b.Path.Launch(child, x, y, tx, ty, w.Db->Gravity(), w.Ctx.RangeParams.BallisticScatterLeptons,
                      key ^ (i * 2654435761u), b.TargetIdx >= 0 && child.Guided);
        ++w.Stats.Launched;
    }
}

void FireShrapnel(RealArenaWorld& w, int shooterIdx, int targetIdx, const RealWeaponDef& child) noexcept {
    const auto& center = w.Units[targetIdx];
    const int team = w.Units[shooterIdx].Team;
    double best = child.RangeLeptons;
    int next = -1;
    for (int i = 0; i < w.UnitCount; ++i) {
        const auto& e = w.Units[i];
        if (!e.Alive || i == targetIdx || e.Team == team || (e.Def->IsInAir ? !child.CanAA : !child.CanAG)) continue;
        const double d = Dist2D(center.X, center.Y, e.X, e.Y);
        if (d > best || d < child.MinRangeLeptons) continue;
        const auto cv = QueryVersesFull(child.WarheadId, e.Def->ArmorIdx);
        if (!cv.Valid || cv.Verses <= 0.0001f) continue;
        best = d;
        next = i;
    }
    if (next >= 0) DetonateRealPayload(w, team, shooterIdx, next, child, child.Damage);
}

void AdvanceCharge(RealSimUnit& u) noexcept {
    const auto& d = *u.Def;
    if (d.GroundCycle.empty()) return;
    // Approximate sustained engagement by time spent rearming after a shot.
    if (u.Rearm > 0 && u.EmpFrames <= 0 && u.DisableWeaponFrames <= 0) {
        u.Charge = static_cast<int>((static_cast<int64_t>(u.Charge) + d.RateUp) % d.GroundCycle.back().End);
    } else {
        u.Charge = std::max(0, u.Charge - d.RateDown);
    }
}

const RealWeaponDef& ActiveWeapon(const RealArenaWorld& w, const RealSimUnit& u,
                                  const RealSimUnit& target, int slot) noexcept {
    if (w.Staged && slot == 0 && !target.Def->IsInAir) {
        for (const auto& stage : u.Def->GroundCycle) {
            if (u.Charge < stage.End) return stage.Weapon;
        }
    }
    return u.Def->Weapons[slot];
}

// One opportunity to answer a nearby attacker before the next squad order.
// Never interrupt a burst or a target already in weapon range.
void AnswerAttack(RealArenaWorld& w, RealSimUnit& u) noexcept {
    const int idx = u.Attacker;
    u.Attacker = -1;
    if (idx < 0 || !u.Alive || u.EmpFrames > 0 || u.DisableWeaponFrames > 0 ||
        u.WayX >= 0 || u.BurstIndex || u.MasterUnitIdx >= 0 || u.TargetIdx == idx) return;
    const auto& enemy = w.Units[idx];
    if (!enemy.Alive || u.Team == enemy.Team) return;
    const int wi = PickRealWeaponIndex(u, enemy);
    if (wi < 0) return;
    const auto& wp = ActiveWeapon(w, u, enemy, wi);
    if (wp.IsMindControl || wp.IsTemporal || (enemy.Def->IsInAir ? !wp.CanAA : !wp.PassiveGround)) return;
    const auto cv = QueryVersesFull(wp.WarheadId, enemy.Def->ArmorIdx);
    if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) return;
    const double d = Dist2D(u.X, u.Y, enemy.X, enemy.Y);
    if (d > std::max(u.Def->SightLeptons, wp.RangeLeptons) || d < wp.MinRangeLeptons) return;
    if (u.TargetIdx >= 0) {
        const auto& old = w.Units[u.TargetIdx];
        if (old.Alive && old.Team != u.Team) {
            const int slot = PickRealWeaponIndex(u, old);
            const double prev = Dist2D(u.X, u.Y, old.X, old.Y);
            if (prev <= d || (slot >= 0 && prev <= ActiveWeapon(w, u, old, slot).RangeLeptons)) return;
        }
    }
    u.TargetIdx = idx;
    u.TargetWpnIdx = static_cast<int8_t>(wi);
}

int ShotDelay(const RealArenaWorld& w, RealSimUnit& u, const RealWeaponDef& wp, int burstSlot) noexcept {
    if (burstSlot >= 0 && (!w.Cadence || wp.ExplicitDelay[burstSlot])) {
        return std::max(1, wp.BurstDelays[burstSlot]);
    }
    if (!w.Cadence) return wp.ROF;
    // A separate stream per shooter keeps timing independent of flight scatter and squad orders.
    uint32_t key = w.Seed ^ (u.SourceId * 2654435761u) ^ (++u.DelayDraws * 2246822519u) ^ 0x93a87b1du;
    const int jitter = static_cast<int>(3 * wave::Draw(key));
    if (burstSlot >= 0) return 3 + jitter;
    return wp.ROF + jitter + (u.Def->InfantryType ? 2 : 0);
}

void FireRealWeapon(RealArenaWorld& w, int shooterIdx, int targetIdx, int8_t wpnIdx) noexcept {
    RealSimUnit& s = w.Units[shooterIdx];
    RealSimUnit& t = w.Units[targetIdx];
    const RealUnitDef& sd = *s.Def;
    const RealWeaponDef& wp = ActiveWeapon(w, s, t, wpnIdx);

    if (s.BurstWpnIdx != wpnIdx) {
        s.BurstIndex = 0;
        s.BurstWpnIdx = wpnIdx;
    }

    auto consumeAmmo = [&]() {
        const bool isFreeNoAmmoFallback = (sd.NoAmmoWeapon >= 0 && wpnIdx == sd.NoAmmoWeapon);
        if (!isFreeNoAmmoFallback && sd.MaxAmmo > 0 && s.Ammo > 0) {
            --s.Ammo;
            if ((w.RestartReload || s.ReloadTimer <= 0) && sd.ReloadFrames > 0) {
                s.ReloadTimer = sd.ReloadFrames;
            }
        }
    };

    if (wp.IsSuicide || sd.IsSuicide) {
        s.BurstIndex = 0;
        s.Rearm = std::max(1, wp.ROF);
        consumeAmmo();
        DetonateRealPayload(w, s.Team, shooterIdx, targetIdx, wp, wp.Damage);
        KillRealUnit(w, shooterIdx);
        return;
    }

    if (wp.IsMindControl) {
        s.BurstIndex = 0;
        s.Rearm = std::max(1, wp.ROF);
        consumeAmmo();
        const bool canCap = t.Def->IsMindControllable && t.MasterUnitIdx < 0 && t.Team != s.Team;
        const bool hasSlot = sd.InfiniteMindControl || (s.ControlledCount < sd.MaxControlNodes);
        if (canCap && hasSlot) {
            t.Team = s.Team;
            t.MasterUnitIdx = shooterIdx;
            t.TargetIdx = -1;
            t.BurstIndex = 0;
            ++s.ControlledCount;
            if (sd.InfiniteMindControl && s.ControlledCount > w.Ctx.RangeParams.OverloadSafeCount) {
                s.Hp -= 120.0;
                if (s.Hp <= 0.0) {
                    KillRealUnit(w, shooterIdx);
                }
            }
        }
        return;
    }

    if (wp.IsTemporal) {
        s.BurstIndex = 0;
        s.Rearm = std::max(1, wp.ROF);
        consumeAmmo();
        if (t.Def->IsWarpable) {
            const CachedVerses cv = QueryVersesFull(wp.WarheadId, t.Def->ArmorIdx);
            const double v = (cv.Valid && cv.Verses > 0.0f) ? static_cast<double>(cv.Verses) : 0.0;
            const int step = std::max(15, static_cast<int>(wp.Damage * v * 45.0));
            t.BeingWarped = true;
            t.WarpRemaining -= step;
            if (t.WarpRemaining <= 0) {
                KillRealUnit(w, targetIdx);
            }
        }
        return;
    }

    // Per-shot Burst scheduling (matches YR BurstDelay0..3 + ROF after final burst shot)
    const int shotNum = s.BurstIndex;
    const bool moreInBurst = (wp.Burst > 1) && (shotNum + 1 < wp.Burst);
    if (moreInBurst) {
        const int dIdx = (shotNum < 4) ? shotNum : 3;
        s.Rearm = ShotDelay(w, s, wp, dIdx);
        ++s.BurstIndex;
        if (w.Scripted) consumeAmmo();
    } else {
        s.BurstIndex = 0;
        s.Rearm = ShotDelay(w, s, wp, -1);
        consumeAmmo();
    }

    const double shotDmg = std::max(0.0, wp.Damage * s.FirepowerMult);
    const int speed = w.FlightModel ? wp.FlightSpeed : wp.ProjectileSpeed;
    if (speed <= 0) {
        DetonateRealPayload(w, s.Team, shooterIdx, targetIdx, wp, shotDmg);
        if (w.Chain && wp.Shrapnel) FireShrapnel(w, shooterIdx, targetIdx, *wp.Shrapnel);
    } else {
        const double dist = Dist2D(s.X, s.Y, t.X, t.Y);
        const int flight = std::max(1, static_cast<int>(std::ceil(dist / speed)));
        for (int bi = 0; bi < kRealMaxBullets; ++bi) {
            if (!w.Bullets[bi].Active) {
                RealSimBullet& b = w.Bullets[bi];
                b.Created = w.Frame;
                b.Team = s.Team;
                b.ShooterIdx = shooterIdx;
                b.TargetIdx = targetIdx;
                b.Wpn = &wp;
                b.ShotDamage = shotDmg;
                b.FramesLeft = flight;
                ++w.Stats.Launched;
                if (w.FlightModel) {
                    const uint32_t key = w.Seed ^ (s.SourceId * 2654435761u) ^ (++s.Launches * 2246822519u);
                    if (w.Split && wp.Fragment) {
                        b.SplitKey = key;
                        b.FramesLeft = std::max(1, static_cast<int>(std::ceil(std::min<double>(dist, wp.SplitRange) / speed)));
                    }
                    b.Path.Launch(wp, s.X, s.Y, t.X, t.Y, w.Db->Gravity(),
                                  w.Ctx.RangeParams.BallisticScatterLeptons, key);
                }
                b.Active = true;
                return;
            }
        }
        w.Overflow = true;
    }
}

} // namespace sfc::sim
