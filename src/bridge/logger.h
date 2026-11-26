#pragma once

namespace sfc {

class Logger {
public:
    static void Init(const char* filename = "SmartFireControl.log");
    static void Shutdown();
    static void Log(const char* fmt, ...);
};

} // namespace sfc
