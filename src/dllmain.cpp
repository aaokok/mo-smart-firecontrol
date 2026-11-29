#include "bridge/config.h"
#include "bridge/logger.h"
#include "control/fire_control_state.h"

#include <Syringe.h>
#include <cstdio>
#include <windows.h>

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReason, LPVOID /*lpReserved*/) {
    switch (ulReason) {
    case DLL_PROCESS_ATTACH: {
        DisableThreadLibraryCalls(hModule);
        sfc::Config::Init(hModule);
        const auto& cfg = sfc::Config::Get();
        sfc::FireControlState::SetMode(cfg.DefaultMode);
        sfc::Logger::Init(sfc::Config::LogPath(), cfg.LogEnabled, cfg.LogMaxSizeKB);
        sfc::Logger::Log(
            "[DLL] DLL_PROCESS_ATTACH hModule=%p | INI Mode=%d RemMode=%d Hud=%d Compact=%d LogMaxKB=%u HumanLog=%d",
            static_cast<void*>(hModule),
            static_cast<int>(cfg.DefaultMode),
            cfg.RememberMode ? 1 : 0,
            cfg.HudVisible ? 1 : 0,
            cfg.HudCompact ? 1 : 0,
            static_cast<unsigned int>(cfg.LogMaxSizeKB),
            cfg.LogHumanOrders ? 1 : 0);
        break;
    }
    case DLL_PROCESS_DETACH:
        sfc::Logger::Log("[DLL] DLL_PROCESS_DETACH");
        sfc::Logger::Shutdown();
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

    const auto& cfg = sfc::Config::Get();
    sfc::Logger::Init(sfc::Config::LogPath(), cfg.LogEnabled, cfg.LogMaxSizeKB);
    sfc::Logger::Log(
        "[HANDSHAKE] cbSize=%d num_hooks=%d exeFilesize=0x%08lX exeTimestamp=0x%08lX exeCRC=0x%08X",
        pInfo->cbSize,
        pInfo->num_hooks,
        static_cast<unsigned long>(pInfo->exeFilesize),
        static_cast<unsigned long>(pInfo->exeTimestamp),
        pInfo->exeCRC);

    if (pInfo->Message && pInfo->cchMessage > 0) {
        std::snprintf(pInfo->Message, static_cast<size_t>(pInfo->cchMessage),
            "SmartFireControl Step4C V2 Solver (MO 3.3.6 / Ares 3.0)");
    }

    return S_OK;
}
