#pragma once

#include "rules_loader.h"

namespace sfc::sim {

struct ReplaySummary {
    bool Loaded = false;
    int  Frame = 0;
    int  Friends = 0;
    int  Enemies = 0;
    int  ExactMatches = 0;
    int  DiffCount = 0;
    int  UnprobedFallbacks = 0;
    int  RulesCalibChecked = 0;
    int  RulesCalibMatched = 0;
    int  RulesCalibMissing = 0;
    int  ExactVerses = 0;
    int  FallbackVerses = 0;
};

// Replays a v1-v4 decision snapshot JSON (exported via F9 in live game or simulator self-test),
// compares against recorded decisions, optionally cross-checks Verses against rulesmo.ini.orig,
// and optionally prints Top-3 score diagnostics (explainFriendIdx: -1=none, -2=all/diffs, >=0=specific friend index).
ReplaySummary ReplayDecisionSnapshot(
    const char* snapshotPath,
    RulesMoDb* optionalRulesDb = nullptr,
    int explainFriendIdx = -1,
    bool quiet = false) noexcept;

// Deterministic round-trip self-test: exports a real-MO snapshot JSON via shared decision_snapshot.h,
// reloads & replays it via ReplayDecisionSnapshot, and verifies 100% bit-exact decision parity.
bool RunSnapshotRoundTripSelfTest(RulesMoDb& db) noexcept;

} // namespace sfc::sim
