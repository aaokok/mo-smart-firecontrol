#include "bridge/config.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace sfc {
namespace {

constexpr const char* kSection = "SmartFireControl";

UserConfig g_cfg{};
char g_iniPath[MAX_PATH] = "SmartFireControl.ini";
char g_logPath[MAX_PATH] = "SmartFireControl.log";
bool g_initialized = false;

void BuildSiblingPath(HMODULE hModule, const char* fileName, char* outBuf, size_t outSize) noexcept {
    char modPath[MAX_PATH]{};
    const DWORD len = GetModuleFileNameA(hModule, modPath, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        char* lastSlash = std::strrchr(modPath, '\\');
        if (!lastSlash) {
            lastSlash = std::strrchr(modPath, '/');
        }
        if (lastSlash) {
            *(lastSlash + 1) = '\0';
            std::snprintf(outBuf, outSize, "%s%s", modPath, fileName);
            return;
        }
    }
    std::snprintf(outBuf, outSize, "%s", fileName);
}

void WriteDefaultIniIfMissing() noexcept {
    if (GetFileAttributesA(g_iniPath) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    FILE* fp = std::fopen(g_iniPath, "wb");
    if (!fp) {
        return;
    }
    std::fputs(
        "; ============================================================================\r\n"
        "; SmartFireControl Configuration (Mental Omega 3.3.6 / Ares 3.0)\r\n"
        "; Changes take effect on next game launch; in-game F7/F8 toggles auto-save\r\n"
        "; when RememberMode=1 / RememberHud=1.\r\n"
        "; ============================================================================\r\n"
        "[SmartFireControl]\r\n"
        "; Isolated, consenting LAN only (1=Enabled by default, 0=Disable LAN).\r\n"
        "ExperimentalLAN=1\r\n"
        "; Expected human clients including observers (0=Auto 2..8, or 2..8 to lock exact count).\r\n"
        "ExpectedLanParticipants=0\r\n"
        "; Default fire-control mode: 0=Off, 1=SelectedOnly, 2=AllUnits\r\n"
        "DefaultMode=1\r\n"
        "; Remember F8 mode changes across matches/restarts (1=Yes, 0=No)\r\n"
        "RememberMode=1\r\n"
        "; Show top-left HUD overlay on launch (1=Yes, 0=No; F7 toggles in-game)\r\n"
        "HudVisible=1\r\n"
        "; Compact single-line HUD (1=Compact, 0=Full telemetry; Shift+F7 toggles in-game)\r\n"
        "HudCompact=1\r\n"
        "; Remember F7 / Shift+F7 HUD toggles (1=Yes, 0=No)\r\n"
        "RememberHud=1\r\n"
        "; Enable SmartFireControl.log (1=Yes, 0=No; F9 JSON snapshot always works)\r\n"
        "LogEnabled=1\r\n"
        "; Auto-rotate SmartFireControl.log -> SmartFireControl.prev.log above this size (KB)\r\n"
        "LogMaxSizeKB=512\r\n"
        "; Verbose logging of every human click order (0=Quiet recommended, 1=Verbose)\r\n"
        "LogHumanOrders=0\r\n",
        fp);
    std::fclose(fp);
}

} // namespace

void Config::Init(HMODULE hModule) noexcept {
    if (g_initialized) {
        return;
    }
    g_initialized = true;

    BuildSiblingPath(hModule, "SmartFireControl.ini", g_iniPath, sizeof(g_iniPath));
    BuildSiblingPath(hModule, "SmartFireControl.log", g_logPath, sizeof(g_logPath));
    WriteDefaultIniIfMissing();

    // Reject partial numbers (e.g. "1foo") and unrecognized values.
    // Missing keys fall back to defaults (ExperimentalLAN=1, ExpectedLanParticipants=0=Auto).
    auto readDigit = [](const char* key, int defaultVal) noexcept {
        char value[8]{};
        const DWORD n = GetPrivateProfileStringA(kSection, key, "\x01", value, sizeof(value), g_iniPath);
        if (n == 1 && value[0] == '\x01') {
            return defaultVal;
        }
        return n == 1 && value[0] >= '0' && value[0] <= '9' ? value[0] - '0' : -1;
    };
    g_cfg.ExperimentalLAN = readDigit("ExperimentalLAN", 1) == 1;
    g_cfg.ExpectedLanParticipants = readDigit("ExpectedLanParticipants", 0);

    const int rawMode = static_cast<int>(GetPrivateProfileIntA(kSection, "DefaultMode", 1, g_iniPath));
    if (rawMode <= 0) {
        g_cfg.DefaultMode = FireControlMode::Off;
    } else if (rawMode >= 2) {
        g_cfg.DefaultMode = FireControlMode::AllUnits;
    } else {
        g_cfg.DefaultMode = FireControlMode::SelectedOnly;
    }

    g_cfg.RememberMode   = (GetPrivateProfileIntA(kSection, "RememberMode", 1, g_iniPath) != 0);
    g_cfg.HudVisible     = (GetPrivateProfileIntA(kSection, "HudVisible", 1, g_iniPath) != 0);
    g_cfg.HudCompact     = (GetPrivateProfileIntA(kSection, "HudCompact", 1, g_iniPath) != 0);
    g_cfg.RememberHud    = (GetPrivateProfileIntA(kSection, "RememberHud", 1, g_iniPath) != 0);
    g_cfg.LogEnabled     = (GetPrivateProfileIntA(kSection, "LogEnabled", 1, g_iniPath) != 0);
    const int rawMaxKb   = static_cast<int>(GetPrivateProfileIntA(kSection, "LogMaxSizeKB", 512, g_iniPath));
    g_cfg.LogMaxSizeKB   = static_cast<uint32_t>(std::clamp(rawMaxKb, 64, 16384));
    g_cfg.LogHumanOrders = (GetPrivateProfileIntA(kSection, "LogHumanOrders", 0, g_iniPath) != 0);
}

const UserConfig& Config::Get() noexcept {
    return g_cfg;
}

const char* Config::IniPath() noexcept {
    return g_iniPath;
}

const char* Config::LogPath() noexcept {
    return g_logPath;
}

void Config::SaveDefaultMode(FireControlMode mode) noexcept {
    g_cfg.DefaultMode = mode;
    if (!g_initialized || !g_cfg.RememberMode) {
        return;
    }
    char val[8]{};
    std::snprintf(val, sizeof(val), "%d", static_cast<int>(mode));
    WritePrivateProfileStringA(kSection, "DefaultMode", val, g_iniPath);
}

void Config::SaveHudVisible(bool visible) noexcept {
    g_cfg.HudVisible = visible;
    if (!g_initialized || !g_cfg.RememberHud) {
        return;
    }
    WritePrivateProfileStringA(kSection, "HudVisible", visible ? "1" : "0", g_iniPath);
}

void Config::SaveHudCompact(bool compact) noexcept {
    g_cfg.HudCompact = compact;
    if (!g_initialized || !g_cfg.RememberHud) {
        return;
    }
    WritePrivateProfileStringA(kSection, "HudCompact", compact ? "1" : "0", g_iniPath);
}

} // namespace sfc
