#pragma once

#include "solver/hit_damage.h"
#include <cstdint>
#include <span>
#ifndef SFC_OFFLINE_SIM
#include <windows.h>
#endif

class TechnoClass;
class BulletTypeClass;
class WarheadTypeClass;

namespace sfc {

#ifndef SFC_OFFLINE_SIM
using AresModuleHandle = HMODULE;
#else
using AresModuleHandle = void*;
#endif

// ABI-safe POD layout for closed-source Ares 3.0 / 3.0p1 (MSVC Release /MT, _ITERATOR_DEBUG_LEVEL == 0)
struct AresVersesData {
    double Verses;
    bool ForceFire;
    bool Retaliate;
    bool PassiveAcquire;
    uint8_t Pad[5];
};
static_assert(sizeof(AresVersesData) == 16, "AresVersesData must be 16 bytes");

template <typename T>
struct AresRawVector {
    const T* first;
    const T* last;
    const T* end;

    bool IsValid() const noexcept {
        return first != nullptr && last >= first && end >= last;
    }

    size_t Size() const noexcept {
        return IsValid() ? static_cast<size_t>(last - first) : 0u;
    }
};
static_assert(sizeof(AresRawVector<AresVersesData>) == 12, "AresRawVector must be 12 bytes (3 x86 pointers)");

struct AresTechnoExtInfo {
    bool Valid = false;
    int DisableWeaponRemaining = 0;
    double ROFMultiplier = 1.0;
    bool DriverKilled = false;
};

// Offsets verified directly against d:\心灵终结\Ares.dll (Ares 3.0 0x5FC37EF6) disassembly
struct AresProjectileInfo {
    bool Valid = false;
    bool Splits = false;
    bool AroundTarget = false;
    bool RetargetSelf = true;
    double Accuracy = 0;
};

struct AresWarheadExtInfo {
    double TemporalHealthFactor = 0; // verified Ares 3.0 +0x38
    bool HasTemporalFactor = false;
    hit::Effects Damage{};
    bool Valid = false;
    int EmpDuration = 0;                     // +0x00C
    int EmpCap = -1;                         // +0x010
    bool AffectsEnemies = true;              // +0x048
    int AttachEffectDuration = 0;            // +0x08C (0x88 + 0x04)
    bool AttachEffectCumulative = false;     // +0x090 (0x88 + 0x08)
    double AttachEffectFirepowerMult = 1.0;  // +0x0A0 (0x88 + 0x18)
    double AttachEffectArmorMult = 1.0;      // +0x0A8 (0x88 + 0x20)
    double AttachEffectRofMult = 1.0;        // +0x0B0 (0x88 + 0x28)
    double AttachEffectSpeedMult = 1.0;      // +0x0B8 (0x88 + 0x30)
    int DisableWeaponsDuration = 0;          // +0x0FC
};

struct AresStatus {
    bool Detected = false;
    bool DirectInteropEnabled = false;
    AresModuleHandle Module = nullptr;
    uint32_t PeTimestamp = 0;
    const char* VersionLabel = "NotDetected";
};

class AresInterop {
public:
    static constexpr uint32_t kAres30Timestamp   = 0x5FC37EF6u; // Ares 3.0 (20.333.289) - MO 3.3.6 exact match
    static constexpr uint32_t kAres30p1Timestamp = 0x61DAA114u; // Ares 3.0p1 (21.352.1218)

    static void Initialize();
    static const AresStatus& GetStatus() noexcept;

    // Preferred zero-truncation direct read via WarheadTypeClass + 0x1CC -> +0x24
    static bool ReadVersesDirect(const WarheadTypeClass* pWH, uint32_t armorIdx, AresVersesData& out) noexcept;

    // Verified layout, read-only view for core rules compatibility checks.
    static std::span<const AresVersesData> ViewVersesDirect(const WarheadTypeClass* pWH) noexcept;

    // Safe fallback via MapClass::GetTotalDamage with positive probe damage <= MaxDamage / 4
    static double ReadVersesFallback(const WarheadTypeClass* pWH, uint32_t armorIdx) noexcept;

    // Unified query: prefers AresRawVector direct read, falls back gracefully if unavailable
    static bool QueryVerses(const WarheadTypeClass* pWH, uint32_t armorIdx, AresVersesData& out, bool* fallback = nullptr) noexcept;

    // Read closed-source Ares 3.0 TechnoExt fields via TechnoClass + 0x154
    static AresTechnoExtInfo ReadTechnoExt(const TechnoClass* pTechno) noexcept;

    // Read closed-source Ares 3.0 WarheadTypeExt fields via WarheadTypeClass + 0x1CC
    static AresProjectileInfo ReadProjectile(const BulletTypeClass* type) noexcept;
    static bool DamageAirConsiderBridges() noexcept;
    static AresWarheadExtInfo ReadWarheadExt(const WarheadTypeClass* pWH) noexcept;

    // Step 1/4 verification: cross-check direct AresRawVector & WarheadTypeExt fields across loaded warheads/armors
    static void RunVersesSelfTest();
};

} // namespace sfc
