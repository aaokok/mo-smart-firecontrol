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

constexpr int kGattlingLockRateDownMin   = 100;
constexpr int kMaxWeaponChainDepth       = 4;
constexpr uint32_t kVanillaHeavyArmor    = 5u; // Armor::Heavy (index 5) for cheap anti-infantry detection
constexpr float kDedicatedControlMaxDmg  = 15.0f;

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
// to uncover hidden EMP / AttachEffect / DisableWeapons (e.g., TTNK TankEMP, SUPR SuppressorPart,
// COON RaccoonDefense, VOLKOV 4-jump chain). Optional prof pointer records unit-wide aggregates.
uint8_t InspectWeaponChain(const WeaponTypeClass* pWpn, int depth, UnitProfile* pProf) noexcept {
    if (!pWpn || depth > kMaxWeaponChainDepth) {
        return ControlBits::None;
    }
    uint8_t mask = ControlBits::None;

    if (WarheadTypeClass* pWH = pWpn->Warhead) {
        const AresWarheadExtInfo ext = AresInterop::ReadWarheadExt(pWH);
        // Filter self-only warheads (AffectsEnemies=no, e.g. ROADR self-root, SIEG self-EMP)
        // so they are never classified as offensive enemy-control weapons.
        if (ext.Valid && ext.AffectsEnemies) {
            if (ext.EmpDuration > 0) {
                mask |= ControlBits::Emp;
                if (pProf) {
                    pProf->HasEmpEffect = true;
                    if (ext.EmpDuration > pProf->MaxEmpDuration) {
                        pProf->MaxEmpDuration = ext.EmpDuration;
                    }
                    if (depth > pProf->EmpChainJumps) {
                        pProf->EmpChainJumps = depth;
                    }
                }
            }
            if (ext.DisableWeaponsDuration > 0) {
                mask |= ControlBits::FirepowerDown;
                if (pProf) {
                    pProf->HasControlDebuff = true;
                }
            }
            if (ext.AttachEffectDuration > 0) {
                if (ext.AttachEffectFirepowerMult <= 0.50) {
                    mask |= ControlBits::FirepowerDown;
                    if (pProf) {
                        pProf->HasControlDebuff = true;
                    }
                }
                if (ext.AttachEffectArmorMult < 0.85) {
                    mask |= ControlBits::ArmorShred;
                    if (pProf) {
                        pProf->HasControlDebuff = true;
                    }
                }
                if (ext.AttachEffectSpeedMult <= 0.50) {
                    mask |= ControlBits::SpeedDown;
                    if (pProf) {
                        pProf->HasControlDebuff = true;
                    }
                }
            }
        }
    }

    if (depth < kMaxWeaponChainDepth && pWpn->Projectile != nullptr) {
        BulletTypeClass* pProj = pWpn->Projectile;
        if (pProj->AirburstWeapon && pProj->AirburstWeapon != pWpn) {
            mask |= InspectWeaponChain(pProj->AirburstWeapon, depth + 1, pProf);
        }
        if (pProj->ShrapnelWeapon && pProj->ShrapnelWeapon != pWpn) {
            mask |= InspectWeaponChain(pProj->ShrapnelWeapon, depth + 1, pProf);
        }
    }

    if (pProf && mask != ControlBits::None) {
        pProf->ControlEffectMask |= mask;
        pProf->ChannelMask |= ChannelBits::Control;
    }
    return mask;
}

WeaponPayloadInfo ResolveWeaponPayloadImpl(const WeaponTypeClass* pWpn, UnitProfile* pProf) noexcept {
    WeaponPayloadInfo info{};
    if (!pWpn) {
        return info;
    }
    info.EvalWeapon = const_cast<WeaponTypeClass*>(pWpn);
    info.SubMunitionMult = 1;
    info.ControlMask = InspectWeaponChain(pWpn, 0, pProf);

    // Promote carrier->AirburstWeapon when a micro-damage carrier shell (Damage <= 15, e.g. SEITAAD SeitaadMissile,
    // BANE_N GodsbaneMissile) carries the unit's actual high-damage combat payload inside Projectile->AirburstWeapon.
    // Note (Antares BulletTypeExt::HasSplitBehavior = Airburst || Splits): in MO 3.3.6 rulesmo.ini, GodsbaneP uses
    // Ares Splits=yes WITHOUT vanilla Airburst=yes, and 0/94 AirburstWeapon projectiles disable both; therefore do NOT
    // gate solely on vanilla Projectile->Airburst here.
    if (pWpn->Damage >= 0 && static_cast<float>(pWpn->Damage) <= kDedicatedControlMaxDmg &&
        pWpn->Projectile != nullptr && pWpn->Projectile->AirburstWeapon != nullptr) {
        WeaponTypeClass* pSub = pWpn->Projectile->AirburstWeapon;
        if (pSub != pWpn && pSub->Warhead != nullptr &&
            !pSub->Suicide && !pSub->AreaFire && !IsDummyWarheadId(pSub->Warhead->ID) &&
            static_cast<float>(pSub->Damage) > kDedicatedControlMaxDmg) {
            const AresWarheadExtInfo subExt = AresInterop::ReadWarheadExt(pSub->Warhead);
            if (!subExt.Valid || subExt.AffectsEnemies) {
                info.EvalWeapon = pSub;
                const int rawCluster = (pWpn->Projectile->Cluster > 1) ? pWpn->Projectile->Cluster : 1;
                // Cap effective single-target hit multiplier at 2 so splitting/cluster salvos (e.g. Cluster=12)
                // value accurate armor counters without falsely marking full-HP targets AlreadyLethal in one volley.
                info.SubMunitionMult = std::clamp(rawCluster, 1, 2);
                info.IsPromotedAirburst = true;
            }
        }
    }
    return info;
}

UnitProfile BuildProfile(TechnoTypeClass* pType) noexcept {
    UnitProfile prof{};
    prof.Type = pType;
    if (!pType) {
        prof.OptOutAuto = true;
        return prof;
    }

    prof.IsGunner     = pType->Gunner;
    prof.IsOpenTopped = pType->OpenTopped;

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

    // Carrier / spawner proxy (e.g., QUETZ, ACAR, VCARR, DRED, V3):
    // Keep HasAnyWeapon & StaticThreatDPS populated so our defenders accurately prioritize ENEMY carriers,
    // but strictly opt-out friendly carriers from auto fire control so SpawnManager drones stay on native AI/player control.
    if (pType->Spawns != nullptr) {
        prof.SpawnPayloadType = pType->Spawns;
        prof.HasAnyWeapon = true;
        prof.HasDirectDamage = true;
        prof.ChannelMask |= ChannelBits::Direct;
        prof.OptOutAuto = true;

        // Pure static read via native TechnoTypeClass::GetWeapon(0)
        if (WeaponStruct* pCarrierSlot = pType->GetWeapon(0)) {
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

    // Slot scan policy (strictly static & instance-isolated):
    // - Gunner (IFV/AMC/TENGU): scan ONLY slot 0! Higher slots (e.g. Weapon18 = FVSpiderBomb Suicide=yes)
    //   belong to specific passenger modes and must NEVER poison the whole IFV type as IsSuicideUnit.
    //   Live passenger weapon is resolved dynamically via CurrentWeaponNumber in Step 2.
    // - Gattling: scan 2 * WeaponStages slots (0..15).
    // - Normal: scan 2 slots (Primary + Secondary).
    int slotCount = 2;
    if (pType->Gunner) {
        slotCount = 1;
    } else if (pType->IsGattling) {
        slotCount = (pType->WeaponStages > 0) ? (pType->WeaponStages * 2) : 2;
        if (slotCount > 16) {
            slotCount = 16;
        }
    }

    bool hasPositiveDirect = false;
    bool hasAnyHealing = false;
    int32_t minPositiveRange = 0x7FFFFFFF;
    float bestPayloadVolley = -1.0f;
    float bestAaVolley = -1.0f;

    for (int s = 0; s < slotCount; ++s) {
        // Pure static read: never depends on first encountered unit instance's elite/passenger state
        WeaponStruct* pSlot = pType->GetWeapon(s);
        WeaponTypeClass* pWpn = pSlot ? pSlot->WeaponType : nullptr;
        if (!pWpn || !pWpn->Warhead) {
            continue;
        }

        if (pWpn->Suicide) {
            prof.IsSuicideUnit = true;
            prof.HasAnyWeapon = true;
            prof.OptOutAuto = true;
            const float suicideDmg = (pWpn->Damage > 0) ? static_cast<float>(pWpn->Damage) : 300.0f;
            if (suicideDmg > prof.PeakShotDamage) {
                prof.PeakShotDamage = suicideDmg;
                prof.StaticThreatDPS = suicideDmg;
            }
            continue;
        }

        if (pWpn->Range <= 0) {
            continue;
        }

        WarheadTypeClass* pWH = pWpn->Warhead;
        const AresWarheadExtInfo whExt = AresInterop::ReadWarheadExt(pWH);
        const bool affectsEnemies = !whExt.Valid || whExt.AffectsEnemies;

        // Ignore non-combat dummy/range-circle/self-buff weapons (e.g. NANRCT NuclearPathWeapon AffectsEnemies=no,
        // GACLAB NotAWarp NeverUse=yes + DummyWH, NADRON CraneWeapon AffectsEnemies=no) so pure support/power
        // buildings are never misclassified as armed Tier 1 defensive structures.
        if (pWpn->NeverUse || (!affectsEnemies && pWpn->Damage >= 0)) {
            continue;
        }

        if (pWpn->Range > prof.MaxRangeLeptons) {
            prof.MaxRangeLeptons = pWpn->Range;
        }
        if (pWpn->MinimumRange < minPositiveRange) {
            minPositiveRange = pWpn->MinimumRange;
        }

        // MindControl weapons (e.g. MIND Dmg=3, YURI/YURIPR/YURIX Dmg=1, YAPSYT Dmg=3):
        // NEVER classify their nominal Damage=1/3 as Direct damage (prevents Direct solver from chasing low-HP fodder).
        if (pWH->MindControl) {
            prof.HasAnyWeapon = true;
            prof.HasMindControl = true;
            prof.ChannelMask |= ChannelBits::MindControl;
            if (s < 2) {
                prof.SlotChannel[s] = ChannelBits::MindControl;
            }
            if (prof.StaticThreatDPS < 180.0f) {
                prof.StaticThreatDPS = 180.0f;
            }
            if (!prof.ControlWeapon) {
                prof.ControlWeapon = pWpn;
                prof.ControlWeaponIdx = static_cast<int8_t>(s);
            }
            continue;
        }

        // Temporal erasure weapons (e.g. CLEG, CHRTNK, SIREN)
        if (pWH->Temporal) {
            prof.HasAnyWeapon = true;
            prof.HasTemporal = true;
            prof.ChannelMask |= ChannelBits::Temporal;
            if (s < 2) {
                prof.SlotChannel[s] = ChannelBits::Temporal;
            }
            if (prof.StaticThreatDPS < 110.0f) {
                prof.StaticThreatDPS = 110.0f;
            }
            if (!prof.ControlWeapon) {
                prof.ControlWeapon = pWpn;
                prof.ControlWeaponIdx = static_cast<int8_t>(s);
            }
            continue;
        }

        // Inspect full weapon -> projectile -> airburst/shrapnel chain for both hidden debuffs
        // AND promoted high-damage AirburstWeapon payloads (e.g. SEITAAD SeitaadMissile -> SeitaadMissileFrag).
        const WeaponPayloadInfo payload = ResolveWeaponPayloadImpl(pWpn, &prof);
        const uint8_t slotControlMask = payload.ControlMask;
        if (s < 2) {
            prof.SlotControlMask[s] = slotControlMask;
            prof.SlotChannel[s] = UnitProfileCache::ClassifyWeaponChannel(pWpn, payload);
        }
        if (slotControlMask != ControlBits::None) {
            prof.HasAnyWeapon = true;
            if (!pWpn->AreaFire) {
                // Prefer highest-stage or primary usable control weapon
                if (!prof.ControlWeapon || pWpn->Range >= prof.ControlWeapon->Range) {
                    prof.ControlWeapon = pWpn;
                    prof.ControlWeaponIdx = static_cast<int8_t>(s);
                }
            }
        }

        if (pWpn->Damage < 0) {
            hasAnyHealing = true;
            continue;
        }

        WeaponTypeClass* pEvalWpn = payload.EvalWeapon ? payload.EvalWeapon : pWpn;
        WarheadTypeClass* pEvalWH = pEvalWpn->Warhead ? pEvalWpn->Warhead : pWH;
        const int32_t effBaseDmg = pEvalWpn->Damage * payload.SubMunitionMult;

        if (effBaseDmg == 0) {
            // Non-dummy 0-damage enemy-affecting warheads (e.g. COYO OxidizerTargetWH, CRYO Cryobeam1..6WH) belong to Control channel.
            if (!IsDummyWarheadId(pWH->ID) && !pWpn->AreaFire) {
                prof.HasAnyWeapon = true;
                prof.ChannelMask |= ChannelBits::Control;
                if (!prof.ControlWeapon) {
                    prof.ControlWeapon = pWpn;
                    prof.ControlWeaponIdx = static_cast<int8_t>(s);
                }
                if (prof.StaticThreatDPS < 55.0f) {
                    prof.StaticThreatDPS = 55.0f;
                }
            }
            continue;
        }

        if (IsDummyWarheadId(pEvalWH->ID)) {
            continue;
        }

        // Positive enemy-affecting damage weapon (even if AreaFire like FAMMIN M.A.D. Mine, still counts as armed threat)
        prof.HasAnyWeapon = true;

        // Ignore unusable AreaFire secondary slots (e.g. YURI PsiWave) when classifying Direct channel
        if (pWpn->AreaFire) {
            continue;
        }

        // Positive direct damage weapon
        hasPositiveDirect = true;
        prof.ChannelMask |= ChannelBits::Direct;

        const BurstTimingInfo timing = UnitProfileCache::ComputeBurstTiming(pType, pWpn);
        const float fullVolley = static_cast<float>(effBaseDmg * timing.Burst);
        const float singleRelease = timing.IsSpacedBurst ? static_cast<float>(effBaseDmg) : fullVolley;
        const float rof = (pWpn->ROF > 1) ? static_cast<float>(pWpn->ROF) : 15.0f;
        const float totalCycle = rof + static_cast<float>(timing.InterShotDelaySum);
        float effThreatDps = fullVolley * (30.0f / totalCycle);

        // P0-4a: Account for AOE area-of-effect & lingering radiation in StaticThreatDPS
        if (pEvalWH->CellSpread >= 0.5f) {
            const float spreadClamped = std::min(pEvalWH->CellSpread, 2.5f);
            float aoeMult = 1.0f + spreadClamped * 0.80f;
            if (pWpn->RadLevel > 0 || pEvalWpn->RadLevel > 0) {
                aoeMult += 0.35f;
            }
            effThreatDps *= aoeMult;
        }

        // P0-4b: Discount cheap pure-anti-infantry rifles (Cost <= 250 & weak vs heavy armor)
        if (unitCost <= 250 && pEvalWH->CellSpread < 0.5f) {
            const CachedVerses cvHeavy = DamageMatrixCache::Query(pEvalWH, kVanillaHeavyArmor);
            if (cvHeavy.Valid && cvHeavy.Verses <= 0.35f) {
                effThreatDps *= 0.45f;
            }
        }

        const bool isGattlingOddAaSlot = pType->IsGattling && ((s & 1) == 1);
        if (isGattlingOddAaSlot) {
            if (pWpn->Projectile && pWpn->Projectile->AA && fullVolley > bestAaVolley) {
                bestAaVolley = fullVolley;
                prof.PayloadAAWeapon = pWpn;
                prof.PayloadAAWeaponIdx = static_cast<int8_t>(s);
            }
            if (prof.PayloadWeapon == nullptr && fullVolley > bestPayloadVolley) {
                bestPayloadVolley = fullVolley;
                prof.PayloadWeapon = pWpn;
                prof.PayloadWeaponIdx = static_cast<int8_t>(s);
                prof.PeakShotDamage = singleRelease;
            }
        } else {
            if (fullVolley > bestPayloadVolley) {
                bestPayloadVolley = fullVolley;
                prof.PayloadWeapon = pWpn;
                prof.PayloadWeaponIdx = static_cast<int8_t>(s);
                prof.PeakShotDamage = singleRelease;
            }
            if (pWpn->Projectile && pWpn->Projectile->AA && fullVolley > bestAaVolley) {
                bestAaVolley = fullVolley;
                prof.PayloadAAWeapon = pWpn;
                prof.PayloadAAWeaponIdx = static_cast<int8_t>(s);
            }
        }
        if (effThreatDps > prof.StaticThreatDPS) {
            prof.StaticThreatDPS = effThreatDps;
        }
    }

    // P0-4c: Add tactical control threat bonus for EMP / chained-EMP / strong debuff units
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

    prof.HasDirectDamage = hasPositiveDirect;

    // Dedicated Channel C controllers: pure 0-dmg or micro-dmg (<= 15) control/debuff units (CRYO/COYO/SUPR/SYNC).
    // High-damage units with bonus EMP (TTNK, VOLKOV) stay in Direct channel for lethal focus fire!
    if ((prof.ChannelMask & ChannelBits::Control) != 0u &&
        !prof.HasMindControl && !prof.HasTemporal &&
        (!hasPositiveDirect || prof.PeakShotDamage <= kDedicatedControlMaxDmg)) {
        prof.PreferControlChannel = true;
    }

    // Opt-out only if unit has NO usable channel (neither Direct, Control, MindControl, Temporal, Gunner, nor OpenTopped).
    // OpenTopped vehicles (e.g. SUNB/MAGNET/BTR) and Gunner IFVs are evaluated dynamically in Step 2.
    const bool hasAnyManagedChannel =
        hasPositiveDirect || prof.PreferControlChannel || prof.HasMindControl || prof.HasTemporal ||
        prof.IsGunner || prof.IsOpenTopped;
    if (!hasAnyManagedChannel || prof.IsSuicideUnit || pType->Spawned || (hasAnyHealing && !hasAnyManagedChannel)) {
        prof.OptOutAuto = true;
    }

    return prof;
}

} // namespace

void UnitProfileCache::Reset() noexcept {
    std::memset(g_profiles, 0, sizeof(g_profiles));
    g_entryCount = 0u;
}

const UnitProfile& UnitProfileCache::GetOrBuild(TechnoTypeClass* pType) noexcept {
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
    g_profiles[dst] = BuildProfile(pType);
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

uint8_t UnitProfileCache::ComputeWeaponControlMask(const WeaponTypeClass* pWpn) noexcept {
    return InspectWeaponChain(pWpn, 0, nullptr);
}

WeaponPayloadInfo UnitProfileCache::ResolveWeaponPayload(const WeaponTypeClass* pWpn) noexcept {
    return ResolveWeaponPayloadImpl(pWpn, nullptr);
}

uint8_t UnitProfileCache::ClassifyWeaponChannel(const WeaponTypeClass* pWpn, const WeaponPayloadInfo& payload) noexcept {
    if (!pWpn || !pWpn->Warhead || pWpn->Suicide || pWpn->AreaFire || pWpn->NeverUse || pWpn->Range <= 0) {
        return ChannelBits::None;
    }
    WarheadTypeClass* pWH = pWpn->Warhead;
    if (pWH->MindControl) {
        return ChannelBits::MindControl;
    }
    if (pWH->Temporal) {
        return ChannelBits::Temporal;
    }
    if (pWpn->Damage < 0) {
        return ChannelBits::None;
    }
    const AresWarheadExtInfo whExt = AresInterop::ReadWarheadExt(pWH);
    if (whExt.Valid && !whExt.AffectsEnemies) {
        return ChannelBits::None;
    }

    const WeaponTypeClass* pEval = payload.EvalWeapon ? payload.EvalWeapon : pWpn;
    const WarheadTypeClass* pEvalWH = pEval->Warhead ? pEval->Warhead : pWH;
    const float effShotDmg = (pEval->Damage > 0)
        ? static_cast<float>(pEval->Damage * std::max(1, payload.SubMunitionMult))
        : 0.0f;

    if (payload.ControlMask != ControlBits::None && effShotDmg <= kDedicatedControlMaxDmg) {
        return ChannelBits::Control;
    }
    if (effShotDmg <= 0.0f) {
        return IsDummyWarheadId(pWH->ID) ? ChannelBits::None : ChannelBits::Control;
    }
    if (IsDummyWarheadId(pEvalWH->ID)) {
        return ChannelBits::None;
    }
    return ChannelBits::Direct;
}

bool UnitProfileCache::IsDummyWarhead(const WarheadTypeClass* pWH) noexcept {
    return !pWH || IsDummyWarheadId(pWH->ID);
}

uint32_t UnitProfileCache::GetEntryCount() noexcept {
    return g_entryCount;
}

} // namespace sfc
