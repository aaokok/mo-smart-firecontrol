// Headless / Fast-Forward Benchmark & Verification Harness DLL for Mental Omega 3.3.6.
// Designed to coexist alongside Ares.dll 3.0, cncnet5/mo, and SmartFireControl.dll
// with zero overlapping hooks and strictly isolated sandbox execution.

#include <BulletClass.h>
#include <BulletTypeClass.h>
#include <CommandClass.h>
#include <EventClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <HouseTypeClass.h>
#include <SessionClass.h>
#include <TeamClass.h>
#include <Syringe.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <Unsorted.h>

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <windows.h>

#ifdef SFC_BENCH_DAMAGE
namespace bench_damage {
    void Start(const char* path) noexcept;
    void OnSample(int frame) noexcept;
    int Finish() noexcept;
}
#endif

namespace {

constexpr uint32_t kExpectedExeFilesize  = 0x00497110u;
constexpr uint32_t kExpectedExeTimestamp = 0x3BDF544Eu;

struct BenchConfig {
    bool Headless = true;
    bool FastForward = true;
    int Seed = 0;
    bool StrictFrames = false;
    bool ProbeSfc = false;
    bool TraceUnits = false;
    bool TraceProjectiles = false;
    bool TraceDamage = false;
    int  MaxFrames = 1500;
    int  NoContactFrames = 900;
    int  StalemateFrames = 1200;
    int  SampleInterval = 30;
    int  HeartbeatInterval = 50;
    char RunId[64] = "adhoc";
    char OutputDir[MAX_PATH] = ".";
};

struct BattlefieldSample {
    int Frame = 0;
    int FriendlyUnits = 0;
    int EnemyUnits = 0;
    int NeutralUnits = 0;
    double FriendlyHp = 0.0;
    double EnemyHp = 0.0;
    int64_t FriendlyCost = 0;
    int64_t EnemyCost = 0;
    double FriendlyCentroidX = 0.0;
    double FriendlyCentroidY = 0.0;
    double EnemyCentroidX = 0.0;
    double EnemyCentroidY = 0.0;
    double FriendlyMoving = 0;
    double EnemyMoving = 0;
    uint32_t FrameCrc = 0;
};

struct BenchState {
    BenchConfig Cfg{};
    bool Enabled = false;
    bool Started = false;
    bool ExitTriggered = false;
    bool WmCloseSent = false;
    int  LastObservedFrame = -1;
    int  PostExitTicks = 0;
    int  StartFrame = 0;
    int  EndFrame = 0;
    uint32_t H1Calls = 0;
    uint32_t H2Calls = 0;
    uint32_t H3Calls = 0;
    uint32_t H4Calls = 0;
    int  LastDamageFrame = -1;
    int  DamageEvents = 0;
    int  FriendlyStartUnits = 0;
    int  EnemyStartUnits = 0;
    int  PeakUnits = 0;
    double LastTotalHp = -1.0;
    double InitialFriendlyCentroidX = 0.0;
    double InitialFriendlyCentroidY = 0.0;
    bool   HasInitialCentroid = false;
    double MaxFriendlyMoveLeptons = 0.0;
    DWORD Pid = 0;

    LARGE_INTEGER QpcFreq{};
    LARGE_INTEGER QpcProcessStart{};
    LARGE_INTEGER QpcFirstFrame{};
    LARGE_INTEGER QpcLastSample{};

    BattlefieldSample Latest{};
    char SummaryPath[MAX_PATH]{};
    char TracePath[MAX_PATH]{};
    char HeartbeatPath[MAX_PATH]{};
    char DoneFlagPath[MAX_PATH]{};
    char LogPath[MAX_PATH]{};
    char ConfigPath[MAX_PATH]{};
};

BenchState g_bench{};

void BuildPath(char* dst, size_t dstCap, const char* dir, const char* file) noexcept {
    const size_t len = std::strlen(dir);
    if (len > 0 && dir[len - 1] != '\\' && dir[len - 1] != '/') {
        std::snprintf(dst, dstCap, "%s\\%s", dir, file);
    } else {
        std::snprintf(dst, dstCap, "%s%s", dir, file);
    }
}

void ResolveOutputDirFromEnvOrModule(char* outDir, size_t cap, const char* fallback) noexcept {
    char envDir[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableA("SFC_BENCH_OUTPUT_DIR", envDir, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::strncpy(outDir, envDir, cap - 1);
        outDir[cap - 1] = '\0';
        return;
    }
    std::strncpy(outDir, fallback, cap - 1);
    outDir[cap - 1] = '\0';
}

void LoadConfig() noexcept {
    g_bench.Pid = GetCurrentProcessId();
    QueryPerformanceFrequency(&g_bench.QpcFreq);
    QueryPerformanceCounter(&g_bench.QpcProcessStart);

    char cfgPath[MAX_PATH]{};
    DWORD envCfgLen = GetEnvironmentVariableA("SFC_BENCH_CONFIG", cfgPath, MAX_PATH);
    if (envCfgLen == 0 || envCfgLen >= MAX_PATH) {
        return; // Inert when the sandbox launcher did not opt in.
    }
    if (GetFileAttributesA(cfgPath) == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    g_bench.Enabled = true;
    std::strncpy(g_bench.ConfigPath, cfgPath, sizeof(g_bench.ConfigPath) - 1);
    const char* ini = cfgPath;

    auto& c = g_bench.Cfg;
    c.Headless          = GetPrivateProfileIntA("Bench", "Headless", 1, ini) != 0;
    c.FastForward       = GetPrivateProfileIntA("Bench", "FastForward", 1, ini) != 0;
    c.Seed              = static_cast<int>(GetPrivateProfileIntA("Bench", "Seed", 0, ini));
    c.ProbeSfc          = GetPrivateProfileIntA("Bench", "ProbeSfc", 0, ini) != 0;
    c.TraceUnits        = GetPrivateProfileIntA("Bench", "TraceUnits", 0, ini) != 0;
    c.TraceProjectiles  = GetPrivateProfileIntA("Bench", "TraceProjectiles", 0, ini) != 0;
    c.TraceDamage       = GetPrivateProfileIntA("Bench", "TraceDamage", 0, ini) != 0;
    c.StrictFrames      = GetPrivateProfileIntA("Bench", "StrictFrames", 0, ini) != 0;
    c.MaxFrames         = static_cast<int>(GetPrivateProfileIntA("Bench", "MaxFrames", 1500, ini));
    c.NoContactFrames   = static_cast<int>(GetPrivateProfileIntA("Bench", "NoContactFrames", 900, ini));
    c.StalemateFrames   = static_cast<int>(GetPrivateProfileIntA("Bench", "StalemateFrames", 1200, ini));
    c.SampleInterval    = static_cast<int>(GetPrivateProfileIntA("Bench", "SampleInterval", 30, ini));
    c.HeartbeatInterval = static_cast<int>(GetPrivateProfileIntA("Bench", "HeartbeatInterval", 50, ini));
    if (c.SampleInterval < 1) c.SampleInterval = 30;
    if (c.HeartbeatInterval < 10) c.HeartbeatInterval = 50;

    GetPrivateProfileStringA("Bench", "RunId", "adhoc", c.RunId, sizeof(c.RunId), ini);

    char rawOut[MAX_PATH]{};
    GetPrivateProfileStringA("Bench", "OutputDir", "bench_out", rawOut, sizeof(rawOut), ini);
    ResolveOutputDirFromEnvOrModule(c.OutputDir, sizeof(c.OutputDir), rawOut);
    CreateDirectoryA(c.OutputDir, nullptr);

    BuildPath(g_bench.SummaryPath, sizeof(g_bench.SummaryPath), c.OutputDir, "bench_summary.json");
    BuildPath(g_bench.TracePath, sizeof(g_bench.TracePath), c.OutputDir, "bench_trace.jsonl");
    BuildPath(g_bench.HeartbeatPath, sizeof(g_bench.HeartbeatPath), c.OutputDir, "bench_heartbeat.txt");
    BuildPath(g_bench.DoneFlagPath, sizeof(g_bench.DoneFlagPath), c.OutputDir, "bench_done.flag");
    BuildPath(g_bench.LogPath, sizeof(g_bench.LogPath), c.OutputDir, "bench_harness.log");
}

void LogLine(const char* fmt, ...) noexcept {
    if (!g_bench.LogPath[0]) {
        return;
    }
    HANDLE h = CreateFileA(
        g_bench.LogPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char prefix[48]{};
    const int pn = std::snprintf(
        prefix, sizeof(prefix), "[%02u:%02u:%02u.%03u][PID=%lu] ",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        static_cast<unsigned long>(g_bench.Pid));

    char body[500]{};
    va_list ap;
    va_start(ap, fmt);
    int bn = std::vsnprintf(body, sizeof(body) - 2, fmt, ap);
    va_end(ap);
    if (bn > 0) {
        if (bn >= static_cast<int>(sizeof(body) - 2)) {
            bn = static_cast<int>(sizeof(body) - 3);
        }
        body[bn++] = '\n';
        body[bn] = '\0';
    }

    DWORD written = 0;
    if (pn > 0) {
        WriteFile(h, prefix, static_cast<DWORD>(pn), &written, nullptr);
    }
    if (bn > 0) {
        const DWORD clamped = (bn >= static_cast<int>(sizeof(body)))
            ? static_cast<DWORD>(sizeof(body) - 1)
            : static_cast<DWORD>(bn);
        WriteFile(h, body, clamped, &written, nullptr);
    }
    CloseHandle(h);
}

bool WriteFileAtomic(const char* path, const char* data, size_t len) noexcept {
    char tmpPath[MAX_PATH]{};
    std::snprintf(tmpPath, sizeof(tmpPath), "%s.tmp", path);
    HANDLE h = CreateFileA(
        tmpPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(h, data, static_cast<DWORD>(len), &written, nullptr);
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok || written != len) {
        DeleteFileA(tmpPath);
        return false;
    }
    return MoveFileExA(tmpPath, path, MOVEFILE_REPLACE_EXISTING) != FALSE;
}

double ElapsedMs(LARGE_INTEGER t0, LARGE_INTEGER t1) noexcept {
    if (g_bench.QpcFreq.QuadPart <= 0) {
        return 0.0;
    }
    return static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 /
           static_cast<double>(g_bench.QpcFreq.QuadPart);
}

BattlefieldSample CaptureBattlefieldSample(int frame) noexcept {
    BattlefieldSample s{};
    s.Frame = frame;
    s.FrameCrc = EventClass::CurrentFrameCRC;

    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    double fSumX = 0.0, fSumY = 0.0;
    double eSumX = 0.0, eSumY = 0.0;

    const auto& technos = TechnoClass::Array;
    for (int i = 0; i < technos.Count; ++i) {
        TechnoClass* pTechno = technos.Items[i];
        if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || !pTechno->Owner) {
            continue;
        }
        HouseClass* pOwner = pTechno->Owner;
        if (pOwner->Type && pOwner->Type->MultiplayPassive && !pTechno->IsMindControlled()) {
            continue;
        }
        auto* pType = pTechno->GetTechnoType();
        if (!pType) {
            continue;
        }

        const int hp = (pTechno->Health > 0) ? pTechno->Health : 0;
        const int cost = (pType->Cost > 0) ? pType->Cost : ((pType->Soylent > 0) ? pType->Soylent : 0);
        const CoordStruct crd = pTechno->GetCoords();
        bool moving = false;
        if (auto* pFoot = abstract_cast<FootClass*>(pTechno)) {
            moving = (pFoot->Destination != nullptr);
        }

        if (pPlayer && pOwner->ArrayIndex == pPlayer->ArrayIndex) {
            ++s.FriendlyUnits;
            s.FriendlyHp += static_cast<double>(hp);
            s.FriendlyCost += cost;
            fSumX += static_cast<double>(crd.X);
            fSumY += static_cast<double>(crd.Y);
            if (moving) ++s.FriendlyMoving;
        } else if (pPlayer && !pPlayer->IsAlliedWith(pOwner)) {
            ++s.EnemyUnits;
            s.EnemyHp += static_cast<double>(hp);
            s.EnemyCost += cost;
            eSumX += static_cast<double>(crd.X);
            eSumY += static_cast<double>(crd.Y);
            if (moving) ++s.EnemyMoving;
        } else {
            ++s.NeutralUnits;
        }
    }

    if (s.FriendlyUnits > 0) {
        s.FriendlyCentroidX = fSumX / static_cast<double>(s.FriendlyUnits);
        s.FriendlyCentroidY = fSumY / static_cast<double>(s.FriendlyUnits);
    }
    if (s.EnemyUnits > 0) {
        s.EnemyCentroidX = eSumX / static_cast<double>(s.EnemyUnits);
        s.EnemyCentroidY = eSumY / static_cast<double>(s.EnemyUnits);
    }
    return s;
}

// Observe flights on game ticks, independently of the coarse unit sampling
// interval. Disappearance from the array is NOT evidence of a hit.
FILE* g_flights = nullptr;
void TraceProjectiles(int frame) noexcept {
    if (!g_flights) {
        char path[MAX_PATH]{};
        BuildPath(path, sizeof(path), g_bench.Cfg.OutputDir, "bench_projectiles.csv");
        g_flights = std::fopen(path, "w");
        if (!g_flights) {
            LogLine("[ERROR] Cannot open bench_projectiles.csv");
            g_bench.Cfg.TraceProjectiles = false;
            return;
        }
        std::fputs("frame,id,type,x,y,z,sx,sy,tx,ty,speed,damage\n", g_flights);
    }
    const auto& all = BulletClass::Array;
    for (int i = 0; i < all.Count; ++i) {
        auto* b = all.Items[i];
        if (!b || !b->IsAlive || b->InLimbo || !b->Type) continue;
        const auto p = b->GetCoords();
        std::fprintf(g_flights, "%d,%lu,%s,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
            frame, b->UniqueID, b->Type->ID, p.X, p.Y, p.Z, b->SourceCoords.X,
            b->SourceCoords.Y, b->TargetCoords.X, b->TargetCoords.Y, b->Speed, b->Health);
    }
}

// Optional per-unit map diagnostics. Never issue orders or dereference target pointers.
void TraceUnits(int frame) noexcept {
    auto* player = HouseClass::CurrentPlayer;
    if (!player) return;
    char path[MAX_PATH]{};
    BuildPath(path, sizeof(path), g_bench.Cfg.OutputDir, "bench_units.csv");
    const bool first = frame == g_bench.StartFrame;
    FILE* out = std::fopen(path, first ? "w" : "a");
    if (!out) {
        LogLine("[ERROR] Cannot open bench_units.csv");
        return;
    }
    if (first) std::fputs("frame,id,side,type,x,y,mission,target,dest,team,rearm,"
        "hp,max_hp,cost,z,air,ammo,reload,burst,target_id,master_id,emp,rank,armor,firepower,team_id\n", out);
    const auto& units = TechnoClass::Array;
    // TeamClass::UniqueID can be -1. Array positions identify squads within one sample only.
    const auto squad = [](const TeamClass* team) {
        if (team) {
            const auto& teams = TeamClass::Array;
            for (int j = 0; j < teams.Count; ++j) {
                if (teams.Items[j] == team) return j + 1;
            }
        }
        return 0;
    };
    // Only resolve registered technos. Targets may also point to cells or terrain.
    const auto idOf = [&](const AbstractClass* obj) -> unsigned long {
        if (obj) {
            for (int j = 0; j < units.Count; ++j) {
                if (units.Items[j] == obj) return units.Items[j]->UniqueID;
            }
        }
        return 0;
    };
    for (int i = 0; i < units.Count; ++i) {
        auto* u = units.Items[i];
        if (!u || !u->IsAlive || u->InLimbo || !u->Owner) continue;
        auto* foot = abstract_cast<FootClass*>(u);
        if (!foot) continue;
        auto* type = u->GetTechnoType();
        if (!type) continue;
        const auto pos = u->GetCoords();
        const int cost = type->Cost > 0 ? type->Cost : (type->Soylent > 0 ? type->Soylent : 0);
        std::fprintf(out, "%d,%lu,%d,%s,%d,%d,%d,%d,%d,%d,%d,"
            "%d,%d,%d,%d,%d,%d,%d,%d,%lu,%lu,%lu,%d,%.6g,%.6g,%d\n",
            frame, u->UniqueID, u->Owner->ArrayIndex, type->ID, pos.X, pos.Y,
            static_cast<int>(u->CurrentMission), u->Target != nullptr,
            foot->Destination != nullptr, foot->Team != nullptr, u->RearmTimer.GetTimeLeft(),
            u->Health, type->Strength, cost, pos.Z, u->IsInAir(), u->Ammo,
            u->ReloadTimer.GetTimeLeft(), u->CurrentBurstIndex, idOf(u->Target),
            idOf(u->MindControlledBy), static_cast<unsigned long>(u->EMPLockRemaining),
            u->Veterancy.IsElite() ? 2 : (u->Veterancy.IsVeteran() ? 1 : 0),
            u->ArmorMultiplier, u->FirepowerMultiplier, squad(foot->Team));
    }
    std::fclose(out);
}

void AppendTraceLine(const BattlefieldSample& s) noexcept {
    if (g_bench.Cfg.TraceUnits) TraceUnits(s.Frame);
    HANDLE h = CreateFileA(
        g_bench.TracePath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    char line[512]{};
    const int n = std::snprintf(
        line, sizeof(line),
        "{\"frame\":%d,\"f_units\":%d,\"e_units\":%d,\"f_hp\":%.1f,\"e_hp\":%.1f,"
        "\"f_cost\":%lld,\"e_cost\":%lld,\"f_mov\":%.0f,\"e_mov\":%.0f,"
        "\"f_cx\":%.1f,\"f_cy\":%.1f,\"e_cx\":%.1f,\"e_cy\":%.1f,\"crc\":%u}\n",
        s.Frame, s.FriendlyUnits, s.EnemyUnits, s.FriendlyHp, s.EnemyHp,
        static_cast<long long>(s.FriendlyCost), static_cast<long long>(s.EnemyCost),
        s.FriendlyMoving, s.EnemyMoving,
        s.FriendlyCentroidX, s.FriendlyCentroidY, s.EnemyCentroidX, s.EnemyCentroidY,
        s.FrameCrc);
    if (n > 0 && n < static_cast<int>(sizeof(line))) {
        DWORD written = 0;
        WriteFile(h, line, static_cast<DWORD>(n), &written, nullptr);
    }
    CloseHandle(h);
}

void WriteHeartbeat(int frame) noexcept {
    char buf[256]{};
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const double ms = ElapsedMs(g_bench.QpcFirstFrame, now);
    const int n = std::snprintf(
        buf, sizeof(buf),
        "pid=%lu\nframe=%d\nelapsed_ms=%.1f\nf_units=%d\ne_units=%d\n",
        static_cast<unsigned long>(g_bench.Pid),
        frame, ms, g_bench.Latest.FriendlyUnits, g_bench.Latest.EnemyUnits);
    if (n > 0) {
        WriteFileAtomic(g_bench.HeartbeatPath, buf, static_cast<size_t>(n));
    }
}

void FlushSummaryAndSignalDone(const char* exitReason) noexcept {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const double wallTotalMs = ElapsedMs(g_bench.QpcProcessStart, now);
    const double wallSimMs = ElapsedMs(g_bench.QpcFirstFrame, now);
    const int simFrames = (g_bench.EndFrame > g_bench.StartFrame) ? (g_bench.EndFrame - g_bench.StartFrame) : 0;
    const double simFps = (wallSimMs > 0.1) ? (static_cast<double>(simFrames) * 1000.0 / wallSimMs) : 0.0;

    const auto& s = g_bench.Latest;
    const int64_t netEcon = s.FriendlyCost - s.EnemyCost;

    char json[2048]{};
    const int n = std::snprintf(
        json, sizeof(json),
        "{\n"
        "  \"schema_version\": 2,\n"
        "  \"run_id\": \"%s\",\n"
        "  \"pid\": %lu,\n"
        "  \"exit_reason\": \"%s\",\n"
        "  \"game_mode\": %d,\n"
        "  \"seed\": %d,\n"
        "  \"headless\": %s,\n"
        "  \"fast_forward\": %s,\n"
        "  \"start_frame\": %d,\n"
        "  \"end_frame\": %d,\n"
        "  \"sim_frames\": %d,\n"
        "  \"max_frames\": %d,\n"
        "  \"wall_total_ms\": %.2f,\n"
        "  \"wall_sim_ms\": %.2f,\n"
        "  \"sim_fps\": %.2f,\n"
        "  \"friendly_units\": %d,\n"
        "  \"enemy_units\": %d,\n"
        "  \"friendly_start_units\": %d,\n"
        "  \"enemy_start_units\": %d,\n"
        "  \"peak_units\": %d,\n"
        "  \"friendly_hp\": %.1f,\n"
        "  \"enemy_hp\": %.1f,\n"
        "  \"friendly_cost\": %lld,\n"
        "  \"enemy_cost\": %lld,\n"
        "  \"net_econ\": %lld,\n"
        "  \"damage_events\": %d,\n"
        "  \"last_damage_frame\": %d,\n"
        "  \"max_friendly_move_leptons\": %.1f,\n"
        "  \"final_crc\": %u\n"
        "}\n",
        g_bench.Cfg.RunId,
        static_cast<unsigned long>(g_bench.Pid),
        exitReason,
        static_cast<int>(SessionClass::Instance.GameMode),
        Game::Seed,
        g_bench.Cfg.Headless ? "true" : "false",
        g_bench.Cfg.FastForward ? "true" : "false",
        g_bench.StartFrame,
        g_bench.EndFrame,
        simFrames,
        g_bench.Cfg.MaxFrames,
        wallTotalMs,
        wallSimMs,
        simFps,
        s.FriendlyUnits,
        s.EnemyUnits,
        g_bench.FriendlyStartUnits,
        g_bench.EnemyStartUnits,
        g_bench.PeakUnits,
        s.FriendlyHp,
        s.EnemyHp,
        static_cast<long long>(s.FriendlyCost),
        static_cast<long long>(s.EnemyCost),
        static_cast<long long>(netEcon),
        g_bench.DamageEvents,
        g_bench.LastDamageFrame,
        g_bench.MaxFriendlyMoveLeptons,
        s.FrameCrc);

    if (n <= 0 || n >= static_cast<int>(sizeof(json)) ||
        !WriteFileAtomic(g_bench.SummaryPath, json, static_cast<size_t>(n))) {
        LogLine("[ERROR] Could not write summary");
        return;
    }
    // Collect the existing SFC probe only after timing and sampling have stopped.
    LogLine("[HOOKS] H1=%u H2=%u H3=%u H4=%u", g_bench.H1Calls, g_bench.H2Calls, g_bench.H3Calls, g_bench.H4Calls);
    if (g_bench.Cfg.ProbeSfc) {
        const auto& commands = CommandClass::Array;
        for (int i = 0; i < commands.Count; ++i) {
            auto* cmd = commands.Items[i];
            const char* name = cmd ? cmd->GetName() : nullptr;
            if (name && std::strcmp(name, "SFC_ProbeDump") == 0) {
                cmd->Execute(WWKey{});
                break;
            }
        }
    }
    const char* doneMsg = "DONE\n";
    WriteFileAtomic(g_bench.DoneFlagPath, doneMsg, 5);
    LogLine("[DONE] exit_reason=%s end_frame=%d sim_fps=%.1f wall_total_ms=%.1f f=%d(%lld) e=%d(%lld) dmg_ev=%d crc=0x%08X",
        exitReason, g_bench.EndFrame, simFps, wallTotalMs,
        s.FriendlyUnits, static_cast<long long>(s.FriendlyCost),
        s.EnemyUnits, static_cast<long long>(s.EnemyCost),
        g_bench.DamageEvents, s.FrameCrc);
}

void RequestGracefulExit(const char* reason) noexcept {
    if (g_bench.ExitTriggered) {
        return;
    }
    g_bench.ExitTriggered = true;
#ifdef SFC_BENCH_DAMAGE
    if (g_bench.Cfg.TraceDamage) LogLine("[DAMAGE] rows=%d", bench_damage::Finish());
#endif
    if (g_flights) {
        std::fclose(g_flights);
        g_flights = nullptr;
    }
    g_bench.PostExitTicks = 0;
    if (g_bench.Latest.Frame != g_bench.EndFrame) {
        g_bench.Latest = CaptureBattlefieldSample(g_bench.EndFrame);
        AppendTraceLine(g_bench.Latest);
    }
    WriteHeartbeat(g_bench.EndFrame);
    FlushSummaryAndSignalDone(reason);

    // Signal native MainLoop to exit cleanly via Game::IsActive (0x00A8E9A0).
    Game::IsActive = false;
}

void OnFrameSyncTick() noexcept {
    if (!g_bench.Enabled || !SessionClass::IsSkirmish()) {
        return;
    }

    ++g_bench.H4Calls;
    const int gameMode = static_cast<int>(SessionClass::Instance.GameMode);
    const int frame = Unsorted::CurrentFrame;
    if (g_bench.H4Calls == 1) {
        LogLine("[TICK] H4#%u H1#%u H2#%u H3#%u GameMode=%d Frame=%d IsActive=%d IsFocused=%d Technos=%d",
            g_bench.H4Calls, g_bench.H1Calls, g_bench.H2Calls, g_bench.H3Calls,
            gameMode, frame, Game::IsActive ? 1 : 0, Game::IsFocused ? 1 : 0,
            TechnoClass::Array.Count);
    }

    // The private desktop never receives foreground focus. Both test arms use
    // the same spawn.ini speed, only H3 changes frame pacing.
    Game::IsFocused = true;

    if (g_bench.ExitTriggered) {
        Game::IsActive = false;
        ++g_bench.PostExitTicks;
        if (g_bench.PostExitTicks == 120 && !g_bench.WmCloseSent) {
            g_bench.WmCloseSent = true;
            HWND hwnd = Game::hWnd;
            if (hwnd && IsWindow(hwnd)) {
                LogLine("[EXIT] Fallback PostMessage(WM_CLOSE) to hWnd=%p after 120 ticks", static_cast<void*>(hwnd));
                PostMessageA(hwnd, WM_CLOSE, 0, 0);
            }
        }
        return;
    }

    if (frame <= 0) {
        return;
    }
    if (frame == g_bench.LastObservedFrame) {
        return;
    }

    g_bench.LastObservedFrame = frame;
#ifdef SFC_BENCH_DAMAGE
    if (g_bench.Cfg.TraceDamage) {
        if (!g_bench.Started) {
            char path[MAX_PATH]{};
            BuildPath(path, sizeof(path), g_bench.Cfg.OutputDir, "bench_damage.csv");
            bench_damage::Start(path);
        }
        bench_damage::OnSample(frame);
    }
#endif
    if (g_bench.Cfg.TraceProjectiles) TraceProjectiles(frame);

    if (!g_bench.Started) {
        g_bench.Started = true;
        g_bench.StartFrame = frame;
        const auto& houses = HouseClass::Array;
        for (int i = 0; i < houses.Count; ++i) {
            auto* h = houses.Items[i];
            if (h && h->Type && !h->Type->MultiplayPassive) {
                LogLine("[HOUSE] index=%d spawn=%d human=%d local=%d defeated=%d",
                    h->ArrayIndex, h->GetSpawnPosition(), h->IsHumanPlayer,
                    h->IsCurrentPlayer(), h->Defeated);
            }
        }
        QueryPerformanceCounter(&g_bench.QpcFirstFrame);
        g_bench.Latest = CaptureBattlefieldSample(frame);
        g_bench.FriendlyStartUnits = g_bench.Latest.FriendlyUnits;
        g_bench.EnemyStartUnits = g_bench.Latest.EnemyUnits;
        g_bench.PeakUnits = g_bench.FriendlyStartUnits + g_bench.EnemyStartUnits;
        g_bench.LastTotalHp = g_bench.Latest.FriendlyHp + g_bench.Latest.EnemyHp;
        AppendTraceLine(g_bench.Latest);
        WriteHeartbeat(frame);
        LogLine("[START] RunId=%s GameMode=%d StartFrame=%d Headless=%d FastForward=%d MaxFrames=%d NoContact=%d Stalemate=%d",
            g_bench.Cfg.RunId, gameMode, frame,
            g_bench.Cfg.Headless ? 1 : 0,
            g_bench.Cfg.FastForward ? 1 : 0,
            g_bench.Cfg.MaxFrames,
            g_bench.Cfg.NoContactFrames,
            g_bench.Cfg.StalemateFrames);
        return;
    }

    g_bench.EndFrame = frame;
    const int relFrame = frame - g_bench.StartFrame;

    if ((relFrame % g_bench.Cfg.SampleInterval) == 0 || relFrame == g_bench.Cfg.MaxFrames) {
        const BattlefieldSample prev = g_bench.Latest;
        BattlefieldSample cur = CaptureBattlefieldSample(frame);
        g_bench.Latest = cur;
        AppendTraceLine(cur);

        const int totalUnits = cur.FriendlyUnits + cur.EnemyUnits;
        if (totalUnits > g_bench.PeakUnits) {
            g_bench.PeakUnits = totalUnits;
        }

        // Approximate damage or departures by comparing total HP or sudden unit count drop
        const double curHp = cur.FriendlyHp + cur.EnemyHp;
        if (g_bench.LastTotalHp >= 0.0) {
            const bool hpDropped = (curHp + 1.0 < g_bench.LastTotalHp);
            const bool unitKilled = (cur.FriendlyUnits < prev.FriendlyUnits) || (cur.EnemyUnits < prev.EnemyUnits);
            if (hpDropped || unitKilled) {
                g_bench.LastDamageFrame = relFrame;
                ++g_bench.DamageEvents;
            }
        }
        g_bench.LastTotalHp = curHp;

        if (cur.FriendlyUnits > 0) {
            if (!g_bench.HasInitialCentroid) {
                g_bench.HasInitialCentroid = true;
                g_bench.InitialFriendlyCentroidX = cur.FriendlyCentroidX;
                g_bench.InitialFriendlyCentroidY = cur.FriendlyCentroidY;
            } else {
                const double dx = cur.FriendlyCentroidX - g_bench.InitialFriendlyCentroidX;
                const double dy = cur.FriendlyCentroidY - g_bench.InitialFriendlyCentroidY;
                const double dist = std::sqrt(dx * dx + dy * dy);
                if (dist > g_bench.MaxFriendlyMoveLeptons) {
                    g_bench.MaxFriendlyMoveLeptons = dist;
                }
            }
        }
    }

    if (relFrame != g_bench.Cfg.MaxFrames && (relFrame % g_bench.Cfg.HeartbeatInterval) == 0) {
        WriteHeartbeat(frame);
    }

    // L1: Hard frame cap
    if (g_bench.Cfg.MaxFrames > 0 && relFrame >= g_bench.Cfg.MaxFrames) {
        RequestGracefulExit("frame_cap");
        return;
    }

    // L2a: No-contact stall early exit (skipped in StrictFrames mode)
    if (!g_bench.Cfg.StrictFrames && g_bench.Cfg.NoContactFrames > 0 &&
        relFrame >= g_bench.Cfg.NoContactFrames && g_bench.LastDamageFrame < 0) {
        RequestGracefulExit("no_contact_timeout");
        return;
    }

    // L2b: Stalemate early exit after combat has started
    if (!g_bench.Cfg.StrictFrames && g_bench.Cfg.StalemateFrames > 0 &&
        g_bench.LastDamageFrame >= 0 && (relFrame - g_bench.LastDamageFrame) >= g_bench.Cfg.StalemateFrames) {
        RequestGracefulExit("stalemate_timeout");
        return;
    }

    // Natural end check (one side wiped after combat started)
    if (!g_bench.Cfg.StrictFrames && g_bench.LastDamageFrame >= 0 && relFrame > 180 &&
        (g_bench.Latest.EnemyUnits == 0 || g_bench.Latest.FriendlyUnits == 0)) {
        RequestGracefulExit(g_bench.Latest.EnemyUnits == 0 ? "victory_wipe" : "defeat_wipe");
        return;
    }
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReason, LPVOID /*lpReserved*/) {
    switch (ulReason) {
    case DLL_PROCESS_ATTACH: {
        DisableThreadLibraryCalls(hModule);
        LoadConfig();
        LogLine("[DLL] PROCESS_ATTACH hModule=%p Cfg=%s Headless=%d FastForward=%d MaxFrames=%d",
            static_cast<void*>(hModule), g_bench.ConfigPath,
            g_bench.Cfg.Headless ? 1 : 0,
            g_bench.Cfg.FastForward ? 1 : 0,
            g_bench.Cfg.MaxFrames);
        break;
    }
    case DLL_PROCESS_DETACH:
        LogLine("[DLL] PROCESS_DETACH Started=%d ExitTriggered=%d EndFrame=%d",
            g_bench.Started ? 1 : 0, g_bench.ExitTriggered ? 1 : 0, g_bench.EndFrame);
        break;
    default:
        break;
    }
    return TRUE;
}

SYRINGE_HANDSHAKE(pInfo) {
    if (!pInfo) {
        return E_INVALIDARG;
    }
    if (pInfo->exeFilesize != kExpectedExeFilesize || pInfo->exeTimestamp != kExpectedExeTimestamp) {
        return E_FAIL;
    }
    if (pInfo->Message && pInfo->cchMessage > 0) {
        std::snprintf(
            pInfo->Message, static_cast<size_t>(pInfo->cchMessage),
            "SmartFireControl Headless Bench Harness v0.1 (MO 3.3.6 / Ares 3.0)");
    }
    return S_OK;
}

// Hook H1: TacticalClass::Render (0x006D3D10, sz=6, bytes: 81 EC F4 00 00 00)
// Skips 2D battlefield rendering when Headless=1.
DEFINE_HOOK(0x006D3D10, Bench_H1_Tactical_Render, 0x6) {
    ++g_bench.H1Calls;
    if (g_bench.Cfg.Headless && g_bench.Started) {
        R->EAX(0);
        return 0x006D4B48; // ret 0xC (three stack arguments), before any pushes.
    }
    return 0;
}

// Hook H2: GScreenClass::DoBlit (0x004F4480, sz=8, bytes: 83 EC 08 A1 1C 73 88 00)
// Skips GDI screen blit in both MainLoop branches when Headless=1.
DEFINE_HOOK(0x004F4480, Bench_H2_GScreen_DoBlit, 0x8) {
    ++g_bench.H2Calls;
    if (g_bench.Cfg.Headless && g_bench.Started) {
        R->EAX(0);
        return 0x004F45A8; // ret (no stack arguments).
    }
    return 0;
}

// H3: skip only the local frame timer wait. Keep the native message pump.
DEFINE_HOOK(0x0055E2B4, Bench_H3_FrameSync_Unthrottle, 0x6) {
    ++g_bench.H3Calls;
    if (g_bench.Started && g_bench.Cfg.FastForward) {
        return 0x0055E33B;
    }
    return 0;
}

// Hook H4: FrameSync Entry (0x0055E160, sz=6, bytes: 8B 0D 48 73 88 00)
// Executes once per MainLoop iteration without colliding with SFC Hook A (0x0055DE3A).
DEFINE_HOOK(0x0055E160, Bench_H4_FrameSync_Tick, 0x6) {
    OnFrameSyncTick();
    return 0;
}

// H5: skirmish regenerates the seed from the clock even after reading spawn.ini.
// Set it before the original mov edx,[Game::Seed] and both RNG constructors.
DEFINE_HOOK(0x0052FDF9, Bench_H5_LocalSeed, 0x6) {
    if (g_bench.Enabled && SessionClass::IsSingleplayer()) {
        Game::Seed = g_bench.Cfg.Seed;
        LogLine("[SEED] GameMode=%d seed=%d", static_cast<int>(SessionClass::Instance.GameMode), Game::Seed);
    }
    return 0;
}
