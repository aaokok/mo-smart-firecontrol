#pragma once

#include "solver/hit_damage.h"

#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <CellClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <RulesClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <WarheadTypeClass.h>

namespace sfc {

inline hit::Firepower ReadFirepower(const TechnoClass* unit, const RulesClass* rules) noexcept {
    hit::Firepower fp{};
    fp.Base = unit->FirepowerMultiplier * (unit->Owner ? unit->Owner->FirepowerMultiplier : 1.0);
    if (rules) {
        if (unit->HasAbility(Ability::Firepower)) fp.Combat = rules->VeteranCombat;
        if (unit->CanOccupyFire()) fp.Occupy = rules->OccupyDamageMultiplier;
        if (unit->BunkerLinkedItem && unit->WhatAmI() != AbstractType::Building)
            fp.Bunker = rules->BunkerDamageMultiplier;
        if (unit->InOpenToppedTransport) fp.OpenTopped = rules->OpenToppedDamageMultiplier;
    }
    return fp;
}

inline hit::Warhead ReadHitWarhead(const WarheadTypeClass* wh) noexcept {
    hit::Warhead result{};
    result.ProneDamage = wh->ProneDamage;
    result.Flags = wh->PenetratesBunker ? hit::Penetrating : hit::Ordinary;
    if (wh->Radiation) result.Flags |= hit::Radiation;
    if (wh->Poison) result.Flags |= hit::Poison;
    if (wh->PsychicDamage) result.Flags |= hit::Psychic;
    return result;
}

// Step 0 only. The native getter selects infantry, vehicles, aircraft,
// defenses or buildings. Take_Damage does not multiply House::ArmorBias.
inline hit::Target ReadHitTarget(TechnoClass* unit, TechnoTypeClass* type, AbstractType kind,
                                 const RulesClass* rules, const HouseClass* shooterHouse) noexcept {
    hit::Target t{};
    const bool building = kind == AbstractType::Building;
    t.SetArmor(unit->Owner && unit->Owner->Type ? unit->Owner->GetArmorMultiplier(type) : 0,
               unit->ArmorMultiplier,
               rules && unit->HasAbility(Ability::Stronger) ? rules->VeteranArmor : 1.0);
    if (type->Immune || unit->BeingWarpedOut || unit->IsIronCurtained()) t.Flags |= hit::Immune;
    if (type->ImmuneToRadiation) t.Flags |= hit::Radiation;
    if (type->ImmuneToPoison) t.Flags |= hit::Poison;
    if (type->ImmuneToPsionicWeapons) t.Flags |= hit::Psychic;
    if (type->TypeImmune && unit->Owner == shooterHouse) t.ImmuneSourceType = type->UniqueID;
    if (kind == AbstractType::Infantry && static_cast<InfantryClass*>(unit)->Crawling)
        t.Flags |= hit::Prone;
    if (building && !static_cast<BuildingTypeClass*>(type)->CanC4) t.Flags |= hit::NonC4Building;
    if (unit->BunkerLinkedItem) {
        if (building) {
            t.Flags |= hit::Penetrating;
        } else if (auto* cell = unit->GetCell(); cell && cell->GetBuilding() == unit->BunkerLinkedItem) {
            t.Flags |= hit::Ordinary;
        }
    }
    return t;
}

} // namespace sfc
