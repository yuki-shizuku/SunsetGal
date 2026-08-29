// crash_handler.cpp — MiniDumpWriteDump-based crash reporting.
#include "crash_handler.h"

#include <windows.h>
#include <dbghelp.h>

#include <spdlog/spdlog.h>

namespace sunset_runtime {

namespace {

LONG WINAPI crash_filter(EXCEPTION_POINTERS* info) {
    // Re-entry guard: a crash inside the filter (e.g. dbghelp failing to
    // load) must not recurse.
    static LONG in_handler = 0;
    if (InterlockedExchange(&in_handler, 1)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    const DWORD code = info ? info->ExceptionRecord->ExceptionCode : 0;
    void* addr = info ? info->ExceptionRecord->ExceptionAddress : nullptr;
    spdlog::critical("[Crash] unhandled exception 0x{:08X} at {}",
                     code, addr);

    HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
    if (!dbghelp) {
        spdlog::critical("[Crash] dbghelp.dll not loadable; no minidump written");
        return EXCEPTION_CONTINUE_SEARCH;
    }
    using MiniDumpWriteDumpFn = BOOL(WINAPI*)(
        HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, const PMINIDUMP_EXCEPTION_INFORMATION,
        const PMINIDUMP_USER_STREAM_INFORMATION, const PMINIDUMP_CALLBACK_INFORMATION);
    auto write_dump = reinterpret_cast<MiniDumpWriteDumpFn>(
        GetProcAddress(dbghelp, "MiniDumpWriteDump"));
    if (!write_dump) {
        spdlog::critical("[Crash] MiniDumpWriteDump not found in dbghelp.dll");
        return EXCEPTION_CONTINUE_SEARCH;
    }

    const wchar_t* dump_path = L"run_crash.dmp";
    HANDLE file = CreateFileW(dump_path, GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        spdlog::critical("[Crash] cannot create '{}'", "run_crash.dmp");
        return EXCEPTION_CONTINUE_SEARCH;
    }

    MINIDUMP_EXCEPTION_INFORMATION mei{};
    mei.ThreadId          = GetCurrentThreadId();
    mei.ExceptionPointers = info;
    mei.ClientPointers    = FALSE;

    const BOOL ok = write_dump(GetCurrentProcess(), GetCurrentProcessId(), file,
                               MiniDumpNormal, &mei, nullptr, nullptr);
    CloseHandle(file);
    if (ok) {
        spdlog::critical("[Crash] minidump written: run_crash.dmp");
    } else {
        spdlog::critical("[Crash] MiniDumpWriteDump failed (last error {})",
                         GetLastError());
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void install_crash_handler() {
    SetUnhandledExceptionFilter(crash_filter);
}

}  // namespace sunset_runtime
