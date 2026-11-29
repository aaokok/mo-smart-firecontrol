#pragma once

#include <cstdint>

namespace sfc::sim {

enum class BluePolicy : int {
    VanillaNearest = 0, // Baseline: vanilla-like nearest-enemy greedy targeting (no overkill/tier/FF/channel awareness)
    SmartFireV2    = 1  // Production Step 4C V2 solver (exact src/solver/ code compiled offline)
};

struct ArenaResult {
    const char* ScenarioName = "";
    BluePolicy  Policy = BluePolicy::VanillaNearest;

    int      DurationFrames = 0;
    bool     BlueWon = false;
    bool     Draw = false;

    int      BlueInitialCount = 0;
    int      BlueAliveCount = 0;
    int      RedInitialCount = 0;
    int      RedAliveCount = 0;

    double   BlueInitialCost = 0.0;
    double   BlueRemainingCost = 0.0;
    double   RedInitialCost = 0.0;
    double   RedRemainingCost = 0.0;

    double   BlueTotalDmgDealt = 0.0;
    double   BlueOverkillDmg = 0.0;     // Wasted damage beyond enemy remaining HP
    double   BlueFriendlyFireDmg = 0.0; // AOE splash damage inflicted on own units

    uint64_t BlueRetargets = 0;
    uint64_t BlueCeaseFires = 0;
    uint64_t BlueLosBlocked = 0;
    uint64_t BlueLosMemoSkips = 0;
    double   AvgSolveUs = 0.0;
};

int GetScenarioCount() noexcept;
const char* GetScenarioName(int index) noexcept;

ArenaResult RunArenaScenario(int scenarioIdx, BluePolicy policy, uint32_t seed = 1337u) noexcept;
void RunAllArenaComparisons(const char* filterName, uint32_t seed = 1337u) noexcept;

} // namespace sfc::sim
