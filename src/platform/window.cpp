#include "platform/window.hpp"

#include "core/text.hpp"
#include "platform/instance.hpp"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <cmath>

namespace vrctt::platform {

namespace {

constexpr UINT k_wake_message  = WM_APP + 1;
constexpr int  k_resize_border = 6;
constexpr int  k_min_width     = 760;
constexpr int  k_min_height    = 480;

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

HWND as_hwnd(void* h) noexcept { return static_cast<HWND>(h); }

} // namespace

Window::~Window()
{
    if (wake_state_) {
        wake_state_->hwnd.store(nullptr, std::memory_order_release);
    }
    if (hwnd_ != nullptr) {
        ::DestroyWindow(as_hwnd(hwnd_));
        hwnd_ = nullptr;
    }
}

bool Window::create(const Config& cfg)
{
    const HINSTANCE inst = ::GetModuleHandleW(nullptr);
    WNDCLASSEXW     wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc   = reinterpret_cast<WNDPROC>(&Window::proc);
    wc.hInstance     = inst;
    wc.hCursor       = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = instance::k_main_window_class;
    ::RegisterClassExW(&wc);

    POINT cursor{};
    ::GetCursorPos(&cursor);
    const HMONITOR mon   = ::MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
    UINT           dpi_x = 96;
    UINT           dpi_y = 96;
    (void)::GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y);
    const float scale = static_cast<float>(dpi_x) / 96.0f;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    ::GetMonitorInfoW(mon, &mi);
    const int work_w = mi.rcWork.right - mi.rcWork.left;
    const int work_h = mi.rcWork.bottom - mi.rcWork.top;
    const int w      = std::min(static_cast<int>(std::lround(cfg.width * scale)), work_w);
    const int h      = std::min(static_cast<int>(std::lround(cfg.height * scale)), work_h);
    const int x      = mi.rcWork.left + (work_w - w) / 2;
    const int y      = mi.rcWork.top + (work_h - h) / 2;

    constexpr DWORD style = WS_POPUP | WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    const std::wstring wtitle = core::text::widen(cfg.title);
    hwnd_ = ::CreateWindowExW(0, instance::k_main_window_class, wtitle.c_str(), style,
                              x, y, w, h, nullptr, nullptr, inst, this);
    if (hwnd_ == nullptr) { return false; }

    wake_state_->hwnd.store(hwnd_, std::memory_order_release);
    wake_state_->pending.store(false, std::memory_order_release);
    platform_.attach(hwnd_);

    const MARGINS shadow{1, 1, 1, 1};
    ::DwmExtendFrameIntoClientArea(as_hwnd(hwnd_), &shadow);
    const int round = 2; // DWMWCP_ROUND on Windows 11
    ::DwmSetWindowAttribute(as_hwnd(hwnd_), DWMWA_WINDOW_CORNER_PREFERENCE, &round, sizeof(round));
    ::SetWindowPos(as_hwnd(hwnd_), nullptr, 0, 0, 0, 0,
                   SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    return true;
}

void Window::show()
{
    ::ShowWindow(as_hwnd(hwnd_), SW_SHOW);
    ::UpdateWindow(as_hwnd(hwnd_));
    ::SetForegroundWindow(as_hwnd(hwnd_));
}

void Window::show_blank(std::uint32_t rgb)
{
    HWND h = as_hwnd(hwnd_);
    ::ShowWindow(h, SW_SHOW);
    ::SetForegroundWindow(h);
    RECT r{};
    ::GetClientRect(h, &r);
    if (HDC dc = ::GetDC(h)) {
        HBRUSH brush = ::CreateSolidBrush(RGB((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff));
        ::FillRect(dc, &r, brush);
        ::DeleteObject(brush);
        ::ReleaseDC(h, dc);
    }
}

bool Window::pump_messages()
{
    bool alive = true;
    MSG  msg{};
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { alive = false; }
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
    return alive;
}

void Window::wait_messages(std::uint32_t timeout_ms)
{
    ::MsgWaitForMultipleObjectsEx(0, nullptr, timeout_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
}

void Window::wake() const noexcept
{
    if (!wake_state_) { return; }
    void* h = wake_state_->hwnd.load(std::memory_order_acquire);
    if (h != nullptr && !wake_state_->pending.exchange(true, std::memory_order_acq_rel)) {
        if (!::PostMessageW(as_hwnd(h), k_wake_message, 0, 0)) {
            wake_state_->pending.store(false, std::memory_order_release);
        }
    }
}

void Window::wake_handle(void* hwnd) noexcept
{
    if (hwnd != nullptr) { ::PostMessageW(as_hwnd(hwnd), k_wake_message, 0, 0); }
}

std::function<void()> Window::waker() const
{
    std::weak_ptr<WakeState> weak = wake_state_;
    return [weak = std::move(weak)] {
        if (auto st = weak.lock()) {
            void* h = st->hwnd.load(std::memory_order_acquire);
            if (h != nullptr && !st->pending.exchange(true, std::memory_order_acq_rel)) {
                if (!::PostMessageW(as_hwnd(h), k_wake_message, 0, 0)) {
                    st->pending.store(false, std::memory_order_release);
                }
            }
        }
    };
}

bool Window::maximized() const noexcept
{
    return hwnd_ != nullptr && ::IsZoomed(as_hwnd(hwnd_)) != FALSE;
}

std::pair<int, int> Window::logical_size() const
{
    RECT r{};
    if (::IsZoomed(as_hwnd(hwnd_)) || ::IsIconic(as_hwnd(hwnd_))) {
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        if (::GetWindowPlacement(as_hwnd(hwnd_), &wp)) { r = wp.rcNormalPosition; }
    } else {
        ::GetWindowRect(as_hwnd(hwnd_), &r);
    }
    const float s = dpi_scale() > 0.0f ? dpi_scale() : 1.0f;
    return {
        static_cast<int>(std::lround(static_cast<float>(r.right - r.left) / s)),
        static_cast<int>(std::lround(static_cast<float>(r.bottom - r.top) / s)),
    };
}

void Window::minimize() const noexcept { ::ShowWindow(as_hwnd(hwnd_), SW_MINIMIZE); }

void Window::toggle_maximize() const noexcept
{
    ::ShowWindow(as_hwnd(hwnd_), maximized() ? SW_RESTORE : SW_MAXIMIZE);
}

void Window::request_close() const noexcept { ::PostMessageW(as_hwnd(hwnd_), WM_CLOSE, 0, 0); }

void Window::set_dark_frame(bool dark) const noexcept
{
    const BOOL v = dark ? TRUE : FALSE;
    ::DwmSetWindowAttribute(as_hwnd(hwnd_), DWMWA_USE_IMMERSIVE_DARK_MODE, &v, sizeof(v));
}

std::intptr_t Window::nc_hit_test(std::intptr_t lparam) const
{
    HWND hwnd = as_hwnd(hwnd_);
    RECT wr{};
    ::GetWindowRect(hwnd, &wr);
    const int   x     = GET_X_LPARAM(lparam) - wr.left;
    const int   y     = GET_Y_LPARAM(lparam) - wr.top;
    const int   w     = wr.right - wr.left;
    const int   h     = wr.bottom - wr.top;
    const float scale = platform_.dpi_scale();

    if (!maximized()) {
        const int  b = std::max(4, static_cast<int>(std::lround(k_resize_border * scale)));
        const bool l = x < b;
        const bool r = x >= w - b;
        const bool t = y < b;
        const bool d = y >= h - b;
        if (t && l) { return HTTOPLEFT; }
        if (t && r) { return HTTOPRIGHT; }
        if (d && l) { return HTBOTTOMLEFT; }
        if (d && r) { return HTBOTTOMRIGHT; }
        if (l) { return HTLEFT; }
        if (r) { return HTRIGHT; }
        if (t) { return HTTOP; }
        if (d) { return HTBOTTOM; }
    }
    if (hit_test) {
        const float ls = logical_scale();
        switch (hit_test({static_cast<float>(x) / ls, static_cast<float>(y) / ls})) {
        case HitZone::caption:         return HTCAPTION;
        case HitZone::maximize_button: return HTMAXBUTTON;
        case HitZone::client:          break;
        }
    }
    return HTCLIENT;
}

std::intptr_t __stdcall Window::proc(void* hwnd, std::uint32_t msg, std::uintptr_t wparam, std::intptr_t lparam)
{
    HWND  h    = as_hwnd(hwnd);
    auto* self = reinterpret_cast<Window*>(::GetWindowLongPtrW(h, GWLP_USERDATA));
    if (self == nullptr) {
        if (msg == WM_NCCREATE) {
            self = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            ::SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return ::DefWindowProcW(h, msg, wparam, lparam);
    }
    return self->handle_message(hwnd, msg, wparam, lparam);
}

std::intptr_t Window::handle_message(void* hwnd, std::uint32_t msg, std::uintptr_t wparam, std::intptr_t lparam)
{
    HWND h    = as_hwnd(hwnd);
    activity_ = true;
    (void)platform_.handle_message(hwnd, msg, wparam, lparam);
    if (strata::win32_platform::swallows(msg)) { return 0; }

    switch (msg) {
    case WM_NCCALCSIZE:
        if (wparam != 0) {
            if (::IsZoomed(h)) {
                auto*      p   = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
                const UINT dpi = ::GetDpiForWindow(h);
                const int  pad = ::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                const int  fx  = ::GetSystemMetricsForDpi(SM_CXFRAME, dpi) + pad;
                const int  fy  = ::GetSystemMetricsForDpi(SM_CYFRAME, dpi) + pad;
                p->rgrc[0].left += fx;
                p->rgrc[0].right -= fx;
                p->rgrc[0].top += fy;
                p->rgrc[0].bottom -= fy;
                APPBARDATA abd{};
                abd.cbSize = sizeof(abd);
                if ((::SHAppBarMessage(ABM_GETSTATE, &abd) & ABS_AUTOHIDE) != 0 &&
                    ::SHAppBarMessage(ABM_GETTASKBARPOS, &abd)) {
                    const HMONITOR mon = ::MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
                    const HMONITOR tb  = ::MonitorFromRect(&abd.rc, MONITOR_DEFAULTTONEAREST);
                    if (mon == tb) {
                        switch (abd.uEdge) {
                        case ABE_BOTTOM: p->rgrc[0].bottom -= 1; break;
                        case ABE_TOP:    p->rgrc[0].top += 1; break;
                        case ABE_LEFT:   p->rgrc[0].left += 1; break;
                        case ABE_RIGHT:  p->rgrc[0].right -= 1; break;
                        default: break;
                        }
                    }
                }
            }
            return 0;
        }
        break;
    case WM_NCHITTEST:
        return nc_hit_test(lparam);
    case WM_NCACTIVATE:
        active_ = wparam != 0;
        return ::DefWindowProcW(h, msg, wparam, -1);
    case WM_GETMINMAXINFO: {
        auto*       mm    = reinterpret_cast<MINMAXINFO*>(lparam);
        const UINT  dpi   = ::GetDpiForWindow(h);
        const float scale = dpi > 0 ? static_cast<float>(dpi) / 96.0f : platform_.dpi_scale();
        mm->ptMinTrackSize.x = static_cast<LONG>(k_min_width * scale);
        mm->ptMinTrackSize.y = static_cast<LONG>(k_min_height * scale);
        return 0;
    }
    case WM_NCMOUSEMOVE:
        if (wparam == HTMAXBUTTON) {
            if (!max_hover_) {
                max_hover_ = true;
                TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE | TME_NONCLIENT, h, 0};
                ::TrackMouseEvent(&t);
            }
        } else {
            max_hover_ = false;
        }
        break;
    case WM_NCMOUSELEAVE:
        max_hover_ = false;
        max_down_  = false;
        break;
    case WM_NCLBUTTONDOWN:
        if (wparam == HTMAXBUTTON) {
            max_down_ = true;
            return 0;
        }
        break;
    case WM_NCLBUTTONUP:
        if (wparam == HTMAXBUTTON) {
            if (max_down_) { toggle_maximize(); }
            max_down_ = false;
            return 0;
        }
        break;
    case WM_NCRBUTTONUP:
        if (wparam == HTCAPTION) {
            const HMENU menu = ::GetSystemMenu(h, FALSE);
            const BOOL  cmd  = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                                GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), 0, h, nullptr);
            if (cmd != 0) { ::PostMessageW(h, WM_SYSCOMMAND, static_cast<WPARAM>(cmd), 0); }
            return 0;
        }
        break;
    case WM_ENTERSIZEMOVE: sizing_ = true; break;
    case WM_EXITSIZEMOVE:
        sizing_ = false;
        if (on_bounds_changed) { on_bounds_changed(); }
        break;
    case WM_SIZE:
        minimized_ = wparam == SIZE_MINIMIZED;
        if (!minimized_) {
            resized_ = true;
            if (sizing_ && on_live_resize) { on_live_resize(); }
        }
        return 0;
    case WM_DPICHANGED: {
        pending_dpi_  = static_cast<float>(HIWORD(wparam)) / 96.0f;
        const RECT* r = reinterpret_cast<const RECT*>(lparam);
        ::SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                       SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT && platform_.apply_cursor()) { return TRUE; }
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_CLOSE:
        quit_ = true;
        return 0;
    case k_wake_message:
        if (wake_state_) { wake_state_->pending.store(false, std::memory_order_release); }
        return 0;
    default:
        break;
    }
    return ::DefWindowProcW(h, msg, wparam, lparam);
}

} // namespace vrctt::platform
