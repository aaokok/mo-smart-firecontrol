#pragma once

#include "control/fire_control_state.h"

class HouseClass;
class TechnoClass;

namespace sfc {

// Returns true when pUnit is a non-Berzerk, non-manual combat unit aiming a positive-damage (or MC/Temporal)
// weapon at an allied TechnoClass* (e.g., Westwood's TechnoClass::Captured -> Restore_Mission zombie target
// bug after Mind Control release). Strictly preserves player Ctrl+Click force-fire, Berzerk debuff,
// healers/repairers, ElectricAssault Tesla charging, and Building-to-Building PrismForwarding.
bool IsUnintendedFriendlyTarget(
    TechnoClass* pUnit,
    TechnoClass* pTgtTech,
    HouseClass* pPlayer,
    int currentFrame) noexcept;

// Per-frame (1-frame) ultra-lightweight CeaseFireSilent pre-pass (< 2 us).
// Eliminates the 1-3 frame gap between solver ticks where Mission::Hunt can re-acquire
// and fire a negative-firepower healing shot, shoot an Iron-Curtained/99x shell, or fire
// a zombie Restore_Mission shot at an allied teammate.
void RunFastCeaseFireGuard(int currentFrame, FireControlMode mode) noexcept;

} // namespace sfc
