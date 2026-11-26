#pragma once

#include "control/fire_control_state.h"

namespace sfc {

// Per-frame (1-frame) ultra-lightweight CeaseFireSilent pre-pass (< 2 us).
// Eliminates the 1-3 frame gap between solver ticks where Mission::Hunt can re-acquire
// and fire a negative-firepower healing shot or shoot an Iron-Curtained/99x shell.
void RunFastCeaseFireGuard(int currentFrame, FireControlMode mode) noexcept;

} // namespace sfc
