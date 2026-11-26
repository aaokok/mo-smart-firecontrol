#include "bridge/logger.h"

#include <windows.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>

namespace sfc {

namespace {
CRITICAL_SECTION g_logCs{};
bool g_csInitialized = false;
FILE* g_logFile = nullptr;
} // namespace

void Logger::Init(const char* filename) {
    if (!g_csInitialized) {
        InitializeCriticalSection(&g_logCs);
        g_csInitialized = true;
    }
    EnterCriticalSection(&g_logCs);
    if (!g_logFile) {
        // Append across consecutive A/B test matches; auto-truncate if log exceeds 8 MB.
        const char* openMode = "a";
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExA(filename, GetFileExInfoStandard, &fad)) {
            const uint64_t fileSize =
                (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
            if (fileSize > (8ull * 1024ull * 1024ull)) {
                openMode = "w";
            }
        }
        g_logFile = std::fopen(filename, openMode);
        if (g_logFile) {
            SYSTEMTIME st{};
            GetLocalTime(&st);
            std::fprintf(g_logFile,
                "\n============================================================\n"
                " SmartFireControl Runtime Log (Step 4A V2 Core)\n"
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
    if (!g_csInitialized) {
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
