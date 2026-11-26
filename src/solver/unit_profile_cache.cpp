#include "solver/unit_profile_cache.h"

#include "bridge/ares_interop.h"
#include "solver/damage_matrix_cache.h"

#include <AircraftTypeClass.h>
#include <BulletTypeClass.h>
#include <FootClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <UnitTypeClass.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>

#include <algorithm>
#include <cstring>

namespace sfc {
namespace {

constexpr int kGattlingLockRateDownMin = 100;
constexpr int kMaxWeaponChainDepth     = 4;
constexpr uint32_t kVanillaHeavyArmor  = 5u; // Armor::Heavy (index 5) for cheap anti-infantry weapon detection

UnitProfile g_profiles[UnitProfileCache::kCapacity]{};
uint32_t g_entryCount = 0u;
const UnitProfile g_emptyProfile{};

inline uint32_t HashTypePtr(const TechnoTypeClass* pType) noexcept {
    uint32_t h = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pType)) >> 4;
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    return h & UnitProfileCache::kMask;
}

bool IsDummyWarheadId(const char* id) noexcept {
    if (!id) {
        return true;
    }
    return std::strcmp(id, "DummyWH") == 0 ||
           std::strcmp(id, "Special") == 0 ||
           std::strcmp(id, "None") == 0;
}

// Recursively inspect weapon -> Projectile -> AirburstWeapon / ShrapnelWeapon (up to depth 4)
// to uncover hidden EMP / AttachEffect / DisableWeapons (e.g., TTNK TankEMP, SUPR SuppressorPart, VOLKOV 4-jump chain).
void InspectWeaponChain(const WeaponTypeClass* pWpn, int depth, UnitProfile& prof) noexcept {
    if (!pWpn || depth > kMaxWeaponChainDepth) {
        return;
    }
    if (WarheadTypeClass* pWH = pWpn->Warhead) {
        const AresWarheadExtInfo ext = AresInterop::ReadWarheadExt(pWH);
        if (ext.Valid) {
            if (ext.EmpDuration > 0) {
                prof.HasEmpEffect = true;
                if (ext.EmpDuration > prof.MaxEmpDuration) {
                    prof.MaxEmpDuration = ext.EmpDuration;
                }
                if (depth > prof.EmpChainJumps) {
                    prof.EmpChainJumps = depth;
                }
                prof.ChannelMask |= ChannelBits::Control;
            }
            if (ext.DisableWeaponsDuration > 0) {
                prof.HasControlDebuff = true;
                prof.ChannelMask |= ChannelBits::Control;
            }
            if (ext.AttachEffectDuration > 0) {
                const bool isStrongDebuff =
                    ext.AttachEffectFirepowerMult <= 0.50 ||
                    ext.AttachEffectArmorMult < 0.85 ||
                    ext.AttachEffectSpeedMult <= 0.50;
                if (isStrongDebuff) {
                    prof.HasControlDebuff = true;
                    prof.ChannelMask |= ChannelBits::Control;
                }
            }
        }
    }

    if (depth < kMaxWeaponChainDepth && pWpn->Projectile != nullptr) {
        BulletTypeClass* pProj = pWpn->Projectile;
        if (pProj->AirburstWeapon && pProj->AirburstWeapon != pWpn) {
            InspectWeaponChain(pProj->AirburstWeapon, depth + 1, prof);
        }
        if (pProj->ShrapnelWeapon && pProj->ShrapnelWeapon != pWpn) {
            InspectWeaponChain(pProj->ShrapnelWeapon, depth + 1, prof);
        }
    }
}

UnitProfile BuildProfile(TechnoClass* pUnit, TechnoTypeClass* pType) noexcept {
    UnitProfile prof{};
    prof.Type = pType;
    if (!pType) {
        prof.OptOutAuto = true;
        return prof;
    }

    // Harvesters and weeders are never auto-controlled for combat
    if (auto* pUnitType = abstract_cast<UnitTypeClass*>(pType)) {
        if (pUnitType->Harvester || pUnitType->Weeder) {
            prof.OptOutAuto = true;
        }
    }

    prof.TurnRateROT = (pType->ROT > 0) ? pType->ROT : 8;
    prof.IsTurretlessSlowTurn = (!pType->Turret && pType->ROT > 0 && pType->ROT <= 4);
    prof.IsChargeGattling = (pType->IsGattling && pType->RateDown >= kGattlingLockRateDownMin);

    const int unitCost = (pType->Cost > 0) ? pType->Cost : ((pType->Soylent > 0) ? pType->Soylent : 200);

    // Carrier proxy (e.g., VCARR -> VENTREX): carrier launcher itself is often Dmg=1
    if (pType->Spawns != nullptr) {
        prof.SpawnPayloadType = pType->Spawns;
        prof.HasAnyWeapon = true;
        prof.HasDirectDamage = true;
        prof.ChannelMask |= ChannelBits::Direct;

        // Read launcher range from carrier slot 0 and payload damage from spawned aircraft weapon 0
        if (WeaponStruct* pCarrierSlot = pUnit ? pUnit->GetWeapon(0) : pType->GetWeapon(0)) {
            if (WeaponTypeClass* pCWpn = pCarrierSlot->WeaponType) {
                if (pCWpn->Range > prof.MaxRangeLeptons) {
                    prof.MaxRangeLeptons = pCWpn->Range;
                }
                if (pCWpn->MinimumRange > 0) {
                    prof.MinRangeLeptons = pCWpn->MinimumRange;
                }
            }
        }
        if (WeaponStruct* pSpawnSlot = pType->Spawns->GetWeapon(0)) {
            if (WeaponTypeClass* pSWpn = pSpawnSlot->WeaponType) {
                if (pSWpn->Warhead && pSWpn->Damage > 0) {
                    prof.PayloadWeapon = pSWpn;
                    const int burst = (pSWpn->Burst > 0) ? pSWpn->Burst : 1;
                    const float volley = static_cast<float>(pSWpn->Damage * burst);
                    const float rof = (pSWpn->ROF > 15) ? static_cast<float>(pSWpn->ROF) : 45.0f;
                    prof.PeakShotDamage = volley;
                    prof.StaticThreatDPS = volley * (30.0f / rof);
                }
            }
        }
        return prof;
    }

    // Scan all weapon slots: Gattling has 2 * WeaponStages slots (0..2*stages-1), normal has 2 slots
    int slotCount = 2;
    if (pType->IsGattling) {
        slotCount = (pType->WeaponStages > 0) ? (pType->WeaponStages * 2) : 2;
        if (slotCount > 16) {
            slotCount = 16;
        }
    }

    bool hasPositiveNonSuicide = false;
    bool hasAnyHealing = false;
    int32_t minPositiveRange = 0x7FFFFFFF;
    float bestPayloadVolley = -1.0f;

    for (int s = 0; s < slotCount; ++s) {
        WeaponStruct* pSlot = pUnit ? pUnit->GetWeapon(s) : pType->GetWeapon(s);
        WeaponTypeClass* pWpn = pSlot ? pSlot->WeaponType : nullptr;
        if (!pWpn || !pWpn->Warhead) {
            continue;
        }

        if (pWpn->Suicide) {
            prof.IsSuicideUnit = true;
            prof.HasAnyWeapon = true;
            prof.OptOutAuto = true;
            // Suicide units still represent huge enemy threat!
            const float suicideDmg = (pWpn->Damage > 0) ? static_cast<float>(pWpn->Damage) : 300.0f;
            if (suicideDmg > prof.PeakShotDamage) {
                prof.PeakShotDamage = suicideDmg;
                prof.StaticThreatDPS = suicideDmg;
            }
            continue;
        }

        // Ignore self-protection ultra-short range dummy/shield weapons (e.g. Range <= 128 on non-melee secondary)
        if (pWpn->Range <= 0) {
            continue;
        }

        prof.HasAnyWeapon = true;

        if (pWpn->Range > prof.MaxRangeLeptons) {
            prof.MaxRangeLeptons = pWpn->Range;
        }
        if (pWpn->MinimumRange < minPositiveRange) {
            minPositiveRange = pWpn->MinimumRange;
        }

        // Inspect full weapon -> projectile -> airburst/shrapnel chain for hidden EMP & AttachEffect debuffs
        InspectWeaponChain(pWpn, 0, prof);

        WarheadTypeClass* pWH = pWpn->Warhead;
        if (pWH->MindControl) {
            prof.ChannelMask |= ChannelBits::MindControl;
            // High threat for enemy mind controllers
            if (prof.StaticThreatDPS < 180.0f) {
                prof.StaticThreatDPS = 180.0f;
            }
        }
        if (pWH->Temporal) {
            prof.ChannelMask |= ChannelBits::Temporal;
            if (prof.StaticThreatDPS < 90.0f) {
                prof.StaticThreatDPS = 90.0f;
            }
        }

        if (pWpn->Damage < 0) {
            hasAnyHealing = true;
            continue;
        }

        if (pWpn->Damage == 0) {
            // Non-dummy 0-damage warheads (e.g. COYO OxidizerTargetWH, CRYO Cryobeam1..6WH) belong to Control channel
            if (!IsDummyWarheadId(pWH->ID) && !pWpn->AreaFire) {
                prof.ChannelMask |= ChannelBits::Control;
                if (prof.StaticThreatDPS < 55.0f) {
                    prof.StaticThreatDPS = 55.0f;
                }
            }
            continue;
        }

        // Positive direct damage weapon
        hasPositiveNonSuicide = true;
        prof.ChannelMask |= ChannelBits::Direct;

        const BurstTimingInfo timing = UnitProfileCache::ComputeBurstTiming(pType, pWpn);
        const float fullVolley = static_cast<float>(pWpn->Damage * timing.Burst);
        const float singleRelease = timing.IsSpacedBurst ? static_cast<float>(pWpn->Damage) : fullVolley;
        const float rof = (pWpn->ROF > 1) ? static_cast<float>(pWpn->ROF) : 15.0f;
        const float totalCycle = rof + static_cast<float>(timing.InterShotDelaySum);
        float effThreatDps = fullVolley * (30.0f / totalCycle);

        // P0-4a: Account for AOE area-of-effect & lingering radiation in StaticThreatDPS
        // so large-spread heavy cannons (AHVYBOT2B CellSpread=2.0, EMPR CellSpread=2.0+Rad) aren't undervalued.
        if (pWH->CellSpread >= 0.5f) {
            const float spreadClamped = std::min(pWH->CellSpread, 2.5f);
            float aoeMult = 1.0f + spreadClamped * 0.80f;
            if (pWpn->RadLevel > 0) {
                aoeMult += 0.35f;
            }
            effThreatDps *= aoeMult;
        }

        // P0-4b: Discount cheap pure-anti-infantry rifles (Cost <= 250 & weak vs heavy armor)
        // so $100 E2 riflemen don't inflate TargetValue to 1/3 of a $2,000 heavy tank.
        if (unitCost <= 250 && pWH->CellSpread < 0.5f) {
            const CachedVerses cvHeavy = DamageMatrixCache::Query(pWH, kVanillaHeavyArmor);
            if (cvHeavy.Valid && cvHeavy.Verses <= 0.35f) {
                effThreatDps *= 0.45f;
            }
        }

        if (fullVolley > bestPayloadVolley) {
            bestPayloadVolley = fullVolley;
            prof.PayloadWeapon = pWpn;
            prof.PayloadWeaponIdx = static_cast<int8_t>(s);
            prof.PeakShotDamage = singleRelease;
        }
        if (effThreatDps > prof.StaticThreatDPS) {
            prof.StaticThreatDPS = effThreatDps;
        }
    }

    // P0-4c: Add tactical control threat bonus for EMP / chained-EMP / strong debuff units
    // (e.g. VOLKOV 4-jump 30f EMP, SUPR -0.5x negative firepower, CRYO armor-shred)
    if (prof.HasEmpEffect) {
        const float empThreat = std::min(140.0f,
            25.0f + static_cast<float>(prof.MaxEmpDuration) * (1.0f + 0.8f * static_cast<float>(prof.EmpChainJumps)));
        prof.StaticThreatDPS += empThreat;
    }
    if (prof.HasControlDebuff && prof.StaticThreatDPS < 90.0f) {
        prof.StaticThreatDPS = 90.0f;
    }

    if (minPositiveRange < 0x7FFFFFFF) {
        prof.MinRangeLeptons = minPositiveRange;
    }

    prof.HasDirectDamage = hasPositiveNonSuicide;

    // Auto-opt-out if unit cannot deal positive non-suicide direct damage (healers, unarmed, suicide, pure 0-dmg Channel C for now)
    if (!hasPositiveNonSuicide || prof.IsSuicideUnit || (hasAnyHealing && !hasPositiveNonSuicide)) {
        prof.OptOutAuto = true;
    }

    return prof;
}

} // namespace

void UnitProfileCache::Reset() noexcept {
    std::memset(g_profiles, 0, sizeof(g_profiles));
    g_entryCount = 0u;
}

const UnitProfile& UnitProfileCache::GetOrBuild(TechnoClass* pUnit, TechnoTypeClass* pType) noexcept {
    if (!pType) {
        return g_emptyProfile;
    }

    const uint32_t start = HashTypePtr(pType);
    uint32_t emptySlot = kCapacity;

    for (uint32_t probe = 0; probe < 32u; ++probe) {
        const uint32_t idx = (start + probe) & kMask;
        if (g_profiles[idx].Type == pType) {
            return g_profiles[idx];
        }
        if (g_profiles[idx].Type == nullptr) {
            emptySlot = idx;
            break;
        }
    }

    const uint32_t dst = (emptySlot < kCapacity) ? emptySlot : start;
    if (g_profiles[dst].Type == nullptr) {
        ++g_entryCount;
    }
    g_profiles[dst] = BuildProfile(pUnit, pType);
    return g_profiles[dst];
}

BurstTimingInfo UnitProfileCache::ComputeBurstTiming(TechnoTypeClass* pType, const WeaponTypeClass* pWpn) noexcept {
    BurstTimingInfo info{};
    if (!pWpn) {
        return info;
    }
    const int burst = (pWpn->Burst > 0) ? pWpn->Burst : 1;
    info.Burst = burst;
    if (burst <= 1) {
        return info;
    }

    UnitTypeClass* pUnitType = pType ? abstract_cast<UnitTypeClass*>(pType) : nullptr;
    int delaySum = 0;
    int maxDelay = 0;
    for (int g = 0; g < burst - 1; ++g) {
        int d = -1;
        if (pUnitType) {
            switch (g) {
            case 0: d = pUnitType->BurstDelay0; break;
            case 1: d = pUnitType->BurstDelay1; break;
            case 2: d = pUnitType->BurstDelay2; break;
            case 3: d = pUnitType->BurstDelay3; break;
            default: d = -1; break;
            }
        }
        if (d < 0) {
            d = 4; // YR default Random_Pick(3, 5) mean
        }
        delaySum += d;
        if (d > maxDelay) {
            maxDelay = d;
        }
    }
    info.InterShotDelaySum = delaySum;
    info.MaxInterShotDelay = maxDelay;
    info.IsSpacedBurst = (maxDelay >= 15);
    return info;
}

uint32_t UnitProfileCache::GetEntryCount() noexcept {
    return g_entryCount;
}

} // namespace sfc
