#pragma once

namespace sfc::sim {

struct UnitTestSummary {
    int Total = 0;
    int Passed = 0;
    int Failed = 0;
};

// Runs deterministic single-frame & cross-cycle regression assertions against the real production solver.
UnitTestSummary RunOfflineUnitTests() noexcept;

} // namespace sfc::sim
