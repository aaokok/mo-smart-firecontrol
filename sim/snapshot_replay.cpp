#include "snapshot_replay.h"

#include "offline_ares_stub.h"

#include "control/fire_control_state.h"
#include "solver/damage_matrix_cache.h"
#include "solver/decision_snapshot.h"
#include "solver/solver_context.h"
#include "solver/solver_pipeline.h"
#include "solver/target_scoring.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace sfc::sim {
namespace {

FILE* OpenUtf8Read(const char* path) noexcept {
    if (!path || !path[0]) return nullptr;
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, nullptr, 0);
    if (wlen > 0) {
        std::vector<wchar_t> wbuf(static_cast<size_t>(wlen));
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wbuf.data(), wlen);
        FILE* f = _wfopen(wbuf.data(), L"rb");
        if (f) return f;
    }
#endif
    return std::fopen(path, "rb");
}

// ============================================================================
// Lightweight Zero-Exception Recursive-Descent JSON Value Parser
// ============================================================================
struct JsonVal {
    enum Type { Null, Bool, Number, String, Array, Object };
    Type Kind = Null;
    bool B = false;
    double Num = 0.0;
    std::string Str;
    std::vector<JsonVal> Arr;
    std::unordered_map<std::string, JsonVal> Obj;

    const JsonVal* Field(const char* k) const noexcept {
        if (Kind != Object) return nullptr;
        auto it = Obj.find(k);
        return (it != Obj.end()) ? &it->second : nullptr;
    }
    bool IntegerIn(const char* key, double low, double high) const noexcept {
        const auto* v = Field(key);
        return v && v->Kind == Number && v->Num >= low && v->Num <= high &&
               v->Num == std::trunc(v->Num);
    }
    int GetInt(const char* k, int def = 0) const noexcept {
        const JsonVal* v = Field(k);
        return (v && v->Kind == Number) ? static_cast<int>(std::llround(v->Num)) : def;
    }
    uint32_t GetU32(const char* k, uint32_t def = 0u) const noexcept {
        const JsonVal* v = Field(k);
        return (v && v->Kind == Number && v->Num >= 0.0) ? static_cast<uint32_t>(std::llround(v->Num)) : def;
    }
    double GetDouble(const char* k, double def = 0.0) const noexcept {
        const JsonVal* v = Field(k);
        return (v && v->Kind == Number) ? v->Num : def;
    }
    bool GetBoolInt(const char* k, bool def = false) const noexcept {
        const JsonVal* v = Field(k);
        if (!v) return def;
        if (v->Kind == Bool) return v->B;
        if (v->Kind == Number) return (std::fabs(v->Num) > 0.5);
        return def;
    }
    std::string GetStr(const char* k, const char* def = "") const {
        const JsonVal* v = Field(k);
        return (v && v->Kind == String) ? v->Str : std::string(def);
    }
};

struct JsonParser {
    const char* P = nullptr;
    const char* End = nullptr;

    void SkipWs() noexcept {
        while (P < End && (*P == ' ' || *P == '\t' || *P == '\r' || *P == '\n')) {
            ++P;
        }
    }

    bool ParseString(std::string& out) {
        SkipWs();
        if (P >= End || *P != '"') return false;
        ++P;
        out.clear();
        while (P < End && *P != '"') {
            if (*P == '\\' && (P + 1) < End) {
                ++P;
                switch (*P) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                default:   out.push_back(*P); break;
                }
            } else {
                out.push_back(*P);
            }
            ++P;
        }
        if (P >= End || *P != '"') return false;
        ++P;
        return true;
    }

    bool ParseValue(JsonVal& out, int depth = 0) {
        if (depth > 16) return false;
        SkipWs();
        if (P >= End) return false;
        const char c = *P;
        if (c == '{') {
            ++P;
            out.Kind = JsonVal::Object;
            SkipWs();
            if (P < End && *P == '}') {
                ++P;
                return true;
            }
            while (P < End) {
                std::string key;
                if (!ParseString(key)) return false;
                SkipWs();
                if (P >= End || *P != ':') return false;
                ++P;
                JsonVal val;
                if (!ParseValue(val, depth + 1)) return false;
                if (!out.Obj.emplace(std::move(key), std::move(val)).second) return false;
                SkipWs();
                if (P < End && *P == ',') {
                    ++P;
                    continue;
                }
                if (P < End && *P == '}') {
                    ++P;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == '[') {
            ++P;
            out.Kind = JsonVal::Array;
            SkipWs();
            if (P < End && *P == ']') {
                ++P;
                return true;
            }
            while (P < End) {
                JsonVal elem;
                if (!ParseValue(elem, depth + 1)) return false;
                out.Arr.push_back(std::move(elem));
                SkipWs();
                if (P < End && *P == ',') {
                    ++P;
                    continue;
                }
                if (P < End && *P == ']') {
                    ++P;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == '"') {
            out.Kind = JsonVal::String;
            return ParseString(out.Str);
        }
        if (c == 't' && (End - P) >= 4 && std::memcmp(P, "true", 4) == 0) {
            P += 4;
            out.Kind = JsonVal::Bool;
            out.B = true;
            return true;
        }
        if (c == 'f' && (End - P) >= 5 && std::memcmp(P, "false", 5) == 0) {
            P += 5;
            out.Kind = JsonVal::Bool;
            out.B = false;
            return true;
        }
        if (c == 'n' && (End - P) >= 4 && std::memcmp(P, "null", 4) == 0) {
            P += 4;
            out.Kind = JsonVal::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            char* endp = nullptr;
            out.Kind = JsonVal::Number;
            out.Num = std::strtod(P, &endp);
            if (endp == P || !std::isfinite(out.Num)) return false;
            P = endp;
            return true;
        }
        return false;
    }
};

// Validate references as JSON numbers before GetInt/llround and any narrowing.
// In particular, neither 65535 nor a fractional value is a valid -1 sentinel.
const char* ValidateSnapshot(const JsonVal& root) {
    if (!root.IntegerIn("version", 1, 6) || !root.IntegerIn("frame", 0, INT32_MAX) ||
        !root.IntegerIn("max_orders", 0, solver_cfg::kMaxFriends)) return "header";
    const bool v2 = root.GetInt("version") >= 2;
    if (v2 && (!root.IntegerIn("dry_run", 1, 1) || !root.IntegerIn("truncated", 0, 0) ||
               !root.IntegerIn("stagger_seed", 0, UINT32_MAX) ||
               !root.IntegerIn("live_mode", -1, 2) || !root.IntegerIn("solve_mode", -1, 2)))
        return "incomplete dry run";

    auto array = [](const JsonVal& obj, const char* key, size_t limit) -> const JsonVal* {
        const auto* v = obj.Field(key);
        return v && v->Kind == JsonVal::Array && v->Arr.size() <= limit ? v : nullptr;
    };
    const auto* enemies = array(root, "enemies", solver_cfg::kMaxEnemies);
    const auto* allies = array(root, "allies", solver_cfg::kMaxAllies);
    const auto* friends = array(root, "friends", solver_cfg::kMaxFriends);
    const auto* probes = array(root, "probes", SnapshotBuffer::kMaxProbes);
    const auto* decisions = array(root, "decisions", solver_cfg::kMaxFriends);
    const auto* warheads = array(root, "warheads", SnapshotBuffer::kMaxWarheads);
    const auto* verses = array(root, "verses", SnapshotBuffer::kMaxVerses);
    const auto* params = root.Field("range_params");
    if (!enemies || !allies || !friends || !probes || !decisions || !warheads || !verses || !params)
        return "array type, capacity or missing section";
    const int nf = static_cast<int>(friends->Arr.size());
    const int ne = static_cast<int>(enemies->Arr.size());
    const int na = static_cast<int>(allies->Arr.size());
    if (decisions->Arr.size() != friends->Arr.size()) return "decision count";
    for (const char* key : {"elev_direct", "elev_arcing"}) {
        const auto* lut = array(*params, key, solver_cfg::kElevLutSize);
        if (!lut || (lut->Arr.size() != solver_cfg::kElevLutSize &&
                     (v2 || lut->Arr.size() != 8))) return "elevation table length";
        for (const auto& v : lut->Arr) {
            if (v.Kind != JsonVal::Number || v.Num < INT32_MIN || v.Num > INT32_MAX ||
                v.Num != std::trunc(v.Num)) return "elevation table entry";
        }
    }
    const int nw = static_cast<int>(warheads->Arr.size());
    for (int i = 0; i < nw; ++i) {
        if (!warheads->Arr[i].IntegerIn("id", i + 1, i + 1)) return "warhead id";
    }
    const bool perShot = root.GetInt("version") >= 3;
    if (perShot && !params->IntegerIn("max_damage", 1, INT32_MAX)) return "maximum damage";
    auto validDefense = [&root](const JsonVal& v) {
        if (root.GetInt("version") >= 4 && !v.IntegerIn("aircraft", 0, 1)) return false;
        if (root.GetInt("version") >= 5 && (!v.IntegerIn("damage_kind", 0, 4) ||
            !v.IntegerIn("current_hp", 0, INT32_MAX) || !v.IntegerIn("strength", 0, INT32_MAX) ||
            !v.IntegerIn("blast_height", INT32_MIN, INT32_MAX) || !v.IntegerIn("house", -1, 31) ||
            !v.IntegerIn("air", 0, 1))) return false;
        return v.GetDouble("armor_base") > 0 && v.GetDouble("stronger") > 0 &&
               v.IntegerIn("immunity", 0, UINT16_MAX) && v.IntegerIn("type_immune", 0, UINT32_MAX);
    };
    if (!params->IntegerIn("rad_wh_id", 0, nw)) return "radiation warhead";
    for (const auto& v : verses->Arr) {
        if (!v.IntegerIn("wh", 1, nw) || !v.IntegerIn("arm", 0, kOfflineMaxArmors - 1))
            return "verses reference";
    }
    std::unordered_set<uint32_t> uids;
    for (int i = 0; i < ne; ++i) {
        const auto& e = enemies->Arr[i];
        if (perShot && !validDefense(e)) return "enemy defense";
        if (!e.IntegerIn("idx", i, i) || !e.IntegerIn("uid", 1, UINT32_MAX) ||
            !uids.insert(e.GetU32("uid")).second || !e.IntegerIn("arm", 0, kOfflineMaxArmors - 1) ||
            !e.IntegerIn("master", -1, ne - 1) || !e.IntegerIn("carrier", -1, ne - 1))
            return "enemy identity or reference";
    }
    for (int i = 0; i < na; ++i) {
        const auto& a = allies->Arr[i];
        if (perShot && !validDefense(a)) return "ally defense";
        if (!a.IntegerIn("idx", i, i) || !a.IntegerIn("arm", 0, kOfflineMaxArmors - 1))
            return "ally identity or armor";
    }
    uids.clear();
    bool seen[solver_cfg::kMaxFriends]{};
    int weaponCounts[solver_cfg::kMaxFriends]{};
    for (int i = 0; i < nf; ++i) {
        const auto& f = friends->Arr[i];
        if (!f.IntegerIn("idx", i, i) || !f.IntegerIn("uid", 1, UINT32_MAX) ||
            !uids.insert(f.GetU32("uid")).second || !f.IntegerIn("ally_idx", -1, na - 1))
            return "friend identity or ally_idx";
        for (const char* key : {"cur_e", "los0", "los1"}) {
            if (!f.IntegerIn(key, -1, ne - 1)) return key;
        }
        const auto* weapons = array(f, "weapons", 2);
        if (!weapons || weapons->Arr.empty()) return "weapon count";
        weaponCounts[i] = static_cast<int>(weapons->Arr.size());
        for (const auto& w : weapons->Arr) {
            if (root.GetInt("version") >= 5) {
                for (const char* key : {"air_threshold", "rel_b", "rel_a", "rel_i", "rel_v", "rel_t"})
                    if (!w.IntegerIn(key, INT32_MIN, INT32_MAX)) return "warhead effects";
                if (!w.IntegerIn("source_house", -1, 31) || !w.IntegerIn("allies_mask", 0, UINT32_MAX) ||
                    !w.IntegerIn("retarget_self", 0, 1) || !w.IntegerIn("aff_enemy", 0, 1) ||
                    !w.IntegerIn("aff_owner", -1, 1) || !w.IntegerIn("relative", 0, 1)) return "warhead flags";
            }
            if (root.GetInt("version") >= 4 && (!w.IntegerIn("burst_index", 0, INT32_MAX) ||
                !w.IntegerIn("cluster", 0, INT32_MAX) || !w.IntegerIn("child_aa", 0, 1) ||
                !w.IntegerIn("profile_fallback", 0, 1) || !w.Field("keep") || w.Field("keep")->Kind != JsonVal::Number ||
                !w.Field("health_factor") || w.Field("health_factor")->Kind != JsonVal::Number ||
                !std::isfinite(w.GetDouble("health_factor")) ||
                (root.GetInt("version") < 6 && (w.GetDouble("health_factor") < 0 || w.GetDouble("health_factor") > 1)) ||
                w.GetDouble("keep") < 0 || w.GetDouble("keep") > 1)) return "volley forecast";
            if (perShot && (!w.IntegerIn("rounds", 0, INT32_MAX) ||
                !w.IntegerIn("hit_flags", 0, UINT16_MAX) || !w.IntegerIn("source_type", 0, UINT32_MAX) ||
                !w.Field("prone") || w.Field("prone")->Kind != JsonVal::Number)) return "weapon impact";
            if (!w.IntegerIn("wh", 1, nw) || !w.IntegerIn("slot", 0, INT8_MAX))
                return "weapon reference";
        }
    }
    std::unordered_set<int> pairs;
    for (const auto& p : probes->Arr) {
        if (!p.IntegerIn("fi", 0, nf - 1) || !p.IntegerIn("ei", 0, ne - 1) ||
            !pairs.insert(p.GetInt("fi") * ne + p.GetInt("ei")).second ||
            !p.IntegerIn("slot", v2 ? -2 : -1, INT8_MAX) || !p.IntegerIn("fe", v2 ? -2 : -1, 11) ||
            !p.IntegerIn("sg", -1, 1) || !p.IntegerIn("close", -1, 1)) return "probe";
    }
    for (const auto& d : decisions->Arr) {
        if (!d.IntegerIn("fi", 0, nf - 1) || !d.IntegerIn("act", 0, 2)) return "decision";
        const int fi = d.GetInt("fi");
        const bool assign = d.GetInt("act") == 1;
        if (seen[fi] || !d.IntegerIn("ei", assign ? 0 : -1, assign ? ne - 1 : -1) ||
            !d.IntegerIn("wi", assign ? 0 : -1, assign ? weaponCounts[fi] - 1 : -1))
            return "duplicate decision or invalid decision reference";
        seen[fi] = true;
    }
    return nullptr;
}

struct ReplayEngineOps {
    const SolverContext* Ctx = nullptr;
    const SnapshotProbeEntry* Probes = nullptr;
    int ProbeCount = 0;
    TargetChoiceResult* Choices = nullptr;

    void RecordChoice(int16_t fi, const TargetChoiceResult& choice) const noexcept {
        if (Choices) Choices[fi] = choice;
    }

    mutable int UnprobedFallbacks = 0;
    SnapshotDecisionEntry ReplayDecisions[solver_cfg::kMaxFriends]{};

    const SnapshotProbeEntry* FindProbe(int16_t fi, int16_t ei) const noexcept {
        for (int i = 0; i < ProbeCount; ++i) {
            if (Probes[i].FriendIdx == fi && Probes[i].EnemyIdx == ei) {
                return &Probes[i];
            }
        }
        return nullptr;
    }

    int16_t FriendIdx(const FriendSnap& f) const noexcept {
        return SnapshotBuffer::FindFriendIdxByUid(*Ctx, f.UniqueId);
    }
    int16_t EnemyIdx(const EnemySnap& e) const noexcept {
        return SnapshotBuffer::FindEnemyIdxByUid(*Ctx, e.UniqueId);
    }

    int SelectWeapon(const FriendSnap& f, const EnemySnap& e) const noexcept {
        const int16_t fi = FriendIdx(f);
        const int16_t ei = EnemyIdx(e);
        if (const auto* p = FindProbe(fi, ei)) {
            if (p->NativeSlot >= -1) return static_cast<int>(p->NativeSlot);
        }
        ++UnprobedFallbacks;
        if (f.WeaponCount <= 1) return (f.WeaponCount == 1) ? static_cast<int>(f.Weapons[0].SlotIdx) : 0;
        CachedVerses cv{};
        bool haveCv = false;
        const int8_t wi = PredictDualWeaponIndex(f, e, cv, haveCv);
        return (wi >= 0) ? static_cast<int>(f.Weapons[wi].SlotIdx) : static_cast<int>(f.Weapons[0].SlotIdx);
    }

    FireError GetFireError(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        const int16_t fi = FriendIdx(f);
        const int16_t ei = EnemyIdx(e);
        if (const auto* p = FindProbe(fi, ei)) {
            if (p->FireErr >= -1) return static_cast<FireError>(p->FireErr);
        }
        ++UnprobedFallbacks;
        if (f.RearmLeft > 0) return FireError::REARM;
        const int8_t wi = ResolveNativeWeaponIndex(f, nativeSlot);
        if (wi < 0) return FireError::ILLEGAL;
        return IsCloseEnough(f, e, nativeSlot) ? FireError::OK : FireError::RANGE;
    }

    bool IsCloseEnough(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        const int16_t fi = FriendIdx(f);
        const int16_t ei = EnemyIdx(e);
        if (const auto* p = FindProbe(fi, ei)) {
            if (p->CloseEnough >= 0) return (p->CloseEnough != 0);
        }
        ++UnprobedFallbacks;
        const int8_t wi = ResolveNativeWeaponIndex(f, nativeSlot);
        if (wi < 0) return false;
        const int64_t dx = static_cast<int64_t>(e.Coord.X) - static_cast<int64_t>(f.Coord.X);
        const int64_t dy = static_cast<int64_t>(e.Coord.Y) - static_cast<int64_t>(f.Coord.Y);
        const int64_t distSq = dx * dx + dy * dy;
        const ResolvedWeapon& w = f.Weapons[wi];
        return (distSq >= w.MinRangeSq && distSq <= w.EffMaxRangeSq);
    }

    bool VerifySpecialGate(const FriendSnap& f, const EnemySnap& e) const noexcept {
        const int16_t fi = FriendIdx(f);
        const int16_t ei = EnemyIdx(e);
        if (const auto* p = FindProbe(fi, ei)) {
            if (p->SpecialGate >= 0) return (p->SpecialGate != 0);
        }
        ++UnprobedFallbacks;
        if (f.ActiveChannel == ChannelBits::MindControl) return e.IsMindControllable;
        if (f.ActiveChannel == ChannelBits::Temporal) return e.IsWarpable;
        return true;
    }

    bool AssignTarget(const FriendSnap& f, const EnemySnap& /*e*/, int enemyIdx, int8_t weaponIdx) const noexcept {
        const int16_t fi = FriendIdx(f);
        if (fi >= 0 && fi < solver_cfg::kMaxFriends) {
            auto* self = const_cast<ReplayEngineOps*>(this);
            self->ReplayDecisions[fi].Action = 1;
            self->ReplayDecisions[fi].EnemyIdx = static_cast<int16_t>(enemyIdx);
            self->ReplayDecisions[fi].WeaponIdx = weaponIdx;
        }
        return true;
    }

    void CeaseFire(const FriendSnap& f) const noexcept {
        const int16_t fi = FriendIdx(f);
        if (fi >= 0 && fi < solver_cfg::kMaxFriends) {
            auto* self = const_cast<ReplayEngineOps*>(this);
            self->ReplayDecisions[fi].Action = 2;
            self->ReplayDecisions[fi].EnemyIdx = -1;
            self->ReplayDecisions[fi].WeaponIdx = -1;
        }
    }
};

const char* ActionLabel(int8_t act) noexcept {
    switch (act) {
    case 1: return "Assign";
    case 2: return "Cease";
    default: return "Keep";
    }
}

SolverContext g_replayCtx{};
SnapshotBuffer g_selfTestBuf{};
SolverContext g_selfTestCtx{};

} // namespace

ReplaySummary ReplayDecisionSnapshot(
    const char* snapshotPath,
    RulesMoDb* optionalRulesDb,
    int explainFriendIdx,
    bool quiet) noexcept {
    ReplaySummary sum{};

    FILE* fp = OpenUtf8Read(snapshotPath);
    if (!fp) {
        if (!quiet) std::printf("[REPLAY][ERROR] Cannot open snapshot '%s'\n", snapshotPath ? snapshotPath : "(null)");
        return sum;
    }
    std::fseek(fp, 0, SEEK_END);
    const long fsize = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (fsize <= 0 || fsize > 32 * 1024 * 1024) {
        std::fclose(fp);
        if (!quiet) std::printf("[REPLAY][ERROR] Invalid snapshot file size (%ld bytes)\n", fsize);
        return sum;
    }
    std::string raw(static_cast<size_t>(fsize), '\0');
    const size_t nread = std::fread(raw.data(), 1, static_cast<size_t>(fsize), fp);
    std::fclose(fp);
    raw.resize(nread);

    JsonVal root;
    JsonParser parser{ raw.data(), raw.data() + raw.size() };
    const bool parsed = parser.ParseValue(root);
    parser.SkipWs();
    if (nread != static_cast<size_t>(fsize) || !parsed || parser.P != parser.End ||
        root.Kind != JsonVal::Object) {
        if (!quiet) std::printf("[REPLAY][ERROR] Failed to parse JSON snapshot '%s'\n", snapshotPath);
        return sum;
    }
    if (const char* reason = ValidateSnapshot(root)) {
        if (!quiet) std::printf("[REPLAY][ERROR] Invalid snapshot: %s\n", reason);
        return sum;
    }
    auto defense = [&root](const JsonVal& v) {
        hit::Target t{};
        if (root.GetInt("version") >= 5) {
            t.Kind = static_cast<hit::Category>(v.GetInt("damage_kind"));
            t.HP = v.GetInt("current_hp");
            t.Strength = v.GetInt("strength");
            t.Airborne = v.GetBoolInt("air");
            t.Height = v.GetInt("blast_height");
            t.House = v.GetInt("house");
        }
        t.Armor = v.GetDouble("armor_base", 1.0);
        t.Stronger = v.GetDouble("stronger", 1.0);
        t.Flags = static_cast<uint16_t>(v.GetInt("immunity"));
        t.ImmuneSourceType = v.GetU32("type_immune");
        return t;
    };
    const int ver = root.GetInt("version");
    const uint32_t staggerSeed = ver >= 2 ? root.GetU32("stagger_seed") : UINT32_MAX;

    const int frame = root.GetInt("frame", 0);
    const int maxOrders = root.GetInt("max_orders", 64);
    const std::string trigger = root.GetStr("trigger", "?");
    const std::string rulesLabel = root.GetStr("rules_label", "?");

    g_replayCtx.ResetAll();
    g_replayCtx.RangeParams.LegacyForecast = ver < 4;
    g_replayCtx.MaxBuildingRangeBonus = root.GetInt("max_bldg_range_bonus", 0);
    g_replayCtx.LowestGroundZ = root.GetInt("lowest_ground_z", 0);

    if (const JsonVal* rp = root.Field("range_params")) {
        auto& dst = g_replayCtx.RangeParams;
        dst.ElevationIncrement = rp->GetInt("elev_inc", 1);
        dst.ElevationIncrementBonus = rp->GetDouble("elev_bonus", 0.0);
        dst.ElevationBonusCap = rp->GetDouble("elev_cap", 0.0);
        dst.MaxElevBonusLeptons = rp->GetInt("max_elev_bonus", 0);
        dst.BunkerRangeBonusLeptons = rp->GetInt("bunker_bonus", 512);
        dst.OpenToppedRangeBonusLeptons = rp->GetInt("open_topped_bonus", 0);
        dst.OpenToppedDamageMult = static_cast<float>(rp->GetDouble("open_topped_mult", 1.0));
        dst.OverloadSafeCount = rp->GetInt("overload_safe", 3);
        dst.BallisticScatterLeptons = rp->GetInt("b_scat", 256);
        const uint32_t radWhId = rp->GetU32("rad_wh_id", 0u);
        dst.RadSiteWarhead = (radWhId > 0u) ? MakeWarheadHandle(radWhId) : nullptr;
        dst.MaxDamage = rp->GetInt("max_damage", 1000);
        dst.RadLevelFactor = rp->GetDouble("rad_factor", 0.2);
        if (const JsonVal* ed = rp->Field("elev_direct"); ed && ed->Kind == JsonVal::Array) {
            for (int i = 0; i < solver_cfg::kElevLutSize && i < static_cast<int>(ed->Arr.size()); ++i) {
                dst.ElevBonusDirect[i] = static_cast<int32_t>(std::llround(ed->Arr[i].Num));
            }
        }
        if (const JsonVal* ea = rp->Field("elev_arcing"); ea && ea->Kind == JsonVal::Array) {
            for (int i = 0; i < solver_cfg::kElevLutSize && i < static_cast<int>(ea->Arr.size()); ++i) {
                dst.ElevBonusArcing[i] = static_cast<int32_t>(std::llround(ea->Arr[i].Num));
            }
        }
    }

    // Load warhead names
    std::unordered_map<uint32_t, std::string> whNames;
    if (const JsonVal* whArr = root.Field("warheads"); whArr && whArr->Kind == JsonVal::Array) {
        for (const auto& wv : whArr->Arr) {
            whNames[wv.GetU32("id", 0u)] = wv.GetStr("name", "WH");
        }
    }

    // Optional live-Ares vs rulesmo.ini.orig Verses cross-check BEFORE overwriting offline stub
    if (optionalRulesDb && optionalRulesDb->IsLoaded()) {
        optionalRulesDb->ApplyToOfflineStub();
        if (const JsonVal* vArr = root.Field("verses"); vArr && vArr->Kind == JsonVal::Array) {
            int printedMismatches = 0;
            std::unordered_set<uint32_t> missingWarheads;
            for (const auto& vv : vArr->Arr) {
                const uint32_t snapWhId = vv.GetU32("wh", 0u);
                const uint32_t armIdx = vv.GetU32("arm", 0u);
                auto it = whNames.find(snapWhId);
                // ValidateSnapshot checked all warhead references before loading.
                const uint32_t iniWhId = optionalRulesDb->FindWarheadId(it->second.c_str());
                if (iniWhId == 0u) {
                    ++sum.RulesCalibMissing;
                    if (!quiet && missingWarheads.insert(snapWhId).second) {
                        std::printf("  [CALIB-MISSING] WH=%s\n", it->second.c_str());
                    }
                    continue;
                }
                ++sum.RulesCalibChecked;
                const CachedVerses iniCv = DamageMatrixCache::Query(MakeWarheadHandle(iniWhId), armIdx);
                const double liveV = vv.GetDouble("v", 0.0);
                const bool livePA = vv.GetBoolInt("pa", false);
                // Preserve the historical calibration tolerance but expose
                // differences that can change an individual integer hit.
                if (iniCv.Valid && iniCv.Verses == liveV) ++sum.ExactVerses;
                if (iniCv.Valid && std::fabs(iniCv.Verses - liveV) < 0.015f && iniCv.PassiveAcquire == livePA) {
                    ++sum.RulesCalibMatched;
                } else if (!quiet && printedMismatches < 8) {
                    ++printedMismatches;
                    std::printf("  [CALIB-DIFF] WH=%s Arm=%u | Live(V=%.3f PA=%d) vs INI(V=%.3f PA=%d)\n",
                                it->second.c_str(), armIdx,
                                static_cast<double>(liveV), livePA ? 1 : 0,
                                static_cast<double>(iniCv.Verses), iniCv.PassiveAcquire ? 1 : 0);
                }
            }
        }
    }

    // Populate offline Ares stub with the snapshot's exact Verses table
    ResetOfflineVersesTable();
    DamageMatrixCache::Reset();
    if (const JsonVal* vArr = root.Field("verses"); vArr && vArr->Kind == JsonVal::Array) {
        for (const auto& vv : vArr->Arr) {
            if (vv.GetBoolInt("fallback", false)) ++sum.FallbackVerses;
            SetOfflineVerses(
                vv.GetU32("wh", 0u),
                vv.GetU32("arm", 0u),
                vv.GetDouble("v", 0.0),
                vv.GetBoolInt("pa", false),
                vv.GetBoolInt("ff", false),
                vv.GetBoolInt("ret", false));
        }
    }

    // Load enemies
    std::vector<std::string> enemyNames;
    if (const JsonVal* eArr = root.Field("enemies"); eArr && eArr->Kind == JsonVal::Array) {
        for (const auto& ev : eArr->Arr) {
            if (g_replayCtx.EnemyCount >= solver_cfg::kMaxEnemies) break;
            const int idx = g_replayCtx.EnemyCount++;
            EnemySnap& e = g_replayCtx.Enemies[idx];
            e = EnemySnap{};
            e.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x10000u + static_cast<uint32_t>(idx) * 16u));
            e.UniqueId = ev.GetU32("uid", static_cast<uint32_t>(1000 + idx));
            e.Coord = CoordStruct{ ev.GetInt("x"), ev.GetInt("y"), ev.GetInt("z") };
            e.ArmorIdx = ev.GetU32("arm", 0u);
            e.CellLevel = static_cast<int8_t>(ev.GetInt("lvl", 0));
            e.Defense = defense(ev);
            e.EffectiveArmorMult = ev.GetDouble("arm_m", 1.0);
            e.RealRawHp = ev.GetDouble("hp", 1.0);
            e.IncomingRawDmg = ev.GetDouble("inc", 0.0);
            e.BaseCost = ev.GetDouble("cost", 200.0);
            e.LiveThreat = ev.GetDouble("threat", 0.0);
            e.BuildingRangeBonusLeptons = ev.GetInt("bldg_rng", 0);
            e.WarpRemaining = ev.GetInt("warp", 100);
            e.HealthRatio = static_cast<float>(ev.GetDouble("hpr", 1.0));
            e.MasterIdx = static_cast<int16_t>(ev.GetInt("master", -1));
            e.CarrierIdx = static_cast<int16_t>(ev.GetInt("carrier", -1));
            e.ControlStatusMask = static_cast<uint8_t>(ev.GetU32("ctrl", 0u));
            e.IsAircraft = ev.GetBoolInt("aircraft", false);
            e.IsInAir = ev.GetBoolInt("air", false);
            e.IsOnWater = ev.GetBoolInt("water", false);
            e.IsBuilding = ev.GetBoolInt("bldg", false);
            e.IsHostage = ev.GetBoolInt("host", false);
            e.IsArmed = ev.GetBoolInt("armed", false);
            e.IsSuicide = ev.GetBoolInt("sui", false);
            e.IsMissileSpawn = ev.GetBoolInt("msl", false);
            e.IsOrganic = ev.GetBoolInt("org", false);
            e.IsUnnatural = ev.GetBoolInt("unnat", false);
            e.IsUnderwater = ev.GetBoolInt("uw", false);
            e.IsHover = ev.GetBoolInt("hov", false);
            e.IsMindControllable = ev.GetBoolInt("mc", false);
            e.IsWarpable = ev.GetBoolInt("warpable", false);
            e.IsBeingWarped = ev.GetBoolInt("warping", false);
            g_replayCtx.EnemyGrid.Insert(static_cast<int16_t>(idx), e.Coord.X, e.Coord.Y);
            enemyNames.push_back(ev.GetStr("name", "ENEMY"));
        }
    }

    // Load allies
    if (const JsonVal* aArr = root.Field("allies"); aArr && aArr->Kind == JsonVal::Array) {
        for (const auto& av : aArr->Arr) {
            if (g_replayCtx.AllyCount >= solver_cfg::kMaxAllies) break;
            const int idx = g_replayCtx.AllyCount++;
            AllySnap& a = g_replayCtx.Allies[idx];
            a = AllySnap{};
            a.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x20000u + static_cast<uint32_t>(idx) * 16u));
            a.Coord = CoordStruct{ av.GetInt("x"), av.GetInt("y"), av.GetInt("z") };
            a.ArmorIdx = av.GetU32("arm", 0u);
            a.Defense = defense(av);
            a.RealRawHp = av.GetDouble("hp", 1.0);
            a.MaxRawHp = av.GetDouble("max_hp", 1.0);
            a.TargetValue = av.GetDouble("val", 10.0);
            a.IsAircraft = av.GetBoolInt("aircraft", false);
            a.IsInAir = av.GetBoolInt("air", false);
            a.IsArmedPlayerUnit = av.GetBoolInt("armed", false);
            g_replayCtx.AllyGrid.Insert(static_cast<int16_t>(idx), a.Coord.X, a.Coord.Y);
        }
    }

    // Reset auto-retarget cooldown table and load friends
    FireControlState::ResetMatch();
    std::vector<std::string> friendNames;
    if (const JsonVal* fArr = root.Field("friends"); fArr && fArr->Kind == JsonVal::Array) {
        for (const auto& fv : fArr->Arr) {
            if (g_replayCtx.FriendCount >= solver_cfg::kMaxFriends) break;
            const int idx = g_replayCtx.FriendCount++;
            FriendSnap& f = g_replayCtx.Friends[idx];
            f = FriendSnap{};
            const int allyIdx = fv.GetInt("ally_idx", -1);
            f.Ptr = (allyIdx >= 0 && allyIdx < g_replayCtx.AllyCount)
                ? g_replayCtx.Allies[allyIdx].Ptr
                : reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x60000u + static_cast<uint32_t>(idx) * 16u));
            f.UniqueId = fv.GetU32("uid", static_cast<uint32_t>(2000 + idx));
            f.Coord = CoordStruct{ fv.GetInt("x"), fv.GetInt("y"), fv.GetInt("z") };
            f.FacingRaw = static_cast<uint16_t>(fv.GetU32("face", 0u));
            f.CellLevel = static_cast<int8_t>(fv.GetInt("lvl", 0));
            f.CurEnemyIdx = static_cast<int16_t>(fv.GetInt("cur_e", -1));
            f.RearmLeft = static_cast<int16_t>(fv.GetInt("rearm", 0));
            f.LosBlockedEnemyIdx[0] = static_cast<int16_t>(fv.GetInt("los0", -1));
            f.LosBlockedEnemyIdx[1] = static_cast<int16_t>(fv.GetInt("los1", -1));
            f.MaxQueryRadius = fv.GetInt("max_q", 0);
            f.AirRangeBonus = fv.GetInt("air_rng", 0);
            f.ExtraRangeBonusLeptons = fv.GetInt("ext_rng", 0);
            f.PeakShotDmg = fv.GetDouble("peak", 0.0);
            f.EffFirepowerMult = fv.GetDouble("fp", 1.0);
            f.ActiveChannel = static_cast<uint8_t>(fv.GetU32("ch", 0u));
            f.NavalTargeting = static_cast<uint8_t>(fv.GetU32("nav", 0u));
            f.ProfileControlMask = static_cast<uint8_t>(fv.GetU32("pctrl", 0u));
            f.CurControlNodes = static_cast<int16_t>(fv.GetInt("cur_mc", 0));
            f.MaxControlNodes = static_cast<int16_t>(fv.GetInt("max_mc", 0));
            f.SelfHealthRatio = static_cast<float>(fv.GetDouble("self_hpr", 1.0));
            f.InfiniteMindControl = fv.GetBoolInt("inf_mc", false);
            f.IsTurretlessSlowTurn = fv.GetBoolInt("slow", false);
            f.HasEmpEffect = fv.GetBoolInt("emp", false);
            f.DamageSelf = fv.GetBoolInt("dself", false);
            f.UsesPassengerWeapon = fv.GetBoolInt("pass", false);
            f.HasCurrentTarget = fv.GetBoolInt("hastgt", false);
            f.IsInAir = fv.GetBoolInt("air", false);
            f.IsMoving = fv.GetBoolInt("mov", false);
            f.HasTurret = fv.GetBoolInt("tur", true);
            f.IsGattling = fv.GetBoolInt("gat", false);
            f.PreferSecondaryOnGround = fv.GetBoolInt("psec", false);
            f.IsOverpoweredBuilding = fv.GetBoolInt("ovp", false);
            f.IsReadySoon = fv.GetBoolInt("rdy", true);
            f.HasAoeWeapon = fv.GetBoolInt("aoe", false);
            f.NeedsObstacleFallback = fv.GetBoolInt("obs", false);
            f.HardLocked = fv.GetBoolInt("lock", false);
            f.CurTargetInvuln = fv.GetBoolInt("invuln", false);
            f.CurTargetLosBlocked = fv.GetBoolInt("cur_blk", false);
            f.IsInfantryFiring = fv.GetBoolInt("inff", false);

            if (fv.GetBoolInt("cd", false)) {
                FireControlState::RecordAutoRetarget(f.UniqueId, frame - 1);
            }

            if (const JsonVal* wArr = fv.Field("weapons"); wArr && wArr->Kind == JsonVal::Array) {
                for (const auto& wv : wArr->Arr) {
                    if (f.WeaponCount >= 2) break;
                    ResolvedWeapon& w = f.Weapons[f.WeaponCount++];
                    w = ResolvedWeapon{};
                    const uint32_t whId = wv.GetU32("wh", 0u);
                    w.Warhead = (whId > 0u) ? MakeWarheadHandle(whId) : nullptr;
                    w.MinRange = wv.GetInt("min_r", 0);
                    w.EffMaxRange = wv.GetInt("max_r", 0);
                    w.MinRangeSq = static_cast<int64_t>(w.MinRange) * w.MinRange;
                    w.EffMaxRangeSq = static_cast<int64_t>(w.EffMaxRange) * w.EffMaxRange;
                    w.SplashRadiusLeptons = wv.GetInt("spl", 0);
                    w.SplashRadiusSq = static_cast<int64_t>(w.SplashRadiusLeptons) * w.SplashRadiusLeptons;
                    w.RadLevel = wv.GetInt("rad", 0);
                    w.PercentAtMax = static_cast<float>(wv.GetDouble("pmax", 1.0));
                    if (ver >= 4) {
                        w.TemporalHealthFactor = wv.GetDouble("health_factor");
                        w.BurstIndex = wv.GetInt("burst_index");
                        w.Split = {wv.GetInt("cluster"), wv.GetDouble("keep"),
                                   wv.GetBoolInt("child_aa"), wv.GetBoolInt("profile_fallback")};
                    }
                    if (ver >= 5) {
                        w.Source = f.Ptr;
                        w.Split.RetargetSelf = wv.GetBoolInt("retarget_self");
                        w.Impact.SourceHouse = wv.GetInt("source_house");
                        w.Impact.Allies = wv.GetU32("allies_mask");
                        auto& ext = w.Impact.Ext;
                        ext.Owner = wv.GetInt("aff_owner");
                        ext.Enemies = wv.GetBoolInt("aff_enemy");
                        ext.AirThreshold = wv.GetInt("air_threshold");
                        ext.IsRelative = wv.GetBoolInt("relative");
                        int n = 0;
                        for (const char* key : {"rel_b", "rel_a", "rel_i", "rel_v", "rel_t"})
                            ext.Relative[n++] = wv.GetInt(key);
                    }
                    w.Rounds = wv.GetInt("rounds");
                    w.SourceType = wv.GetU32("source_type");
                    w.Impact.Flags = static_cast<uint16_t>(wv.GetInt("hit_flags", hit::Ordinary));
                    w.Impact.ProneDamage = wv.GetDouble("prone", 1.0);
                    w.BaseVolleyDmg = wv.GetDouble("dmg", 0.0);
                    w.EffROF = wv.GetDouble("rof", 30.0);
                    w.SlotIdx = static_cast<int8_t>(wv.GetInt("slot", 0));
                    w.ControlMask = static_cast<uint8_t>(wv.GetU32("ctrl", 0u));
                    w.CanAG = wv.GetBoolInt("ag", true);
                    w.WaterOnly = wv.GetBoolInt("water_only", false);
                    w.CanAA = wv.GetBoolInt("aa", false);
                    w.OmniFire = wv.GetBoolInt("omni", false);
                    w.AffectsAllies = wv.GetBoolInt("aff_a", false);
                    w.HasRadiation = wv.GetBoolInt("hrad", false);
                    w.IsAoe = wv.GetBoolInt("aoe", false);
                    w.IsLocomotor = wv.GetBoolInt("loco", false);
                    w.IsArcing = wv.GetBoolInt("arc", false);
                    w.IsInaccurate = wv.GetBoolInt("inacc", false);
                    w.FlakScatter = wv.GetBoolInt("flak", false);
                    w.SubjectToElevation = wv.GetBoolInt("elev", false);
                    w.SubjectToObstacles = wv.GetBoolInt("obs", false);
                    w.IsMindControl = wv.GetBoolInt("mc", false);
                    w.IsTemporal = wv.GetBoolInt("tmp", false);
                    w.IsControlOnly = wv.GetBoolInt("conly", false);
                }
            }
            g_replayCtx.FriendOrder[idx] = static_cast<int16_t>(idx);
            friendNames.push_back(fv.GetStr("name", "FRIEND"));
        }
    }

    // Load probes & baseline decisions
    std::vector<SnapshotProbeEntry> probes;
    if (const JsonVal* pArr = root.Field("probes"); pArr && pArr->Kind == JsonVal::Array) {
        for (const auto& pv : pArr->Arr) {
            SnapshotProbeEntry pe{};
            pe.FriendIdx = static_cast<int16_t>(pv.GetInt("fi", -1));
            pe.EnemyIdx = static_cast<int16_t>(pv.GetInt("ei", -1));
            pe.NativeSlot = static_cast<int8_t>(pv.GetInt("slot", -1));
            pe.FireErr = static_cast<int8_t>(pv.GetInt("fe", -1));
            pe.CloseEnough = static_cast<int8_t>(pv.GetInt("close", -1));
            pe.SpecialGate = static_cast<int8_t>(pv.GetInt("sg", -1));
            if (ver == 1) {
                // v1 used -1 both for missing queries and negative results.
                if (pe.NativeSlot == -1) pe.NativeSlot = -2;
                if (pe.FireErr == -1) pe.FireErr = -2;
            }
            probes.push_back(pe);
        }
    }

    std::vector<SnapshotDecisionEntry> liveDec(static_cast<size_t>(g_replayCtx.FriendCount));
    if (const JsonVal* dArr = root.Field("decisions"); dArr && dArr->Kind == JsonVal::Array) {
        for (const auto& dv : dArr->Arr) {
            const int fi = dv.GetInt("fi", -1);
            if (fi >= 0 && fi < g_replayCtx.FriendCount) {
                liveDec[static_cast<size_t>(fi)].Action = static_cast<int8_t>(dv.GetInt("act", 0));
                liveDec[static_cast<size_t>(fi)].EnemyIdx = static_cast<int16_t>(dv.GetInt("ei", -1));
                liveDec[static_cast<size_t>(fi)].WeaponIdx = static_cast<int8_t>(dv.GetInt("wi", -1));
            }
        }
    }

    // Execute shared production pipeline!
    RunEnemySemanticPreprocess(g_replayCtx);
    SortFriendShooters(g_replayCtx);

    ReplayEngineOps ops{};
    ops.Ctx = &g_replayCtx;
    ops.Probes = probes.empty() ? nullptr : probes.data();
    ops.ProbeCount = static_cast<int>(probes.size());
    std::vector<TargetChoiceResult> choices;
    if (!quiet && explainFriendIdx != -1) {
        choices.resize(g_replayCtx.FriendCount);
        ops.Choices = choices.data();
    }
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_replayCtx, frame, maxOrders, ops, tel, false, 0, staggerSeed);

    sum.Loaded = true;
    sum.Frame = frame;
    sum.Friends = g_replayCtx.FriendCount;
    sum.Enemies = g_replayCtx.EnemyCount;
    sum.UnprobedFallbacks = ops.UnprobedFallbacks;

    for (int i = 0; i < g_replayCtx.FriendCount; ++i) {
        const auto& ld = liveDec[static_cast<size_t>(i)];
        const auto& rd = ops.ReplayDecisions[i];
        const bool same = (ld.Action == rd.Action && ld.EnemyIdx == rd.EnemyIdx && ld.WeaponIdx == rd.WeaponIdx);
        if (same) ++sum.ExactMatches;
        else ++sum.DiffCount;
    }

    if (!quiet) {
        std::printf("========================================================================\n");
        std::printf(" [SNAPSHOT REPLAY] %s\n", snapshotPath);
        std::printf("   Schema=v%d | dry run | MaxOrders=%d | StaggerSeed=%u\n", ver, maxOrders, staggerSeed);
        std::printf("   Frame=%d | Trigger=%s | Rules=%s | Friends=%d Enemies=%d Allies=%d Probes=%zu\n",
                    frame, trigger.c_str(), rulesLabel.c_str(),
                    g_replayCtx.FriendCount, g_replayCtx.EnemyCount, g_replayCtx.AllyCount, probes.size());
        if (sum.RulesCalibChecked > 0 || sum.RulesCalibMissing > 0) {
            std::printf("   Rules Calibration (Live Ares vs rulesmo.ini): %d/%d matched | Missing=%d\n",
                        sum.RulesCalibMatched, sum.RulesCalibChecked, sum.RulesCalibMissing);
            if (ver >= 3)
                std::printf("   Exact Verses=%d/%d | Live fallback=%d\n",
                            sum.ExactVerses, sum.RulesCalibChecked, sum.FallbackVerses);
        }
        std::printf("   Decision Parity : %d/%d exact matches | Diffs=%d | UnprobedFallbacks=%d\n",
                    sum.ExactMatches, sum.Friends, sum.DiffCount, sum.UnprobedFallbacks);
        std::printf("   Replay Telemetry: Retargets=%d Cease=%u Special=%u LOS(chk=%u blk=%u skips=%u) BudgetHit=%d\n",
                    tel.Retargets, tel.CeaseFires, tel.SpecialOrders,
                    tel.LosChecks, tel.LosBlocked, tel.LosMemoSkips, tel.BudgetHit ? 1 : 0);
        std::printf("========================================================================\n");

        auto enemyName = [&](int idx) -> const char* {
            return (idx >= 0 && idx < static_cast<int>(enemyNames.size())) ? enemyNames[static_cast<size_t>(idx)].c_str() : "NONE";
        };

        if (sum.DiffCount > 0) {
            std::printf("  [DECISION DIFFS]\n");
            for (int i = 0; i < g_replayCtx.FriendCount; ++i) {
                const auto& ld = liveDec[static_cast<size_t>(i)];
                const auto& rd = ops.ReplayDecisions[i];
                if (ld.Action != rd.Action || ld.EnemyIdx != rd.EnemyIdx || ld.WeaponIdx != rd.WeaponIdx) {
                    std::printf("    F#%02d %-10s | Live: %-6s E#%d(%s) W%d  ->  Replay: %-6s E#%d(%s) W%d\n",
                                i, friendNames[static_cast<size_t>(i)].c_str(),
                                ActionLabel(ld.Action), ld.EnemyIdx, enemyName(ld.EnemyIdx), ld.WeaponIdx,
                                ActionLabel(rd.Action), rd.EnemyIdx, enemyName(rd.EnemyIdx), rd.WeaponIdx);
                }
            }
        }

        // Microscope mode: inspect selected candidates for selected shooter(s)
        if (explainFriendIdx != -1) {
            std::printf("  [MICROSCOPE - RANKED BEFORE NATIVE CHECKS, IN SOLVE ORDER]\n");
            for (int oi = 0; oi < g_replayCtx.FriendCount; ++oi) {
                const int i = g_replayCtx.FriendOrder[oi];
                const auto& ld = liveDec[static_cast<size_t>(i)];
                const auto& rd = ops.ReplayDecisions[i];
                const bool isDiff = (ld.Action != rd.Action || ld.EnemyIdx != rd.EnemyIdx || ld.WeaponIdx != rd.WeaponIdx);
                const bool show = (explainFriendIdx == i) ||
                                  (explainFriendIdx == -2 && (isDiff || rd.Action != 0));
                if (!show) continue;
                const FriendSnap& f = g_replayCtx.Friends[i];
                const auto& ch = choices[i];
                std::printf("    F#%02d %-10s (Ch=%u Cur=E#%d(%s) Rearm=%d) => Replay=%s E#%d(%s) W%d | Cands=%d\n",
                            i, friendNames[static_cast<size_t>(i)].c_str(),
                            static_cast<unsigned int>(f.ActiveChannel),
                            f.CurEnemyIdx, enemyName(f.CurEnemyIdx), f.RearmLeft,
                            ActionLabel(rd.Action), rd.EnemyIdx, enemyName(rd.EnemyIdx), rd.WeaponIdx, ch.CandCount);
                for (int ci = 0; ci < ch.CandCount; ++ci) {
                    const auto& c = ch.Cands[ci];
                    const EnemySnap& ce = g_replayCtx.Enemies[c.EnemyIdx];
                    std::printf("       #%d: E#%d(%-10s) Tier=%u Score=%.2f ShotDmg=%.1f W%d EstHp=%.0f RealHp=%.0f\n",
                                ci + 1, c.EnemyIdx, enemyName(c.EnemyIdx),
                                static_cast<unsigned int>(ce.Tier), c.Score, c.ShotDmg,
                                static_cast<int>(c.WeaponIdx), ce.EstRawHp, ce.RealRawHp);
                    if (const auto* p = ops.FindProbe(static_cast<int16_t>(i), c.EnemyIdx)) {
                        std::printf("           recorded: gate=%d slot=%d fire_error=%d close=%d\n",
                                    p->SpecialGate, p->NativeSlot, p->FireErr, p->CloseEnough);
                    }
                }
            }
        }
    }

    return sum;
}

static bool CheckSnapshotRoundTrip(RulesMoDb& db, bool exhaustOrders) noexcept {
    if (!db.IsLoaded()) return false;

    g_selfTestCtx.ResetAll();
    g_selfTestCtx.RangeParams = db.RangeParams();
    for (int i : {7, 8, 31}) {
        g_selfTestCtx.RangeParams.ElevBonusDirect[i] = 1100 + i;
        g_selfTestCtx.RangeParams.ElevBonusArcing[i] = 2200 + i;
    }
    db.ApplyToOfflineStub();
    FireControlState::ResetMatch();
    g_selfTestBuf.Reset();
    g_selfTestBuf.Frame = 420;
    g_selfTestBuf.MaxOrdersPerFrame = exhaustOrders ? 1 : 64;
    std::strncpy(g_selfTestBuf.Trigger, "SelfTest", sizeof(g_selfTestBuf.Trigger) - 1);
    std::strncpy(g_selfTestBuf.RulesLabel, "MO336_SelfTest", sizeof(g_selfTestBuf.RulesLabel) - 1);

    auto addE = [&](const char* id, int32_t x, int32_t y, double hpFrac, double inc) {
        const RealUnitDef* d = db.ResolveUnit(id);
        if (!d) return -1;
        const int idx = g_selfTestCtx.EnemyCount++;
        EnemySnap& e = g_selfTestCtx.Enemies[idx];
        e = EnemySnap{};
        e.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x10000u + idx * 16u));
        e.UniqueId = static_cast<uint32_t>(5000 + idx);
        e.Coord = CoordStruct{ x, y, 0 };
        e.ArmorIdx = d->ArmorIdx;
        e.EffectiveArmorMult = 1.0;
        e.RealRawHp = std::max(1.0, d->MaxHp * hpFrac);
        e.IncomingRawDmg = inc;
        e.HealthRatio = static_cast<float>(hpFrac);
        e.BaseCost = d->Cost;
        e.LiveThreat = d->StaticThreatDps;
        e.IsInAir = d->IsInAir;
        e.IsBuilding = d->IsBuilding;
        e.IsArmed = (d->StaticThreatDps > 0.0);
        e.IsSuicide = d->IsSuicide;
        e.IsMindControllable = d->IsMindControllable;
        e.IsWarpable = d->IsWarpable;
        e.WarpRemaining = static_cast<int>(d->MaxHp * 10.0);
        g_selfTestCtx.EnemyGrid.Insert(static_cast<int16_t>(idx), x, y);
        std::strncpy(g_selfTestBuf.EnemyNames[idx], id, sizeof(g_selfTestBuf.EnemyNames[idx]) - 1);
        return idx;
    };

    auto addF = [&](const char* id, int32_t x, int32_t y, int16_t rearm) {
        const RealUnitDef* d = db.ResolveUnit(id);
        if (!d) return -1;
        const int aIdx = g_selfTestCtx.AllyCount++;
        AllySnap& a = g_selfTestCtx.Allies[aIdx];
        a = AllySnap{};
        a.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x20000u + aIdx * 16u));
        a.Coord = CoordStruct{ x, y, 0 };
        a.ArmorIdx = d->ArmorIdx;
        a.MaxRawHp = d->MaxHp;
        a.RealRawHp = d->MaxHp;
        a.TargetValue = d->Cost * 0.01 + d->StaticThreatDps * 0.35;
        a.IsInAir = d->IsInAir;
        a.IsArmedPlayerUnit = (d->StaticThreatDps > 0.0);
        g_selfTestCtx.AllyGrid.Insert(static_cast<int16_t>(aIdx), x, y);

        const int fIdx = g_selfTestCtx.FriendCount++;
        FriendSnap& f = g_selfTestCtx.Friends[fIdx];
        f = FriendSnap{};
        f.Ptr = a.Ptr;
        f.UniqueId = static_cast<uint32_t>(6000 + fIdx);
        f.Coord = CoordStruct{ x, y, 0 };
        f.RearmLeft = rearm;
        f.IsReadySoon = (rearm <= 10);
        f.ActiveChannel = d->Channel;
        f.NavalTargeting = d->NavalTargeting;
        f.HasTurret = d->HasTurret;
        f.IsTurretlessSlowTurn = d->IsTurretlessSlowTurn;
        f.HasEmpEffect = d->HasEmpEffect;
        f.DamageSelf = d->DamageSelf;
        f.IsInAir = d->IsInAir;
        f.EffFirepowerMult = 1.0;
        f.MaxControlNodes = d->MaxControlNodes;
        f.InfiniteMindControl = d->InfiniteMindControl;
        f.SelfHealthRatio = 1.0f;
        f.WeaponCount = d->WeaponCount;
        for (uint8_t wi = 0; wi < d->WeaponCount && wi < 2; ++wi) {
            f.Weapons[wi] = BuildResolvedWeaponFromReal(d->Weapons[wi], static_cast<int8_t>(wi));
            if (f.Weapons[wi].EffMaxRange > f.MaxQueryRadius) f.MaxQueryRadius = f.Weapons[wi].EffMaxRange;
            if (f.Weapons[wi].BaseVolleyDmg > f.PeakShotDmg) f.PeakShotDmg = f.Weapons[wi].BaseVolleyDmg;
            if (f.Weapons[wi].IsAoe) f.HasAoeWeapon = true;
            if (f.Weapons[wi].SubjectToObstacles) f.NeedsObstacleFallback = true;
            f.ProfileControlMask |= f.Weapons[wi].ControlMask;
            if (f.Weapons[wi].Warhead) {
                g_selfTestBuf.RegisterWarhead(f.Weapons[wi].Warhead, d->Weapons[wi].WarheadName.c_str());
            }
        }
        g_selfTestBuf.SelfAllyIdx[fIdx] = static_cast<int16_t>(aIdx);
        std::strncpy(g_selfTestBuf.FriendNames[fIdx], id, sizeof(g_selfTestBuf.FriendNames[fIdx]) - 1);
        g_selfTestCtx.FriendOrder[fIdx] = static_cast<int16_t>(fIdx);
        return fIdx;
    };

    if (g_selfTestCtx.RangeParams.RadSiteWarhead) {
        g_selfTestBuf.RegisterWarhead(g_selfTestCtx.RangeParams.RadSiteWarhead, "RadSite");
    }

    if (exhaustOrders) {
        // The recorder and replay must both clear the second MIND's invalid fourth capture.
        if (addE("MAMM", 1600, 1000, 0.30, 0.0) < 0 || addF("MIND", 1000, 1000, 0) < 0 ||
            addF("MIND", 1000, 1256, 1) < 0) return false;
        auto& f = g_selfTestCtx.Friends[1];
        f.CurControlNodes = static_cast<int16_t>(g_selfTestCtx.RangeParams.OverloadSafeCount);
        f.HasCurrentTarget = true;
        f.CurEnemyIdx = 0;
    } else {
        addE("DTRUCK",  1550, 1000, 1.0, 0.0);
        addE("MAMM",    1620, 1080, 0.8, 0.0);
        addE("HTNK",    1520,  940, 1.0, 900.0);
        addE("E2",      1450, 1020, 1.0, 0.0);
        addF("PANTHER", 1000,  980, 0);
        addF("PANTHER", 1000, 1040, 6);
        addF("RIOT",    1050, 1000, 0);
        addF("YURI",    1020, 1080, 0);
        addF("CRYO",     980, 1010, 0);
    }

    g_selfTestBuf.CollectVersesTable(g_selfTestCtx);
    RunEnemySemanticPreprocess(g_selfTestCtx);
    SortFriendShooters(g_selfTestCtx);

    struct SimpleOps {
        int SelectWeapon(const FriendSnap& f, const EnemySnap& e) const noexcept {
            if (f.WeaponCount <= 1) return 0;
            const CachedVerses cv0 = DamageMatrixCache::Query(f.Weapons[0].Warhead, e.ArmorIdx);
            return (!cv0.Valid || cv0.Verses <= 0.0001f) ? 1 : 0;
        }
        FireError GetFireError(const FriendSnap& f, const EnemySnap& /*e*/, int /*slot*/) const noexcept {
            return (f.RearmLeft > 0) ? FireError::REARM : FireError::OK;
        }
        bool IsCloseEnough(const FriendSnap& /*f*/, const EnemySnap& /*e*/, int /*slot*/) const noexcept {
            return true;
        }
        bool VerifySpecialGate(const FriendSnap& f, const EnemySnap& e) const noexcept {
            if (f.ActiveChannel == ChannelBits::MindControl) return e.IsMindControllable;
            return true;
        }
        bool AssignTarget(const FriendSnap&, const EnemySnap&, int, int8_t) const noexcept { return true; }
        void CeaseFire(const FriendSnap&) const noexcept {}
    };

    RecordingDryRunOps<SimpleOps> rec{ &g_selfTestCtx, &g_selfTestBuf, SimpleOps{} };
    RunSolveAndDispatch(g_selfTestCtx, g_selfTestBuf.Frame, g_selfTestBuf.MaxOrdersPerFrame, rec, g_selfTestBuf.Telemetry, false);
    if (exhaustOrders && (g_selfTestBuf.Telemetry.Retargets != 1 || g_selfTestBuf.Decisions[1].Action != 2))
        return false;

    char dir[MAX_PATH]{}, tmpPath[MAX_PATH]{};
    const auto n = GetTempPathA(MAX_PATH, dir);
    if (!n || n >= MAX_PATH || !GetTempFileNameA(dir, "sfc", 0, tmpPath)) return false;
    FILE* fp = std::fopen(tmpPath, "wb");
    if (!fp) {
        std::remove(tmpPath);
        return false;
    }
    const bool wrote = WriteDecisionSnapshotJson(fp, g_selfTestCtx, g_selfTestBuf);
    if (std::fclose(fp) != 0 || !wrote) {
        std::remove(tmpPath);
        return false;
    }

    const ReplaySummary rs = ReplayDecisionSnapshot(tmpPath, &db, -1, true);
    std::remove(tmpPath);
    for (int i = 0; i < solver_cfg::kElevLutSize; ++i) {
        if (g_replayCtx.RangeParams.ElevBonusDirect[i] != g_selfTestCtx.RangeParams.ElevBonusDirect[i] ||
            g_replayCtx.RangeParams.ElevBonusArcing[i] != g_selfTestCtx.RangeParams.ElevBonusArcing[i])
            return false;
    }
    return rs.Loaded && rs.Friends == g_selfTestCtx.FriendCount &&
           rs.ExactMatches == rs.Friends && rs.DiffCount == 0 &&
           rs.UnprobedFallbacks == 0 &&
           (rs.RulesCalibChecked > 0 && !rs.RulesCalibMissing && rs.RulesCalibMatched == rs.RulesCalibChecked);
}

bool RunSnapshotRoundTripSelfTest(RulesMoDb& db) noexcept {
    return CheckSnapshotRoundTrip(db, false) && CheckSnapshotRoundTrip(db, true);
}

} // namespace sfc::sim
