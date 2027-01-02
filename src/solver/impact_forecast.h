#pragma once

#include "solver/solver_context.h"
#include "solver/damage_matrix_cache.h"
#include <type_traits>

namespace sfc {

// Distances are truncated before comparison. We know current centers,
// not future impact positions or multi-cell building foundations.
inline double DistanceSquared3D(const CoordStruct& a, const CoordStruct& b) noexcept {
    const double x = double(a.X) - b.X, y = double(a.Y) - b.Y, z = double(a.Z) - b.Z;
    return x * x + y * y + z * z;
}

template<typename Unit>
inline int BlastDistance(const EnemySnap& center, const Unit& victim, int spread, bool legacy) noexcept {
    if (spread <= 0 || ((legacy || center.Defense.Height == hit::UnknownHeight) &&
        center.IsInAir != victim.IsInAir)) return -1;
    if (legacy) {
        const double dx = double(center.Coord.X) - victim.Coord.X;
        const double dy = double(center.Coord.Y) - victim.Coord.Y;
        const double d2 = dx * dx + dy * dy;
        return d2 > double(spread) * spread ? -1 : static_cast<int>(std::sqrt(d2));
    }
    const int d = engine_math::BlastNorm(DistanceSquared3D(center.Coord, victim.Coord));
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

// Analytical split expectation over visible candidates within 5 cells.
// Non-locked draws are approximated uniformly over max(Cluster, candidates).
struct ImpactForecast {
    static constexpr int SplitRadius = 0x500;
    const ResolvedWeapon& Weapon;
    const EnemySnap& Center;
    double Locked = 1.0;
    double PerCandidate = 0.0;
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
        if (w.Split.Count <= 0) return;
        Radius = std::max(Radius, SplitRadius);
        int candidates = -1;
        int cacheIdx = -1;
        uint64_t cacheKey = 0;
        const bool canCache = (w.Split.RetargetSelf || !w.Source) &&
            (&center >= ctx.Enemies && &center < ctx.Enemies + ctx.EnemyCount);
        if (canCache) {
            if (ctx.SplitCacheEnemyCount != ctx.EnemyCount || ctx.SplitCacheAllyCount != ctx.AllyCount) {
                ctx.ClearSplitCache();
            }
            cacheIdx = static_cast<int>(&center - ctx.Enemies);
            cacheKey =
                (static_cast<uint64_t>(w.Impact.Allies) << 32) |
                (static_cast<uint64_t>(static_cast<uint32_t>(w.Impact.SourceHouse + 2) & 0x3Fu) << 8) |
                (static_cast<uint64_t>(static_cast<uint32_t>(w.Impact.Ext.Owner + 1) & 0x3u) << 4) |
                (w.Impact.Ext.Enemies ? 1u : 0u) |
                (w.AffectsAllies ? 2u : 0u) |
                (w.Split.CanAA ? 4u : 0u) |
                8u;
            for (int s = 0; s < 2; ++s) {
                if (ctx.SplitCache[cacheIdx][s].Gen == ctx.SplitCacheGen &&
                    ctx.SplitCache[cacheIdx][s].Key == cacheKey) {
                    candidates = ctx.SplitCache[cacheIdx][s].Count;
                    break;
                }
            }
        }
        if (candidates < 0) {
            candidates = 0;
            VisitNearby(ctx.EnemyGrid, center.Coord, SplitRadius, [&](int j) {
                if (Eligible(ctx.Enemies[j])) ++candidates;
            });
            if (w.AffectsAllies || w.Impact.Ext.Owner == 1 || w.Impact.SourceHouse >= 0) {
                VisitNearby(ctx.AllyGrid, center.Coord, SplitRadius, [&](int j) {
                    if (Eligible(ctx.Allies[j])) ++candidates;
                });
            }
            if (canCache) {
                const int dst = (ctx.SplitCache[cacheIdx][0].Gen != ctx.SplitCacheGen) ? 0 : 1;
                ctx.SplitCache[cacheIdx][dst].Key = cacheKey;
                ctx.SplitCache[cacheIdx][dst].Gen = ctx.SplitCacheGen;
                ctx.SplitCache[cacheIdx][dst].Count = static_cast<int16_t>(candidates);
            }
        }
        Locked = w.Split.Keep * w.Split.Count;
        const int slots = std::max(w.Split.Count, candidates);
        PerCandidate = slots > 0 ? (w.Split.Count - Locked) / slots : 0.0;
    }

    double CenterShots() const noexcept {
        if (!Weapon.Split.Count) return 1.0;
        return Locked + (Eligible(Center) ? PerCandidate : 0.0);
    }

    // Include directed shots at each neighbor and blast from shots aimed
    // at the center. Once children exist, each has its own actual aim point.
    template<typename Unit>
    double Neighbor(const Unit& u, int distance, double verses, int cap) const noexcept {
        double raw = 0.0;
        if (!Weapon.Impact.Affects(u.Defense, Weapon.AffectsAllies, std::is_same_v<Unit, AllySnap>)) return 0.0;
        if (Weapon.Split.Count && Eligible(u)) {
            raw += PerCandidate * VolleyRawDamage(Weapon, u.Defense, verses, cap);
        }
        if (distance >= 0)
            raw += CenterShots() * VolleyRawDamage(Weapon, u.Defense, verses, cap, distance, Center.Defense.Height);
        return raw;
    }
};

// Never re-credit the direct victim. Caller may pass an already-constructed ImpactForecast
// to avoid rescanning the spatial grids for in-flight split carriers.
inline void CreditNeighbors(SolverContext& ctx, const ImpactForecast& plan, int centerIdx,
                            double scale, bool inFlight) noexcept {
    const ResolvedWeapon& w = plan.Weapon;
    if (!w.Warhead || (w.SplashRadiusLeptons <= 0 && w.Split.Count <= 0) || scale <= 0.0) return;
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

inline void CreditNeighbors(SolverContext& ctx, const ResolvedWeapon& w, int centerIdx,
                            double scale, bool inFlight) noexcept {
    if (!w.Warhead || (w.SplashRadiusLeptons <= 0 && w.Split.Count <= 0) || scale <= 0.0) return;
    const ImpactForecast plan(ctx, w, ctx.Enemies[centerIdx]);
    CreditNeighbors(ctx, plan, centerIdx, scale, inFlight);
}

} // namespace sfc
