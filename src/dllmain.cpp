#include "bridge/config.h"
#include "bridge/logger.h"
#include "control/fire_control_state.h"
#include "solver/fire_control_solver.h"

#include <Syringe.h>
#include <cstdio>
#include <windows.h>

#ifndef SFC_AUTO_EDITION
#define SFC_AUTO_EDITION 0
#endif

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReason, LPVOID /*lpReserved*/) {
    switch (ulReason) {
    case DLL_PROCESS_ATTACH: {
        DisableThreadLibraryCalls(hModule);
        sfc::Config::Init(hModule);
        const auto& cfg = sfc::Config::Get();
        // Hook A activates the edition's mode after the session is admitted.
        sfc::FireControlState::SetMode(sfc::FireControlMode::Off);
        sfc::Logger::Init(sfc::Config::LogPath(), cfg.LogEnabled, cfg.LogMaxSizeKB);
        sfc::Logger::Log(
            "[DLL] DLL_PROCESS_ATTACH Edition=%s hModule=%p | INI ExpLAN=%d ExpPeers=%d Mode=%d RemMode=%d Hud=%d Compact=%d LogMaxKB=%u HumanLog=%d",
#if SFC_AUTO_EDITION
            "Auto",
#else
            "Debug",
#endif
            static_cast<void*>(hModule),
            cfg.ExperimentalLAN ? 1 : 0,
            cfg.ExpectedLanParticipants,
            static_cast<int>(cfg.DefaultMode),
            cfg.RememberMode ? 1 : 0,
            cfg.HudVisible ? 1 : 0,
            cfg.HudCompact ? 1 : 0,
            static_cast<unsigned int>(cfg.LogMaxSizeKB),
            cfg.LogHumanOrders ? 1 : 0);
        break;
    }
    case DLL_PROCESS_DETACH:
        sfc::FireControlSolver::LogMatchPerfSummary("Process_Detach");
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
#if SFC_AUTO_EDITION
            "SmartFireControl V2 + MP B3 [Auto] (MO 3.3.6 / Ares 3.0)");
#else
            "SmartFireControl V2 + MP B3 [Debug] (MO 3.3.6 / Ares 3.0)");
#endif
    }

    return S_OK;
}
