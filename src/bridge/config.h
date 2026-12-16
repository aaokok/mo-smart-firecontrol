#pragma once

#include "control/fire_control_state.h"

#include <cstdint>
#include <windows.h>

namespace sfc {

struct UserConfig {
    bool ExperimentalLAN = true;
    int ExpectedLanParticipants = 0; // 0 automatic (default); 2..8 includes initial observers; -1 invalid disables LAN
    FireControlMode DefaultMode = FireControlMode::SelectedOnly;
    bool RememberMode   = true;
    bool HudVisible     = true;
    bool HudCompact     = true;
    bool RememberHud    = true;
    bool LogEnabled     = true;
    uint32_t LogMaxSizeKB = 512u; // Auto-rotate to SmartFireControl.prev.log on startup when exceeded
    bool LogHumanOrders = false;  // Quiet by default to keep runtime log small
};

// Lightweight Win32 INI persistence next to SmartFireControl.dll (zero heap alloc, zero exceptions).
class Config {
public:
    static void Init(HMODULE hModule) noexcept;
    static const UserConfig& Get() noexcept;
    static const char* IniPath() noexcept;
    static const char* LogPath() noexcept;

    static void SaveDefaultMode(FireControlMode mode) noexcept;
    static void SaveHudVisible(bool visible) noexcept;
    static void SaveHudCompact(bool compact) noexcept;
};

} // namespace sfc
