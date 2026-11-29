#include "bridge/logger.h"

#include <windows.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace sfc {

namespace {
CRITICAL_SECTION g_logCs{};
bool g_csInitialized = false;
bool g_logEnabled = true;
FILE* g_logFile = nullptr;

void RotateLogIfTooLarge(const char* filename, uint32_t maxSizeKB) noexcept {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExA(filename, GetFileExInfoStandard, &fad)) {
        return;
    }
    const uint64_t fileSize =
        (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
    const uint64_t limitBytes = static_cast<uint64_t>(maxSizeKB > 0u ? maxSizeKB : 512u) * 1024ull;
    if (fileSize <= limitBytes) {
        return;
    }
    char prevPath[MAX_PATH]{};
    const char* dot = std::strrchr(filename, '.');
    if (dot && dot > filename) {
        const size_t prefixLen = static_cast<size_t>(dot - filename);
        if (prefixLen + 10 < sizeof(prevPath)) {
            std::memcpy(prevPath, filename, prefixLen);
            std::snprintf(prevPath + prefixLen, sizeof(prevPath) - prefixLen, ".prev%s", dot);
        }
    }
    if (prevPath[0] == '\0') {
        std::snprintf(prevPath, sizeof(prevPath), "%s.prev", filename);
    }
    if (!MoveFileExA(filename, prevPath, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileA(filename);
    }
}
} // namespace

void Logger::Init(const char* filename, bool enabled, uint32_t maxSizeKB) {
    if (!g_csInitialized) {
        InitializeCriticalSection(&g_logCs);
        g_csInitialized = true;
    }
    EnterCriticalSection(&g_logCs);
    g_logEnabled = enabled;
    if (!g_logEnabled) {
        LeaveCriticalSection(&g_logCs);
        return;
    }
    if (!g_logFile) {
        RotateLogIfTooLarge(filename, maxSizeKB);
        g_logFile = std::fopen(filename, "a");
        if (g_logFile) {
            SYSTEMTIME st{};
            GetLocalTime(&st);
            std::fprintf(g_logFile,
                "\n============================================================\n"
                " SmartFireControl Runtime Log (Step 4C V2)\n"
                " Started: %04u-%02u-%02u %02u:%02u:%02u.%03u (PID=%lu)\n"
                "============================================================\n",
                st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                static_cast<unsigned long>(GetCurrentProcessId()));
            std::fflush(g_logFile);
        }
    }
    LeaveCriticalSection(&g_logCs);
}

void Logger::Shutdown() {
    if (!g_csInitialized) {
        return;
    }
    EnterCriticalSection(&g_logCs);
    if (g_logFile) {
        std::fprintf(g_logFile, "[SHUTDOWN] Logger closed cleanly.\n");
        std::fflush(g_logFile);
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
    LeaveCriticalSection(&g_logCs);
}

void Logger::Log(const char* fmt, ...) {
    if (!g_csInitialized || !g_logEnabled) {
        return;
    }
    EnterCriticalSection(&g_logCs);
    if (g_logFile) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        std::fprintf(g_logFile, "[%02u:%02u:%02u.%03u] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

        va_list args;
        va_start(args, fmt);
        std::vfprintf(g_logFile, fmt, args);
        va_end(args);

        std::fputc('\n', g_logFile);
        std::fflush(g_logFile);
    }
    LeaveCriticalSection(&g_logCs);
}

} // namespace sfc
