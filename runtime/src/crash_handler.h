// crash_handler.h — MiniDump crash reporting for the runtime.
#pragma once

namespace sunset_runtime {

// Installs a global unhandled-exception filter that writes a minidump
// (run_crash.dmp) next to the current working directory and logs the fault
// address. Safe to call once at process start.
void install_crash_handler();

}  // namespace sunset_runtime
