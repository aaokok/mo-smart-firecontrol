// Standalone policy/serialization tests: no game, Windows SDK, or YRpp.
#include "bridge/core_rules_signature.h"
#include "bridge/session_policy.h"

#include <cstdio>
#include <cstring>
#include <limits>

namespace {
using namespace sfc;

struct Row { const char* Name; double Verses; bool Passive; };
struct Table {
    const Row* const* Items = nullptr;
    int Count = 0, Capacity = 0;
};

uint32_t Digest(std::string_view map, const Table& tech, const Table& weapons, const Table& warheads) {
    CoreRulesHasher hash;
    hash.Name(map);
    const auto row = [](CoreRulesHasher& h, const Row& r) {
        h.Name(r.Name);
        h.Real(r.Verses);
        h.Byte(r.Passive);
        return true;
    };
    return AddCoreTable(hash, tech, row) && AddCoreTable(hash, weapons, row) &&
        AddCoreTable(hash, warheads, row) ? hash.Result() : 0;
}

const Row Unit{"unit", 1.0, true}, Weapon{"weapon", 1.0, true}, Wh{"wh", 0.5, true};
const Row* const TechRows[]{&Unit}, * const WeaponRows[]{&Weapon}, * const WarheadRows[]{&Wh};
const Table Tech{TechRows, 1, 1}, Weapons{WeaponRows, 1, 1}, Warheads{WarheadRows, 1, 1};

bool IncompleteCoreTables() {
    return !Digest({}, Tech, Weapons, Warheads) &&
        !Digest("map", Table{}, Weapons, Warheads) &&
        !Digest("map", Tech, Table{WeaponRows, 0, 1}, Warheads) &&
        !Digest("map", Tech, Weapons, Table{WarheadRows, 2, 1}) &&
        !Digest("map", Tech, Weapons, Table{nullptr, 1, 1}) &&
        BoundedRuleName("ok") == "ok" && BoundedRuleName("").empty();
}

bool MissingRows() {
    const Row* const missing[] = {nullptr};
    const Row nan{"wh", std::numeric_limits<double>::quiet_NaN(), false}, empty{"", 0.5, false};
    const Row* const corrupt[] = {&nan}, * const unnamed[] = {&empty};
    const char unterminated[] = {'a','b'};
    return !Digest("map", Table{missing, 1, 1}, Weapons, Warheads) &&
        !Digest("map", Tech, Table{missing, 1, 1}, Warheads) &&
        !Digest("map", Tech, Weapons, Table{missing, 1, 1}) &&
        !Digest("map", Tech, Weapons, Table{corrupt, 1, 1}) &&
        !Digest("map", Tech, Weapons, Table{unnamed, 1, 1}) &&
        BoundedRuleName(unterminated).empty();
}

bool FixedWidthTypeIds() {
    char id[24] = "short\0padding";
    if (RuleTypeId(id) != "short") return false;
    id[0] = '\0';
    CoreRulesHasher empty;
    empty.Name(RuleTypeId(id));
    if (empty.Result()) return false;

    for (std::string_view name : {"MultipleMindControlTower", "MultipleMindControlTankE"}) {
        if (name.size() != sizeof id) return false;
        std::memcpy(id, name.data(), sizeof id);
        if (RuleTypeId(id) != name || !BoundedRuleName(id).empty()) return false;
        CoreRulesHasher hash;
        hash.Name(RuleTypeId(id));
        if (!hash.Result()) return false;
    }
    return true;
}

bool StableAndSensitive() {
    const Row versesEdit{"wh", 0.75, true}, flagEdit{"wh", 0.5, false};
    const Row* const altered[]{&versesEdit}, * const differentFlag[]{&flagEdit};
    const uint32_t expected = Digest("map", Tech, Weapons, Warheads);
    return expected && expected == Digest("MAP", Tech, Weapons, Warheads) &&
        expected != Digest("new-map", Tech, Weapons, Warheads) &&
        expected != Digest("map", Tech, Weapons, Table{altered, 1, 1}) &&
        expected != Digest("map", Tech, Weapons, Table{differentFlag, 1, 1});
}

bool CacheReadinessResetAndChanges() {
    CoreRulesCache<int> cache;
    unsigned calls = 0;
    uint32_t sample = 0;
    const auto compute = [&]() { ++calls; return sample; };
    if (cache.Refresh(false, 1, 0, compute) || calls) return false;
    if (cache.Refresh(true, 1, 1, compute) || calls != 1) return false;
    sample = 42;
    if (cache.Refresh(true, 1, 2, compute) || calls != 1 ||
        cache.Refresh(true, 1, 31, compute) != 42 || calls != 2) return false;
    if (cache.Refresh(true, 1, 32, compute) != 42 || calls != 2) return false;
    sample = 43;
    if (cache.Refresh(true, 1, 181, compute) || calls != 3) return false;
    if (cache.Refresh(true, 1, 182, compute) != 43 || calls != 4) return false;
    if (cache.Refresh(true, 2, 183, compute) || calls != 4) return false;
    if (cache.Refresh(true, 2, 184, compute) != 43 || calls != 5) return false;
    if (cache.Refresh(true, 2, 5, compute) || calls != 5) return false; // frame rollback
    cache.Reset();
    return cache.Refresh(true, 3, 0, compute) == 43 && calls == 6;
}

bool BuildMismatchBlocksOrders() {
    LanRoster roster;
    if (!roster.Add(0, false) || !roster.Add(1, false)) return false;
    LanAdmission a, b;
    a.Observe(roster, 2, 0, 100, 200, 300);
    b.Observe(roster, 2, 0, 101, 200, 300);
    a.Confirm(0, a.Version, a.Fingerprint, a.Rules);
    a.Confirm(1, b.Version, b.Fingerprint, b.Rules);
    a.Confirm(1, a.Version, a.Fingerprint, a.Rules);
    return a.Blocked && !a.Ready() && !a.CanIssue(0);
}

bool QuorumAndInvalidation() {
    LanRoster roster;
    roster.Add(0, false);
    roster.Add(1, true);
    LanAdmission session;
    session.Observe(roster, 2, 0, 1, 2, 0);
    if (session.Ready() || session.Roster.Members || session.Blocked) return false;
    const uint32_t digest = Digest("map", Tech, Weapons, Warheads);
    session.Observe(roster, 2, 0, 1, 2, digest);
    if (session.Ready() || !session.Roster.Members) return false;
    session.Confirm(0, session.Version, session.Fingerprint, digest);
    if (session.Ready()) return false;
    session.Confirm(1, session.Version, session.Fingerprint, digest);
    if (!session.Ready()) return false;
    auto mismatched = session;
    mismatched.Observe(roster, 2, 0, 1, 2, digest ^ 1u);
    if (!mismatched.Blocked || mismatched.Ready()) return false;
    session.Observe(roster, 2, 0, 1, 2, 0);
    session.Observe(roster, 2, 0, 1, 2, digest);
    return session.Blocked && !session.Ready();
}

bool OptInAndCounts() {
    enum class Mode { Campaign, Skirmish, LAN, Internet, Unknown };
    using S = SessionScope;
    if (ParseLanIniDigit("") != -1 || ParseLanIniDigit("1bad") != -1 ||
        ParseLanIniDigit(" 1") != -1 || ParseLanIniDigit("0") != 0 || ParseLanIniDigit("1") != 1) return false;
    for (const auto mode : {Mode::LAN, Mode::Internet, Mode::Unknown}) {
        for (bool optIn : {false, true}) {
            for (int count : {-1, 0, 1, 2, 8, 9}) {
                const bool allowed = mode == Mode::LAN && optIn && (count == 0 || (count >= 2 && count <= 8));
                if (ClassifySession(mode, optIn, count) != (allowed ? S::ExperimentalLan : S::Silent)) return false;
            }
        }
    }
    LanRoster roster;
    roster.Add(0, false);
    roster.Add(1, false);
    return roster.Valid(2, 0) && roster.Valid(2, 2) && !roster.Valid(2, -1) && !roster.Valid(3, 0) &&
        ClassifySession(Mode::Campaign, false, -1) == S::SinglePlayer;
}
} // namespace

int main() {
    const struct { const char* Name; bool (*Fn)(); } tests[] = {
        {"incomplete core tables", IncompleteCoreTables},
        {"missing or invalid rows", MissingRows},
        {"full-width type IDs and strict terminated names", FixedWidthTypeIds},
        {"determinism and input changes", StableAndSensitive},
        {"signature readiness, recheck and reset", CacheReadinessResetAndChanges},
        {"quorum and invalidation", QuorumAndInvalidation},
        {"mixed LAN builds stay blocked", BuildMismatchBlocksOrders},
        {"LAN enable/disable flag and automatic/fixed counts", OptInAndCounts},
    };
    int failed = 0;
    for (const auto& test : tests) {
        const bool ok = test.Fn();
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", test.Name);
        failed += !ok;
    }
    return failed != 0;
}
