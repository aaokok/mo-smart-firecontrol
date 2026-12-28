#include "bridge/ares_interop.h"
#include "bridge/logger.h"

#include <FootClass.h>
#include <MapClass.h>
#include <RulesClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <WarheadTypeClass.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sfc {

namespace {

AresStatus g_status{};
bool g_initialized = false;

bool HasSyhksSection(HMODULE hMod, uint32_t& outTimestamp) noexcept {
    if (!hMod) return false;
    const auto* base = reinterpret_cast<const uint8_t*>(hMod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    outTimestamp = nt->FileHeader.TimeDateStamp;
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::strncmp(reinterpret_cast<const char*>(sec[i].Name), ".syhks00", 8) == 0) {
            return true;
        }
    }
    return false;
}

bool IsPlausiblePointer(const void* p) noexcept {
    const auto addr = reinterpret_cast<uintptr_t>(p);
    return addr >= 0x00010000u && addr < 0x7FFF0000u;
}

// Offsets verified in docs/06-source-verification-notes.md §2.2 & Ares.dll (0x5FC37EF6) disassembly
constexpr uintptr_t kWarheadExtSlotOffset           = 0x1CCu;
constexpr uintptr_t kWarheadExtEmpDurationOffset    = 0x00Cu;
constexpr uintptr_t kWarheadExtEmpCapOffset         = 0x010u;
constexpr uintptr_t kWarheadExtVersesVecOffset      = 0x024u;
constexpr uintptr_t kWarheadExtAffectsEnemiesOffset = 0x048u;
constexpr uintptr_t kWarheadExtAeDurationOffset     = 0x08Cu; // 0x88 + 0x04
constexpr uintptr_t kWarheadExtAeCumulativeOffset   = 0x090u; // 0x88 + 0x08
constexpr uintptr_t kWarheadExtAeFirepowerOffset    = 0x0A0u; // 0x88 + 0x18
constexpr uintptr_t kWarheadExtAeArmorOffset        = 0x0A8u; // 0x88 + 0x20
constexpr uintptr_t kWarheadExtAeRofOffset          = 0x0B0u; // 0x88 + 0x28
constexpr uintptr_t kWarheadExtAeSpeedOffset        = 0x0B8u; // 0x88 + 0x30
constexpr uintptr_t kWarheadExtDisableWpnDurOffset  = 0x0FCu;

constexpr uintptr_t kTechnoExtSlotOffset            = 0x154u;
constexpr uintptr_t kTechnoExtDisableTimerOffset    = 0x50u;
constexpr uintptr_t kTechnoExtRofMultiplierOffset   = 0x78u;
constexpr uintptr_t kTechnoExtDriverKilledOffset    = 0x9Cu;

} // namespace

void AresInterop::Initialize() {
    if (g_initialized) {
        return;
    }
    g_initialized = true;

    HMODULE hAres = GetModuleHandleA("Ares.dll");
    uint32_t ts = 0;
    if (hAres && HasSyhksSection(hAres, ts)) {
        g_status.Detected = true;
        g_status.Module = hAres;
        g_status.PeTimestamp = ts;

        if (ts == kAres30Timestamp) {
            g_status.DirectInteropEnabled = true;
            g_status.VersionLabel = "Ares 3.0 (20.333.289)";
        } else if (ts == kAres30p1Timestamp) {
            g_status.DirectInteropEnabled = true;
            g_status.VersionLabel = "Ares 3.0p1 (21.352.1218)";
        } else {
            g_status.DirectInteropEnabled = false;
            g_status.VersionLabel = "Ares Unknown Timestamp (Fallback Only)";
        }
    } else {
        g_status.Detected = false;
        g_status.DirectInteropEnabled = false;
        g_status.VersionLabel = "Ares.dll Not Loaded";
    }

    Logger::Log("[ARES] Detected=%d DirectInterop=%d Module=%p Timestamp=0x%08X Label=%s",
        g_status.Detected ? 1 : 0,
        g_status.DirectInteropEnabled ? 1 : 0,
        static_cast<void*>(g_status.Module),
        g_status.PeTimestamp,
        g_status.VersionLabel);
}

const AresStatus& AresInterop::GetStatus() noexcept {
    return g_status;
}

std::span<const AresVersesData> AresInterop::ViewVersesDirect(const WarheadTypeClass* pWH) noexcept {
    if (!g_status.DirectInteropEnabled || !pWH) return {};
    const auto* whBytes = reinterpret_cast<const uint8_t*>(pWH);
    const void* pExt = *reinterpret_cast<const void* const*>(whBytes + kWarheadExtSlotOffset);
    if (!IsPlausiblePointer(pExt)) return {};

    const auto* extBytes = reinterpret_cast<const uint8_t*>(pExt);
    const auto* vec = reinterpret_cast<const AresRawVector<AresVersesData>*>(extBytes + kWarheadExtVersesVecOffset);
    if (!vec->IsValid() || !IsPlausiblePointer(vec->first)) return {};
    const size_t count = vec->Size();
    if (count == 0 || count > 4096) return {};
    return {vec->first, count};
}

bool AresInterop::ReadVersesDirect(const WarheadTypeClass* pWH, uint32_t armorIdx, AresVersesData& out) noexcept {
    const auto entries = ViewVersesDirect(pWH);
    if (armorIdx >= entries.size()) return false;
    out = entries[armorIdx];
    return std::isfinite(out.Verses);
}

double AresInterop::ReadVersesFallback(const WarheadTypeClass* pWH, uint32_t armorIdx) noexcept {
    if (!pWH) return 0.0;
    int maxDmg = 1000;
    if (RulesClass::Instance && RulesClass::Instance->MaxDamage > 0) {
        maxDmg = RulesClass::Instance->MaxDamage;
    }
    // Always pass small positive probe damage <= MaxDamage/4 to avoid MaxDamage clamping & negative-damage short-circuit
    const int probeDmg = std::max(1, std::min(100, maxDmg / 4));
    const int total = MapClass::GetTotalDamage(probeDmg, pWH, static_cast<Armor>(armorIdx), 0);
    return static_cast<double>(total) / static_cast<double>(probeDmg);
}

bool AresInterop::QueryVerses(const WarheadTypeClass* pWH, uint32_t armorIdx, AresVersesData& out, bool* fallback) noexcept {
    if (fallback) *fallback = false;
    if (!pWH) {
        return false;
    }
    if (ReadVersesDirect(pWH, armorIdx, out)) {
        return true;
    }
    if (fallback) *fallback = true;
    const double v = ReadVersesFallback(pWH, armorIdx);
    if (!std::isfinite(v)) {
        return false;
    }
    out.Verses = v;
    out.ForceFire = (v > 0.0);
    out.Retaliate = (v > 0.015);
    out.PassiveAcquire = (v > 0.025);
    return true;
}

AresTechnoExtInfo AresInterop::ReadTechnoExt(const TechnoClass* pTechno) noexcept {
    AresTechnoExtInfo info{};
    if (!g_status.DirectInteropEnabled || !pTechno) {
        return info;
    }

    const auto* tBytes = reinterpret_cast<const uint8_t*>(pTechno);
    const void* pExt = *reinterpret_cast<const void* const*>(tBytes + kTechnoExtSlotOffset);
    if (!IsPlausiblePointer(pExt)) {
        return info;
    }

    const auto* extBytes = reinterpret_cast<const uint8_t*>(pExt);
    const auto* disableTimer = reinterpret_cast<const CDTimerClass*>(extBytes + kTechnoExtDisableTimerOffset);
    const double rofMult = *reinterpret_cast<const double*>(extBytes + kTechnoExtRofMultiplierOffset);
    const bool driverKilled = *reinterpret_cast<const bool*>(extBytes + kTechnoExtDriverKilledOffset);

    info.Valid = true;
    info.DisableWeaponRemaining = disableTimer->GetTimeLeft();
    info.ROFMultiplier = (std::isfinite(rofMult) && rofMult > 0.01 && rofMult < 100.0) ? rofMult : 1.0;
    info.DriverKilled = driverKilled;
    return info;
}

// These additional fields were verified only for the 3.0 build in docs/evidence.
AresProjectileInfo AresInterop::ReadProjectile(const BulletTypeClass* type) noexcept {
    AresProjectileInfo r{};
    if (!type || !g_status.DirectInteropEnabled || g_status.PeTimestamp != kAres30Timestamp) return r;
    const auto* ext = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<const uint8_t*>(type) + 0x2C4);
    if (!IsPlausiblePointer(ext)) return r;
    r.Splits = ext[0x1C] != 0;
    r.RetargetSelf = ext[0x1D] != 0;
    r.AroundTarget = ext[0x31] ? ext[0x30] != 0 : r.Splits;
    std::memcpy(&r.Accuracy, ext + 0x20, sizeof(r.Accuracy));
    r.Valid = std::isfinite(r.Accuracy);
    return r;
}

bool AresInterop::DamageAirConsiderBridges() noexcept {
    if (!g_status.DirectInteropEnabled || g_status.PeTimestamp != kAres30Timestamp) return false;
    const auto* rules = *reinterpret_cast<const uint8_t* const*>(
        reinterpret_cast<const uint8_t*>(g_status.Module) + 0xC1B80);
    return IsPlausiblePointer(rules) && rules[0x111] != 0;
}

AresWarheadExtInfo AresInterop::ReadWarheadExt(const WarheadTypeClass* pWH) noexcept {
    AresWarheadExtInfo info{};
    if (!g_status.DirectInteropEnabled || !pWH) {
        return info;
    }

    const auto* whBytes = reinterpret_cast<const uint8_t*>(pWH);
    const void* pExt = *reinterpret_cast<const void* const*>(whBytes + kWarheadExtSlotOffset);
    if (!IsPlausiblePointer(pExt)) {
        return info;
    }

    const auto* extBytes = reinterpret_cast<const uint8_t*>(pExt);
    info.Valid = true;
    if (g_status.PeTimestamp == kAres30Timestamp) {
        if (pWH->Temporal) {
            std::memcpy(&info.TemporalHealthFactor, extBytes + 0x38, sizeof(double));
            info.HasTemporalFactor = std::isfinite(info.TemporalHealthFactor);
        }
        auto& effect = info.Damage;
        effect.Owner = extBytes[0x4A] ? int(extBytes[0x49] != 0) : -1;
        std::memcpy(&effect.AirThreshold, extBytes + 0x80, sizeof(int));
        effect.IsRelative = extBytes[0xE0] != 0;
        if (effect.IsRelative)
            std::memcpy(effect.Relative, extBytes + 0xE4, sizeof(effect.Relative));
    }
    info.Damage.Enemies = extBytes[kWarheadExtAffectsEnemiesOffset] != 0;
    info.EmpDuration = *reinterpret_cast<const int*>(extBytes + kWarheadExtEmpDurationOffset);
    info.EmpCap = *reinterpret_cast<const int*>(extBytes + kWarheadExtEmpCapOffset);
    info.AffectsEnemies = info.Damage.Enemies;
    info.AttachEffectDuration = *reinterpret_cast<const int*>(extBytes + kWarheadExtAeDurationOffset);
    info.AttachEffectCumulative = *reinterpret_cast<const bool*>(extBytes + kWarheadExtAeCumulativeOffset);

    const double fp = *reinterpret_cast<const double*>(extBytes + kWarheadExtAeFirepowerOffset);
    const double arm = *reinterpret_cast<const double*>(extBytes + kWarheadExtAeArmorOffset);
    const double rof = *reinterpret_cast<const double*>(extBytes + kWarheadExtAeRofOffset);
    const double spd = *reinterpret_cast<const double*>(extBytes + kWarheadExtAeSpeedOffset);

    info.AttachEffectFirepowerMult = (std::isfinite(fp) && fp > -10.0 && fp < 100.0) ? fp : 1.0;
    info.AttachEffectArmorMult     = (std::isfinite(arm) && arm > 0.001 && arm < 200.0) ? arm : 1.0;
    info.AttachEffectRofMult       = (std::isfinite(rof) && rof > 0.01 && rof < 100.0) ? rof : 1.0;
    info.AttachEffectSpeedMult     = (std::isfinite(spd) && spd >= 0.0 && spd < 100.0) ? spd : 1.0;
    info.DisableWeaponsDuration    = *reinterpret_cast<const int*>(extBytes + kWarheadExtDisableWpnDurOffset);
    return info;
}

void AresInterop::RunVersesSelfTest() {
    Logger::Log("[SELFTEST] Starting AresRawVector vs MapClass::GetTotalDamage cross-check...");
    if (!g_status.DirectInteropEnabled) {
        Logger::Log("[SELFTEST] Skipped direct check: DirectInteropEnabled=0");
        return;
    }

    const char* sampleWHNames[] = {
        "RiotGunWH",
        "RiotGrenadeWH",
        "AP",
        "SA",
        "TeslaAP",
        "KillDriverWH",
        "SuppressorPartWH",
        "Cryobeam6WH",
        "ChronoFreezeWH"
    };

    // Sample a mix of vanilla armors (0..10) + custom armor indices from loaded TechnoTypes
    uint32_t sampleArmors[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
    int armorCount = 11;
    const char* sampleUnitNames[] = { "RIOT", "GACPIL", "ABRM", "HTNK", "CRYO" };
    for (const char* uName : sampleUnitNames) {
        if (armorCount >= 16) break;
        if (auto* pType = TechnoTypeClass::Find(uName)) {
            const uint32_t a = static_cast<uint32_t>(pType->Armor);
            bool dup = false;
            for (int i = 0; i < armorCount; ++i) {
                if (sampleArmors[i] == a) { dup = true; break; }
            }
            if (!dup) sampleArmors[armorCount++] = a;
        }
    }

    int tested = 0;
    int matched = 0;
    int mismatches = 0;
    int passiveNoCount = 0;

    for (const char* whName : sampleWHNames) {
        auto* pWH = WarheadTypeClass::Find(whName);
        if (!pWH) {
            Logger::Log("[SELFTEST] Warhead '%s' not found in current scenario.", whName);
            continue;
        }

        const auto* whBytes = reinterpret_cast<const uint8_t*>(pWH);
        const void* pExt = *reinterpret_cast<const void* const*>(whBytes + kWarheadExtSlotOffset);
        size_t vecSize = 0;
        if (IsPlausiblePointer(pExt)) {
            const auto* vec = reinterpret_cast<const AresRawVector<AresVersesData>*>(
                reinterpret_cast<const uint8_t*>(pExt) + kWarheadExtVersesVecOffset);
            vecSize = vec->Size();
        }
        Logger::Log("[SELFTEST] WH='%s' ext=%p versesVecSize=%zu", whName, pExt, vecSize);

        for (int i = 0; i < armorCount; ++i) {
            const uint32_t armor = sampleArmors[i];
            AresVersesData direct{};
            if (!ReadVersesDirect(pWH, armor, direct)) {
                continue;
            }
            ++tested;
            if (!direct.PassiveAcquire && direct.Verses > 0.0) {
                ++passiveNoCount;
            }

            // MapClass::GetTotalDamage rounds integer result & caps at MaxDamage; check tolerance when direct.Verses <= 2.5
            const double fb = ReadVersesFallback(pWH, armor);
            if (direct.Verses >= 0.0 && direct.Verses <= 2.5) {
                if (std::fabs(direct.Verses - fb) <= 0.025) {
                    ++matched;
                } else {
                    ++mismatches;
                    Logger::Log("[SELFTEST][MISMATCH] WH='%s' armor=%u direct=%.4f fallback=%.4f (FF=%d Ret=%d PA=%d)",
                        whName, armor, direct.Verses, fb,
                        direct.ForceFire ? 1 : 0, direct.Retaliate ? 1 : 0, direct.PassiveAcquire ? 1 : 0);
                }
            } else {
                ++matched;
            }

            // Log notable Riot/KillDriver/high-multiplier rows for visual confirmation
            if (std::strcmp(whName, "RiotGunWH") == 0 && (armor == 4 || armor == 5 || armor == 6 || armor >= 11)) {
                Logger::Log("[SELFTEST][SAMPLE] WH='%s' armor=%u verses=%.3f fb=%.3f FF=%d Ret=%d PA=%d",
                    whName, armor, direct.Verses, fb,
                    direct.ForceFire ? 1 : 0, direct.Retaliate ? 1 : 0, direct.PassiveAcquire ? 1 : 0);
            }
        }
    }

    Logger::Log("[SELFTEST] Done: tested=%d matched=%d mismatches=%d (Verses>0 & PassiveAcquire=no entries=%d)",
        tested, matched, mismatches, passiveNoCount);

    // Step 4A WarheadTypeExt offset verification across key MO mechanics warheads
    const char* extSampleWHs[] = {
        "FTankCannonWH",
        "UraniumWH",
        "ShockCyborg",
        "ElectricTankEMP",
        "SuppressorPartWH",
        "Cryobeam6WH",
        "OxidizerTargetWH"
    };
    for (const char* whName : extSampleWHs) {
        auto* pWH = WarheadTypeClass::Find(whName);
        if (!pWH) {
            continue;
        }
        const auto ext = ReadWarheadExt(pWH);
        Logger::Log("[SELFTEST][WHEXT] WH='%s' ok=%d Spread=%.2f PctMax=%.2f AffAllies=%d AffEnemies=%d EMP=%d(cap=%d) DisWpn=%d AE(dur=%d cum=%d FP=%.2f Arm=%.2f ROF=%.2f Spd=%.2f)",
            whName,
            ext.Valid ? 1 : 0,
            static_cast<double>(pWH->CellSpread),
            static_cast<double>(pWH->PercentAtMax),
            pWH->AffectsAllies ? 1 : 0,
            ext.AffectsEnemies ? 1 : 0,
            ext.EmpDuration,
            ext.EmpCap,
            ext.DisableWeaponsDuration,
            ext.AttachEffectDuration,
            ext.AttachEffectCumulative ? 1 : 0,
            ext.AttachEffectFirepowerMult,
            ext.AttachEffectArmorMult,
            ext.AttachEffectRofMult,
            ext.AttachEffectSpeedMult);
    }
}

} // namespace sfc
