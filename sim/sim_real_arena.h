#pragma once

#include "rules_loader.h"
#include "sim_arena.h"

#include <cstdint>

namespace sfc::sim {

int GetRealScenarioCount() noexcept;
const char* GetRealScenarioName(int index) noexcept;

ArenaResult RunRealArenaScenario(RulesMoDb& db, int scenarioIdx, BluePolicy policy, uint32_t seed = 1337u) noexcept;
void RunAllRealArenaComparisons(RulesMoDb& db, const char* filterName, uint32_t seed = 1337u) noexcept;

} // namespace sfc::sim
