#pragma once

#include "control/fire_control_state.h"
#include "bridge/session_policy.h"

#include <cstdint>

class EventClass;
class TechnoClass;

namespace sfc {

// Reason tag carried in B3 SilentCeaseFire (0xF3) packets so Hook E receivers can
// deterministically reject stale cease-fires if the triggering condition already ended
// during the MaxAhead network flight window.
enum class CeaseFireReason : uint8_t {
    General            = 0,
    AntiHealNegFP      = 1,
    InvulnShell        = 2,
    MindOverload       = 3,
    UnintendedFriendly = 4,
    SolverClear        = 5
};

struct MpB3Stats {
    uint32_t TxPing        = 0;
    uint32_t TxRetarget    = 0;
    uint32_t TxCease       = 0;
    uint32_t TxStatus      = 0;
    uint32_t TxDedupSkip   = 0;
    uint32_t TxBudgetSkip  = 0;

    uint32_t RxPing        = 0;
    uint32_t RxRetarget    = 0;
    uint32_t RxCease       = 0;
    uint32_t RxStatus      = 0;
    uint32_t RxStaleDrop   = 0;
    uint32_t RxBadPacket   = 0;

    int PeakOutList        = 0;
    int PeakDoList         = 0;
};

// Production Route B3 Multiplayer Transport:
// - Uses stock 10-byte EventType::Archive (0x1E) packets with sentinel Whom1.m_RTTI != 0x34
//   so gamemd.exe / Ares.dll / cncnet5.dll forward them verbatim with zero wire-size hooks.
// - Local solver & 1-frame guard submit silent retarget / ceasefire orders here in MP;
//   in-flight pending deduplication & per-frame rate limiting prevent OutList floods at
//   21f~42f MaxAhead latency while preserving human command bandwidth.
// - Hook E (EventClass::Execute @ 0x004C6CB0) decodes and deterministically executes the
//   exact same AssignTargetSilent / CeaseFireSilent on every peer (players + observers).
class MpB3Transport {
public:
    static constexpr uint8_t kProtocolVersion     = LanAdmission::Version;
    static constexpr uint8_t kTagPing             = 0xF1u;
    static constexpr uint8_t kTagSilentRetarget   = 0xF2u;
    static constexpr uint8_t kTagSilentCeaseFire  = 0xF3u;
    static constexpr uint8_t kTagModeStatus       = 0xF4u;
    static constexpr uint8_t kTagCapability       = 0xF5u;

    static constexpr int kMaxRetargetPerFrame     = 16;
    static constexpr int kMaxTotalPacketsPerFrame = 20; // Extra +4 priority reserve for emergency CeaseFire
    static constexpr int kRetargetOutListLimit    = 96; // Reserve >=32 OutList slots for human/system commands
    static constexpr int kCeaseOutListLimit       = 104;
    static constexpr uint32_t kMaxSensorHouses    = 24u; // Matches CellClass::SensorsOfHouses[0x18]

    static void ResetMatch() noexcept;

    // Session & frame guards shared by Hook A / Hook C / Hook D / Solver:
    static SessionScope Scope() noexcept;
    static SessionAccess Access() noexcept;
    static bool CanSubmitOrders() noexcept;
    static bool IsReplayPlayback() noexcept;
    static bool IsLocalSpectatorOrDefeated() noexcept;
    static bool IsCombatSendFrame(int currentFrame) noexcept;
    static bool IsProtocolBlocked() noexcept;

    // Called once per logic frame from Hook A (0x0055DE3A) BEFORE solver/guard ticks.
    static void BeginFrame(int currentFrame) noexcept;

    // Periodic telemetry logging + deferred ModeStatus retry + Shift+F12 sync ping + Observer F7 HUD toggle.
    static void OnMainLoopTick(bool& hudEnabled, bool& hudCompact) noexcept;

    // Called from Hook E (0x004C6CB0, EventClass::Execute entry) on EVERY client (players & observers).
    static void OnEventExecute(EventClass* pEvent) noexcept;

    // Submit a synchronized silent retarget from the local player's solver in MP.
    // Returns true if an Archive(0xF2) packet was enqueued into EventClass::OutList.
    static bool SubmitSilentRetarget(
        TechnoClass* pUnit,
        TechnoClass* pTarget,
        bool isMoving,
        bool isSpecialChannel) noexcept;

    // Submit a synchronized silent ceasefire from the local player's solver/guard in MP.
    // Returns true if an Archive(0xF3) packet was enqueued into EventClass::OutList.
    static bool SubmitSilentCeaseFire(
        TechnoClass* pUnit,
        CeaseFireReason reason) noexcept;

    // Broadcast local player's F8 fire-control mode change transparently to all players & observers.
    static bool BroadcastModeStatus(FireControlMode mode) noexcept;

    // Queue a ModeStatus broadcast with automatic retry (and Frame >= 1 deferral at match start).
    static void RequestModeStatusBroadcast(FireControlMode mode) noexcept;

    // Virtual target lookahead: returns non-zero target UniqueID if this own unit currently has
    // an unexpired in-flight SilentRetarget packet, allowing the solver to reserve AllocHp and
    // avoid duplicate packets or overkill during the MaxAhead flight window.
    static uint32_t GetPendingRetargetTarget(uint32_t unitUid, int currentFrame) noexcept;

    // Clear in-flight pending tracking when the local player issues a manual click (Hook C1/C2).
    static void ClearPendingUnit(uint32_t unitUid) noexcept;

    // Draw Multiplayer / Observer HUD (called from Hook D @ 0x004F4583).
    static void DrawMultiplayerHud(bool compact, int bulletCount, int humanCmdCount, const char* lastHumanCmd) noexcept;

    static const LanAdmission& GetAdmission() noexcept;
    static const MpB3Stats& GetStats() noexcept;
};

} // namespace sfc
