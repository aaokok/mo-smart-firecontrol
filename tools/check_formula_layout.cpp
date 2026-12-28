#include <BulletClass.h>
#include <WeaponTypeClass.h>
#include <WarheadTypeClass.h>
#include <TechnoClass.h>
#include <HouseClass.h>
#include <ScenarioClass.h>
#include <UnitTypeClass.h>
#include <RulesClass.h>
#include <TemporalClass.h>
#include <cstddef>

#define CHECK(t, n, x) static_assert(offsetof(t, n) == x, #t "." #n)
CHECK(BulletClass, Type, 0xac);
CHECK(BulletClass, Owner, 0xb0);
CHECK(BulletClass, Target, 0x10c);
CHECK(BulletClass, Speed, 0x110);
CHECK(BulletClass, WH, 0x128);
CHECK(BulletClass, Velocity, 0xe8);
CHECK(BulletClass, SourceCoords, 0x134);
CHECK(BulletClass, TargetCoords, 0x140);
CHECK(BulletClass, DamageMultiplier, 0x150);
CHECK(BulletClass, Range, 0x15c);
CHECK(ObjectClass, Health, 0x6c);
CHECK(ObjectClass, IsOnMap, 0x74);
CHECK(ObjectClass, IsAlive, 0x90);
CHECK(ObjectClass, Location, 0x9c);
CHECK(TechnoClass, IsInPlayfield, 0x3d5);
CHECK(TechnoClass, Owner, 0x21c);
CHECK(HouseClass, ArrayIndex, 0x30);
CHECK(HouseClass, Allies, 0x5788);
CHECK(ScenarioClass, Random, 0x218);
CHECK(BulletTypeClass, Airburst, 0x294);
CHECK(BulletTypeClass, AA, 0x2a4);
CHECK(BulletTypeClass, AG, 0x2a5);
CHECK(BulletTypeClass, Cluster, 0x2ac);
CHECK(BulletTypeClass, AirburstWeapon, 0x2b0);
CHECK(WeaponTypeClass, Projectile, 0xa0);
CHECK(WeaponTypeClass, Damage, 0xa4);
CHECK(WeaponTypeClass, Speed, 0xa8);
CHECK(WeaponTypeClass, Warhead, 0xac);
CHECK(WeaponTypeClass, Bright, 0x12f);
CHECK(WarheadTypeClass, AffectsAllies, 0x179);
CHECK(TechnoClass, Target, 0x2b4);
CHECK(TechnoClass, BunkerLinkedItem, 0x2e4);
CHECK(TechnoClass, ChargeTurretDelay, 0x2f8);
CHECK(TechnoClass, Ammo, 0x2fc);
CHECK(TechnoClass, CurrentBurstIndex, 0x3b8);
CHECK(UnitTypeClass, BurstDelay0, 0xe48);
CHECK(UnitTypeClass, BurstDelay3, 0xe54);
CHECK(WeaponTypeClass, Burst, 0x9c);
CHECK(WeaponTypeClass, ROF, 0xb0);
CHECK(WeaponTypeClass, IsSonic, 0x130);
CHECK(WeaponTypeClass, OmniFire, 0x12b);
CHECK(TechnoTypeClass, ConsideredAircraft, 0xd96);
CHECK(TechnoTypeClass, Organic, 0xd97);
CHECK(TechnoTypeClass, Ammo, 0x684);
CHECK(TechnoTypeClass, PipWrap, 0x3e4);
CHECK(TechnoTypeClass, Reload, 0x698);
CHECK(TechnoTypeClass, EmptyReload, 0x69c);
CHECK(TechnoTypeClass, ReloadIncrement, 0x6a0);
CHECK(HouseClass, ROFMultiplier, 0x1a8);
CHECK(RulesClass, VeteranROF, 0x690);
CHECK(RulesClass, OccupyROFMultiplier, 0xf44);
CHECK(RulesClass, BunkerROFMultiplier, 0xf50);
CHECK(WarheadTypeClass, CellSpread, 0x124);
CHECK(WarheadTypeClass, PercentAtMax, 0x12c);
CHECK(TemporalClass, WarpRemaining, 0x48);
CHECK(TemporalClass, WarpPerStep, 0x4c);
CHECK(TemporalClass, PrevTemporal, 0x44);

// These calls exist only for reading virtual slot offsets in the /FA output.
// This file is compiled in isolation and never linked to the plugin.
void CheckTargetSlots(BulletClass* b, AbstractClass* a, CoordStruct& c, BulletVelocity& v) {
    a->GetCoords(&c);
    a->IsInAir();
    a->GetCenterCoords(&c);
    b->MoveTo(c, v);
}
void CheckCadenceSlots(TechnoClass* u, int w) {
    u->GetROF(w);
    u->DecreaseAmmo();
    u->CanOccupyFire();
    u->GetOccupantCount();
}
