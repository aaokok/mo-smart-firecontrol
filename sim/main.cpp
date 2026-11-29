#include "rules_loader.h"
#include "sim_arena.h"
#include "sim_real_arena.h"
#include "sim_unit_tests.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

int main(int argc, char** argv) {
    bool runTests = true;
    bool runArena = true;
    bool forceSynthetic = false;
    const char* rulesPath = sfc::sim::RulesMoDb::kDefaultMoRulesPath;
    const char* filterScenario = nullptr;
    const char* dumpUnitId = nullptr;
    uint32_t seed = 1337u;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--tests-only") == 0) {
            runArena = false;
        } else if (std::strcmp(argv[i], "--arena-only") == 0) {
            runTests = false;
        } else if (std::strcmp(argv[i], "--synthetic") == 0) {
            forceSynthetic = true;
        } else if (std::strcmp(argv[i], "--rules") == 0 && (i + 1) < argc) {
            rulesPath = argv[++i];
        } else if (std::strcmp(argv[i], "--scenario") == 0 && (i + 1) < argc) {
            filterScenario = argv[++i];
        } else if (std::strcmp(argv[i], "--dump-unit") == 0 && (i + 1) < argc) {
            dumpUnitId = argv[++i];
        } else if (std::strcmp(argv[i], "--seed") == 0 && (i + 1) < argc) {
            seed = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            std::printf("SmartFireControl Offline Simulator (Single Source of Truth)\n");
            std::printf("Usage: sfc_sim.exe [options]\n");
            std::printf("  --rules <path>      Path to MO 3.3.6 rulesmo.ini (default: %s)\n",
                        sfc::sim::RulesMoDb::kDefaultMoRulesPath);
            std::printf("  --synthetic         Run built-in synthetic scenarios instead of real MO rules\n");
            std::printf("  --tests-only        Run Level 1 deterministic regression tests only\n");
            std::printf("  --arena-only        Run Level 2 30 FPS A/B combat arena only\n");
            std::printf("  --scenario <substr> Filter scenarios by substring (e.g. R1, R4, S3)\n");
            std::printf("  --dump-unit <ID>    Print resolved MO 3.3.6 unit profile from rulesmo.ini\n");
            std::printf("  --seed <u32>        Deterministic RNG seed (default: 1337)\n");
            return 0;
        }
    }

    int exitCode = 0;

    // Level 1 unit tests always run first with clean synthetic fixtures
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
            std::printf("[WARN] Failed to load rulesmo.ini from '%s'\n", rulesPath);
        }
        return exitCode;
    }

    if (runArena) {
        if (!forceSynthetic) {
            sfc::sim::RulesMoDb db;
            if (db.LoadFromIni(rulesPath)) {
                db.PrintLoadSummary();
                sfc::sim::RunAllRealArenaComparisons(db, filterScenario, seed);
                return exitCode;
            }
            std::printf("[INFO] Real rulesmo.ini not found at '%s'; falling back to synthetic arena.\n\n",
                        rulesPath);
        }
        sfc::sim::RunAllArenaComparisons(filterScenario, seed);
    }

    return exitCode;
}
