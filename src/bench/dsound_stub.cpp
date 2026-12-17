// Minimal headless DirectSound stub for isolated sandbox testing.
// gamemd.exe imports only Ordinal #1 (DirectSoundCreate) from DSOUND.dll.
// Returning DSERR_NODRIVER causes gamemd.exe (0x0040948E) to cleanly disable audio.

#include <windows.h>

extern "C" HRESULT WINAPI DirectSoundCreate(
    LPCGUID /*pcGuidDevice*/,
    void** /*ppDS*/,
    void* /*pUnkOuter*/) noexcept {
    return static_cast<HRESULT>(0x88780078u); // DSERR_NODRIVER
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReason, LPVOID /*lpReserved*/) {
    if (ulReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
