#pragma once

#include "control/fire_control_state.h"

#include <bit>
#include <cstdint>
#include <initializer_list>
#include <string_view>

namespace sfc {

// No YRpp dependency. The live adapter supplies GameMode and the synchronized
// house roster. Order admission never depends on the local F8 mode or selection.
enum class SessionScope { Silent, SinglePlayer, ExperimentalLan };

constexpr int ParseLanIniDigit(std::string_view text) noexcept {
    return text.size() == 1 && text[0] >= '0' && text[0] <= '9' ? text[0] - '0' : -1;
}

template<class Mode>
constexpr SessionScope ClassifySession(Mode mode, bool experimentalLan, int expectedPeers) noexcept {
    if (mode == Mode::Campaign || mode == Mode::Skirmish) return SessionScope::SinglePlayer;
    if (mode == Mode::LAN && experimentalLan && (expectedPeers == 0 || (expectedPeers >= 2 && expectedPeers <= 8)))
        return SessionScope::ExperimentalLan;
    return SessionScope::Silent;
}

struct LanRoster {
    uint32_t Members = 0;
    uint32_t Observers = 0;

    static constexpr uint32_t Bit(int house) noexcept {
        return house >= 0 && house < 24 ? 1u << house : 0u;
    }
    bool Add(int house, bool observer) noexcept {
        const uint32_t bit = Bit(house);
        if (!bit || (Members & bit)) return false;
        Members |= bit;
        if (observer) Observers |= bit;
        return true;
    }
    bool Valid(int engineCount, int expectedCount) const noexcept {
        const int required = expectedCount == 0 ? engineCount : expectedCount;
        return required >= 2 && required <= 8 && engineCount == required &&
               std::popcount(Members) == required && (Members & ~Observers) != 0;
    }
    bool operator==(const LanRoster&) const = default;
};

// F5 is a capability announcement, independent of F4 (mode). Only the echo
// through the synchronized event stream counts, including for the local house.
struct LanAdmission {
    static constexpr uint8_t Version = 2;
    struct HouseMode {
        bool Known = false;
        FireControlMode Mode = FireControlMode::Off;
    };
    HouseMode Modes[24]{};
    LanRoster Roster{};
    uint32_t Fingerprint = 0;
    uint32_t Rules = 0;
    uint32_t Confirmed = 0;
    bool Blocked = false;

    bool Ready() const noexcept {
        return !Blocked && Roster.Members != 0 && Confirmed == Roster.Members;
    }
    bool CanIssue(int house) const noexcept {
        return Ready() && (Roster.Members & ~Roster.Observers & LanRoster::Bit(house)) != 0;
    }
    bool RecordMode(int house, uint8_t version, uint8_t mode) noexcept {
        if (version != Version) Blocked = true;
        if (!CanIssue(house) || mode > static_cast<uint8_t>(FireControlMode::AllUnits)) return false;
        Modes[house] = { true, static_cast<FireControlMode>(mode) };
        return true;
    }
    bool CanOrder(int house) const noexcept {
        return CanIssue(house) && Modes[house].Known && Modes[house].Mode != FireControlMode::Off;
    }
    // Freeze the first valid roster. Losing a peer must never reduce the quorum.
    void Observe(LanRoster roster, int engineCount, int expectedCount,
                 uint32_t build, uint32_t ares, uint32_t rules) noexcept {
        if (Blocked) return;
        if (!roster.Valid(engineCount, expectedCount) || !build || !ares || !rules) {
            if (Roster.Members) Blocked = true;
            return;
        }
        uint32_t hash = build;
        for (uint32_t value : {ares, roster.Members, roster.Observers}) {
            hash = (hash ^ value) * 16777619u;
        }
        if (Roster.Members && (roster != Roster || Fingerprint != hash || Rules != rules)) {
            Blocked = true;
            return;
        }
        Roster = roster;
        Fingerprint = hash;
        Rules = rules;
    }
    void Confirm(int house, uint8_t version, uint32_t fingerprint, uint32_t rules) noexcept {
        const uint32_t bit = LanRoster::Bit(house);
        if (Blocked || !(Roster.Members & bit) || version != Version ||
            fingerprint != Fingerprint || rules != Rules) {
            Blocked = true;
            return;
        }
        Confirmed |= bit;
    }
};

struct SessionAccess {
    bool LocalControl = false;  // Solver, guard, local commands, F9
    bool Announce = false;      // One LAN compatibility announcement, including initial observers
    bool Transmit = false;      // All other LAN traffic
    bool Execute = false;       // Synchronized LAN execution, independent of local role
};

inline SessionAccess EvaluateAccess(SessionScope scope, const LanAdmission& lan, int localHouse,
                                    bool playback, bool observer, bool defeated) noexcept {
    const bool active = !playback && !observer && !defeated && localHouse >= 0;
    if (scope == SessionScope::SinglePlayer) return {active};
    if (scope != SessionScope::ExperimentalLan || lan.Blocked) return {};
    const uint32_t bit = LanRoster::Bit(localHouse);
    const bool announce = !playback && (lan.Roster.Members & bit) && !(lan.Confirmed & bit) &&
        ((!observer && !defeated) || (lan.Roster.Observers & bit));
    const bool player = active && lan.CanIssue(localHouse);
    return {player, announce, player, lan.Ready()};
}

} // namespace sfc
