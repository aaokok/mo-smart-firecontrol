#pragma once

#include <cstdint>

namespace sfc {

class Logger {
public:
    static void Init(const char* filename = "SmartFireControl.log", bool enabled = true, uint32_t maxSizeKB = 512u);
    static void Shutdown();
    static void Log(const char* fmt, ...);
};

} // namespace sfc
