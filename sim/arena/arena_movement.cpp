#include "arena/real_arena_internal.h"

#include <algorithm>
#include <cmath>

namespace sfc::sim {

// Vanilla-like sticky nearest-enemy AI respecting real PassiveAcquire & AA/AG & MC slots
void RunRealVanillaAI(RealArenaWorld& w, int team) noexcept {
    for (int i = 0; i < w.UnitCount; ++i) {
        RealSimUnit& u = w.Units[i];
        if (!u.Alive || u.Team != team || u.Def->WeaponCount == 0 || u.BeingWarped || u.BeamTarget >= 0) continue;
        if (u.EmpFrames > 0 || u.DisableWeaponFrames > 0) continue;

        // Keep sticky target if still valid and reachable
        if (u.TargetIdx >= 0 && u.TargetIdx < w.UnitCount &&
            w.Units[u.TargetIdx].Alive && w.Units[u.TargetIdx].Team != team) {
            const RealWeaponDef& tw = u.Def->Weapons[u.TargetWpnIdx];
            const double d = Dist2D(u.X, u.Y, w.Units[u.TargetIdx].X, w.Units[u.TargetIdx].Y);
            const bool blocked = tw.SubjectToObstacles &&
                SegmentHitsCliff(w.Cliff, u.X, u.Y, w.Units[u.TargetIdx].X, w.Units[u.TargetIdx].Y);
            if (d <= static_cast<double>(tw.RangeLeptons) + 384.0 && !blocked) {
                // Fixed-slot MC stops once full
                if (!tw.IsMindControl || u.Def->InfiniteMindControl || u.ControlledCount < u.Def->MaxControlNodes) {
                    continue;
                }
            }
        }

        int bestIdx = -1;
        int8_t bestWpn = 0;
        double bestDist = 1e18;
        for (int j = 0; j < w.UnitCount; ++j) {
            const RealSimUnit& e = w.Units[j];
            if (!e.Alive || e.Team == team) continue;
            const int wi = PickRealWeaponIndex(u, e);
            if (wi < 0) continue;
            const RealWeaponDef& wp = u.Def->Weapons[wi];
            if (e.Def->IsInAir ? !wp.CanAA : !wp.CanAG) continue;
            if (wp.IsMindControl) {
                if (!e.Def->IsMindControllable || e.MasterUnitIdx >= 0) continue;
                if (!u.Def->InfiniteMindControl && u.ControlledCount >= u.Def->MaxControlNodes) continue;
            }
            if (wp.IsTemporal && !e.Def->IsWarpable) continue;

            const CachedVerses cv = QueryVersesFull(wp.WarheadId, e.Def->ArmorIdx);
            if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) continue;

            const double d = Dist2D(u.X, u.Y, e.X, e.Y);
            if (d < bestDist) {
                bestDist = d;
                bestIdx = j;
                bestWpn = static_cast<int8_t>(wi);
            }
        }
        if (bestIdx != u.TargetIdx && team == w.ControlledTeam && bestIdx >= 0) {
            ++w.OwnRetargets;
        }
        if (bestIdx < 0) {
            u.BurstIndex = 0;
        }
        u.TargetIdx = bestIdx;
        u.TargetWpnIdx = bestWpn;
    }
}

// Attack Any selects a common objective. Most members keep that order even if
// they have to approach from beyond weapon range. A live solver override persists
// until the assigned target dies or changes owner.
void RunSquadOrders(RealArenaWorld& w, int frame) noexcept {
    for (int si = 0; si < w.SquadCount; ++si) {
        auto& squad = w.Squads[si];
        if (frame < squad.Start) continue;
        if (squad.Target >= 0 && w.Units[squad.Target].Alive &&
            w.Units[squad.Target].Team != squad.Side) continue;
        double x = 0, y = 0;
        int n = 0;
        const RealSimUnit* leader = nullptr;
        for (int i = 0; i < w.UnitCount; ++i) {
            const auto& u = w.Units[i];
            if (!u.Alive || u.Team != squad.Side || u.Squad != si) continue;
            // TeamClass::FetchALeader prefers the highest LeadershipRating.
            // In a tie, retain the ground-capable representative for Attack Any.
            const int rating = w.Routing ? u.Def->LeadershipRating : 0;
            const int current = w.Routing && leader ? leader->Def->LeadershipRating : 0;
            if (!leader || rating > current || (rating == current &&
                !leader->Def->Weapons[0].PassiveGround && u.Def->Weapons[0].PassiveGround)) leader = &u;
            x += u.X;
            y += u.Y;
            ++n;
        }
        squad.Target = -1;
        if (!leader) continue;
        x = w.Routing ? leader->X : x / n;
        y = w.Routing ? leader->Y : y / n;
        double best = 1e18;
        for (int j = 0; j < w.UnitCount; ++j) {
            const auto& e = w.Units[j];
            if (!e.Alive || e.Team == squad.Side) continue;
            const int wi = PickRealWeaponIndex(*leader, e);
            if (wi < 0) continue;
            const auto& wp = leader->Def->Weapons[wi];
            if (e.Def->IsInAir ? !wp.CanAA : !wp.PassiveGround) continue;
            const auto cv = QueryVersesFull(wp.WarheadId, e.Def->ArmorIdx);
            if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) continue;
            // The map's team Attack Any objective overwhelmingly selects ground
            // objects. Still permit air targets when no valid ground objective remains.
            const double d = Dist2D(x, y, e.X, e.Y) + (e.Def->IsInAir ? 200000.0 : 0.0);
            if (d < best) {
                best = d;
                squad.Target = j;
            }
        }
    }
    for (int i = 0; i < w.UnitCount; ++i) {
        auto& u = w.Units[i];
        if (!u.Alive || u.EmpFrames > 0) continue;
        if (u.TargetIdx >= 0 && w.Units[u.TargetIdx].Alive &&
            w.Units[u.TargetIdx].Team != u.Team) continue;
        u.TargetIdx = -1;
        u.BurstIndex = 0;
        const auto& squad = w.Squads[u.Squad];
        if (squad.Side != u.Team || squad.Target < 0 || u.WayX >= 0) continue;
        const int wi = PickRealWeaponIndex(u, w.Units[squad.Target]);
        if (wi < 0) continue;
        if (!w.Units[squad.Target].Def->IsInAir && !u.Def->Weapons[wi].PassiveGround &&
            !u.Def->Weapons[wi].CanAA) continue;
        u.TargetIdx = squad.Target;
        u.TargetWpnIdx = static_cast<int8_t>(wi);
        u.AimDelay = 4 + static_cast<int>(w.NextRand() % 12);
    }
}

double ApproachSpeed(const RealSimUnit& u) noexcept {
    // JumpjetSpeed is already in leptons/frame. Ground rates include formation
    // congestion and turning, estimated over the first unengaged movement samples.
    const auto& d = *u.Def;
    if (d.IsInAir) return d.JumpjetSpeed;
    return d.SpeedLeptonsPerFrame * (d.IsInfantry ? 0.65 : 0.85);
}

// Short-horizon navigation for a crowded open field. Rebuild from a common
// snapshot each frame. Check a disc swept over the next solve interval before
// taking a step. Obstacles behind the mover must never prevent separation.
void GroundTraffic::Build(const RealArenaWorld& w) noexcept {
    std::fill_n(Head, Dim * Dim, -1);
    for (int i = 0; i < w.UnitCount; ++i) {
        const auto& u = w.Units[i];
        if (!u.Alive || u.Def->IsInAir) continue;
        X[i] = u.X;
        Y[i] = u.Y;
        Radius[i] = wave::BodyRadius(*u.Def);
        const int b = Bucket(static_cast<int>(X[i] / Cell), static_cast<int>(Y[i] / Cell));
        Next[i] = Head[b];
        Head[b] = i;
    }
}

void GroundTraffic::Step(RealArenaWorld& w, int i, double nx, double ny, double step) const noexcept {
    auto& u = w.Units[i];
    const double look = std::min(256.0, step * kRealSolveInterval);
    const int bx = static_cast<int>(X[i] / Cell), by = static_cast<int>(Y[i] / Cell);
    // Candidate headings are straight, +/-45 degrees, +/-90 degrees. Prefer
    // the previous detour side on ties to reduce left/right oscillation.
    constexpr double diag = 0.7071067811865476;
    constexpr double along[] = {1, diag, diag, 0, 0};
    constexpr double across[] = {0, diag, -diag, 1, -1};
    const int sign = u.TurnSign ? u.TurnSign : ((u.SourceId & 1) ? 1 : -1);
    double best = -1.0;
    double dx = 0, dy = 0;
    int choice = -1;
    for (int c = 0; c < 5; ++c) {
        const double vx = nx * along[c] - ny * across[c] * sign;
        const double vy = ny * along[c] + nx * across[c] * sign;
        double free = look;
        for (int yy = by - 1; yy <= by + 1 && free > 0; ++yy) {
            for (int xx = bx - 1; xx <= bx + 1 && free > 0; ++xx) {
                for (int j = Head[Bucket(xx, yy)]; j >= 0; j = Next[j]) {
                    if (i == j) continue;
                    // Allow a column to advance behind its moving leader.
                    // Never extrapolate farther than our own lookahead.
                    const auto& other = w.Units[j];
                    const double advance = std::clamp((other.LastDX * vx + other.LastDY * vy)
                                                      * kRealSolveInterval, 0.0, look);
                    const double ax = X[j] - X[i] + vx * advance;
                    const double ay = Y[j] - Y[i] + vy * advance;
                    const double projected = ax * vx + ay * vy;
                    if (projected <= 0) continue;
                    // Mobile groups can yield to each other. Reserve one body
                    // around a mobile centre; use full clearance against fixed
                    // objects. SeparateGroundUnits shares the residual overlap.
                    const bool fixed = other.EmpFrames > 0 || other.Def->SpeedLeptonsPerFrame <= 0;
                    const double gap = fixed ? Radius[i] + Radius[j] : std::max(Radius[i], Radius[j]);
                    if (projected >= free + gap) continue;
                    const double side = ax * vy - ay * vx;
                    if (side * side >= gap * gap) continue;
                    free = std::min(free, projected - std::sqrt(gap * gap - side * side));
                    if (free <= 0) break;
                }
            }
        }
        if (free <= 0) continue;
        const double score = free * (1 + along[c]);
        if (score > best) {
            const double move = std::min(free, step);
            best = score;
            dx = vx * move;
            dy = vy * move;
            choice = c;
        }
        if (c == 0 && free == look) break;
    }
    if (choice < 0) {
        ++w.Stats.Waits;
        u.Moving = false;
        return;
    }
    if (choice > 0) {
        ++w.Stats.Detours;
        u.TurnSign = across[choice] > 0 ? sign : -sign;
    }
    u.X += dx;
    u.Y += dy;
}

// Approximate one vehicle or three infantry per cell. Resolve only local
// overlaps, independently of faction and policy. This is not terrain pathfinding.
void SeparateGroundUnits(RealArenaWorld& w) noexcept {
    constexpr int dim = 64;
    int head[dim * dim];
    int next[kRealMaxUnits];
    std::fill_n(head, dim * dim, -1);
    for (int i = 0; i < w.UnitCount; ++i) {
        auto& u = w.Units[i];
        if (!u.Alive || u.Def->IsInAir) continue;
        const int x = static_cast<int>(u.X / 256.0);
        const int y = static_cast<int>(u.Y / 256.0);
        const auto bucket = [](int bx, int by) {
            return (by & (dim - 1)) * dim + (bx & (dim - 1));
        };
        const double radius = u.Def->IsInfantry ? 74.0 : 128.0;
        for (int by = y - 1; by <= y + 1; ++by) {
            for (int bx = x - 1; bx <= x + 1; ++bx) {
                for (int j = head[bucket(bx, by)]; j >= 0; j = next[j]) {
                    auto& v = w.Units[j];
                    const double gap = radius + (v.Def->IsInfantry ? 74.0 : 128.0);
                    double dx = u.X - v.X, dy = u.Y - v.Y;
                    if (dx * dx + dy * dy >= gap * gap) continue;
                    if (dx == 0 && dy == 0) dx = 1;
                    const double dist = std::sqrt(dx * dx + dy * dy);
                    const double shift = (gap - dist) * 0.5 / dist;
                    const bool lockU = w.Routing && (u.EmpFrames > 0 || u.Def->SpeedLeptonsPerFrame <= 0);
                    const bool lockV = w.Routing && (v.EmpFrames > 0 || v.Def->SpeedLeptonsPerFrame <= 0);
                    if (!lockU) {
                        u.X += dx * shift * (lockV ? 2 : 1);
                        u.Y += dy * shift * (lockV ? 2 : 1);
                    }
                    if (!lockV) {
                        v.X -= dx * shift * (lockU ? 2 : 1);
                        v.Y -= dy * shift * (lockU ? 2 : 1);
                    }
                }
            }
        }
        next[i] = head[bucket(x, y)];
        head[bucket(x, y)] = i;
    }
}

// A dead target or a former enemy is never a valid fallback destination.
// Scripted squads wait for a new order. Classic arenas can approach another enemy.
int ResolveMoveGoal(const RealArenaWorld& w, RealSimUnit& u) noexcept {
    int moveGoalIdx = u.TargetIdx;
    if (moveGoalIdx < 0 || !w.Units[moveGoalIdx].Alive || w.Units[moveGoalIdx].Team == u.Team) {
        u.TargetIdx = -1;
        u.BurstIndex = 0;
        if (w.Scripted) return -1;
        moveGoalIdx = -1;
        double bestD = 1e18;
        for (int j = 0; j < w.UnitCount; ++j) {
            const RealSimUnit& e = w.Units[j];
            if (!e.Alive || e.Team == u.Team) continue;
            const int wi = PickRealWeaponIndex(u, e);
            if (wi < 0) continue;
            const RealWeaponDef& wp = u.Def->Weapons[wi];
            if (e.Def->IsInAir ? !wp.CanAA : !wp.CanAG) continue;
            const CachedVerses cv = QueryVersesFull(wp.WarheadId, e.Def->ArmorIdx);
            if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) continue;
            const double d = Dist2D(u.X, u.Y, e.X, e.Y);
            if (d < bestD) {
                bestD = d;
                moveGoalIdx = j;
            }
        }
    }
    return moveGoalIdx;
}

} // namespace sfc::sim
