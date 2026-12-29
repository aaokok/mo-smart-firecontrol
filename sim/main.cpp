#include "rules_loader.h"
#include "sim_arena.h"
#include "sim_real_arena.h"
#include "sim_unit_tests.h"
#include "snapshot_replay.h"
#include "solver/solver_context.h"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>

int main(int argc, char** argv) {
    bool runTests = true;
    bool runArena = true;
    bool forceSynthetic = false;
    bool strict = false;
    bool explicitRules = false;
    bool swapSides = true;
    const char* rulesPath = sfc::sim::RulesMoDb::kDefaultMoRulesPath;
    const char* filterScenario = nullptr;
    const char* dumpUnitId = nullptr;
    const char* csvOutputPath = nullptr;
    const char* replayPath = nullptr;
    const char* wave = nullptr;
    bool smart = false;
    bool legacyWave = false;
    bool damageEvents = false;
    const char* waveModel = nullptr;
    bool batchOption = false;
    int explainFriendIdx = -1; // -1 = none, -2 = all/diffs, >=0 = specific friend index
    uint32_t seed = 1337u;
    int seedCount = 5;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--tests-only") == 0) {
            runArena = false;
        } else if (std::strcmp(argv[i], "--arena-only") == 0) {
            runTests = false;
        } else if (std::strcmp(argv[i], "--synthetic") == 0) {
            forceSynthetic = true;
        } else if (std::strcmp(argv[i], "--strict") == 0) {
            strict = true;
        } else if (std::strcmp(argv[i], "--swap") == 0) {
            batchOption = true;
            swapSides = true;
        } else if (std::strcmp(argv[i], "--no-swap") == 0) {
            batchOption = true;
            swapSides = false;
        } else if (std::strcmp(argv[i], "--rules") == 0 && (i + 1) < argc) {
            explicitRules = true;
            rulesPath = argv[++i];
        } else if (std::strcmp(argv[i], "--scenario") == 0 && (i + 1) < argc) {
            filterScenario = argv[++i];
        } else if (std::strcmp(argv[i], "--dump-unit") == 0 && (i + 1) < argc) {
            dumpUnitId = argv[++i];
        } else if (std::strcmp(argv[i], "--csv") == 0 && (i + 1) < argc) {
            csvOutputPath = argv[++i];
        } else if (std::strcmp(argv[i], "--wave") == 0 && (i + 1) < argc) {
            wave = argv[++i];
        } else if (std::strcmp(argv[i], "--smart") == 0) {
            smart = true;
        } else if (std::strcmp(argv[i], "--legacy-wave") == 0) {
            legacyWave = true;
        } else if (std::strcmp(argv[i], "--damage-events") == 0) {
            damageEvents = true;
        } else if (std::strcmp(argv[i], "--wave-model") == 0 && (i + 1) < argc) {
            waveModel = argv[++i];
        } else if (std::strcmp(argv[i], "--replay") == 0 && (i + 1) < argc) {
            replayPath = argv[++i];
        } else if (std::strcmp(argv[i], "--explain") == 0 && (i + 1) < argc) {
            const char* arg = argv[++i];
            if (std::strcmp(arg, "all") == 0) {
                explainFriendIdx = -2;
            } else {
                explainFriendIdx = std::atoi(arg);
            }
        } else if (std::strcmp(argv[i], "--seed") == 0 && (i + 1) < argc) {
            const char* arg = argv[++i];
            const char* end = arg + std::strlen(arg);
            const auto parsed = std::from_chars(arg, end, seed);
            if (parsed.ec != std::errc{} || parsed.ptr != end) {
                std::fprintf(stderr, "[ERROR] Invalid seed\n");
                return 2;
            }
        } else if (std::strcmp(argv[i], "--seeds") == 0 && (i + 1) < argc) {
            batchOption = true;
            seedCount = std::atoi(argv[++i]);
            if (seedCount < 1) seedCount = 1;
        } else if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            std::printf("SmartFireControl Offline Simulator (Single Source of Truth)\n");
            std::printf("Usage: sfc_sim.exe [options]\n");
            std::printf("  --rules <path>      Path to MO 3.3.6 rulesmo.ini (default: %s)\n",
                        sfc::sim::RulesMoDb::kDefaultMoRulesPath);
            std::printf("  --replay <json>     Replay a live F9 decision snapshot JSON & check parity/diffs\n");
            std::printf("  --wave <csv>        Simulate a bench_sim.py opening offline, requires --csv <trace>\n");
            std::printf("  --smart             Enable SmartFire on side 0 in --wave mode (default both vanilla)\n");
            std::printf("  --legacy-wave       Compare the original arena model on the same wave\n");
            std::printf("  --damage-events     Emit projectile launches and payload damage on stdout with --wave\n");
            std::printf("  --wave-model <id>   squad (default), flight, routing, combined, reload, split, payload,\n");
            std::printf("                      armor, cadence, staged, cycle, chain, retaliate, chainretaliate or\n");
            std::printf("                      nearest (arena targeting with cycle physics, no squad orders)\n");
            std::printf("  --strict            Fail empty/different or fallback replay. Require full rules calibration unless --synthetic\n");
            std::printf("  --explain <all|N>   With --replay, print up to %d candidate scores\n",
                        sfc::solver_cfg::kFallbackTopK);
            std::printf("  --synthetic         Run built-in synthetic scenarios instead of real MO rules\n");
            std::printf("  --tests-only        Run Level 1 deterministic regression tests only\n");
            std::printf("  --arena-only        Run Level 2 30 FPS A/B combat arena only\n");
            std::printf("  --scenario <substr> Filter scenarios by substring (e.g. R1, R4, S3)\n");
            std::printf("  --dump-unit <ID>    Print resolved MO 3.3.6 unit profile from rulesmo.ini\n");
            std::printf("  --seed <u32>        Base deterministic RNG seed (default: 1337)\n");
            std::printf("  --seeds <N>         Number of paired seeds per scenario (default: 5)\n");
            std::printf("  --swap / --no-swap  Enable/disable Blue<->Red side swap (default: --swap)\n");
            std::printf("  --csv <path>        Export per-run paired arena metrics to CSV\n");
            return 0;
        } else {
            std::fprintf(stderr, "[ERROR] Unknown option or missing argument: %s\n", argv[i]);
            return 2;
        }
    }

    int exitCode = 0;
    if ((forceSynthetic && explicitRules) || (!runTests && !runArena) ||
        (!wave && (smart || legacyWave || waveModel || damageEvents)) || (legacyWave && waveModel) ||
        (wave && (!csvOutputPath || replayPath || forceSynthetic || !runArena || dumpUnitId ||
                  filterScenario || batchOption || seed == 0 || explainFriendIdx != -1))) {
        std::fprintf(stderr, "[ERROR] Conflicting simulator options\n");
        return 2;
    }

    if (wave) {
        using sfc::sim::WaveModel;
        WaveModel model = legacyWave ? WaveModel::Legacy : WaveModel::Squad;
        if (waveModel) {
            if (!std::strcmp(waveModel, "flight")) model = WaveModel::Flight;
            else if (!std::strcmp(waveModel, "routing")) model = WaveModel::Routing;
            else if (!std::strcmp(waveModel, "combined")) model = WaveModel::Combined;
            else if (!std::strcmp(waveModel, "reload")) model = WaveModel::Reload;
            else if (!std::strcmp(waveModel, "split")) model = WaveModel::Split;
            else if (!std::strcmp(waveModel, "payload")) model = WaveModel::Payload;
            else if (!std::strcmp(waveModel, "armor")) model = WaveModel::Armor;
            else if (!std::strcmp(waveModel, "cadence")) model = WaveModel::Cadence;
            else if (!std::strcmp(waveModel, "staged")) model = WaveModel::Staged;
            else if (!std::strcmp(waveModel, "cycle")) model = WaveModel::Cycle;
            else if (!std::strcmp(waveModel, "nearest")) model = WaveModel::Nearest;
            else if (!std::strcmp(waveModel, "chain")) model = WaveModel::Chain;
            else if (!std::strcmp(waveModel, "retaliate")) model = WaveModel::Retaliate;
            else if (!std::strcmp(waveModel, "chainretaliate")) model = WaveModel::ChainRetaliate;
            else if (std::strcmp(waveModel, "squad")) {
                std::fprintf(stderr, "[ERROR] Unknown wave model\n");
                return 2;
            }
        }
        sfc::sim::RulesMoDb db;
        if (!db.LoadFromIni(rulesPath)) {
            std::fprintf(stderr, "[ERROR] Wave mode requires real MO rules\n");
            return 1;
        }
        return sfc::sim::RunBenchWave(db, wave, csvOutputPath, seed, smart, model, damageEvents) ? 0 : 1;
    }

    // Dedicated snapshot replay mode (Microscope)
    if (replayPath) {
        sfc::sim::RulesMoDb db;
        sfc::sim::RulesMoDb* dbPtr = nullptr;
        if (!forceSynthetic && db.LoadFromIni(rulesPath)) {
            dbPtr = &db;
        } else if (!forceSynthetic && (explicitRules || strict)) {
            std::fprintf(stderr, "[ERROR] Cannot load required rules '%s'\n", rulesPath);
            return 1;
        }
        const auto rs = sfc::sim::ReplayDecisionSnapshot(replayPath, dbPtr, explainFriendIdx, false);
        if (!rs.Loaded) return 1;
        if (strict && (rs.Friends == 0 || rs.DiffCount || rs.UnprobedFallbacks ||
                       rs.RulesCalibMissing || rs.RulesCalibChecked != rs.RulesCalibMatched ||
                       (dbPtr && rs.RulesCalibChecked == 0))) {
            std::fprintf(stderr, "[ERROR] Strict replay failed\n");
            return 1;
        }
        return 0;
    }

    // Level 1 synthetic unit tests always run first
    if (runTests) {
        const auto sum = sfc::sim::RunOfflineUnitTests();
        if (sum.Failed > 0) {
            exitCode = 1;
        }
    }

    if (dumpUnitId) {
        sfc::sim::RulesMoDb db;
        if (db.LoadFromIni(rulesPath)) {
            db.DumpUnitSummary(dumpUnitId);
        } else {
            std::fprintf(stderr, "[ERROR] Failed to load rulesmo.ini from '%s'\n", rulesPath);
            return 1;
        }
        return exitCode;
    }

    // Load real MO 3.3.6 rules once if available
    sfc::sim::RulesMoDb db;
    bool realLoaded = false;
    if (!forceSynthetic) {
        realLoaded = db.LoadFromIni(rulesPath);
        if (realLoaded) {
            db.PrintLoadSummary();
        } else if (explicitRules || strict) {
            std::fprintf(stderr, "[ERROR] Cannot load required rules '%s'\n", rulesPath);
            return 1;
        } else {
            std::printf("[INFO] Real rulesmo.ini not found at '%s'; falling back to synthetic mode.\n\n",
                        rulesPath);
        }
    }

    // Level 1B real-rules deterministic boundary tests + snapshot export/replay round-trip self-test
    if (runTests && realLoaded) {
        const auto rsum = sfc::sim::RunRealRulesUnitTests(db);
        if (rsum.Failed > 0) {
            exitCode = 1;
        }
        const bool waveOk = sfc::sim::RunWaveMechanicsTests(db);
        std::printf("  [%s] Movement goals, wave flight, traffic, armor, cadence, stages and secondary hits\n", waveOk ? "PASS" : "FAIL");
        if (!waveOk) exitCode = 1;
        const bool rtOk = sfc::sim::RunSnapshotRoundTripSelfTest(db);
        std::printf("  [%s] R_T6_DecisionSnapshotExportReplayRoundTrip (100%% parity + Verses calib)\n\n",
                    rtOk ? "PASS" : "FAIL");
        if (!rtOk) {
            exitCode = 1;
        }
    }

    if (runArena) {
        bool ran = false;
        if (realLoaded) {
            sfc::sim::RealArenaRunConfig cfg{};
            cfg.FilterName = filterScenario;
            cfg.BaseSeed = seed;
            cfg.SeedCount = seedCount;
            cfg.SwapSides = swapSides;
            cfg.CsvOutputPath = csvOutputPath;
            ran = sfc::sim::RunAllRealArenaComparisons(db, cfg);
        } else {
            ran = sfc::sim::RunAllArenaComparisons(filterScenario, seed);
        }
        if (!ran) {
            std::fprintf(stderr, "[ERROR] No matching scenarios or arena output failed\n");
            return 1;
        }
    }

    return exitCode;
}
