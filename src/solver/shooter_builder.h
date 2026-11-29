#pragma once

#include "control/fire_control_state.h"
#include "solver/solver_context.h"

class HouseClass;
class RulesClass;

namespace sfc {

struct ShooterBuildSummary {
    int MovingFireCount = 0;
    int SkippedManualCount = 0;
};

// Step 2: player shooter filtering, active weapon pre-resolution, HardLock check, and two-tier sorting.
ShooterBuildSummary BuildFriendShootersAndSort(
    SolverContext& ctx,
    HouseClass* pPlayer,
    RulesClass* pRules,
    int currentFrame,
    FireControlMode mode,
    bool allowSideEffects = true) noexcept;

} // namespace sfc
