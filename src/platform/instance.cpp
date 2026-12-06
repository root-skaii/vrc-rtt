#include "platform/instance.hpp"

#include <windows.h>

namespace vrctt::platform::instance {

namespace {
HANDLE g_mutex = nullptr;
} // namespace

bool acquire_or_activate_existing()
{
    g_mutex = ::CreateMutexW(nullptr, TRUE, L"Local\\VRC_RTT_SingleInstance_Mutex");
    if (g_mutex == nullptr) { return true; }
    if (::GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND hwnd = ::FindWindowW(k_main_window_class, nullptr)) {
            if (::IsIconic(hwnd)) { ::ShowWindow(hwnd, SW_RESTORE); }
            ::SetForegroundWindow(hwnd);
        }
        ::CloseHandle(g_mutex);
        g_mutex = nullptr;
        return false;
    }
    return true;
}

void release()
{
    if (g_mutex != nullptr) {
        ::CloseHandle(g_mutex);
        g_mutex = nullptr;
    }
}

} // namespace vrctt::platform::instance
