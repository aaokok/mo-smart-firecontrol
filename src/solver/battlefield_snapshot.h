#pragma once

#include "solver/solver_context.h"

class HouseClass;
class RulesClass;

namespace sfc {

// Step 0 (single-pass enemy/ally snapshot + spatial grids + in-flight bullet ledger)
// and Step 1 (enemy semantic tiering, hostage rescue gating, bounty redirection, AllocHp init).
void BuildBattlefieldSnapshot(
    SolverContext& ctx,
    HouseClass* pPlayer,
    RulesClass* pRules) noexcept;

} // namespace sfc
