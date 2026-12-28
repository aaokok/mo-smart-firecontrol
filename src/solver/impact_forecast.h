#pragma once

#include "solver/solver_context.h"
#include "solver/damage_matrix_cache.h"
#include <type_traits>

namespace sfc {

// combat.cpp:148-170, 247-286. Distances are truncated before comparison.
// We know current centers, not future impact positions or building cells.
inline double DistanceSquared3D(const CoordStruct& a, const CoordStruct& b) noexcept {
    const double x = double(a.X) - b.X, y = double(a.Y) - b.Y, z = double(a.Z) - b.Z;
    return x*x + y*y + z*z;
}

template<typename Unit>
inline int BlastDistance(const EnemySnap& center, const Unit& victim, int spread, bool legacy, bool oldMath = false) noexcept {
    if (spread <= 0 || ((legacy || center.Defense.Height == hit::UnknownHeight) &&
        center.IsInAir != victim.IsInAir)) return -1;
    if (legacy) {
        const double dx = double(center.Coord.X) - victim.Coord.X;
        const double dy = double(center.Coord.Y) - victim.Coord.Y;
        const double d2 = dx*dx + dy*dy;
        return d2 > double(spread)*spread ? -1 : static_cast<int>(std::sqrt(d2));
    }
    const double d2 = DistanceSquared3D(center.Coord, victim.Coord);
    const int d = oldMath ? static_cast<int>(std::sqrt(d2)) : engine_math::BlastNorm(d2);
    if (d > spread) return -1;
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

// docs/evidence/ares-splits.md SPL30-35. If the shooter is drawn,
// Ares retries once with probability P(U > .5), removing only the final slot.
// Sum over the binomial distribution of unlocked draws, without touching RNG.
inline double ShooterDraws(int slots, int count, double lock) noexcept {
    constexpr double retry = 1073741823.0 / 2147483647.0;
    if (lock >= 1 || slots <= 0 || count <= 0) return 0;
    if (count > 64) return count * (1 - lock) / slots; // bound work on custom maps
    double survival = 1, expectation = 0;
    double survived[65]{1};
    for (int i = 0; i < count; ++i) {
        const double m = slots - i;
        survival *= 1 - ((1 - retry) + retry / m) / m;
        survived[i + 1] = survival;
    }
    // Start at the more probable end so p close to 1 never underflows.
    const double major = std::max(lock, 1 - lock);
    double probability = std::pow(major, count);
    for (int i = 0; i <= count; ++i) {
        const int n = lock > 0.5 ? i : count - i;
        expectation += probability * (1 - survived[n]);
        probability *= (count - i) * (1 - major) / ((i + 1) * major);
    }
    return expectation;
}
// Non-locked draws are without replacement, padded with cells to Cluster.
// This is conditional on the visible roster at the time of the snapshot.
struct ImpactForecast {
    static constexpr int SplitRadius = 0x500;
    const ResolvedWeapon& Weapon;
    const EnemySnap& Center;
    double Locked = 1;
    double PerCandidate = 0;
    double PerShooter = 0;
    int Radius;
    bool Legacy;

    template<typename Unit>
    bool Eligible(const Unit& u) const noexcept {
        return Weapon.Impact.Affects(u.Defense, Weapon.AffectsAllies, std::is_same_v<Unit, AllySnap>) &&
            (Weapon.Split.RetargetSelf || !Weapon.Source || Weapon.Source != u.Ptr) &&
            (!u.IsInAir || Weapon.Split.CanAA) &&
            DistanceSquared3D(Center.Coord, u.Coord) < SplitRadius * SplitRadius;
    }

    ImpactForecast(const SolverContext& ctx, const ResolvedWeapon& w, const EnemySnap& center) noexcept
        : Weapon(w), Center(center), Radius(w.SplashRadiusLeptons), Legacy(ctx.RangeParams.LegacyForecast) {
        // Table truncation can bring a point just beyond the nominal radius
        // into the blast. Expand the broad phase only, never the damage radius.
        if (!w.OldMath && Radius > 0) Radius += 1 + Radius / 16384;
        if (w.Split.Count <= 0) return;
        Radius = std::max(Radius, SplitRadius);
        int candidates = 0;
        bool self = false;
        VisitNearby(ctx.EnemyGrid, center.Coord, SplitRadius, [&](int j) {
            if (Eligible(ctx.Enemies[j])) {
                ++candidates;
                self |= w.Source && w.Source == ctx.Enemies[j].Ptr;
            }
        });
        if (w.AffectsAllies || w.Impact.Ext.Owner == 1 || w.Impact.SourceHouse >= 0) {
            VisitNearby(ctx.AllyGrid, center.Coord, SplitRadius, [&](int j) {
                if (Eligible(ctx.Allies[j])) {
                    ++candidates;
                    self |= w.Source && w.Source == ctx.Allies[j].Ptr;
                }
            });
        }
        // SPL30-35: U in {1,...,2^31-1} * 2^-31, lock iff U <= accuracy.
        // v4 snapshots lack source identity and used the continuous approximation.
        const double lock = w.Source ? std::min(1.0, std::floor(w.Split.Keep * 2147483648.0) / 2147483647.0)
                                     : w.Split.Keep;
        Locked = lock * w.Split.Count;
        const int slots = std::max(w.Split.Count, candidates);
        PerShooter = self ? ShooterDraws(slots, w.Split.Count, lock) : 0;
        if (slots > int(self)) PerCandidate = (w.Split.Count - Locked - PerShooter) / (slots - int(self));
    }

    double CenterShots() const noexcept {
        if (!Weapon.Split.Count) return 1;
        return Locked + (Eligible(Center) ? (Weapon.Source && Weapon.Source == Center.Ptr ? PerShooter : PerCandidate) : 0);
    }

    // Include directed shots at each neighbor and blast from shots aimed
    // at the center. Once children exist, each has its own actual aim point.
    template<typename Unit>
    double Neighbor(const Unit& u, int distance, double verses, int cap) const noexcept {
        double raw = 0;
        if (!Weapon.Impact.Affects(u.Defense, Weapon.AffectsAllies, std::is_same_v<Unit, AllySnap>)) return 0;
        if (Weapon.Split.Count && Eligible(u)) {
            const double aimed = Weapon.Source && Weapon.Source == u.Ptr ? PerShooter : PerCandidate;
            raw += aimed * VolleyRawDamage(Weapon, u.Defense, verses, cap);
        }
        if (distance >= 0)
            raw += CenterShots() * VolleyRawDamage(Weapon, u.Defense, verses, cap, distance, Center.Defense.Height);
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
        const int d = BlastDistance(plan.Center, victim, w.SplashRadiusLeptons, plan.Legacy, w.OldMath);
        if (d < 0 && !w.Split.Count) return;
        const auto cv = DamageMatrixCache::Query(w.Warhead, victim.ArmorIdx);
        if (!cv.Valid || cv.Verses <= 0) return;
        const double raw = plan.Neighbor(victim, d, cv.Verses, ctx.RangeParams.MaxDamage) * scale;
        if (inFlight) victim.IncomingRawDmg += raw;
        else if (raw > (plan.Legacy ? 1.0 : 0.0)) DeductEnemyAllocHp(victim, raw * solver_cfg::kAoeSplashDeductFactor);
    });
}

} // namespace sfc
