// Read measured engine inputs and exercise the exact headers shipped by both builds.
// H square distance damage armor stronger verses radius edge hp pct expected
// W hp strength factor expected   B count damage drop
#include "solver/hit_damage.h"
#include <cstdio>

int main() {
    using namespace sfc;
    int hits = 0, distances = 0, losses = 0, starts = 0, warp = 0, beams = 0, drops = 0;
    char event;
    while (std::scanf(" %c", &event) == 1) {
        int hp, expected;
        if (event == 'H') {
            int distance, damage, radius, pct;
            double square, verses;
            float edge;
            hit::Target t{};
            hit::Warhead wh{};
            if (std::scanf("%lf%d%d%lf%lf%lf%d%f%d%d%d", &square, &distance, &damage,
                &t.Armor, &t.Stronger, &verses, &radius, &edge, &hp, &pct, &expected) != 11) return 2;
            if (pct) {
                t.Kind = hit::Category::Infantry;
                t.HP = hp;
                t.Strength = 135; // MedusaWH fixture
                wh.Ext.IsRelative = true;
                wh.Ext.Relative[2] = pct;
            }
            const int d = engine_math::BlastNorm(square);
            ++hits;
            distances += d != distance;
            losses += hit::Loss(damage, t, wh, verses, INT32_MAX, d, radius, edge) != expected;
        } else if (event == 'W') {
            int strength;
            double factor;
            if (std::scanf("%d%d%lf%d", &hp, &strength, &factor, &expected) != 4) return 2;
            ++starts;
            warp += engine_math::WarpStart(10 * strength, hp, strength, factor) != expected;
        } else if (event == 'B') {
            int count, step;
            if (std::scanf("%d%d%d", &count, &step, &expected) != 3) return 2;
            ++beams;
            drops += std::min(count, engine_math::BeamLimit) * step != expected;
        } else return 2;
    }
    std::printf("%d %d %d %d %d %d %d\n", hits, distances, losses, starts, warp, beams, drops);
    return (distances || losses || warp || drops) ? 1 : 0;
}
