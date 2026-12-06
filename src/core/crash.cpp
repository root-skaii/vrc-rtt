#include "core/crash.hpp"

#include "core/paths.hpp"
#include "core/text.hpp"

#include <windows.h>

#include <cstdio>
#include <format>

namespace vrctt::core::crash {

namespace {

LONG WINAPI unhandled_filter(EXCEPTION_POINTERS* ep)
{
    const DWORD code = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionCode : 0;
    const void* addr = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionAddress : nullptr;

    (void)paths::ensure_dir(paths::logs_dir());
    const std::string path = paths::join(paths::logs_dir(), "crash.txt");
    FILE* f = nullptr;
    _wfopen_s(&f, text::widen(path).c_str(), L"wb");
    if (f != nullptr) {
        const std::string txt = std::format(
            "VRC-RTT Crash Report\nExceptionCode: 0x{:08X}\nAddress: 0x{:016X}\nPID: {}\nTID: {}\n",
            static_cast<unsigned int>(code),
            reinterpret_cast<std::uintptr_t>(addr),
            ::GetCurrentProcessId(),
            ::GetCurrentThreadId());
        std::fwrite(txt.data(), 1, txt.size(), f);
        std::fclose(f);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

void install()
{
    ::SetUnhandledExceptionFilter(unhandled_filter);
}

} // namespace vrctt::core::crash
