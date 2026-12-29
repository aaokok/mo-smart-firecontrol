#pragma once

#include "rules_loader.h"
#include "sim_arena.h"

#include <cstdint>

namespace sfc::sim {

struct RealArenaRunConfig {
    const char* FilterName = nullptr;
    uint32_t    BaseSeed = 1337u;
    int         SeedCount = 5;          // Paired multi-seed batch count (default 5 seeds)
    bool        SwapSides = true;       // Evaluate both Blue-controlled and Red-controlled sides per seed
    const char* CsvOutputPath = nullptr;
};

int GetRealScenarioCount() noexcept;
const char* GetRealScenarioName(int index) noexcept;

ArenaResult RunRealArenaScenario(
    RulesMoDb& db,
    int scenarioIdx,
    BluePolicy policy,
    uint32_t seed = 1337u,
    int controlledTeam = 0) noexcept;

bool RunAllRealArenaComparisons(RulesMoDb& db, const RealArenaRunConfig& cfg) noexcept;

enum class WaveModel { Legacy, Squad, Flight, Routing, Combined, Reload, Split, Payload,
                       Armor, Cadence, Staged, Cycle, Chain, Retaliate, ChainRetaliate, Nearest };
bool RunWaveMechanicsTests(RulesMoDb& db) noexcept;
bool RunBenchWave(RulesMoDb& db, const char* opening, const char* trace,
                  uint32_t seed, bool smart, WaveModel model, bool damageEvents = false) noexcept;

} // namespace sfc::sim
