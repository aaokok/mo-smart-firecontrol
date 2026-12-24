#pragma once

namespace sfc {

// Detailed diagnostic dump (triggered via F9 hotkey or SFC_ProbeDump CommandClass).
// Separated from probe_hooks.cpp so the hook entry file stays focused on Syringe dispatch.
void DumpDetailedProbeSnapshot(const char* trigger, int humanCmdCount) noexcept;

} // namespace sfc
