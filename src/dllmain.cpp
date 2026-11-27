#include "bridge/logger.h"

#include <Syringe.h>
#include <cstdio>
#include <windows.h>

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReason, LPVOID /*lpReserved*/) {
    switch (ulReason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hModule);
        sfc::Logger::Init("SmartFireControl.log");
        sfc::Logger::Log("[DLL] DLL_PROCESS_ATTACH hModule=%p", static_cast<void*>(hModule));
        break;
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

    sfc::Logger::Init("SmartFireControl.log");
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
