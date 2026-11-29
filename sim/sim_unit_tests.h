#pragma once

namespace sfc::sim {

class RulesMoDb;

struct UnitTestSummary {
    int Total = 0;
    int Passed = 0;
    int Failed = 0;
};

// Runs deterministic single-frame & cross-cycle regression assertions against the real production solver.
UnitTestSummary RunOfflineUnitTests() noexcept;

// Runs deterministic real MO 3.3.6 rulesmo.ini boundary tests (dual weapon, REARM piercing, AOE FF, bullet ledger, MC).
UnitTestSummary RunRealRulesUnitTests(RulesMoDb& db) noexcept;

} // namespace sfc::sim
