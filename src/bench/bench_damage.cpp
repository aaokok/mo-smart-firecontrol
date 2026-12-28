// Optional read-only observations for the isolated YR 1.001 skirmish harness.
// No callbacks are active until the first accepted FrameSync in the game.
#include <BulletClass.h>
#include <BulletTypeClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <Syringe.h>
#include <TechnoClass.h>
#include <WarheadTypeClass.h>
#include <Unsorted.h>
#include <cstdio>
#ifdef SFC_BENCH_HIT_AUDIT
#include "bench/bench_hit_audit.h"
#endif

namespace bench_damage {
namespace {
struct Explosion {
    unsigned long Bullet;
    int Serial;
    DWORD EntryStack;
#ifdef SFC_BENCH_HIT_AUDIT
    bench_hit::Payload Payload;
#endif
};
struct Pending {
    DWORD Stack;
    ObjectClass* Victim;
    int Amount;
};
// Nested explosions (including secondary effects) must not inherit the wrong ID.
constexpr int kLimit = 64;
Explosion explosions[kLimit]{};
Pending pending[kLimit]{};
int depth = 0, hits = 0, serial = 0, tick = 0, rows = 0;
bool failed = false;
FILE* stream = nullptr;

unsigned long RegisteredId(const AbstractClass* p) noexcept {
    if (p) {
        const auto& all = TechnoClass::Array;
        for (int i = 0; i < all.Count; ++i) {
            if (all.Items[i] == p) return all.Items[i]->UniqueID;
        }
    }
    return 0;
}

void Record(char event, unsigned long bullet, const BulletTypeClass* type,
            const AbstractClass* attacker, const AbstractClass* target, const WarheadTypeClass* wh,
            unsigned long victim, int before, int after, int amount, int distance) noexcept {
    const int context = depth && event != 'L' ? explosions[depth - 1].Serial : 0;
    if (std::fprintf(stream, "%d,%d,%c,%lu,%d,%s,%lu,%lu,%s,%lu,%d,%d,%d,%d\n",
        tick, static_cast<int>(Unsorted::CurrentFrame), event, bullet, context, type ? type->ID : "-",
        RegisteredId(attacker), RegisteredId(target), wh ? wh->ID : "-", victim,
        before, after, amount, distance) < 0) failed = true;
    ++rows;
}

void Leave(REGISTERS* r) noexcept {
    if (!stream || failed) return;
    // Detonate saves EBP before aligning ESP. Both epilogues restore the same frame.
    if (depth == 0 || explosions[depth - 1].EntryStack != r->EBP() + 4u) failed = true;
    else --depth;
}
} // namespace

void Start(const char* path) noexcept {
#ifdef SFC_BENCH_HIT_AUDIT
    bench_hit::Start(path);
#endif
    stream = std::fopen(path, "w");
    if (stream) std::fputs("tick,frame,event,bullet,context,type,attacker,target,wh,victim,before,after,amount,distance\n", stream);
}

void OnSample(int frame) noexcept {
    // tick is the last completed FrameSync sample, not a guessed frame offset.
    if (depth || hits) failed = true;
    tick = frame;
#ifdef SFC_BENCH_HIT_AUDIT
    bench_hit::ObserveWarp(frame);
#endif
}

int Finish() noexcept {
#ifdef SFC_BENCH_HIT_AUDIT
    if (!bench_hit::Finish()) failed = true;
#endif
    if (!stream) return -1;
    const bool error = std::ferror(stream) != 0;
    const int status = std::fclose(stream);
    stream = nullptr;
    return error || status || depth || hits || failed ? -1 : rows;
}
} // namespace bench_damage

// BulletClass::Construct, before a projectile can be redirected or lose its target.
DEFINE_HOOK(0x004664C0, Bench_D1_Construct, 0x8) {
    using namespace bench_damage;
    if (stream && !failed) {
#ifdef SFC_BENCH_HIT_AUDIT
        auto* shooter = R->Stack<TechnoClass*>(12);
        if (RegisteredId(shooter))
            bench_hit::Launch(R->ECX<BulletClass*>()->UniqueID, shooter, R->Stack<BulletTypeClass*>(4),
                              R->Stack<WarheadTypeClass*>(20), R->Stack<int>(16));
#endif
        Record('L', R->ECX<BulletClass*>()->UniqueID, R->Stack<BulletTypeClass*>(4),
               R->Stack<TechnoClass*>(12), R->Stack<AbstractClass*>(8),
               R->Stack<WarheadTypeClass*>(20), 0, 0, 0, R->Stack<int>(16), 0);
    }
    return 0;
}

DEFINE_HOOK(0x004690B0, Bench_D2_Detonate, 0x6) {
    using namespace bench_damage;
    if (stream && !failed) {
        if (depth == kLimit) { failed = true; return 0; }
        auto* b = R->ECX<BulletClass*>();
        explosions[depth++] = {b->UniqueID, ++serial, R->ESP()};
#ifdef SFC_BENCH_HIT_AUDIT
        const auto* point = R->Stack<const CoordStruct*>(4);
        explosions[depth - 1].Payload = {b->WH, b->Owner, b->Health, b->DamageMultiplier,
                                        point ? *point : CoordStruct{}};
#endif
        Record('D', b->UniqueID, b->Type, b->Owner, b->Target, b->WH, 0, 0, 0, b->Health, 0);
    }
    return 0;
}

DEFINE_HOOK(0x0046A290, Bench_D3_DetonateEnd, 0x5) {
    bench_damage::Leave(R);
    return 0;
}

DEFINE_HOOK(0x0046A2FB, Bench_D4_DetonateEndAlt, 0x5) {
    bench_damage::Leave(R);
    return 0;
}

// ObjectClass::ReceiveDamage, positive branch after armor and distance,
// before the engine caps damage to the victim's current health.
DEFINE_HOOK(0x005F5498, Bench_D5_PreCap, 0xC) {
    using namespace bench_damage;
    if (stream && !failed) {
        if (hits == kLimit) { failed = true; return 0; }
        pending[hits++] = {R->ESP(), R->ESI<ObjectClass*>(), R->ECX<int>()};
#ifdef SFC_BENCH_HIT_AUDIT
        if (depth && RegisteredId(R->ESI<ObjectClass*>())) {
            const auto& exp = explosions[depth - 1];
            bench_hit::Impact(exp.Bullet, exp.Serial, exp.Payload, R->ESI<TechnoClass*>(),
                R->Stack<WarheadTypeClass*>(0x30), R->Stack<TechnoClass*>(0x34),
                R->Stack<int>(0x2C), R->ECX<int>());
        }
#endif
    }
    return 0;
}

// Join after the write (including the infantry survival path). The saved old
// health is at ESP+14h. The two arguments at +30h/+34h are warhead and source.
DEFINE_HOOK(0x005F55EE, Bench_D6_PostDamage, 0x7) {
    using namespace bench_damage;
    if (stream && !failed) {
        auto* v = R->ESI<ObjectClass*>();
        if (!hits || pending[hits - 1].Stack != R->ESP() || pending[hits - 1].Victim != v) {
            failed = true;
            return 0;
        }
        const auto& p = pending[--hits];
        Record('H', depth ? explosions[depth - 1].Bullet : 0, nullptr,
               R->Stack<TechnoClass*>(0x34), nullptr, R->Stack<WarheadTypeClass*>(0x30),
               v->UniqueID, R->Stack<int>(0x14), v->Health, p.Amount, R->Stack<int>(0x2C));
    }
    return 0;
}
