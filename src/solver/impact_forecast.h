#pragma once

#include "solver/solver_context.h"
#include "solver/damage_matrix_cache.h"

namespace sfc {

// combat.cpp:148-170, 247-286. Distances are truncated before comparison.
// We know current centers, not future impact positions or building cells.
inline double DistanceSquared3D(const CoordStruct& a, const CoordStruct& b) noexcept {
    const double x = double(a.X) - b.X, y = double(a.Y) - b.Y, z = double(a.Z) - b.Z;
    return x*x + y*y + z*z;
}

template<typename Unit>
inline int BlastDistance(const EnemySnap& center, const Unit& victim, int spread, bool legacy) noexcept {
    if (spread <= 0 || center.IsInAir != victim.IsInAir) return -1;
    if (legacy) {
        const double dx = double(center.Coord.X) - victim.Coord.X;
        const double dy = double(center.Coord.Y) - victim.Coord.Y;
        const double d2 = dx*dx + dy*dy;
        return d2 > double(spread)*spread ? -1 : static_cast<int>(std::sqrt(d2));
    }
    const double d2 = DistanceSquared3D(center.Coord, victim.Coord);
    const double edge = double(spread) + 1;
    if (d2 >= edge * edge) return -1;
    const int d = static_cast<int>(std::sqrt(d2));
    return victim.IsAircraft && victim.IsInAir ? d / 2 : d;
}

template<typename Visit>
inline void VisitNearby(const SpatialGrid& grid, const CoordStruct& center, int radius, Visit visit) noexcept {
    int x0, x1, y0, y1;
    grid.ComputeQueryRange(center.X, center.Y, radius, x0, x1, y0, y1);
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
            for (int16_t j = grid.BucketHead(x, y); j >= 0; j = grid.NextItem(j)) visit(j);
}

// Antares 792ead3, Ext/Bullet/Hooks.cpp:163-245. One draw per child.
// Non-locked draws are without replacement, padded with cells to Cluster.
// This is conditional on the visible roster at the time of the snapshot.
struct ImpactForecast {
    static constexpr int SplitRadius = 0x500;
    const ResolvedWeapon& Weapon;
    const EnemySnap& Center;
    double Locked = 1;
    double PerCandidate = 0;
    int Radius;
    bool Legacy;

    template<typename Unit>
    bool Eligible(const Unit& u) const noexcept {
        return (!u.IsInAir || Weapon.Split.CanAA) &&
            DistanceSquared3D(Center.Coord, u.Coord) < SplitRadius * SplitRadius;
    }

    ImpactForecast(const SolverContext& ctx, const ResolvedWeapon& w, const EnemySnap& center) noexcept
        : Weapon(w), Center(center), Radius(w.SplashRadiusLeptons), Legacy(ctx.RangeParams.LegacyForecast) {
        if (w.Split.Count <= 0) return;
        Radius = std::max(Radius, SplitRadius);
        int candidates = 0;
        VisitNearby(ctx.EnemyGrid, center.Coord, SplitRadius, [&](int j) {
            candidates += Eligible(ctx.Enemies[j]);
        });
        if (w.AffectsAllies) {
            VisitNearby(ctx.AllyGrid, center.Coord, SplitRadius, [&](int j) {
                candidates += Eligible(ctx.Allies[j]);
            });
        }
        Locked = w.Split.Keep * w.Split.Count;
        PerCandidate = (w.Split.Count - Locked) / std::max(w.Split.Count, candidates);
    }

    double CenterShots() const noexcept {
        return Locked + (PerCandidate > 0 && Eligible(Center) ? PerCandidate : 0);
    }

    // Include directed shots at each neighbor and blast from shots aimed
    // at the center. Once children exist, each has its own actual aim point.
    template<typename Unit>
    double Neighbor(const Unit& u, int distance, double verses, int cap) const noexcept {
        double raw = 0;
        if (PerCandidate > 0 && Eligible(u))
            raw += PerCandidate * VolleyRawDamage(Weapon, u.Defense, verses, cap);
        if (distance >= 0)
            raw += CenterShots() * VolleyRawDamage(Weapon, u.Defense, verses, cap, distance);
        return raw;
    }
};

// Never re-credit the direct victim. The caller knows whether a shot is
// already airborne or still subject to the solver's reservation policy.
inline void CreditNeighbors(SolverContext& ctx, const ResolvedWeapon& w, int centerIdx,
                            double scale, bool inFlight) noexcept {
    if (!w.Warhead || (w.SplashRadiusLeptons <= 0 && w.Split.Count <= 0) || scale <= 0) return;
    const ImpactForecast plan(ctx, w, ctx.Enemies[centerIdx]);
    VisitNearby(ctx.EnemyGrid, plan.Center.Coord, plan.Radius, [&](int j) {
        if (j == centerIdx) return;
        EnemySnap& victim = ctx.Enemies[j];
        if (!inFlight && victim.AlreadyLethal) return;
        const int d = BlastDistance(plan.Center, victim, w.SplashRadiusLeptons, plan.Legacy);
        if (d < 0 && !w.Split.Count) return;
        const auto cv = DamageMatrixCache::Query(w.Warhead, victim.ArmorIdx);
        if (!cv.Valid || cv.Verses <= 0) return;
        const double raw = plan.Neighbor(victim, d, cv.Verses, ctx.RangeParams.MaxDamage) * scale;
        if (inFlight) victim.IncomingRawDmg += raw;
        else if (raw > (plan.Legacy ? 1.0 : 0.0)) DeductEnemyAllocHp(victim, raw * solver_cfg::kAoeSplashDeductFactor);
    });
}

} // namespace sfc
